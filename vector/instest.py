"""sevecd without --data: insert, build, search, drop, insert again. (Random rows are the worst case of the one-bit pass: its recall is only checked loosely here.)"""
import subprocess, sys
import numpy as np
from sevec import Client
rng = np.random.default_rng(5)
n, dim = 30000, 96
base = rng.standard_normal((n, dim), dtype='f4'); qs = rng.standard_normal((20, dim), dtype='f4')
want = np.argsort(-(qs / np.linalg.norm(qs, axis=1, keepdims=True)) @ (base / np.linalg.norm(base, axis=1, keepdims=True)).T, axis=1)[:, :10]
p = subprocess.Popen(['./sevecd', '--dim', str(dim), '--capacity', '50000', '--port', '9500', '--threads', '2'], stdout=subprocess.PIPE, text=True)
while 'port' not in p.stdout.readline():
    pass
c = Client(port=9500); bad = 0
for rnd, (nlist, sq8, bq) in enumerate(((0, False, False), (64, True, False), (0, True, False), (0, True, True), (64, True, True))):
    order = rng.permutation(n)
    got = sum(c.insert(order[a:a + 5000], base[order[a:a + 5000]]) for a in range(0, n, 5000))
    ok = c.build(nlist=nlist, sq8=sq8, bq=bq, bq_over=100)
    ids, _ = c.search(qs, k=10, nprobe=64)
    rec = np.mean([len(set(a) & set(b)) / 10 for a, b in zip(ids, want)])
    good = got == n and ok and rec >= (0.6 if bq else 0.99 if sq8 else 1.0) and c.info()['n'] == n
    bad += not good
    print('round', rnd, 'inserted', got, 'built', ok, 'recall %.3f' % rec, 'OK' if good else 'FAIL')
    assert c.drop()
p.kill(); print("FAILED" if bad else "ALL OK"); sys.exit(1 if bad else 0)
