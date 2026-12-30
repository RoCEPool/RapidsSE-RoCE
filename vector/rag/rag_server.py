"""RAG retrieval service: a question in, the passages to hand to the language model out.

  rag_server.py <dir> <model> [--http 8900] [--vec-port 9200] [--ef 200] [--fake-embed DIM]

<dir> holds texts.bin and offsets.npy (rag_prep.py); the vectors are served by sevecd on --vec-port.
POST /ask  {"question": "...", "k": 10}  ->  {"passages": [{"row", "score", "text"}], "ms": {"embed",
"search", "fetch", "total"}};  GET /health.  Questions that arrive while the GPU is busy are embedded
together in its next call. --fake-embed serves without a model (for testing the plumbing).
"""
import argparse
import hashlib
import json
import os
import queue
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from sevec import Client  # noqa: E402

A = None
OFFS = None
FD = -1
WAITING = queue.Queue()
LOCAL = threading.local()
STATS = {'asked': 0, 'batches': 0}


def embedder(model, prefix, fake_dim):
    import_torch = model is not None
    if import_torch:
        import torch
    while True:
        items = [WAITING.get()]
        while len(items) < 64:
            try:
                items.append(WAITING.get_nowait())
            except queue.Empty:
                break
        try:
            if model is None:
                v = np.stack([np.random.default_rng(int.from_bytes(hashlib.md5(x[0].encode()).digest()[:8], 'little')).standard_normal(fake_dim) for x in items]).astype('<f4')
            else:
                with torch.inference_mode():
                    v = model.encode([prefix + x[0] for x in items], normalize_embeddings=True, convert_to_numpy=True, batch_size=64).astype('<f4')
            for j, x in enumerate(items):
                x[1].append(v[j:j + 1])
        except Exception as e:                      # (the waiting requests must not hang)
            for x in items:
                x[1].append(e)
        STATS['batches'] += 1
        for x in items:
            x[2].set()


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    disable_nagle_algorithm = True

    def log_message(self, *a):
        pass

    def _send(self, code, obj):
        b = json.dumps(obj, ensure_ascii=False).encode('utf-8')
        self.send_response(code)
        self.send_header('Content-Type', 'application/json; charset=utf-8')
        self.send_header('Content-Length', str(len(b)))
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        if self.path.startswith('/health'):
            self._send(200, {'ok': True, 'passages': int(len(OFFS) - 1), 'asked': STATS['asked'], 'gpu_calls': STATS['batches']})
        else:
            self._send(404, {'error': 'not found'})

    def do_POST(self):
        try:
            n = int(self.headers.get('Content-Length', '0'))
            req = json.loads(self.rfile.read(n).decode('utf-8'))
            q = str(req['question'])
            k = max(1, min(int(req.get('k', 10)), 100))
        except Exception:
            self._send(400, {'error': 'send {"question": "...", "k": 10}'})
            return
        if not self.path.startswith('/ask'):
            self._send(404, {'error': 'not found'})
            return
        try:
            t0 = time.perf_counter()
            got, ev = [], threading.Event()
            WAITING.put((q, got, ev))
            ev.wait()
            if isinstance(got[0], Exception):
                raise got[0]
            t1 = time.perf_counter()
            c = getattr(LOCAL, 'c', None)
            if c is None:
                c = LOCAL.c = Client(port=A.vec_port)
            try:
                ids, dist = c.search(got[0], k=k, nprobe=A.ef)
            except Exception:
                c = LOCAL.c = Client(port=A.vec_port)
                ids, dist = c.search(got[0], k=k, nprobe=A.ef)
            t2 = time.perf_counter()
            out = []
            for r, d in zip(ids[0], dist[0]):
                if r >= 0:
                    out.append({'row': int(r), 'score': round(1.0 - float(d), 4), 'text': os.pread(FD, int(OFFS[r + 1] - OFFS[r]), int(OFFS[r])).decode('utf-8', 'replace')})
            t3 = time.perf_counter()
            STATS['asked'] += 1
            self._send(200, {'passages': out, 'ms': {'embed': round((t1 - t0) * 1e3, 2), 'search': round((t2 - t1) * 1e3, 2), 'fetch': round((t3 - t2) * 1e3, 2), 'total': round((t3 - t0) * 1e3, 2)}})
        except Exception as e:
            self._send(500, {'error': str(e)[:200]})


class Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 2048


def main():
    global A, OFFS, FD
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('model')
    ap.add_argument('--http', type=int, default=8900)
    ap.add_argument('--vec-port', type=int, default=9200)
    ap.add_argument('--ef', type=int, default=200)
    ap.add_argument('--prefix', default='query: ')
    ap.add_argument('--fake-embed', type=int, default=0)
    A = ap.parse_args()
    OFFS = np.load(os.path.join(A.dir, 'offsets.npy'))
    FD = os.open(os.path.join(A.dir, 'texts.bin'), os.O_RDONLY)
    model = None
    if not A.fake_embed:
        import torch
        from sentence_transformers import SentenceTransformer
        dev = 'cuda' if torch.cuda.is_available() else 'cpu'
        model = SentenceTransformer(A.model, device=dev)
        if dev == 'cuda' and os.environ.get('RAG_HALF', '1') == '1':
            model.half()
        with torch.inference_mode():
            model.encode([A.prefix + 'warm up'], normalize_embeddings=True)
    threading.Thread(target=embedder, args=(model, A.prefix, A.fake_embed), daemon=True).start()
    print('rag_server: %d passages, http port %d' % (len(OFFS) - 1, A.http), flush=True)
    Server(('0.0.0.0', A.http), Handler).serve_forever()


if __name__ == '__main__':
    main()
