"""sevecd against numpy on made-up clustered vectors: the ids must be the same (float mode), and
the recall of the one-byte mode is printed."""
import subprocess, sys, time, os
import numpy as np
from sevec import Client
n, dim, nq, k = int(sys.argv[1]), int(sys.argv[2]), 50, 10
rng = np.random.default_rng(1)
cent = rng.standard_normal((64, dim)).astype('f4')
base = (cent[rng.integers(0, 64, n)] + 0.6 * rng.standard_normal((n, dim))).astype('f4')
qs = (cent[rng.integers(0, 64, nq)] + 0.6 * rng.standard_normal((nq, dim))).astype('f4')
base.tofile('/tmp/vt.f32')
def truth(metric, ge):
    b, q = base[ge:], qs
    if metric == 'cos':
        s = (q / np.linalg.norm(q, axis=1, keepdims=True)) @ (b / np.linalg.norm(b, axis=1, keepdims=True)).T
    elif metric == 'ip':
        s = q @ b.T
    else:
        s = -((q * q).sum(1)[:, None] + (b * b).sum(1)[None, :] - 2 * q @ b.T)
    return np.argsort(-s, axis=1, kind='stable')[:, :k] + ge
port = 9300
for metric in ('cos', 'ip', 'l2'):
    for sq8 in (0, 1):
        port += 1
        p = subprocess.Popen(['./sevecd', '--data', '/tmp/vt.f32', '--dim', str(dim), '--metric', metric, '--port', str(port), '--sq8', str(sq8), '--threads', '2', '--rerank', '10'], stdout=subprocess.DEVNULL)
        for _ in range(100):
            try: c = Client(port=port); break
            except OSError: time.sleep(0.05)
        for ge in (-1, n - n // 100, n // 100):
            g = max(ge, 0); t = truth(metric, g)
            ids, d = c.search(qs, k, ge)
            one, _ = c.search(qs[3], k, ge)
            rec = np.mean([len(set(ids[i]) & set(t[i])) / k for i in range(nq)])
            ok = (rec == 1.0) if not sq8 else rec > 0.9
            print(metric, 'sq8' if sq8 else 'f32', 'id_ge', ge, 'recall %.3f' % rec, 'single==batch', bool((one[0] == ids[3]).all()), 'dist sorted', bool((np.diff(d, axis=1) >= -1e-5).all()), 'OK' if ok and (ids >= g).all() else 'FAIL')
        c.close(); p.kill()
