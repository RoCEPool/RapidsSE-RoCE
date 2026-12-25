from __future__ import annotations

import errno
import os
import stat
import tempfile
import threading
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from .config import RuntimeConfig
from .errors import (AlreadyExists, DirectoryNotEmpty, IsDirectory, NotDirectory,
                     NotFound, RagssdError)
from .filesystem import ObjectFileSystem
from .metadata import InodeRecord


def _load_fuse() -> tuple[Any, Any]:
    try:
        import pyfuse3  # type: ignore
        import trio  # type: ignore
    except ImportError as error:
        raise RuntimeError(
            "POSIX mount requires pyfuse3 and trio. Install the distro packages "
            "python3-pyfuse3/python3-trio and ensure /dev/fuse is available. "
            "The storage core and CLI remain usable without the optional mount adapter."
        ) from error
    return pyfuse3, trio


def _errno(error: Exception) -> int:
    if isinstance(error, NotFound):
        return errno.ENOENT
    if isinstance(error, AlreadyExists):
        return errno.EEXIST
    if isinstance(error, NotDirectory):
        return errno.ENOTDIR
    if isinstance(error, IsDirectory):
        return errno.EISDIR
    if isinstance(error, DirectoryNotEmpty):
        return errno.ENOTEMPTY
    if isinstance(error, PermissionError):
        return errno.EACCES
    if isinstance(error, ValueError):
        return errno.EINVAL
    return errno.EIO


@dataclass
class Handle:
    inode: int
    flags: int
    descriptor: int | None = None
    temporary_path: Path | None = None
    dirty: bool = False


