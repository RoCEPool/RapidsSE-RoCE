"""Embed the passages of the test on the GPU into a raw float32 file (row r = passage r).

  rag_embed.py <dir of rag_prep.py> <model> [batch=256] [max tokens=256] [prefix="passage: "]

Resumes where it stopped; writes its rate to <dir>/embed_progress.txt every minute.
"""
import json
import os
import sys
import time

import numpy as np
import torch
from sentence_transformers import SentenceTransformer


def main():
    d, name = sys.argv[1], sys.argv[2]
    batch = int(sys.argv[3]) if len(sys.argv) > 3 else 256
    maxlen = int(sys.argv[4]) if len(sys.argv) > 4 else 256
    prefix = sys.argv[5] if len(sys.argv) > 5 else 'passage: '
    offs = np.load(os.path.join(d, 'offsets.npy'))
    n = len(offs) - 1
    dev = 'cuda' if torch.cuda.is_available() else 'cpu'
    m = SentenceTransformer(name, device=dev)
    m.max_seq_length = maxlen
    if dev == 'cuda' and os.environ.get('RAG_HALF', '1') == '1':     # (RAG_HALF=0: 32-bit floats on the GPU)
        m.half()
    dim = m.get_sentence_embedding_dimension()
    path = os.path.join(d, 'base.f32')
    state = os.path.join(d, 'embed_state.json')
    start = json.load(open(state))['done'] if os.path.exists(state) and os.path.exists(path) else 0
    base = np.memmap(path, mode='r+' if start else 'w+', dtype='<f4', shape=(n, dim))
    tb = open(os.path.join(d, 'texts.bin'), 'rb')
    t0 = last = time.time()
    chunk = batch * 64
    for a in range(start, n, chunk):
        b = min(n, a + chunk)
        tb.seek(int(offs[a]))
        blob = tb.read(int(offs[b] - offs[a]))
        texts = [prefix + blob[int(offs[i] - offs[a]):int(offs[i + 1] - offs[a])].decode('utf-8', 'replace') for i in range(a, b)]
        with torch.inference_mode():
            e = m.encode(texts, batch_size=batch, normalize_embeddings=True, convert_to_numpy=True, show_progress_bar=False)
        base[a:b] = e.astype('<f4')
        base.flush()
        json.dump({'done': b, 'dim': dim, 'model': name}, open(state, 'w'))
        now = time.time()
        if now - last > 60 or b == n:
            rate = (b - start) / (now - t0)
            open(os.path.join(d, 'embed_progress.txt'), 'w').write('%s rows %d of %d, %.0f passages/s, about %.0f s to go, device %s\n' % (time.strftime('%H:%M'), b, n, rate, (n - b) / max(rate, 1e-9), dev))
            last = now
    el = time.time() - t0
    print('embedded', n - start, 'passages of dimension', dim, 'in %.0f s (%.0f passages/s) on' % (el, (n - start) / max(el, 1e-9)), dev)


if __name__ == '__main__':
    main()
