"""Client of sevecd: search(queries, k, id_ge) -> (ids, distances)."""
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

    def close(self):
        self.s.close()