def mount(config: RuntimeConfig, mountpoint: str, foreground: bool = True) -> None:
    pyfuse3, trio = _load_fuse()
    target = Path(mountpoint).resolve()
    if not target.is_dir():
        raise RuntimeError(f"mountpoint is not a directory: {target}")
    filesystem = ObjectFileSystem(config)

    class Operations(pyfuse3.Operations):
        enable_writeback_cache = False

        def __init__(self) -> None:
            super().__init__()
            self.handles: dict[int, Handle] = {}
            self.next_handle = 1
            self.lock = threading.RLock()
            self.staging = config.metadata_root / "staging"
            self.staging.mkdir(parents=True, exist_ok=True)

        @staticmethod
        def attrs(record: InodeRecord) -> Any:
            result = pyfuse3.EntryAttributes()
            result.st_ino = record.inode
            result.generation = record.version
            result.entry_timeout = 1.0
            result.attr_timeout = 1.0
            result.st_mode = record.mode
            result.st_nlink = record.nlink
            result.st_uid = record.uid
            result.st_gid = record.gid
            result.st_rdev = 0
            result.st_size = record.size
            result.st_blksize = 4096
            result.st_blocks = (record.size + 511) // 512
            result.st_atime_ns = record.atime_ns
            result.st_mtime_ns = record.mtime_ns
            result.st_ctime_ns = record.ctime_ns
            return result

        def fail(self, error: Exception) -> None:
            raise pyfuse3.FUSEError(_errno(error))

        async def lookup(self, parent_inode: int, name: bytes, ctx: Any = None) -> Any:
            try:
                return self.attrs(filesystem.metadata.lookup_child(parent_inode, os.fsdecode(name)))
            except Exception as error:
                self.fail(error)

        async def getattr(self, inode: int, ctx: Any = None) -> Any:
            try:
                return self.attrs(filesystem.metadata.get_inode(inode))
            except Exception as error:
                self.fail(error)

        async def opendir(self, inode: int, ctx: Any) -> int:
            try:
                record = filesystem.metadata.get_inode(inode)
                if record.kind != "directory":
                    raise NotDirectory(str(inode))
                return inode
            except Exception as error:
                self.fail(error)

        async def readdir(self, inode: int, start_id: int, token: Any) -> None:
            try:
                rows = filesystem.metadata.listdir(inode)
                for index, (name, record) in enumerate(rows, start=1):
                    if index <= start_id:
                        continue
                    if not pyfuse3.readdir_reply(token, os.fsencode(name), self.attrs(record), index):
                        break
            except Exception as error:
                self.fail(error)

        async def releasedir(self, inode: int) -> None:
            return None

        def _new_handle(self, inode: int, flags: int, writable: bool) -> int:
            with self.lock:
                handle_id = self.next_handle
                self.next_handle += 1
                handle = Handle(inode, flags)
                if writable:
                    descriptor, name = tempfile.mkstemp(prefix=f"inode-{inode}-", dir=self.staging)
                    handle.descriptor, handle.temporary_path = descriptor, Path(name)
                    if not (flags & os.O_TRUNC):
                        data = filesystem.read_inode(filesystem.metadata.get_inode(inode))
                        os.write(descriptor, data)
                    handle.dirty = bool(flags & os.O_TRUNC)
                self.handles[handle_id] = handle
                return handle_id

        async def open(self, inode: int, flags: int, ctx: Any) -> Any:
            try:
                record = filesystem.metadata.get_inode(inode)
                if record.kind != "file":
                    raise IsDirectory(str(inode))
                writable = bool(flags & (os.O_WRONLY | os.O_RDWR))
                info = pyfuse3.FileInfo(fh=self._new_handle(inode, flags, writable))
                info.direct_io = True
                return info
            except Exception as error:
                self.fail(error)

        async def create(self, parent_inode: int, name: bytes, mode: int, flags: int, ctx: Any) -> Any:
            try:
                record = filesystem.metadata.create_child(parent_inode, os.fsdecode(name), "file", mode,
                                                          getattr(ctx, "uid", None), getattr(ctx, "gid", None))
                info = pyfuse3.FileInfo(fh=self._new_handle(record.inode, flags | os.O_RDWR, True))
                info.direct_io = True
                return info, self.attrs(record)
            except Exception as error:
                self.fail(error)

        async def read(self, handle_id: int, offset: int, size: int) -> bytes:
            try:
                handle = self.handles[handle_id]
                if handle.descriptor is not None:
                    return os.pread(handle.descriptor, size, offset)
                data = filesystem.read_inode(filesystem.metadata.get_inode(handle.inode))
                return data[offset:offset + size]
            except Exception as error:
                self.fail(error)

        async def write(self, handle_id: int, offset: int, buf: bytes) -> int:
            try:
                handle = self.handles[handle_id]
                if handle.descriptor is None:
                    raise PermissionError("file was not opened for write")
                written = os.pwrite(handle.descriptor, bytes(buf), offset)
                handle.dirty = True
                return written
            except Exception as error:
                self.fail(error)

        def _commit_handle(self, handle: Handle) -> None:
            if handle.descriptor is not None and handle.dirty:
                os.fsync(handle.descriptor)
                size = os.fstat(handle.descriptor).st_size
                data = os.pread(handle.descriptor, size, 0)
                filesystem.write_inode(handle.inode, data)
                handle.dirty = False

        async def flush(self, handle_id: int) -> None:
            try:
                self._commit_handle(self.handles[handle_id])
            except Exception as error:
                self.fail(error)

        async def fsync(self, handle_id: int, datasync: bool) -> None:
            await self.flush(handle_id)

        async def release(self, handle_id: int) -> None:
            handle = self.handles.pop(handle_id, None)
            if handle is None:
                return
            try:
                self._commit_handle(handle)
            finally:
                if handle.descriptor is not None:
                    os.close(handle.descriptor)
                if handle.temporary_path is not None:
                    handle.temporary_path.unlink(missing_ok=True)

        async def mkdir(self, parent_inode: int, name: bytes, mode: int, ctx: Any) -> Any:
            try:
                record = filesystem.metadata.create_child(parent_inode, os.fsdecode(name), "directory", mode,
                                                          getattr(ctx, "uid", None), getattr(ctx, "gid", None))
                return self.attrs(record)
            except Exception as error:
                self.fail(error)

        async def unlink(self, parent_inode: int, name: bytes, ctx: Any) -> None:
            try:
                filesystem.metadata.unlink_child(parent_inode, os.fsdecode(name), False)
            except Exception as error:
                self.fail(error)

        async def rmdir(self, parent_inode: int, name: bytes, ctx: Any) -> None:
            try:
                filesystem.metadata.unlink_child(parent_inode, os.fsdecode(name), True)
            except Exception as error:
                self.fail(error)

        async def rename(self, parent_inode_old: int, name_old: bytes, parent_inode_new: int,
                         name_new: bytes, flags: int, ctx: Any) -> None:
            if flags:
                raise pyfuse3.FUSEError(errno.EINVAL)
            try:
                filesystem.metadata.rename_child(parent_inode_old, os.fsdecode(name_old),
                                                 parent_inode_new, os.fsdecode(name_new))
            except Exception as error:
                self.fail(error)

        async def setattr(self, inode: int, attr: Any, fields: Any, fh: int | None, ctx: Any) -> Any:
            try:
                if getattr(fields, "update_size", False):
                    filesystem.truncate_inode(inode, int(attr.st_size))
                record = filesystem.metadata.update_attributes(
                    inode,
                    mode=int(attr.st_mode) if getattr(fields, "update_mode", False) else None,
                    uid=int(attr.st_uid) if getattr(fields, "update_uid", False) else None,
                    gid=int(attr.st_gid) if getattr(fields, "update_gid", False) else None,
                    atime_ns=int(attr.st_atime_ns) if getattr(fields, "update_atime", False) else None,
                    mtime_ns=int(attr.st_mtime_ns) if getattr(fields, "update_mtime", False) else None,
                )
                return self.attrs(record)
            except Exception as error:
                self.fail(error)

        async def setxattr(self, inode: int, name: bytes, value: bytes, ctx: Any) -> None:
            try:
                filesystem.metadata.set_xattr(inode, os.fsdecode(name), os.fsdecode(value))
            except Exception as error:
                self.fail(error)

        async def getxattr(self, inode: int, name: bytes, ctx: Any) -> bytes:
            try:
                record = filesystem.metadata.get_inode(inode)
                key = os.fsdecode(name)
                if key == "user.ragssd.object_id" and record.object_id:
                    return os.fsencode(record.object_id)
                if key not in record.xattrs:
                    raise pyfuse3.FUSEError(errno.ENODATA)
                return os.fsencode(record.xattrs[key])
            except pyfuse3.FUSEError:
                raise
            except Exception as error:
                self.fail(error)

        async def statfs(self, ctx: Any) -> Any:
            infos = [os.statvfs(volume.root) for volume in filesystem.array.volumes.values()]
            result = pyfuse3.StatvfsData()
            result.f_bsize = infos[0].f_bsize; result.f_frsize = infos[0].f_frsize
            divisor = max(1, config.replicas)
            result.f_blocks = sum(item.f_blocks for item in infos) // divisor
            result.f_bfree = sum(item.f_bfree for item in infos) // divisor
            result.f_bavail = sum(item.f_bavail for item in infos) // divisor
            result.f_files = (1 << 63) - 1; result.f_ffree = (1 << 63) - filesystem.metadata.stat_summary()["next_inode"]
            result.f_favail = result.f_ffree; result.f_namemax = 255
            return result

    options = set(pyfuse3.default_options)
    options.add("fsname=ragssd-objectfs")
    options.add("default_permissions")
    options.add("allow_other")
    pyfuse3.init(Operations(), str(target), options)
    try:
        trio.run(pyfuse3.main)
    finally:
        pyfuse3.close(unmount=True)
        filesystem.close()
