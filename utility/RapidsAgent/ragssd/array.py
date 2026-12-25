from __future__ import annotations

import concurrent.futures
import hashlib
import threading
from collections import defaultdict
from dataclasses import dataclass
from typing import Iterable

from .config import RuntimeConfig
from .errors import CorruptObject, InsufficientVolumes
from .metadata import ExtentReplica
from .packstore import PackVolume
from .util import sha256_bytes


@dataclass(frozen=True)
class StoredObject:
    size: int
    checksum: str
    extents: tuple[ExtentReplica, ...]


class SSDArray:
    """Object-aware striping and replication across independent SSD pack volumes."""

    def __init__(self, config: RuntimeConfig):
        self.config = config
        self.volumes = {item.volume_id: PackVolume(config, item) for item in config.volumes if item.enabled}
        self._offline: set[str] = set()
        self._lock = threading.RLock()
        # V0.3 correctness boundary: publish one whole object at a time. Chunk
        # replicas inside that object still use the I/O pool and independent
        # SSD volumes. This prevents inter-object extent interleaving from
        # exposing a partially materialized pack tail.
        self._object_publication_lock = threading.RLock()
        self._write_poison: Exception | None = None
        self.executor = concurrent.futures.ThreadPoolExecutor(max_workers=config.io_workers,
                                                              thread_name_prefix="ragssd-io")

    def mark_offline(self, volume_id: str, offline: bool = True) -> None:
        if volume_id not in self.volumes:
            raise KeyError(volume_id)
        with self._lock:
            if offline:
                self._offline.add(volume_id)
            else:
                self._offline.discard(volume_id)

    def _ranked_volumes(self, key: str) -> list[PackVolume]:
        with self._lock:
            candidates = [item for volume_id, item in self.volumes.items() if volume_id not in self._offline]
        scores: list[tuple[int, PackVolume]] = []
        for volume in candidates:
            material = f"{key}\x00{volume.volume.volume_id}".encode("utf-8")
            score = int.from_bytes(hashlib.blake2b(material, digest_size=16).digest(), "big")
            score *= max(1, volume.volume.weight)
            scores.append((score, volume))
        scores.sort(key=lambda item: item[0], reverse=True)
        return [item[1] for item in scores]

    def _write_chunk(self, object_id: str, logical_offset: int, chunk: bytes) -> list[ExtentReplica]:
        ranked = self._ranked_volumes(f"{object_id}:{logical_offset}")
        if len(ranked) < self.config.replicas:
            raise InsufficientVolumes(f"need {self.config.replicas} online volumes, have {len(ranked)}")
        results: list[ExtentReplica] = []
        for replica_index, volume in enumerate(ranked[:self.config.replicas]):
            physical = volume.append(chunk)
            results.append(ExtentReplica(logical_offset=logical_offset, length=len(chunk),
                                         checksum=physical.checksum, replica_index=replica_index,
                                         volume_id=physical.volume_id, pack_id=physical.pack_id,
                                         physical_offset=physical.physical_offset, stored_length=physical.length))
        return results

    def write_object(self, object_id: str, data: bytes) -> StoredObject:
        with self._object_publication_lock:
            if self._write_poison is not None:
                raise CorruptObject(f"SSDArray write path is fail-stopped: {self._write_poison}")
            data = bytes(data)
            if not data:
                return StoredObject(0, sha256_bytes(data), ())
            if len(data) >= self.config.stripe_threshold_bytes and len(self.volumes) > 1:
                chunks = [(offset, data[offset:offset + self.config.stripe_size_bytes])
                          for offset in range(0, len(data), self.config.stripe_size_bytes)]
            else:
                chunks = [(0, data)]
            extents: list[ExtentReplica] = []
            # Correctness-first V0.3 boundary: chunk offsets of one object are
            # committed in logical order. Parallel chunk append previously
            # allowed a failed physical rollback to invalidate a sibling
            # extent. Read striping remains parallel; safe write sharding can
            # return only with a transaction coordinator per object.
            try:
                for offset, chunk in chunks:
                    extents.extend(self._write_chunk(object_id, offset, chunk))
            except Exception as error:
                self._write_poison = error
                raise
            extents.sort(key=lambda item: (item.logical_offset, item.replica_index))
            return StoredObject(len(data), sha256_bytes(data), tuple(extents))

    def _read_replicated_chunk(self, replicas: list[ExtentReplica]) -> tuple[int, bytes]:
        errors: list[str] = []
        for item in sorted(replicas, key=lambda value: value.replica_index):
            if item.volume_id in self._offline:
                errors.append(f"{item.volume_id}:offline")
                continue
            volume = self.volumes.get(item.volume_id)
            if volume is None:
                errors.append(f"{item.volume_id}:unknown")
                continue
            try:
                data = volume.read(item.pack_id, item.physical_offset, item.stored_length, item.checksum)
                return item.logical_offset, data[:item.length]
            except Exception as error:
                errors.append(f"{item.volume_id}:{error}")
        raise CorruptObject("all replicas failed: " + "; ".join(errors))

    def read_object(self, extents: Iterable[ExtentReplica], expected_size: int,
                    expected_checksum: str | None = None) -> bytes:
        with self._object_publication_lock:
            groups: dict[int, list[ExtentReplica]] = defaultdict(list)
            for item in extents:
                groups[item.logical_offset].append(item)
            futures = [self.executor.submit(self._read_replicated_chunk, replicas)
                       for _, replicas in sorted(groups.items())]
            chunks = [future.result() for future in futures]
            chunks.sort(key=lambda item: item[0])
            data = b"".join(item[1] for item in chunks)
            if len(data) != expected_size:
                raise CorruptObject(f"object size mismatch expected={expected_size} actual={len(data)}")
            if expected_checksum is not None and sha256_bytes(data) != expected_checksum:
                raise CorruptObject("object checksum mismatch")
            return data

    def physical_plan(self, extents: Iterable[ExtentReplica]) -> list[dict[str, object]]:
        return [{"logical_offset": item.logical_offset, "length": item.length, "checksum": item.checksum,
                 "replica_index": item.replica_index, "volume_id": item.volume_id,
                 "pack_path": str(self.volumes[item.volume_id].packs / f"pack-{item.pack_id:016x}.dat"),
                 "pack_id": item.pack_id, "physical_offset": item.physical_offset,
                 "stored_length": item.stored_length, "online": item.volume_id not in self._offline}
                for item in extents]

    def health(self) -> dict[str, object]:
        details = []
        for volume_id, volume in self.volumes.items():
            item = volume.health()
            item["administratively_offline"] = volume_id in self._offline
            details.append(item)
        online = sum(1 for item in details if item.get("online") and not item["administratively_offline"])
        return {"status": "READY" if online >= self.config.replicas else "DEGRADED_UNAVAILABLE",
                "online_volumes": online, "required_replicas": self.config.replicas, "volumes": details}

    def close(self) -> None:
        self.executor.shutdown(wait=True, cancel_futures=False)
        for volume in self.volumes.values():
            volume.close()
