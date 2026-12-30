#!/usr/bin/env python3
"""Client of the RAG retrieval service (rag_server.py). Needs only Python 3.

  rag_client.py ask "question" [--url http://host:8900] [--k 10]
      one question: the passages and the time it took.

  rag_client.py load --questions questions.json|questions.txt [--url ...]
        [--users 10,50,100,200] [--think 3.0]      simulated users: ask, read the answer, think, ask again
        [--rates 20,50,100,200,400]                or: questions arriving at a fixed rate per second
        [--seconds 30] [--warmup 5] [--k 10] [--timeout 10] [--out report]
      Every level runs --seconds. Time is measured at the client, from the moment the question is
      due until the whole answer is read (a question that waits for a free connection is still late).
      Written: <out>.json and <out>.md.  A level is "real-time" when 99% of the answers come within
      --realtime-ms (100) and "near real-time" within --near-ms (500), with no failed question.
"""
import argparse
import http.client
import json
import queue
import random
import socket
import sys
import threading
import time
from urllib.parse import urlparse


class Conn:
    def __init__(self, url, timeout):
        u = urlparse(url)
        self.host, self.port, self.timeout = u.hostname, u.port or 80, timeout
        self.c = None

    def ask(self, question, k):
        body = json.dumps({'question': question, 'k': k}).encode('utf-8')
        for attempt in (0, 1):
            try:
                if self.c is None:
                    self.c = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout)
                    self.c.connect()
                    self.c.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                self.c.request('POST', '/ask', body, {'Content-Type': 'application/json'})
                r = self.c.getresponse()
                data = r.read()
                if r.status != 200:
                    return None, 'http %d' % r.status
                return json.loads(data.decode('utf-8')), None
            except Exception as e:                    # (a kept connection may have been closed: once more)
                try:
                    self.c.close()
                except Exception:
                    pass
                self.c = None
                if attempt:
                    return None, type(e).__name__
        return None, 'failed'


def load_questions(path):
    if path.endswith('.json'):
        q = json.load(open(path, encoding='utf-8'))
        return [(x['text'], set(x.get('rows', []))) for x in q]
    return [(line.strip(), set()) for line in open(path, encoding='utf-8') if line.strip()]


def pct(v, p):
    return v[min(len(v) - 1, int(p * len(v)))] if v else 0.0


def summarise(kind, level, rec, seconds, a):
    ok = sorted(r[0] for r in rec if r[1] is None)
    errs = [r[1] for r in rec if r[1] is not None]
    s = {'mode': kind, 'level': level, 'questions': len(rec), 'failed': len(errs), 'answers_per_second': round(len(ok) / seconds, 1),
         'ms': {x: round(pct(ok, p), 1) for x, p in (('p50', .5), ('p95', .95), ('p99', .99))}}
    s['ms']['max'] = round(ok[-1], 1) if ok else 0
    s['ms']['mean'] = round(sum(ok) / len(ok), 1) if ok else 0
    s['within_realtime'] = round(sum(1 for x in ok if x <= a.realtime_ms) / max(1, len(rec)), 4)
    s['within_near'] = round(sum(1 for x in ok if x <= a.near_ms) / max(1, len(rec)), 4)
    st = [r[2] for r in rec if r[2]]
    for name in ('embed', 'search', 'fetch', 'total'):
        v = sorted(x[name] for x in st)
        s['server_' + name + '_ms'] = {'p50': round(pct(v, .5), 1), 'p99': round(pct(v, .99), 1)}
    lab = [r[3] for r in rec if r[3] is not None]
    if lab:
        s['hit_rate'] = round(sum(lab) / len(lab), 4)
    if errs:
        s['errors'] = {e: errs.count(e) for e in set(errs)}
    s['verdict'] = 'failed questions' if errs else 'real-time' if s['ms']['p99'] <= a.realtime_ms else 'near real-time' if s['ms']['p99'] <= a.near_ms else 'too slow'
    return s


def run_users(a, qs, users):
    """users simulated people: ask, wait for the answer, think (exponential, mean --think), ask again"""
    rec, lock, stop = [], threading.Lock(), time.time() + a.warmup + a.seconds
    t_meas = time.time() + a.warmup

    def user(i):
        rnd = random.Random(i)
        c = Conn(a.url, a.timeout)
        time.sleep(rnd.uniform(0, max(a.think, 0.2)))
        while time.time() < stop:
            text, rows = qs[rnd.randrange(len(qs))]
            t0 = time.perf_counter()
            ans, err = c.ask(text, a.k)
            ms = (time.perf_counter() - t0) * 1e3
            if time.time() >= t_meas:
                hit = (1 if any(p['row'] in rows for p in ans['passages']) else 0) if ans and rows else None
                with lock:
                    rec.append((ms, err, ans['ms'] if ans else None, hit))
            if a.think > 0:
                time.sleep(rnd.expovariate(1.0 / a.think))

    th = [threading.Thread(target=user, args=(i,), daemon=True) for i in range(users)]
    for t in th:
        t.start()
    for t in th:
        t.join()
    return summarise('users', users, rec, a.seconds, a)


