"""MLPerf Storage's vector database query loop and statistics (vdbbench/simple_bench.py), with RapidsSE's
vector server in the place of Milvus.

  run_rapidsse.py --base base.f32 --dim 1536 --port 9200 --processes 4 --batch-size 10 --runtime 120
                  --search-limit 10 --search-ef 200 --output-dir out [--seed 42] [--num-query-vectors 1000]

Taken unchanged from the benchmark: the query vectors (generate_query_vectors, seed 42), the timed loop of
every process (execute_batch_queries: one search of batch-size queries, timed around the search call only),
the statistics (calculate_statistics: throughput_qps, mean / p95 / p99 / p999 latency) and the recall
(calc_recall, recall@k outside the timed loop). Replaced: the connection (a search goes to sevecd) and the
ground truth (exact scores computed here from the float file instead of a FLAT collection in Milvus).
"""
import argparse
import json
import multiprocessing as mp
import os
import sys

import numpy as np
import vdbbench.simple_bench as sb

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
from sevec import Client  # noqa: E402

A = None


class _Hit:
    __slots__ = ('id',)

    def __init__(self, i):
        self.id = i


class _Collection:
    def __init__(self, name):
        self.c = Client(A.host, A.port)

    def load(self):
        pass

    def search(self, data, anns_field=None, param=None, limit=10, **kw):
        ids, _ = self.c.search(np.asarray(data, dtype='<f4'), k=limit, nprobe=A.search_ef)
        return [[_Hit(int(i)) for i in row if i >= 0] for row in ids]


class _Connections:
    def disconnect(self, *a, **k):
        pass


def ground_truth(base, dim, queries, k):
    m = np.memmap(base, dtype='<f4', mode='r').reshape(-1, dim)
    q = np.asarray(queries, dtype='<f4')
    best_s = np.full((len(q), k), -np.inf, dtype='f4')
    best_i = np.zeros((len(q), k), dtype='i8')
    for a in range(0, len(m), 50000):
        x = np.asarray(m[a:a + 50000])
        x = x / np.linalg.norm(x, axis=1, keepdims=True)
        s = q @ x.T
        s = np.concatenate([best_s, s], axis=1)
        i = np.concatenate([best_i, np.broadcast_to(np.arange(a, a + len(x)), (len(q), len(x)))], axis=1)
        top = np.argpartition(-s, k - 1, axis=1)[:, :k]
        best_s, best_i = np.take_along_axis(s, top, 1), np.take_along_axis(i, top, 1)
    order = np.argsort(-best_s, axis=1)
    best_s, best_i = np.take_along_axis(best_s, order, 1), np.take_along_axis(best_i, order, 1)
    return {j: [int(v) for v in best_i[j]] for j in range(len(q))}, {j: [float(v) for v in best_s[j]] for j in range(len(q))}


def main():
    global A
    p = argparse.ArgumentParser()
    p.add_argument('--base', required=True)
    p.add_argument('--dim', type=int, default=1536)
    p.add_argument('--host', default='127.0.0.1')
    p.add_argument('--port', type=int, default=9200)
    p.add_argument('--processes', type=int, default=4)
    p.add_argument('--batch-size', type=int, default=10)
    p.add_argument('--runtime', type=int, default=120)
    p.add_argument('--search-limit', type=int, default=10)
    p.add_argument('--search-ef', type=int, default=200)
    p.add_argument('--report-count', type=int, default=0)
    p.add_argument('--num-query-vectors', type=int, default=1000)
    p.add_argument('--seed', type=int, default=42)
    p.add_argument('--gt-cache', default=None)
    p.add_argument('--output-dir', required=True)
    A = p.parse_args()
    if mp.get_start_method(allow_none=True) != 'fork':
        mp.set_start_method('fork', force=True)
    sb.connect_to_milvus = lambda host, port: True
    sb.Collection = _Collection
    sb.connections = _Connections()
    os.makedirs(A.output_dir, exist_ok=True)
    queries = sb.generate_query_vectors(A.num_query_vectors, A.dim, seed=A.seed)
    k = A.search_limit
    if A.gt_cache and os.path.exists(A.gt_cache):
        g = json.load(open(A.gt_cache))
        gt, gts = {int(a): b for a, b in g['ids'].items()}, {int(a): b for a, b in g['scores'].items()}
    else:
        gt, gts = ground_truth(A.base, A.dim, queries, k)
        if A.gt_cache:
            json.dump({'ids': gt, 'scores': gts}, open(A.gt_cache, 'w'))
    ann = mp.Manager().dict()
    stop = mp.Value('i', 0)
    procs = []
    for i in range(A.processes):
        pr = mp.Process(target=sb.execute_batch_queries, args=(i, A.host, str(A.port), 'rapidsse', A.dim, A.batch_size, A.report_count, None, A.runtime,
                                                               A.output_dir, stop, queries, ann, k, A.search_ef, 'vector', 'COSINE', 'HNSW'))
        pr.start()
        procs.append(pr)
    for pr in procs:
        pr.join()
    got = {}
    for key, ids in dict(ann).items():
        got.setdefault(int(key.split('_')[1]), list(ids))
    recall = sb.calc_recall(got, gt, k, ground_truth_scores=gts)
    stats = sb.calculate_statistics(A.output_dir, recall_stats=recall)
    json.dump(stats, open(os.path.join(A.output_dir, 'statistics.json'), 'w'), indent=1, default=str)
    keep = ('total_queries', 'total_time_seconds', 'throughput_qps', 'mean_latency_ms', 'median_latency_ms', 'p95_latency_ms', 'p99_latency_ms', 'p999_latency_ms')
    line = {a: stats.get(a) for a in keep}
    line['recall'] = {a: recall.get(a) for a in ('mean_recall', 'recall_at_k', 'num_queries_evaluated') if a in recall}
    print('RESULT', json.dumps(line, default=str))


if __name__ == '__main__':
    main()
