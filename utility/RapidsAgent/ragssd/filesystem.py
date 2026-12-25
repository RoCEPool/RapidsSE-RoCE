from __future__ import annotations

import os
import stat as stat_module
from pathlib import Path
from typing import Any

from .array import SSDArray
from .config import RuntimeConfig
from .errors import AlreadyExists, IsDirectory, NotFound
from .metadata import InodeRecord, MetadataStore
from .util import new_object_id


class ObjectFileSystem:
    """POSIX-like namespace backed by sharded metadata and append-only SSD packs."""

    def __init__(self, config: RuntimeConfig):
        self.config = config
        self.metadata = MetadataStore(config)
        self.array = SSDArray(config)

    def mkdir(self, path: str, mode: int = 0o755, parents: bool = False) -> InodeRecord:
        if not parents:
            return self.metadata.create(path, "directory", mode)
        # Hold the namespace lock across the entire path walk. Locking only an
        # individual create leaves a dentry/inode visibility window between
        # adjacent components under high fan-in mkdir -p workloads.
        with self.metadata._lock:
            record = self.metadata.resolve("/")
            for part in path.strip("/").split("/") if path.strip("/") else []:
                try:
                    record = self.metadata.lookup_child(record.inode, part)
                except NotFound:
                    try:
                        record = self.metadata.create_child(record.inode, part, "directory", mode)
                    except AlreadyExists:
                        record = self.metadata.lookup_child(record.inode, part)
        return record

    def create(self, path: str, mode: int = 0o644) -> InodeRecord:
        return self.metadata.create(path, "file", mode)

    def write(self, path: str, data: bytes, create: bool = True, mode: int = 0o644) -> InodeRecord:
        with self.metadata._lock:
            try:
                record = self.metadata.resolve(path)
            except NotFound:
                if not create:
                    raise
                parent_path = str(Path(path).parent)
                parent = self.mkdir(parent_path, parents=True)
                name = Path(path).name
                try:
                    record = self.metadata.create_child(parent.inode, name, "file", mode)
                except AlreadyExists:
                    record = self.metadata.lookup_child(parent.inode, name)
        if record.kind != "file":
            raise IsDirectory(path)
        return self.write_inode(record.inode, data)

    def write_inode(self, inode: int, data: bytes) -> InodeRecord:
        record = self.metadata.get_inode(inode)
        if record.kind != "file":
            raise IsDirectory(str(inode))
        object_id = new_object_id(record.inode, record.version + 1)
        stored = self.array.write_object(object_id, bytes(data))
        return self.metadata.replace_file_data(record.inode, object_id, stored.size, stored.checksum, stored.extents)

    def write_from_file(self, path: str, source: str | Path, create: bool = True, mode: int = 0o644) -> InodeRecord:
        # MVP uses whole-object copy-on-write; the production data plane will stream pack extents.
        return self.write(path, Path(source).read_bytes(), create=create, mode=mode)

    def read_inode(self, record: InodeRecord) -> bytes:
        if record.kind != "file":
            raise IsDirectory(str(record.inode))
        return self.array.read_object(self.metadata.get_extents(record.inode), record.size, record.checksum)

    def read(self, path: str, offset: int = 0, length: int | None = None) -> bytes:
        record = self.metadata.resolve(path)
        data = self.read_inode(record)
        if offset < 0:
            raise ValueError("offset cannot be negative")
        return data[offset:] if length is None else data[offset:offset + max(0, length)]

    def read_object(self, object_id: str) -> bytes:
        return self.read_inode(self.metadata.lookup_object(object_id))

    def truncate_inode(self, inode: int, size: int) -> InodeRecord:
        if size < 0:
            raise ValueError("size cannot be negative")
        record = self.metadata.get_inode(inode)
        data = self.read_inode(record)
        if len(data) >= size:
            data = data[:size]
        else:
            data = data + (b"\x00" * (size - len(data)))
        return self.write_inode(inode, data)

    def object_plan(self, object_id: str) -> dict[str, Any]:
        record = self.metadata.lookup_object(object_id)
        return {"object_id": object_id, "inode": record.inode, "version": record.version,
                "size": record.size, "checksum": record.checksum,
                "physical_extents": self.array.physical_plan(self.metadata.get_extents(record.inode))}

    def listdir(self, path: str) -> list[dict[str, Any]]:
        return [{"name": name, "inode": record.inode, "kind": record.kind, "size": record.size,
                 "object_id": record.object_id, "version": record.version}
                for name, record in self.metadata.listdir(path)]

    def stat(self, path: str) -> dict[str, Any]:
        record = self.metadata.resolve(path)
        return self.inode_stat(record)

    @staticmethod
    def inode_stat(record: InodeRecord) -> dict[str, Any]:
        return {"inode": record.inode, "kind": record.kind, "mode": record.mode, "uid": record.uid,
                "gid": record.gid, "size": record.size, "atime_ns": record.atime_ns,
                "mtime_ns": record.mtime_ns, "ctime_ns": record.ctime_ns, "nlink": record.nlink,
                "object_id": record.object_id, "version": record.version, "checksum": record.checksum,
                "xattrs": record.xattrs}

    def unlink(self, path: str) -> None:
        self.metadata.unlink(path, expect_directory=False)

    def rmdir(self, path: str) -> None:
        self.metadata.unlink(path, expect_directory=True)

    def rename(self, source: str, destination: str) -> None:
        self.metadata.rename(source, destination)

    def set_context_hint(self, path: str, context_id: str) -> None:
        record = self.metadata.resolve(path)
        self.metadata.set_xattr(record.inode, "user.ragssd.context_hint", context_id)

    def health(self) -> dict[str, Any]:
        return {"schema_version": "ragssd.health/1.0", "execution_mode": self.config.execution_mode,
                "metadata": self.metadata.stat_summary(), "array": self.array.health()}

    def close(self) -> None:
        self.array.close()
        self.metadata.close()

    def __enter__(self) -> "ObjectFileSystem":
        return self

    def __exit__(self, exc_type: object, exc: object, traceback: object) -> None:
        self.close()
