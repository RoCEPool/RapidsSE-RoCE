from __future__ import annotations

import os
import sqlite3
import threading
import time
import traceback
from dataclasses import dataclass
from pathlib import Path

from .config import RuntimeConfig, VolumeConfig
from .errors import CorruptObject
from .util import align_up, sha256_bytes


_PACK_LOCKS_GUARD = threading.RLock()
_PACK_LOCKS: dict[str, threading.RLock] = {}


def _shared_pack_lock(root: Path) -> threading.RLock:
    key = str(root.resolve())
    with _PACK_LOCKS_GUARD:
        return _PACK_LOCKS.setdefault(key, threading.RLock())


@dataclass(frozen=True)
class PhysicalExtent:
    volume_id: str
    pack_id: int
    physical_offset: int
    length: int
    checksum: str


class PackVolume:
    """Append-only, 4KiB-aligned pack files on one SSD volume."""

    def __init__(self, config: RuntimeConfig, volume: VolumeConfig):
        self.config = config
        self.volume = volume
        self.root = volume.path
        self.packs = self.root / "packs"
        self.packs.mkdir(parents=True, exist_ok=True)
        # Multiple ObjectFileSystem/SSDArray instances may point at the same
        # mounted SSD in one daemon. Their pack publication must share a lock
        # keyed by physical volume root, not an instance-local lock.
        self._lock = _shared_pack_lock(self.root)
        self.state = sqlite3.connect(self.root / "volume_state.sqlite3", timeout=30.0,
                                     isolation_level=None, check_same_thread=False)
        self.state.row_factory = sqlite3.Row
        self.state.execute("PRAGMA journal_mode=WAL")
        self.state.execute("PRAGMA synchronous=FULL")
        self.state.execute("""CREATE TABLE IF NOT EXISTS packs(
            pack_id INTEGER PRIMARY KEY, logical_size INTEGER NOT NULL, sealed INTEGER NOT NULL DEFAULT 0)""")
        self.state.execute("CREATE TABLE IF NOT EXISTS counters(name TEXT PRIMARY KEY,value INTEGER NOT NULL)")
        self.state.execute("INSERT OR IGNORE INTO counters(name,value) VALUES('pack_id',1)")
        self._ensure_current_pack()

    def _pack_path(self, pack_id: int) -> Path:
        return self.packs / f"pack-{pack_id:016x}.dat"

    def _allocate_pack_id(self) -> int:
        row = self.state.execute("SELECT value FROM counters WHERE name='pack_id'").fetchone()
        value = int(row["value"])
        self.state.execute("UPDATE counters SET value=? WHERE name='pack_id'", (value + 1,))
        return value

    @staticmethod
    def _restore_physical_after_rollback(created_pack_path: Path | None,
                                         rollback_path: Path | None,
                                         rollback_size: int) -> None:
        """Restore the append-only side even if the SQLite rollback itself fails."""
        if created_pack_path is not None:
            created_pack_path.unlink(missing_ok=True)
        elif rollback_path is not None and rollback_path.exists():
            os.truncate(rollback_path, rollback_size)
            descriptor = os.open(rollback_path, os.O_RDONLY)
            try:
                os.fsync(descriptor)
            finally:
                os.close(descriptor)

    def _ensure_current_pack(self) -> tuple[int, int]:
        row = self.state.execute("SELECT pack_id,logical_size FROM packs WHERE sealed=0 ORDER BY pack_id DESC LIMIT 1").fetchone()
        if row is not None:
            pack_id, logical_size = int(row["pack_id"]), int(row["logical_size"])
            path = self._pack_path(pack_id)
            if not path.is_file() or path.stat().st_size != logical_size:
                raise CorruptObject(
                    f"current pack state/EOF mismatch: pack={pack_id} logical={logical_size} "
                    f"physical={path.stat().st_size if path.exists() else 'MISSING'}")
            return pack_id, logical_size
        pack_id = self._allocate_pack_id()
        self.state.execute("INSERT INTO packs(pack_id,logical_size,sealed) VALUES(?,?,0)", (pack_id, 0))
        path = self._pack_path(pack_id)
        descriptor = os.open(path, os.O_CREAT | os.O_EXCL | os.O_RDWR, 0o640)
        os.close(descriptor)
        return pack_id, 0

    def append(self, data: bytes) -> PhysicalExtent:
        if not isinstance(data, bytes):
            data = bytes(data)
        checksum = sha256_bytes(data)
        with self._lock:
            rollback_path: Path | None = None
            rollback_size = 0
            created_pack_path: Path | None = None
            self.state.execute("BEGIN IMMEDIATE")
            try:
                pack_id, logical_size = self._ensure_current_pack()
                path = self._pack_path(pack_id)
                rollback_path, rollback_size = path, logical_size
                descriptor = os.open(path, os.O_RDWR | os.O_APPEND)
                actual_size = os.fstat(descriptor).st_size
                if actual_size != logical_size:
                    os.close(descriptor)
                    raise CorruptObject(
                        f"pack state/EOF mismatch before append: pack={pack_id} "
                        f"logical={logical_size} physical={actual_size}")
                offset = align_up(actual_size, self.config.alignment_bytes)
                if offset + len(data) > self.config.pack_size_bytes and actual_size > 0:
                    os.close(descriptor)
                    self.state.execute("UPDATE packs SET sealed=1 WHERE pack_id=?", (pack_id,))
                    pack_id = self._allocate_pack_id()
                    logical_size, offset = 0, 0
                    self.state.execute("INSERT INTO packs(pack_id,logical_size,sealed) VALUES(?,?,0)", (pack_id, 0))
                    path = self._pack_path(pack_id)
                    descriptor = os.open(path, os.O_CREAT | os.O_EXCL | os.O_RDWR | os.O_APPEND, 0o640)
                    created_pack_path = path
                    if os.fstat(descriptor).st_size != 0:
                        os.close(descriptor)
                        raise CorruptObject(f"new pack path is not empty: {path}")
                try:
                    expected_end = offset + len(data)
                    padding = offset - logical_size
                    while padding:
                        amount = os.write(descriptor, b"\x00" * min(padding, 4096))
                        if amount <= 0:
                            raise OSError("short pack alignment write")
                        padding -= amount
                    written = 0
                    while written < len(data):
                        amount = os.write(descriptor, data[written:])
                        if amount <= 0:
                            raise OSError("short pack write")
                        written += amount
                    verified: list[bytes] = []
                    remaining = len(data)
                    position = offset
                    while remaining:
                        chunk = os.pread(descriptor, remaining, position)
                        if not chunk:
                            raise OSError("short pack read-after-write")
                        verified.append(chunk)
                        position += len(chunk)
                        remaining -= len(chunk)
                    if b"".join(verified) != data:
                        raise CorruptObject("pack read-after-write verification failed")
                    if os.fstat(descriptor).st_size != expected_end:
                        raise CorruptObject("pack EOF changed during append publication")
                    if self.config.fsync_data:
                        os.fsync(descriptor)
                finally:
                    os.close(descriptor)
                self.state.execute("UPDATE packs SET logical_size=? WHERE pack_id=?", (offset + len(data), pack_id))
                self.state.execute("COMMIT")
                return PhysicalExtent(self.volume.volume_id, pack_id, offset, len(data), checksum)
            except Exception:
                diagnostic = self.root / "pack-errors.log"
                try:
                    with diagnostic.open("a", encoding="utf-8") as stream:
                        stream.write(f"timestamp_ns={time.time_ns()}\n")
                        stream.write(traceback.format_exc())
                        stream.write("\n")
                except OSError:
                    pass
                # SQLite rollback cannot undo append-only file mutations. A
                # failed COMMIT may also leave no active SQL transaction, so
                # ROLLBACK itself is best-effort and must never skip physical
                # restoration.
                try:
                    self.state.execute("ROLLBACK")
                except sqlite3.Error:
                    pass
                try:
                    self._restore_physical_after_rollback(
                        created_pack_path, rollback_path, rollback_size)
                except OSError as restore_error:
                    raise CorruptObject(
                        "failed to restore Pack physical tail after SQL publication failure") from restore_error
                raise

    def read(self, pack_id: int, offset: int, length: int, expected_checksum: str | None = None) -> bytes:
        path = self._pack_path(pack_id)
        # Serialize a read with append/rollover on the same physical volume.
        # Different volumes still operate concurrently through SSDArray.
        with self._lock:
            descriptor = os.open(path, os.O_RDONLY)
            try:
                chunks: list[bytes] = []
                remaining = length
                position = offset
                while remaining:
                    chunk = os.pread(descriptor, remaining, position)
                    if not chunk:
                        raise CorruptObject(f"short read {self.volume.volume_id}:{pack_id}:{offset}+{length}")
                    chunks.append(chunk)
                    position += len(chunk)
                    remaining -= len(chunk)
                data = b"".join(chunks)
            finally:
                os.close(descriptor)
        if expected_checksum is not None and sha256_bytes(data) != expected_checksum:
            raise CorruptObject(f"checksum mismatch {self.volume.volume_id}:{pack_id}:{offset}")
        return data

    def health(self) -> dict[str, object]:
        try:
            with self._lock:
                pack_id, logical_size = self._ensure_current_pack()
                physical_size = self._pack_path(pack_id).stat().st_size
                if physical_size != logical_size:
                    raise CorruptObject("RAGSSD health probe detected pack EOF divergence")
                statistics = os.statvfs(self.root)
            return {"id": self.volume.volume_id, "path": str(self.root), "configured_enabled": self.volume.enabled,
                    "online": True, "free_bytes": statistics.f_bavail * statistics.f_frsize,
                    "total_bytes": statistics.f_blocks * statistics.f_frsize,
                    "pack_id": pack_id, "logical_size": logical_size,
                    "physical_size": physical_size}
        except Exception as error:
            return {"id": self.volume.volume_id, "path": str(self.root), "configured_enabled": self.volume.enabled,
                    "online": False, "error": str(error)}

    def close(self) -> None:
        self.state.close()
