"""Client of sevecd: search(queries, k, id_ge, nprobe) -> (ids, distances); insert, build, drop."""
import socket
import struct

import numpy as np


class Client:
    def __init__(self, host='127.0.0.1', port=9200):
        self.s = socket.create_connection((host, port))
        self.s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)

    def _read(self, n):
        b = bytearray(n)
        v, got = memoryview(b), 0
        while got < n:
            r = self.s.recv_into(v[got:], n - got)
            if r == 0:
                raise ConnectionError('sevecd closed the connection')
            got += r
        return b

    def info(self):
        self.s.sendall(struct.pack('<5Iq', 0x51564553, 2, 0, 0, 0, -1))
        n, dim, metric, sq8 = struct.unpack('<4q', self._read(32))
        return {'n': n, 'dim': dim, 'metric': ('cos', 'ip', 'l2')[metric], 'sq8': bool(sq8)}

    def search(self, q, k=100, id_ge=-1, nprobe=0):
        q = np.ascontiguousarray(q, dtype='<f4')
        if q.ndim == 1:
            q = q[None, :]
        nq, dim = q.shape
        self.s.sendall(struct.pack('<5Iq', 0x51564553, 1 | (nprobe << 16), k, nq, dim, id_ge) + q.tobytes())
        nq2, k2 = struct.unpack('<2I', self._read(8))
        ids = np.frombuffer(self._read(nq2 * k2 * 8), dtype='<i8').reshape(nq2, k2)
        dist = np.frombuffer(self._read(nq2 * k2 * 4), dtype='<f4').reshape(nq2, k2)
        return ids, dist

    def insert(self, ids, x):
        x = np.ascontiguousarray(x, dtype='<f4')
        ids = np.ascontiguousarray(ids, dtype='<i8')
        self.s.sendall(struct.pack('<5Iq', 0x51564553, 3, 0, len(ids), x.shape[1], -1) + ids.tobytes() + x.tobytes())
        return struct.unpack('<I', self._read(4))[0]

    def build(self, nlist=0, sq8=False, rerank=4, bq=False, bq_over=20, hnsw=0, efc=200):
        self.s.sendall(struct.pack('<5Iq', 0x51564553, 4, nlist, (1 if sq8 else 0) | (2 if bq else 0), rerank | (bq_over << 16), (hnsw | (efc << 16)) if hnsw else -1))
        return struct.unpack('<I', self._read(4))[0] == 1

    def drop(self):
        self.s.sendall(struct.pack('<5Iq', 0x51564553, 5, 0, 0, 0, -1))
        return struct.unpack('<I', self._read(4))[0] == 1

    def close(self):
        self.s.close()
