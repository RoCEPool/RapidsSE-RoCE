from __future__ import annotations

import json
import os
import sqlite3
import stat as stat_module
import threading
from collections import OrderedDict
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Iterable

from .config import RuntimeConfig
from .errors import AlreadyExists, CorruptObject, DirectoryNotEmpty, IsDirectory, NotDirectory, NotFound
from .util import new_object_id, normalize_path, now_ns, stable_u64


ROOT_INODE = 1

_NAMESPACE_LOCKS_GUARD = threading.RLock()
_NAMESPACE_LOCKS: dict[str, threading.RLock] = {}


def _shared_namespace_lock(root: Path) -> threading.RLock:
    key = str(root.resolve())
    with _NAMESPACE_LOCKS_GUARD:
        return _NAMESPACE_LOCKS.setdefault(key, threading.RLock())


@dataclass(frozen=True)
class ExtentReplica:
    logical_offset: int
    length: int
    checksum: str
    replica_index: int
    volume_id: str
    pack_id: int
    physical_offset: int
    stored_length: int


@dataclass(frozen=True)
class InodeRecord:
    inode: int
    kind: str
    mode: int
    uid: int
    gid: int
    size: int
    atime_ns: int
    mtime_ns: int
    ctime_ns: int
    nlink: int
    object_id: str | None
    version: int
    checksum: str | None
    xattrs: dict[str, str]


class ConnectionCache:
    def __init__(self, maximum: int, synchronous: str):
        self.maximum = maximum
        self.synchronous = synchronous if synchronous in {"OFF", "NORMAL", "FULL", "EXTRA"} else "NORMAL"
        self._items: OrderedDict[Path, sqlite3.Connection] = OrderedDict()
        self._lock = threading.RLock()

    def get(self, path: Path, schema: tuple[str, ...]) -> sqlite3.Connection:
        with self._lock:
            connection = self._items.get(path)
            if connection is None:
                path.parent.mkdir(parents=True, exist_ok=True)
                connection = sqlite3.connect(path, timeout=30.0, isolation_level=None, check_same_thread=False)
                connection.row_factory = sqlite3.Row
                connection.execute("PRAGMA journal_mode=WAL")
                connection.execute(f"PRAGMA synchronous={self.synchronous}")
                connection.execute("PRAGMA busy_timeout=30000")
                connection.execute("PRAGMA foreign_keys=ON")
                for statement in schema:
                    connection.execute(statement)
                self._items[path] = connection
            # Connections are intentionally retained until MetadataStore.close().
            # Closing an LRU entry while another FUSE/ingest thread is executing
            # against that shard can invalidate an in-flight transaction. With
            # 256 shards the upper bound is 3*256 SQLite handles, which is safer
            # than connection eviction for this single-daemon MVP.
            return connection

    def close(self) -> None:
        with self._lock:
            for connection in self._items.values():
                connection.close()
            self._items.clear()


