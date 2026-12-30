"""Run MLPerf Storage's loader (vdbbench/load_vdb.py) unchanged, with numpy's generator seeded.

  seeded_load.py <seed> <loader arguments...>
"""
import runpy
import sys

import numpy as np

seed = int(sys.argv[1])
sys.argv = ['load_vdb'] + sys.argv[2:]
np.random.seed(seed)
runpy.run_module('vdbbench.load_vdb', run_name='__main__')
