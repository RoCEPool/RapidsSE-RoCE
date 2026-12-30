"""Do rows of the raw file equal the rows Milvus holds?  check_rows.py <file> <dim> <collection> [host] [port]"""
import sys

import numpy as np
from pymilvus import Collection, connections

path, dim, name = sys.argv[1], int(sys.argv[2]), sys.argv[3]
connections.connect('default', host=sys.argv[4] if len(sys.argv) > 4 else '127.0.0.1', port=sys.argv[5] if len(sys.argv) > 5 else '19530')
c = Collection(name)
c.load()
m = np.memmap(path, dtype='<f4', mode='r').reshape(-1, dim)
pk = c.schema.primary_field.name
vec = [f.name for f in c.schema.fields if f.name != pk][0]
ids = [0, 1, 99999, 100000, len(m) // 2, len(m) - 1]
rows = c.query(expr=f'{pk} in {ids}', output_fields=[pk, vec])
worst = max(float(np.abs(np.asarray(r[vec], dtype='f4') - m[r[pk]]).max()) for r in rows)
print('rows in Milvus', c.num_entities, 'rows in file', len(m), 'checked', len(rows), 'largest difference', worst, 'SAME' if worst < 1e-6 and len(rows) == len(ids) else 'DIFFERENT')
