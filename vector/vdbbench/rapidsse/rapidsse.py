"""VectorDBBench client of RapidsSE's vector server (sevecd).

Start the server before the run:  sevecd --dim <d> --capacity <rows> --metric cos
"""

import logging
import socket
import struct
from contextlib import contextmanager

import numpy as np

from vectordb_bench.backend.filter import Filter, FilterOp

from ..api import VectorDB
from .config import RapidsSEIndexConfig

log = logging.getLogger(__name__)
MAGIC = 0x51564553


class RapidsSE(VectorDB):
    thread_safe: bool = False
    supported_filter_types: list[FilterOp] = [FilterOp.NonFilter, FilterOp.NumGE]

    def __init__(
        self,
        dim: int,
        db_config: dict,
        db_case_config: RapidsSEIndexConfig,
        collection_name: str = "VectorDBBenchCollection",
        drop_old: bool = False,
        **kwargs,
    ):
        self.dim = dim
        self.db_config = db_config
        self.case_config = db_case_config
        self.collection_name = collection_name
        self.id_ge = -1
        self.s = None
        if drop_old:
            with self.init():
                self._send(5, 0, 0, 0)
                if self._u32() != 1:
                    msg = "sevecd refused the drop (start it with --capacity)"
                    raise RuntimeError(msg)

    @contextmanager
    def init(self):
        self.s = socket.create_connection((self.db_config["host"], self.db_config["port"]))
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        try:
            yield
        finally:
            self.s.close()
            self.s = None

    def _send(self, op: int, k: int, nq: int, dim: int, id_ge: int = -1, payload: bytes = b""):
        self.s.sendall(struct.pack("<5Iq", MAGIC, op, k, nq, dim, id_ge) + payload)

    def _read(self, n: int) -> bytearray:
        b = bytearray(n)
        v, got = memoryview(b), 0
        while got < n:
            r = self.s.recv_into(v[got:], n - got)
            if r == 0:
                msg = "sevecd closed the connection"
                raise ConnectionError(msg)
            got += r
        return b

    def _u32(self) -> int:
        return struct.unpack("<I", self._read(4))[0]

    def insert_embeddings(self, embeddings: list[list[float]], metadata: list[int], **kwargs) -> tuple[int, Exception]:
        try:
            x = np.asarray(embeddings, dtype="<f4")
            ids = np.asarray(metadata, dtype="<i8")
            self._send(3, 0, len(ids), x.shape[1], -1, ids.tobytes() + x.tobytes())
            return self._u32(), None
        except Exception as e:
            log.warning(f"Failed to insert data: {e}")
            return 0, e

    def optimize(self, data_size: int | None = None):
        c = self.case_config
        flags = (1 if c.sq8 or c.bq else 0) | (2 if c.bq else 0)
        self._send(4, c.nlist, flags, c.rerank | (c.bq_over << 16), (c.hnsw_m | (c.efc << 16)) if c.hnsw_m else -1)
        if self._u32() != 1:
            msg = "sevecd: the build failed"
            raise RuntimeError(msg)

    def prepare_filter(self, filters: Filter):
        if filters.type == FilterOp.NonFilter:
            self.id_ge = -1
        elif filters.type == FilterOp.NumGE:
            self.id_ge = int(filters.int_value)
        else:
            msg = f"Not support Filter for RapidsSE - {filters}"
            raise ValueError(msg)

    def search_embedding(self, query: list[float], k: int = 100, *args, **kwargs) -> list[int]:
        q = np.asarray(query, dtype="<f4")
        self._send(1 | ((self.case_config.ef if self.case_config.hnsw_m else self.case_config.nprobe) << 16), k, 1, len(q), self.id_ge, q.tobytes())
        nq, kk = struct.unpack("<2I", self._read(8))
        ids = np.frombuffer(self._read(nq * kk * 8), dtype="<i8")
        self._read(nq * kk * 4)
        return [int(i) for i in ids if i >= 0]