class MetadataStore:
    DENTRY_SCHEMA = (
        """CREATE TABLE IF NOT EXISTS dentries(
               parent_inode INTEGER NOT NULL, name TEXT NOT NULL, inode INTEGER NOT NULL,
               PRIMARY KEY(parent_inode, name), UNIQUE(inode)) WITHOUT ROWID""",
        "CREATE INDEX IF NOT EXISTS dentries_inode ON dentries(inode)",
    )
    INODE_SCHEMA = (
        """CREATE TABLE IF NOT EXISTS inodes(
               inode INTEGER PRIMARY KEY, kind TEXT NOT NULL, mode INTEGER NOT NULL,
               uid INTEGER NOT NULL, gid INTEGER NOT NULL, size INTEGER NOT NULL,
               atime_ns INTEGER NOT NULL, mtime_ns INTEGER NOT NULL, ctime_ns INTEGER NOT NULL,
               nlink INTEGER NOT NULL, object_id TEXT, version INTEGER NOT NULL,
               checksum TEXT, xattrs_json TEXT NOT NULL DEFAULT '{}')""",
        """CREATE TABLE IF NOT EXISTS extents(
               inode INTEGER NOT NULL, version INTEGER NOT NULL, logical_offset INTEGER NOT NULL,
               length INTEGER NOT NULL, checksum TEXT NOT NULL, replica_index INTEGER NOT NULL,
               volume_id TEXT NOT NULL, pack_id INTEGER NOT NULL, physical_offset INTEGER NOT NULL,
               stored_length INTEGER NOT NULL,
               PRIMARY KEY(inode, version, logical_offset, replica_index)) WITHOUT ROWID""",
        "CREATE INDEX IF NOT EXISTS extents_inode ON extents(inode, version, logical_offset)",
    )
    OBJECT_SCHEMA = (
        "CREATE TABLE IF NOT EXISTS objects(object_id TEXT PRIMARY KEY, inode INTEGER NOT NULL, version INTEGER NOT NULL) WITHOUT ROWID",
    )

    def __init__(self, config: RuntimeConfig):
        self.config = config
        self.root = config.metadata_root
        self.root.mkdir(parents=True, exist_ok=True)
        self.cache = ConnectionCache(config.connection_cache, config.sqlite_sync)
        # All MetadataStore instances addressing the same RAGSSD namespace
        # share one lock for cross-shard dentry/inode publication.
        self._lock = _shared_namespace_lock(self.root)
        self.control = sqlite3.connect(self.root / "control.sqlite3", timeout=30.0,
                                       isolation_level=None, check_same_thread=False)
        self.control.row_factory = sqlite3.Row
        self.control.execute("PRAGMA journal_mode=WAL")
        self.control.execute(f"PRAGMA synchronous={config.sqlite_sync}")
        self.control.execute("CREATE TABLE IF NOT EXISTS counters(name TEXT PRIMARY KEY, value INTEGER NOT NULL)")
        self.control.execute("INSERT OR IGNORE INTO counters(name,value) VALUES('inode',2)")
        self.control.execute("""CREATE TABLE IF NOT EXISTS journal(
            op_id TEXT PRIMARY KEY, op_type TEXT NOT NULL, payload_json TEXT NOT NULL,
            state TEXT NOT NULL, created_ns INTEGER NOT NULL, updated_ns INTEGER NOT NULL)""")
        self._ensure_root()
        self.recover_journal()

    def _shard(self, value: int | str) -> int:
        number = value if isinstance(value, int) else stable_u64(value)
        return int(number) & (self.config.metadata_shards - 1)

    def _dentry_db(self, parent_inode: int) -> sqlite3.Connection:
        index = self._shard(parent_inode)
        return self.cache.get(self.root / "dentry" / f"{index:04x}.sqlite3", self.DENTRY_SCHEMA)

    def _inode_db(self, inode: int) -> sqlite3.Connection:
        index = self._shard(inode)
        return self.cache.get(self.root / "inode" / f"{index:04x}.sqlite3", self.INODE_SCHEMA)

    def _object_db(self, object_id: str) -> sqlite3.Connection:
        index = self._shard(object_id)
        return self.cache.get(self.root / "object" / f"{index:04x}.sqlite3", self.OBJECT_SCHEMA)

    def _ensure_root(self) -> None:
        connection = self._inode_db(ROOT_INODE)
        timestamp = now_ns()
        connection.execute("""INSERT OR IGNORE INTO inodes
            (inode,kind,mode,uid,gid,size,atime_ns,mtime_ns,ctime_ns,nlink,object_id,version,checksum,xattrs_json)
            VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)""",
                           (ROOT_INODE, "directory", stat_module.S_IFDIR | 0o755, os.getuid(), os.getgid(), 0,
                            timestamp, timestamp, timestamp, 2, None, 0, None, "{}"))

    def allocate_inode(self) -> int:
        with self._lock:
            # The counter is the fast allocator, but the inode shards are the
            # source of truth. Never reuse an existing inode even if a copied,
            # restored or externally replaced control DB contains a stale
            # counter value.
            while True:
                self.control.execute("BEGIN IMMEDIATE")
                try:
                    value = int(self.control.execute(
                        "SELECT value FROM counters WHERE name='inode'").fetchone()[0])
                    self.control.execute("UPDATE counters SET value=? WHERE name='inode'", (value + 1,))
                    self.control.execute("COMMIT")
                except Exception:
                    self.control.execute("ROLLBACK")
                    raise
                row = self._inode_db(value).execute(
                    "SELECT inode FROM inodes WHERE inode=?", (value,)).fetchone()
                if row is None:
                    return value

    def _record_op(self, op_id: str, op_type: str, payload: dict[str, Any]) -> None:
        timestamp = now_ns()
        self.control.execute("INSERT INTO journal VALUES(?,?,?,?,?,?)",
                             (op_id, op_type, json.dumps(payload, separators=(",", ":")), "PENDING",
                              timestamp, timestamp))

    def _commit_op(self, op_id: str) -> None:
        # The journal is a crash-recovery intent log, not an audit log. Removing
        # committed rows prevents a central 100M-row bottleneck.
        self.control.execute("DELETE FROM journal WHERE op_id=?", (op_id,))

    def recover_journal(self) -> None:
        """Complete idempotent namespace operations interrupted between SQLite shards."""
        with self._lock:
            rows = self.control.execute("SELECT * FROM journal WHERE state='PENDING' ORDER BY created_ns").fetchall()
            for row in rows:
                payload = json.loads(row["payload_json"])
                if row["op_type"] == "create":
                    self._complete_create(payload)
                elif row["op_type"] == "unlink":
                    self._complete_unlink(payload)
                elif row["op_type"] == "rename":
                    self._complete_rename(payload)
                self._commit_op(row["op_id"])

    def _row_to_inode(self, row: sqlite3.Row) -> InodeRecord:
        return InodeRecord(
            inode=int(row["inode"]), kind=str(row["kind"]), mode=int(row["mode"]), uid=int(row["uid"]),
            gid=int(row["gid"]), size=int(row["size"]), atime_ns=int(row["atime_ns"]),
            mtime_ns=int(row["mtime_ns"]), ctime_ns=int(row["ctime_ns"]), nlink=int(row["nlink"]),
            object_id=row["object_id"], version=int(row["version"]), checksum=row["checksum"],
            xattrs=json.loads(row["xattrs_json"] or "{}"),
        )

    def get_inode(self, inode: int) -> InodeRecord:
        with self._lock:
            row = self._inode_db(inode).execute("SELECT * FROM inodes WHERE inode=?", (inode,)).fetchone()
            if row is None:
                raise NotFound(f"inode not found: {inode}")
            return self._row_to_inode(row)

    def lookup_child(self, parent_inode: int, name: str) -> InodeRecord:
        with self._lock:
            row = self._dentry_db(parent_inode).execute(
                "SELECT inode FROM dentries WHERE parent_inode=? AND name=?", (parent_inode, name)).fetchone()
            if row is None:
                raise NotFound(name)
            return self.get_inode(int(row["inode"]))

    def resolve(self, path: str) -> InodeRecord:
        path = normalize_path(path)
        current = self.get_inode(ROOT_INODE)
        if path == "/":
            return current
        for name in path.strip("/").split("/"):
            if current.kind != "directory":
                raise NotDirectory(path)
            current = self.lookup_child(current.inode, name)
        return current

    def resolve_parent(self, path: str) -> tuple[InodeRecord, str]:
        path = normalize_path(path)
        if path == "/":
            raise ValueError("root has no parent")
        parts = path.strip("/").split("/")
        name = parts.pop()
        parent = self.resolve("/" + "/".join(parts)) if parts else self.get_inode(ROOT_INODE)
        if parent.kind != "directory":
            raise NotDirectory(path)
        return parent, name

    def _insert_inode(self, payload: dict[str, Any]) -> None:
        self._inode_db(int(payload["inode"])).execute("""INSERT OR IGNORE INTO inodes
          (inode,kind,mode,uid,gid,size,atime_ns,mtime_ns,ctime_ns,nlink,object_id,version,checksum,xattrs_json)
          VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)""", (
            payload["inode"], payload["kind"], payload["mode"], payload["uid"], payload["gid"], payload["size"],
            payload["atime_ns"], payload["mtime_ns"], payload["ctime_ns"], payload["nlink"], payload.get("object_id"),
            payload["version"], payload.get("checksum"), json.dumps(payload.get("xattrs", {}), separators=(",", ":"))))

    def _complete_create(self, payload: dict[str, Any]) -> None:
        inode = int(payload["inode"])
        existing_inode = self._inode_db(inode).execute(
            "SELECT kind FROM inodes WHERE inode=?", (inode,)).fetchone()
        if existing_inode is not None and str(existing_inode["kind"]) != str(payload["kind"]):
            raise CorruptObject(f"inode {inode} kind collision during namespace publication")
        existing_dentry = self._dentry_db(int(payload["parent_inode"])).execute(
            "SELECT inode FROM dentries WHERE parent_inode=? AND name=?",
            (payload["parent_inode"], payload["name"])).fetchone()
        if existing_dentry is not None and int(existing_dentry["inode"]) != inode:
            raise CorruptObject("dentry points to a different inode during create replay")
        self._insert_inode(payload)
        self._dentry_db(int(payload["parent_inode"])).execute(
            "INSERT OR IGNORE INTO dentries(parent_inode,name,inode) VALUES(?,?,?)",
            (payload["parent_inode"], payload["name"], payload["inode"]))
        if payload.get("object_id"):
            self._object_db(payload["object_id"]).execute(
                "INSERT OR IGNORE INTO objects(object_id,inode,version) VALUES(?,?,?)",
                (payload["object_id"], payload["inode"], payload["version"]))

    def create(self, path: str, kind: str, mode: int, uid: int | None = None, gid: int | None = None) -> InodeRecord:
        parent, name = self.resolve_parent(path)
        return self.create_child(parent.inode, name, kind, mode, uid, gid)

    def create_child(self, parent_inode: int, name: str, kind: str, mode: int,
                     uid: int | None = None, gid: int | None = None) -> InodeRecord:
        if not name or "/" in name or len(name.encode("utf-8")) > 255:
            raise ValueError("invalid POSIX name")
        with self._lock:
            parent = self.get_inode(parent_inode)
            if parent.kind != "directory":
                raise NotDirectory(str(parent_inode))
            try:
                self.lookup_child(parent.inode, name)
            except NotFound:
                pass
            else:
                raise AlreadyExists(name)
            inode = self.allocate_inode()
            timestamp = now_ns()
            if kind == "directory":
                full_mode, nlink, object_id = stat_module.S_IFDIR | (mode & 0o7777), 2, None
            elif kind == "file":
                full_mode, nlink, object_id = stat_module.S_IFREG | (mode & 0o7777), 1, new_object_id(inode, 0)
            else:
                raise ValueError(f"unsupported inode kind: {kind}")
            payload = {
                "parent_inode": parent.inode, "name": name, "inode": inode, "kind": kind,
                "mode": full_mode, "uid": os.getuid() if uid is None else uid,
                "gid": os.getgid() if gid is None else gid, "size": 0, "atime_ns": timestamp,
                "mtime_ns": timestamp, "ctime_ns": timestamp, "nlink": nlink, "object_id": object_id,
                "version": 0, "checksum": None, "xattrs": {},
            }
            op_id = f"create-{inode}-{timestamp}"
            self._record_op(op_id, "create", payload)
            self._complete_create(payload)
            self._commit_op(op_id)
            if kind == "directory":
                self._inode_db(parent.inode).execute("UPDATE inodes SET nlink=nlink+1,mtime_ns=? WHERE inode=?",
                                                     (timestamp, parent.inode))
            return self.get_inode(inode)

    def listdir(self, inode_or_path: int | str) -> list[tuple[str, InodeRecord]]:
        with self._lock:
            directory = self.get_inode(inode_or_path) if isinstance(inode_or_path, int) else self.resolve(inode_or_path)
            if directory.kind != "directory":
                raise NotDirectory(str(inode_or_path))
            rows = self._dentry_db(directory.inode).execute(
                "SELECT name,inode FROM dentries WHERE parent_inode=? ORDER BY name", (directory.inode,)).fetchall()
            return [(str(row["name"]), self.get_inode(int(row["inode"]))) for row in rows]

    def get_extents(self, inode: int, version: int | None = None) -> list[ExtentReplica]:
        with self._lock:
            record = self.get_inode(inode)
            version = record.version if version is None else version
            rows = self._inode_db(inode).execute(
                "SELECT * FROM extents WHERE inode=? AND version=? ORDER BY logical_offset,replica_index",
                (inode, version)).fetchall()
            return [ExtentReplica(logical_offset=int(row["logical_offset"]), length=int(row["length"]),
                                  checksum=str(row["checksum"]), replica_index=int(row["replica_index"]),
                                  volume_id=str(row["volume_id"]), pack_id=int(row["pack_id"]),
                                  physical_offset=int(row["physical_offset"]), stored_length=int(row["stored_length"]))
                    for row in rows]

    def replace_file_data(self, inode: int, object_id: str, size: int, checksum: str,
                          extents: Iterable[ExtentReplica]) -> InodeRecord:
        with self._lock:
            record = self.get_inode(inode)
            if record.kind != "file":
                raise IsDirectory(str(inode))
            version = record.version + 1
            timestamp = now_ns()
            connection = self._inode_db(inode)
            connection.execute("BEGIN IMMEDIATE")
            try:
                connection.execute("DELETE FROM extents WHERE inode=?", (inode,))
                connection.executemany("""INSERT INTO extents
                    (inode,version,logical_offset,length,checksum,replica_index,volume_id,pack_id,physical_offset,stored_length)
                    VALUES(?,?,?,?,?,?,?,?,?,?)""",
                                       [(inode, version, item.logical_offset, item.length, item.checksum,
                                         item.replica_index, item.volume_id, item.pack_id,
                                         item.physical_offset, item.stored_length) for item in extents])
                connection.execute("""UPDATE inodes SET size=?,mtime_ns=?,ctime_ns=?,object_id=?,version=?,checksum=?
                                      WHERE inode=?""", (size, timestamp, timestamp, object_id, version, checksum, inode))
                connection.execute("COMMIT")
            except Exception:
                connection.execute("ROLLBACK")
                raise
            if record.object_id:
                self._object_db(record.object_id).execute("DELETE FROM objects WHERE object_id=?", (record.object_id,))
            self._object_db(object_id).execute("INSERT OR REPLACE INTO objects VALUES(?,?,?)", (object_id, inode, version))
            return self.get_inode(inode)

    def lookup_object(self, object_id: str) -> InodeRecord:
        with self._lock:
            row = self._object_db(object_id).execute("SELECT inode,version FROM objects WHERE object_id=?",
                                                     (object_id,)).fetchone()
            if row is None:
                raise NotFound(object_id)
            record = self.get_inode(int(row["inode"]))
            if record.object_id != object_id or record.version != int(row["version"]):
                raise NotFound(f"stale object mapping: {object_id}")
            return record

    def _complete_unlink(self, payload: dict[str, Any]) -> None:
        self._dentry_db(int(payload["parent_inode"])).execute(
            "DELETE FROM dentries WHERE parent_inode=? AND name=? AND inode=?",
            (payload["parent_inode"], payload["name"], payload["inode"]))
        self._inode_db(int(payload["inode"])).execute("DELETE FROM extents WHERE inode=?", (payload["inode"],))
        self._inode_db(int(payload["inode"])).execute("DELETE FROM inodes WHERE inode=?", (payload["inode"],))
        if payload.get("object_id"):
            self._object_db(payload["object_id"]).execute("DELETE FROM objects WHERE object_id=?",
                                                           (payload["object_id"],))

    def unlink(self, path: str, expect_directory: bool = False) -> None:
        parent, name = self.resolve_parent(path)
        self.unlink_child(parent.inode, name, expect_directory)

    def unlink_child(self, parent_inode: int, name: str, expect_directory: bool = False) -> None:
        with self._lock:
            parent = self.get_inode(parent_inode)
            record = self.lookup_child(parent.inode, name)
            if record.kind == "directory":
                if not expect_directory:
                    raise IsDirectory(name)
                if self.listdir(record.inode):
                    raise DirectoryNotEmpty(name)
            elif expect_directory:
                raise NotDirectory(name)
            payload = {"parent_inode": parent.inode, "name": name, "inode": record.inode,
                       "object_id": record.object_id}
            op_id = f"unlink-{record.inode}-{now_ns()}"
            self._record_op(op_id, "unlink", payload)
            self._complete_unlink(payload)
            self._commit_op(op_id)
            if record.kind == "directory":
                self._inode_db(parent.inode).execute("UPDATE inodes SET nlink=MAX(2,nlink-1),mtime_ns=? WHERE inode=?",
                                                     (now_ns(), parent.inode))

    def _complete_rename(self, payload: dict[str, Any]) -> None:
        source = self._dentry_db(int(payload["source_parent"]))
        destination = self._dentry_db(int(payload["destination_parent"]))
        destination.execute("INSERT OR REPLACE INTO dentries(parent_inode,name,inode) VALUES(?,?,?)",
                            (payload["destination_parent"], payload["destination_name"], payload["inode"]))
        source.execute("DELETE FROM dentries WHERE parent_inode=? AND name=? AND inode=?",
                       (payload["source_parent"], payload["source_name"], payload["inode"]))

    def rename(self, source_path: str, destination_path: str) -> None:
        source_parent, source_name = self.resolve_parent(source_path)
        destination_parent, destination_name = self.resolve_parent(destination_path)
        self.rename_child(source_parent.inode, source_name, destination_parent.inode, destination_name)

    def rename_child(self, source_parent_inode: int, source_name: str,
                     destination_parent_inode: int, destination_name: str) -> None:
        if source_parent_inode == destination_parent_inode and source_name == destination_name:
            return
        with self._lock:
            source_parent = self.get_inode(source_parent_inode)
            destination_parent = self.get_inode(destination_parent_inode)
            if source_parent.kind != "directory" or destination_parent.kind != "directory":
                raise NotDirectory("rename parent")
            record = self.lookup_child(source_parent.inode, source_name)
            try:
                self.lookup_child(destination_parent.inode, destination_name)
            except NotFound:
                pass
            else:
                raise AlreadyExists(destination_name)
            payload = {"source_parent": source_parent.inode, "source_name": source_name,
                       "destination_parent": destination_parent.inode, "destination_name": destination_name,
                       "inode": record.inode}
            op_id = f"rename-{record.inode}-{now_ns()}"
            self._record_op(op_id, "rename", payload)
            self._complete_rename(payload)
            self._commit_op(op_id)

    def set_xattr(self, inode: int, name: str, value: str) -> None:
        if not name.startswith("user."):
            raise ValueError("MVP only supports user.* xattrs")
        with self._lock:
            record = self.get_inode(inode)
            xattrs = dict(record.xattrs)
            xattrs[name] = value
            self._inode_db(inode).execute("UPDATE inodes SET xattrs_json=?,ctime_ns=? WHERE inode=?",
                                          (json.dumps(xattrs, separators=(",", ":")), now_ns(), inode))

    def update_attributes(self, inode: int, *, mode: int | None = None, uid: int | None = None,
                          gid: int | None = None, atime_ns: int | None = None,
                          mtime_ns: int | None = None) -> InodeRecord:
        with self._lock:
            record = self.get_inode(inode)
            values = {"mode": record.mode if mode is None else (stat_module.S_IFMT(record.mode) | (mode & 0o7777)),
                      "uid": record.uid if uid is None else uid, "gid": record.gid if gid is None else gid,
                      "atime_ns": record.atime_ns if atime_ns is None else atime_ns,
                      "mtime_ns": record.mtime_ns if mtime_ns is None else mtime_ns, "ctime_ns": now_ns()}
            self._inode_db(inode).execute("""UPDATE inodes SET mode=:mode,uid=:uid,gid=:gid,
                atime_ns=:atime_ns,mtime_ns=:mtime_ns,ctime_ns=:ctime_ns WHERE inode=:inode""",
                                          {**values, "inode": inode})
            return self.get_inode(inode)

    def stat_summary(self) -> dict[str, Any]:
        with self._lock:
            next_inode = int(self.control.execute("SELECT value FROM counters WHERE name='inode'").fetchone()[0])
            pending = int(self.control.execute("SELECT COUNT(*) FROM journal WHERE state='PENDING'").fetchone()[0])
            return {"next_inode": next_inode, "logical_inodes_created": next_inode - 2,
                    "metadata_shards": self.config.metadata_shards, "pending_journal_operations": pending}

    def close(self) -> None:
        self.cache.close()
        self.control.close()
