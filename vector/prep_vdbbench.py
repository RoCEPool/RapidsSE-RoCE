"""Turn a VectorDBBench dataset directory (parquet) into the raw files sevecd and svbench read.

  prep_vdbbench.py <dataset dir> <out dir> [gt]      (gt: only the query and ground truth files)

Writes base.f32 (row number = id), test.f32, and one gt_<name>.i32 for every neighbors*.parquet
(100 int32 per query). Prints the number of rows and the dimension.
"""
import glob
import os
import sys

import numpy as np
import pyarrow.parquet as pq


def emb(col):
    flat = col.combine_chunks() if hasattr(col, 'combine_chunks') else col
    values = flat.flatten().to_numpy(zero_copy_only=False).astype('<f4', copy=False)
    return values.reshape(len(flat), -1)


def vBase(out, base, n):
    base.flush()
    del base
    # sevecd reads raw float32: strip the npy header by copying the payload
    m = np.load(os.path.join(out, 'base.npy'), mmap_mode='r')
    with open(os.path.join(out, 'base.f32'), 'wb') as o:
        for a in range(0, n, 100000):
            o.write(np.ascontiguousarray(m[a:a + 100000]).tobytes())
    del m
    os.remove(os.path.join(out, 'base.npy'))


def main():
    src, out = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    only_gt = len(sys.argv) > 3 and sys.argv[3] == 'gt'
    trains = [] if only_gt else sorted(glob.glob(os.path.join(src, 'train*.parquet'))) or sorted(glob.glob(os.path.join(src, 'shuffle_train*.parquet')))
    n = sum(pq.ParquetFile(t).metadata.num_rows for t in trains)
    base, dim = None, 0
    for t in trains:
        f = pq.ParquetFile(t)
        for batch in f.iter_batches(batch_size=50000, columns=['id', 'emb']):
            ids = batch.column('id').to_numpy()
            v = emb(batch.column('emb'))
            if base is None:
                dim = v.shape[1]
                base = np.lib.format.open_memmap(os.path.join(out, 'base.npy'), mode='w+', dtype='<f4', shape=(n, dim))
            base[ids] = v
    if only_gt:
        n = dim = 0
    else:
        vBase(out, base, n)
    t = pq.read_table(os.path.join(src, 'test.parquet')).sort_by('id')
    emb(t.column('emb')).tofile(os.path.join(out, 'test.f32'))
    for g in sorted(glob.glob(os.path.join(src, 'neighbors*.parquet'))):
        t = pq.read_table(g).sort_by('id')
        rows = t.column('neighbors_id').to_pylist()      # (the filtered lists are not all of one length)
        a = np.full((len(rows), 100), -1, dtype='<i4')
        for i, r in enumerate(rows):
            a[i, :min(100, len(r))] = r[:100]
        name = os.path.basename(g)[:-len('.parquet')].replace('neighbors', 'gt')
        a.tofile(os.path.join(out, name + '.i32'))
        print(name, a.shape)
    print('rows', n, 'dim', dim)


if __name__ == '__main__':
    main()
