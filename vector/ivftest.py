"""sevecd --ivf: reading every group must give the exact answer; fewer groups are checked for recall."""
import subprocess, sys, time
import numpy as np
from sevec import Client

n, dim, nlist = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3])
rng = np.random.default_rng(3)
cent = rng.standard_normal((200, dim), dtype='f4')
base = (cent[rng.integers(0, 200, n)] + 0.6 * rng.standard_normal((n, dim), dtype='f4')).astype('f4')
qs = (cent[rng.integers(0, 200, 50)] + 0.6 * rng.standard_normal((50, dim), dtype='f4')).astype('f4')
base.tofile('/tmp/ivf_base.f32')
bad = 0
port = 9400
for metric in ('cos', 'ip', 'l2'):
    if metric == 'cos':
        s = (qs / np.linalg.norm(qs, axis=1, keepdims=True)) @ (base / np.linalg.norm(base, axis=1, keepdims=True)).T
    elif metric == 'ip':
        s = qs @ base.T
    else:
        s = -((qs ** 2).sum(1)[:, None] + (base ** 2).sum(1)[None, :] - 2 * qs @ base.T)
    for sq8 in (0, 1):
        port += 1
        p = subprocess.Popen(['./sevecd', '--data', '/tmp/ivf_base.f32', '--dim', str(dim), '--metric', metric, '--port', str(port),
                              '--threads', '2', '--sq8', str(sq8), '--ivf', str(nlist), '--rerank', '4'], stdout=subprocess.PIPE, text=True)
        while 'port' not in p.stdout.readline():
            pass
        c = Client(port=port)
        for ge in (-1, n // 100, n - n // 100):
            ss = s.copy()
            if ge > 0:
                ss[:, :ge] = -np.inf
            want = np.argsort(-ss, axis=1, kind='stable')[:, :10]
            line = '%s sq8=%d id_ge %d' % (metric, sq8, ge)
            for nprobe in (nlist, 8, 32):
                ids, dist = c.search(qs, k=10, id_ge=ge, nprobe=nprobe)
                one = np.concatenate([c.search(q, k=10, id_ge=ge, nprobe=nprobe)[0] for q in qs[:5]])
                rec = np.mean([len(set(a) & set(b)) / 10 for a, b in zip(ids, want)])
                ok = (ids[:5] == one).all() and (ids[ids >= 0] >= ge).all() and (np.diff(dist, axis=1) >= -1e-4).all()
                need = (0.99 if sq8 else 1.0) if nprobe == nlist else 0.0
                if not ok or rec < need:
                    bad += 1
                line += '  nprobe %d recall %.3f%s' % (nprobe, rec, '' if ok and rec >= need else ' FAIL')
            print(line)
        p.kill()
print('FAILED' if bad else 'ALL OK')