def run_rate(a, qs, rate):
    """questions become due at random moments, rate a second on average, whether or not earlier ones are answered"""
    rec, lock = [], threading.Lock()
    due = queue.Queue()
    workers = int(min(1024, max(16, rate * 2)))

    def worker(i):
        c = Conn(a.url, a.timeout)
        while True:
            item = due.get()
            if item is None:
                return
            t_due, measured, text, rows = item
            ans, err = c.ask(text, a.k)
            ms = (time.perf_counter() - t_due) * 1e3
            if measured:
                hit = (1 if any(p['row'] in rows for p in ans['passages']) else 0) if ans and rows else None
                with lock:
                    rec.append((ms, err, ans['ms'] if ans else None, hit))

    th = [threading.Thread(target=worker, args=(i,), daemon=True) for i in range(workers)]
    for t in th:
        t.start()
    rnd = random.Random(rate)
    t0 = time.perf_counter()
    t = t0
    end = t0 + a.warmup + a.seconds
    while True:
        t += rnd.expovariate(rate)
        if t >= end:
            break
        d = t - time.perf_counter()
        if d > 0:
            time.sleep(d)
        text, rows = qs[rnd.randrange(len(qs))]
        due.put((t, t >= t0 + a.warmup, text, rows))
    for _ in th:
        due.put(None)
    for x in th:
        x.join(timeout=a.timeout + 5)
    return summarise('rate', rate, rec, a.seconds, a)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('cmd', choices=['ask', 'load'])
    ap.add_argument('question', nargs='?')
    ap.add_argument('--url', default='http://127.0.0.1:8900')
    ap.add_argument('--k', type=int, default=10)
    ap.add_argument('--questions')
    ap.add_argument('--users', default='')
    ap.add_argument('--think', type=float, default=3.0)
    ap.add_argument('--rates', default='')
    ap.add_argument('--seconds', type=float, default=30)
    ap.add_argument('--warmup', type=float, default=5)
    ap.add_argument('--timeout', type=float, default=10)
    ap.add_argument('--realtime-ms', type=float, default=100)
    ap.add_argument('--near-ms', type=float, default=500)
    ap.add_argument('--out', default='rag_load_report')
    a = ap.parse_args()
    if a.cmd == 'ask':
        t0 = time.perf_counter()
        ans, err = Conn(a.url, a.timeout).ask(a.question or '', a.k)
        ms = (time.perf_counter() - t0) * 1e3
        if err:
            print('failed:', err)
            return 1
        for i, p in enumerate(ans['passages']):
            print('%2d  %.3f  %s' % (i + 1, p['score'], p['text'][:200]))
        print('%.1f ms at the client; in the service: %s' % (ms, ans['ms']))
        return 0
    qs = load_questions(a.questions)
    levels = [('users', int(x)) for x in a.users.split(',') if x] + [('rate', float(x)) for x in a.rates.split(',') if x]
    if not levels:
        levels = [('users', x) for x in (10, 50, 100, 200)]
    out = []
    for kind, lv in levels:
        s = run_users(a, qs, lv) if kind == 'users' else run_rate(a, qs, lv)
        out.append(s)
        print('LEVEL', json.dumps(s, ensure_ascii=False), flush=True)
        json.dump({'url': a.url, 'k': a.k, 'think_seconds': a.think, 'seconds_a_level': a.seconds, 'realtime_ms': a.realtime_ms, 'near_ms': a.near_ms, 'levels': out}, open(a.out + '.json', 'w'), indent=1, ensure_ascii=False)
        time.sleep(2)
    lines = ['| mode | level | answers/s | failed | p50 ms | p95 ms | p99 ms | max ms | within %g ms | within %g ms | verdict |' % (a.realtime_ms, a.near_ms), '|---|---|---|---|---|---|---|---|---|---|---|']
    for s in out:
        lines.append('| %s | %g | %s | %d | %s | %s | %s | %s | %.1f%% | %.1f%% | %s |' % (s['mode'], s['level'], s['answers_per_second'], s['failed'], s['ms']['p50'], s['ms']['p95'], s['ms']['p99'], s['ms']['max'], 100 * s['within_realtime'], 100 * s['within_near'], s['verdict']))
    open(a.out + '.md', 'w').write('\n'.join(lines) + '\n')
    print('\n'.join(lines))
    return 0


if __name__ == '__main__':
    sys.exit(main())
