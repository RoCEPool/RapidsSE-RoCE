"""End-to-end RAG retrieval, timed by stage: question -> vector (GPU) -> search (sevecd) -> passage texts
(from disk) -> optional rerank (GPU). What comes out is what would be handed to the language model.

  rag_query.py <dir> <model> [--port 9200] [--k 10] [--ef 200] [--rerank MODEL] [--candidates 50]
               [--threads 1] [--questions 1000] [--prefix "query: "] [--label x]

Prints, in ms: p50 / p95 / p99 of each stage and of the whole, and how often a passage that answers the
question is among the k handed over (hit@k) with the mean reciprocal rank.
"""
import argparse
import json
import os
import sys
import threading
import time

import numpy as np
import torch
from sentence_transformers import CrossEncoder, SentenceTransformer

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from sevec import Client  # noqa: E402


def pct(v, p):
    v = sorted(v)
    return v[min(len(v) - 1, int(p * len(v)))]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('dir')
    ap.add_argument('model')
    ap.add_argument('--port', type=int, default=9200)
    ap.add_argument('--k', type=int, default=10)
    ap.add_argument('--ef', type=int, default=200)
    ap.add_argument('--rerank', default='')
    ap.add_argument('--candidates', type=int, default=50)
    ap.add_argument('--threads', type=int, default=1)
    ap.add_argument('--questions', type=int, default=1000)
    ap.add_argument('--prefix', default='query: ')
    ap.add_argument('--label', default='run')
    a = ap.parse_args()
    dev = 'cuda' if torch.cuda.is_available() else 'cpu'
    m = SentenceTransformer(a.model, device=dev)
    if dev == 'cuda':
        m.half()
    rr = CrossEncoder(a.rerank, device=dev, max_length=384) if a.rerank else None
    if rr is not None and dev == 'cuda':
        rr.model.half()
    offs = np.load(os.path.join(a.dir, 'offsets.npy'))
    fd = os.open(os.path.join(a.dir, 'texts.bin'), os.O_RDONLY)
    qs = json.load(open(os.path.join(a.dir, 'questions.json'), encoding='utf-8'))[:a.questions]
    gpu = threading.Lock()
    with torch.inference_mode():                     # (the first call loads kernels: not a question's time)
        m.encode([a.prefix + 'warm up'], normalize_embeddings=True)
        if rr is not None:
            rr.predict([('warm up', 'warm up')])
    rows = [None] * len(qs)
    nxt = [0]
    pick = threading.Lock()

    def work():
        c = Client(port=a.port)
        want = a.candidates if rr is not None else a.k
        while True:
            with pick:
                i = nxt[0]
                nxt[0] += 1
            if i >= len(qs):
                return
            q = qs[i]
            t0 = time.perf_counter()
            with gpu, torch.inference_mode():
                v = m.encode([a.prefix + q['text']], normalize_embeddings=True, convert_to_numpy=True)
            t1 = time.perf_counter()
            ids, _ = c.search(v.astype('<f4'), k=want, nprobe=a.ef)
            ids = [int(x) for x in ids[0] if x >= 0]
            t2 = time.perf_counter()
            texts = [os.pread(fd, int(offs[r + 1] - offs[r]), int(offs[r])).decode('utf-8', 'replace') for r in ids]
            t3 = time.perf_counter()
            if rr is not None and ids:
                with gpu, torch.inference_mode():
                    s = rr.predict([(q['text'], t) for t in texts], batch_size=64)
                order = np.argsort(-np.asarray(s))[:a.k]
                ids = [ids[j] for j in order]
                texts = [texts[j] for j in order]
            t4 = time.perf_counter()
            rank = next((j + 1 for j, r in enumerate(ids[:a.k]) if r in q['rows']), 0)
            rows[i] = ((t1 - t0) * 1e3, (t2 - t1) * 1e3, (t3 - t2) * 1e3, (t4 - t3) * 1e3, (t4 - t0) * 1e3, rank, sum(len(t) for t in texts[:a.k]))

    w0 = time.perf_counter()
    th = [threading.Thread(target=work) for _ in range(a.threads)]
    for t in th:
        t.start()
    for t in th:
        t.join()
    wall = time.perf_counter() - w0
    r = np.asarray(rows, dtype='f8')
    out = {'label': a.label, 'questions': len(qs), 'threads': a.threads, 'device': dev, 'questions_per_second': round(len(qs) / wall, 1),
           'hit_at_k': round(float((r[:, 5] > 0).mean()), 4), 'mrr_at_k': round(float(np.where(r[:, 5] > 0, 1.0 / np.maximum(r[:, 5], 1), 0).mean()), 4),
           'characters_handed_over_mean': int(r[:, 6].mean())}
    for j, name in enumerate(('embed_question', 'vector_search', 'fetch_texts', 'rerank', 'total')):
        out[name + '_ms'] = {'p50': round(pct(r[:, j], .5), 2), 'p95': round(pct(r[:, j], .95), 2), 'p99': round(pct(r[:, j], .99), 2), 'max': round(float(r[:, j].max()), 2)}
    print('RESULT', json.dumps(out, ensure_ascii=False))


if __name__ == '__main__':
    main()
