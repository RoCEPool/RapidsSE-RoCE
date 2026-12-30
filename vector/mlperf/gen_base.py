"""The vectors MLPerf Storage's loader (vdbbench/load_vdb.py) makes, as a raw float32 file.

  gen_base.py <seed> <num vectors> <dimension> <chunk size> <distribution> <out file>

The loader draws its vectors from numpy's global generator without seeding it. seeded_load.py runs
the loader with a seed; this script repeats the same draws (same chunks, same function), so that
another engine can be given the rows Milvus got.
"""
import sys

import numpy as np
from vdbbench.load_vdb import generate_vectors

seed, n, dim, chunk, dist, out = int(sys.argv[1]), int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), sys.argv[5], sys.argv[6]
np.random.seed(seed)
with open(out, 'wb') as f:
    left = n
    if n <= chunk:
        generate_vectors(n, dim, dist).astype('<f4').tofile(f)
    else:
        while left > 0:
            c = min(chunk, left)
            generate_vectors(c, dim, dist).astype('<f4').tofile(f)
            left -= c
print('wrote', n, 'x', dim, 'to', out)
