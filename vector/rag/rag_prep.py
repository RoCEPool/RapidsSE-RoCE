"""A document set for the end-to-end RAG test, from a passage collection with questions and relevance labels.

  rag_prep.py <collection.tsv> <queries.tsv> <qrels.tsv> <out dir> [passages=1000000] [questions=1000]

collection.tsv: id <tab> text; queries.tsv: id <tab> text; qrels.tsv: question id, (0), passage id, (1).
The subset holds every passage that answers one of the chosen questions, filled up with the first passages
of the collection. Written: texts.bin (the passages, UTF-8, one after another) and offsets.npy (where each
starts; row r is passage r of the test), questions.json (text and the rows that answer it).
"""
import json
import os
import sys

import numpy as np


def main():
    col, qf, rf, out = sys.argv[1:5]
    n = int(sys.argv[5]) if len(sys.argv) > 5 else 1000000
    nq = int(sys.argv[6]) if len(sys.argv) > 6 else 1000
    os.makedirs(out, exist_ok=True)
    rel = {}
    for line in open(rf, encoding='utf-8'):
        p = line.split()
        if len(p) >= 3:
            rel.setdefault(p[0], set()).add(p[2] if len(p) >= 4 else p[1])
    qs = []
    for line in open(qf, encoding='utf-8'):
        i, _, t = line.rstrip('\n').partition('\t')
        if i in rel and t:
            qs.append((i, t))
        if len(qs) >= nq:
            break
    need = set()
    for i, _ in qs:
        need |= rel[i]
    row = {}
    offs = [0]
    missing = len(need)                 # needed passages not yet seen: room is kept for them
    with open(os.path.join(out, 'texts.bin'), 'wb') as tb:
        for line in open(col, encoding='utf-8'):
            i, _, t = line.rstrip('\n').partition('\t')
            if not t or i in row:
                continue
            wanted = i in need
            if wanted or len(row) + missing < n:
                row[i] = len(row)
                missing -= wanted
                b = t.encode('utf-8')
                tb.write(b)
                offs.append(offs[-1] + len(b))
            if missing == 0 and len(row) >= n:
                break
    np.save(os.path.join(out, 'offsets.npy'), np.asarray(offs, dtype='<i8'))
    questions = [{'id': i, 'text': t, 'rows': sorted(row[p] for p in rel[i] if p in row)} for i, t in qs]
    questions = [q for q in questions if q['rows']]
    json.dump(questions, open(os.path.join(out, 'questions.json'), 'w', encoding='utf-8'), ensure_ascii=False)
    print('passages', len(row), 'bytes', offs[-1], 'questions', len(questions))


if __name__ == '__main__':
    main()
