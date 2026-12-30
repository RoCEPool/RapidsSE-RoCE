// sevecd -- vector search over vectors held in memory: the fast path, before it is tied to SQL.
//
//   sevecd --data base.f32 --dim 768 [--n N] [--metric cos|ip|l2] [--port 9200] [--threads T]
//          [--sq8 1] [--rerank 4] [--max-batch 256]
//
// The vectors are a raw file of float32, row after row; the id of a vector is its row number.
// A search is exact: every vector that passes the filter is compared.
//   * Many queries are answered in one pass over the vectors. A tile of rows is brought into the
//     cache once and compared with every query of the batch, so the memory traffic, which is what
//     an exact search costs, is paid once per batch and not once per query. Queries that arrive
//     while a pass runs form the next batch by themselves; nothing waits for a batch to fill.
//   * --sq8: a copy of one byte per dimension is scanned (a quarter of the bytes), the best
//     rerank*k rows of every query are then compared exactly.
//   * A filter "id >= x" limits the rows before anything is compared.
// Protocol (little endian), one request, one reply, on a connection that stays open:
//   (a search with --hnsw: the high 16 bits of op are the size of the walk's list, 0 = --ef; a build
//   request's id_ge: links a row | efc << 16)
//   (op 3 insert: nq rows, nq i64 ids, nq*dim float32 -> u32 rows taken; op 4 build: k groups, nq 1 = one
//   byte a dimension, dim = rerank factor -> u32 ok; op 5 drop -> u32 ok; the high 16 bits of op of a
//   search: groups to read, 0 = --nprobe)
//   request  u32 'SEVQ', u32 op (1 search, 2 info), u32 k, u32 nq, u32 dim, i64 id_ge (-1: none), nq*dim float32
//   reply    u32 nq, u32 k, nq*k i64 ids (-1: none), nq*k float32 distances
//            (cos: 1 - cosine, ip: -inner product, l2: squared distance; smaller is nearer)
#include <immintrin.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

typedef int64_t i8;
static int gDim, gThreads = 0, gPort = 9200, gRerank = 4, gMaxBatch = 256;
static i8 gN = 0;
static int gMetric = 0;                 // 0 cos, 1 ip, 2 l2
static bool gSq8 = false;
static float* gBase = nullptr;          // gN * gDim, 64-byte aligned rows (gDim a multiple of 8 here or padded)
static uint8_t* gCode = nullptr;        // gN * gDimC (one byte a dimension, padded to 32)
static int gDimC = 0;
static std::vector<float> gLo, gStep;   // of the bytes
static float* gNorm2 = nullptr;         // l2: |x|^2
// --bq: one bit a dimension (the value against the mean of the dimension) is scanned first; the best
// gBqOver * k rows by the number of equal bits go on to the bytes, the best of those to the floats
static bool gBq = false;
static int gBqOver = 20, gW = 0;        // 64-bit words a row
static uint64_t* gBits = nullptr;
static size_t gBitsBytes = 0;
static std::vector<float> gMean;
// --ivf: the rows are grouped by their nearest centre (in a group: by id), a query reads the groups of
// its nearest centres only
static int gNlist = 0, gNprobe = 16, gKmIter = 10;
static std::vector<float> gCent, gCentHalf;   // gNlist * gDim; l2: |c|^2 / 2
static std::vector<i8> gListStart;            // gNlist + 1
static std::vector<int32_t> gRowId;           // id of the row at a position

static inline float fDot(const float* a, const float* b, int n)
{
  __m256 s0 = _mm256_setzero_ps(), s1 = s0, s2 = s0, s3 = s0;
  int i = 0;
  for (; i + 32 <= n; i += 32) {
    s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), s0);
    s1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8), s1);
    s2 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 16), _mm256_loadu_ps(b + i + 16), s2);
    s3 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 24), _mm256_loadu_ps(b + i + 24), s3);
  }
  for (; i + 8 <= n; i += 8)
    s0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), s0);
  s0 = _mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3));
  __m128 h = _mm_add_ps(_mm256_castps256_ps128(s0), _mm256_extractf128_ps(s0, 1));
  h = _mm_add_ps(h, _mm_movehl_ps(h, h));
  h = _mm_add_ss(h, _mm_shuffle_ps(h, h, 1));
  float r = _mm_cvtss_f32(h);
  for (; i < n; i++)
    r += a[i] * b[i];
  return r;
}

// sum of (byte of the row) * (signed byte of the query, -63..63): n a multiple of 32
static inline int iDotU8S8(const uint8_t* c, const int8_t* q, int n)
{
  __m256i acc = _mm256_setzero_si256();
  const __m256i one = _mm256_set1_epi16(1);
  for (int i = 0; i < n; i += 32) {
    __m256i p = _mm256_maddubs_epi16(_mm256_loadu_si256((const __m256i*) (c + i)), _mm256_loadu_si256((const __m256i*) (q + i)));
    acc = _mm256_add_epi32(acc, _mm256_madd_epi16(p, one));
  }
  __m128i h = _mm_add_epi32(_mm256_castsi256_si128(acc), _mm256_extracti128_si256(acc, 1));
  h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0x4e));
  h = _mm_add_epi32(h, _mm_shuffle_epi32(h, 0xb1));
  return _mm_cvtsi128_si32(h);
}

// --lowmem: the floats stay in the file (mapped, read only when the answer is reranked); memory holds
// the bytes, and the graph is built from the bytes alone. One step for all dimensions, so that two
// rows can be compared by their bytes:  a.b = C0 + step (T_a + T_b) + step^2 sum(c_a c_b)
static bool gLowMem = false;
static float* gInv = nullptr;            // 1 / |x| of the row in the file
static float* gRowT = nullptr;           // sum of lo_d c_d
static int32_t* gRowS = nullptr;         // sum of c_d
static float gC0 = 0, gStepU = 0;

// sum of (byte of a) * ((byte of b) / 2 - 64): n a multiple of 32
static inline int iDotSym(const uint8_t* a, const uint8_t* b, int n)
{
  __m256i acc = _mm256_setzero_si256();
  const __m256i one = _mm256_set1_epi16(1), m7 = _mm256_set1_epi8(0x7f), c64 = _mm256_set1_epi8(64);
  for (int i = 0; i < n; i += 32) {
    __m256i h = _mm256_sub_epi8(_mm256_and_si256(_mm256_srli_epi16(_mm256_loadu_si256((const __m256i*) (b + i)), 1), m7), c64);
    acc = _mm256_add_epi32(acc, _mm256_madd_epi16(_mm256_maddubs_epi16(_mm256_loadu_si256((const __m256i*) (a + i)), h), one));
  }
  __m128i x = _mm_add_epi32(_mm256_castsi256_si128(acc), _mm256_extracti128_si256(acc, 1));
  x = _mm_add_epi32(x, _mm_shuffle_epi32(x, 0x4e));
  x = _mm_add_epi32(x, _mm_shuffle_epi32(x, 0xb1));
  return _mm_cvtsi128_si32(x);
}

// the k largest scores seen (a heap with the smallest of them on top)
struct Top {
  int k = 0, n = 0;
  std::vector<float> s;
  std::vector<i8> id;
  float fMin = -3.0e38f;
  void vInit(int kk) { k = kk; n = 0; s.assign(k, 0); id.assign(k, -1); fMin = -3.0e38f; }
  inline void vPut(float f, i8 i)
  {
    if (n < k) {
      int p = n++;
      while (p > 0 && s[(p - 1) / 2] > f) { s[p] = s[(p - 1) / 2]; id[p] = id[(p - 1) / 2]; p = (p - 1) / 2; }
      s[p] = f; id[p] = i;
      if (n == k) fMin = s[0];
      return;
    }
    if (f <= fMin) return;
    int p = 0;
    for (;;) {
      int c = 2 * p + 1;
      if (c >= k) break;
      if (c + 1 < k && s[c + 1] < s[c]) c++;
      if (s[c] >= f) break;
      s[p] = s[c]; id[p] = id[c]; p = c;
    }
    s[p] = f; id[p] = i; fMin = s[0];
  }
};

struct Request {
  int k = 0, nq = 0;
  i8 idGe = -1;
  int nprobe = 0;
  std::vector<float> q;                 // nq * gDim
  std::vector<i8> ids;                  // reply
  std::vector<float> dist;
  std::atomic<int> done{0};
};

// one pass: nq queries, rows [r0, gN)
struct Pass {
  int nq = 0, k = 0, kScan = 0;
  i8 r0 = 0;
  const float* q = nullptr;             // nq * gDim (cos: unit length)
  std::vector<int8_t> q8;               // nq * gDimC
  std::vector<float> qn2;               // l2: |q|^2
  std::vector<uint64_t> qb;             // nq * gW
  int kBits = 0;
  std::vector<float> q8bias, q8scale;   // q.x = bias + scale * (sum of the byte products)
  std::atomic<i8> next{0};
  std::vector<std::vector<Top>> top;    // [thread][query]
  std::vector<int> lists;               // ivf: the groups to read, and the queries of each
  std::vector<std::vector<int>> listQ;
  std::vector<int> allQ;
  // the lowest score that can still be in a query's answer, as far as any thread knows: a thread whose
  // own list is full publishes its lowest score, and every thread drops rows below the highest of them
  std::unique_ptr<std::atomic<float>[]> bound;
};
// time of the stages (SEVEC_STATS=1 prints them every 5 s)
static std::atomic<i8> gStBatch{0}, gStQuery{0}, gStPrep{0}, gStSelect{0}, gStScan{0}, gStMerge{0};
static inline i8 iNowUs(void) { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// the work of the pool: items 0..n-1, each given to one thread
struct Job {
  std::atomic<i8> next{0};
  i8 n = 0;
  std::function<void(i8, int)> f;
};
static Job* gJob = nullptr;
static std::mutex gPoolMu;
static std::condition_variable gPoolCv;
static std::atomic<i8> gPassNo{0};
static std::atomic<int> gWorking{0}, gSleepers{0};
static const i8 TILE = 256;

// rows [a, b) against the queries qi[0..nqi)
static inline void vScanRows(Pass* p, std::vector<Top>& top, i8 a, i8 b, const int* qi, int nqi)
{
  if (gBq) {
    for (int x = 0; x < nqi; x++) {
      int j = qi[x];
      const uint64_t* qb = p->qb.data() + (size_t) j * gW;
      Top& T = top[j];
      float lim = p->bound[j].load(std::memory_order_relaxed);
      for (i8 r = a; r < b; r++) {
        const uint64_t* rb = gBits + (size_t) r * gW;
        int h = 0;
        for (int w = 0; w < gW; w++) h += __builtin_popcountll(rb[w] ^ qb[w]);
        if ((float) -h > lim) T.vPut((float) -h, r);
      }
      if (T.n == T.k && T.fMin > lim) p->bound[j].store(T.fMin, std::memory_order_relaxed);
    }
  }
  else if (gSq8) {
    for (int x = 0; x < nqi; x++) {
      int j = qi[x];
      const int8_t* q8 = p->q8.data() + (size_t) j * gDimC;
      Top& T = top[j];
      if (gMetric == 2) {               // -|q - x|^2 without |q|^2: 2 q.x - |x|^2, q.x from the bytes
        float bias = p->q8bias[j], sc = p->q8scale[j];
        for (i8 r = a; r < b; r++)
          T.vPut(2 * (bias + sc * (float) iDotU8S8(gCode + (size_t) r * gDimC, q8, gDimC)) - gNorm2[r], r);
      }
      else {
        float lim = p->bound[j].load(std::memory_order_relaxed);
        for (i8 r = a; r < b; r++) {
          float f = (float) iDotU8S8(gCode + (size_t) r * gDimC, q8, gDimC);
          if (f > lim) T.vPut(f, r);
        }
        if (T.n == T.k && T.fMin > lim) p->bound[j].store(T.fMin, std::memory_order_relaxed);
      }
    }
  }
  else {
    for (int x = 0; x < nqi; x++) {
      int j = qi[x];
      const float* q = p->q + (size_t) j * gDim;
      Top& T = top[j];
      if (gMetric == 2) {
        float qn = p->qn2[j];
        for (i8 r = a; r < b; r++)
          T.vPut(-(qn + gNorm2[r] - 2 * fDot(gBase + (size_t) r * gDim, q, gDim)), r);
      }
      else {
        float lim = p->bound[j].load(std::memory_order_relaxed);
        for (i8 r = a; r < b; r++) {
          float f = fDot(gBase + (size_t) r * gDim, q, gDim);
          if (f > lim) T.vPut(f, r);
        }
        if (T.n == T.k && T.fMin > lim) p->bound[j].store(T.fMin, std::memory_order_relaxed);
      }
    }
  }
}

static void vScanItem(Pass* p, i8 x, int t)
{
  std::vector<Top>& top = p->top[t];
  if (gNlist) {
    int L = p->lists[x];
    i8 a = gListStart[L], e = gListStart[L + 1];
    if (p->r0 > 0)                      // (in a group the rows are in the order of their id)
      a = std::lower_bound(gRowId.begin() + a, gRowId.begin() + e, (int32_t) std::min<i8>(p->r0, 0x7fffffff)) - gRowId.begin();
    const std::vector<int>& lq = p->listQ[x];
    for (; a < e; a += TILE)
      vScanRows(p, top, a, std::min(a + TILE, e), lq.data(), (int) lq.size());
    return;
  }
  i8 a = std::max(p->r0, p->r0 - p->r0 % TILE + x * TILE), b = std::min(p->r0 - p->r0 % TILE + (x + 1) * TILE, gN);
  if (a < b) vScanRows(p, top, a, b, p->allQ.data(), p->nq);
}

static inline void vJobWork(Job* j, int t)
{
  for (;;) { i8 x = j->next.fetch_add(1); if (x >= j->n) break; j->f(x, t); }
}

// (a thread that became idle looks for the next pass for a short time before it sleeps: at a few
// thousand passes a second the wake-up through the kernel would be most of a pass)
static void vWorker(int t)
{
  i8 seen = 0;
  for (;;) {
    int spin = 0;
    while (gPassNo.load(std::memory_order_acquire) == seen) {
      if (++spin < 4000) { _mm_pause(); continue; }
      std::unique_lock<std::mutex> l(gPoolMu);
      gSleepers++;
      gPoolCv.wait(l, [&] { return gPassNo.load() != seen; });
      gSleepers--;
    }
    seen = gPassNo.load(std::memory_order_acquire);
    vJobWork(gJob, t);
    gWorking.fetch_sub(1, std::memory_order_release);
  }
}

static inline float fScore(const float* q, float qn2, i8 r)
{
  float d = fDot(gBase + (size_t) r * gDim, q, gDim);
  if (gLowMem) d *= gInv[r];
  return gMetric == 2 ? -(qn2 + gNorm2[r] - 2 * d) : d;
}

// --hnsw M: every row is linked to rows near it (a graph with a few upper levels to enter by); a query
// walks the links from the entry row and scores only the rows it passes. The rows keep their order, so
// an id filter that keeps few rows is still answered by the exact scan of the kept rows.
static int gHnswM = 0, gEfC = 200, gEf = 128;
static uint32_t* gL0 = nullptr;                    // gN * (1 + 2M): count, neighbours
static size_t gL0Bytes = 0;
static std::vector<std::vector<uint32_t>> gUp;     // levels 1..: (1 + M) each
static std::atomic<int> gMaxLevel{-1};
static std::atomic<uint32_t> gEntry{0};
static std::unique_ptr<std::atomic<uint8_t>[]> gNodeLock;
static std::mutex gTopMu;

struct Visited {
  std::vector<uint32_t> tag;
  uint32_t cur = 0;
  void vNext(void) { if (tag.size() != (size_t) gN) { tag.assign((size_t) gN, 0); cur = 0; } if (++cur == 0) { std::fill(tag.begin(), tag.end(), 0); cur = 1; } }
  inline bool bSeen(uint32_t r) { if (tag[r] == cur) return true; tag[r] = cur; return false; }
};
static inline uint32_t* pLinks(uint32_t r, int level) { return level == 0 ? gL0 + (size_t) r * (1 + 2 * gHnswM) : gUp[r].data() + (size_t) (level - 1) * (1 + gHnswM); }
static inline void vNodeLock(uint32_t r) { while (gNodeLock[r].exchange(1, std::memory_order_acquire)) _mm_pause(); }
static inline void vNodeUnlock(uint32_t r) { gNodeLock[r].store(0, std::memory_order_release); }

typedef std::pair<float, uint32_t> Cand;           // score (higher is nearer), row

// the ef best rows reachable from the entries at a level; rows below r0 are passed but not kept
template <class Score>
static void vSearchLevel(const Score& score, std::vector<Cand>& entries, int ef, int level, Visited& vis, bool bLock, i8 r0, std::vector<Cand>& out)
{
  std::priority_queue<Cand> cand;                                             // best first
  std::priority_queue<Cand, std::vector<Cand>, std::greater<Cand>> res;       // worst on top
  for (const Cand& e : entries) {
    if (vis.bSeen(e.second)) continue;
    cand.push(e);
    if ((i8) e.second >= r0) res.push(e);
  }
  uint32_t nb[512];
  while (! cand.empty()) {
    Cand c = cand.top();
    if ((int) res.size() >= ef && c.first < res.top().first) break;
    cand.pop();
    const uint32_t* l = pLinks(c.second, level);
    uint32_t n;
    if (bLock) { vNodeLock(c.second); n = l[0]; memcpy(nb, l + 1, n * 4); vNodeUnlock(c.second); }
    else { n = l[0]; memcpy(nb, l + 1, n * 4); }
    uint32_t m = 0;
    for (uint32_t i = 0; i < n; i++)
      if (! vis.bSeen(nb[i])) {
        nb[m++] = nb[i];
        const char* a = gSq8 ? (const char*) (gCode + (size_t) nb[i] * gDimC) : (const char*) (gBase + (size_t) nb[i] * gDim);
        _mm_prefetch(a, _MM_HINT_T0); _mm_prefetch(a + 64, _MM_HINT_T0); _mm_prefetch(a + 128, _MM_HINT_T0);
      }
    for (uint32_t i = 0; i < m; i++) {
      float f = score(nb[i]);
      if ((int) res.size() < ef || f > res.top().first) {
        cand.push({f, nb[i]});
        if ((i8) nb[i] >= r0) { res.push({f, nb[i]}); if ((int) res.size() > ef) res.pop(); }
      }
    }
  }
  out.clear();
  while (! res.empty()) { out.push_back(res.top()); res.pop(); }
  std::reverse(out.begin(), out.end());                                       // best first
}

static inline float fSimRows(uint32_t a, uint32_t b)
{
  if (gLowMem)
    return gC0 + gStepU * (gRowT[a] + gRowT[b]) + gStepU * gStepU * (2.0f * (float) iDotSym(gCode + (size_t) a * gDimC, gCode + (size_t) b * gDimC, gDimC) + 128.0f * (float) gRowS[a]);
  float d = fDot(gBase + (size_t) a * gDim, gBase + (size_t) b * gDim, gDim);
  return gMetric == 2 ? -(gNorm2[a] + gNorm2[b] - 2 * d) : d;
}

// of the candidates (best first) those that are nearer to the row than to a neighbour already taken
static void vSelect(const std::vector<Cand>& c, int m, std::vector<Cand>& sel)
{
  sel.clear();
  for (const Cand& x : c) {
    if ((int) sel.size() >= m) break;
    bool ok = true;
    for (const Cand& s : sel) if (fSimRows(x.second, s.second) > x.first) { ok = false; break; }
    if (ok) sel.push_back(x);
  }
}

static void vHnswInsert(uint32_t r, int level, Visited& vis)
{
  // the walk scores rows by their bytes (a quarter of the memory read), the floats choose the links
  const float* x = gBase + (size_t) r * gDim;
  std::vector<int8_t> q8;
  float bias = 0, scale = 0;
  if (gSq8 && ! gLowMem) {
    q8.assign(gDimC, 0);
    float m = 1e-30f;
    for (int d = 0; d < gDim; d++) m = std::max(m, fabsf(x[d] * gStep[d]));
    for (int d = 0; d < gDim; d++) { q8[d] = (int8_t) lrintf(x[d] * gStep[d] * 63.0f / m); bias += x[d] * gLo[d]; }
    scale = m / 63.0f;
  }
  auto score = [&](uint32_t o) -> float {
    if (! gSq8 || gLowMem) return fSimRows(r, o);
    float f = (float) iDotU8S8(gCode + (size_t) o * gDimC, q8.data(), gDimC);
    return gMetric == 2 ? 2 * (bias + scale * f) - gNorm2[o] : f;
  };
  std::unique_lock<std::mutex> top(gTopMu, std::defer_lock);
  if (level > gMaxLevel.load()) top.lock();
  int maxL = gMaxLevel.load();
  if (maxL < 0) { gEntry = r; gMaxLevel = level; return; }
  uint32_t ep = gEntry.load();
  float fe = score(ep);
  for (int lc = maxL; lc > level; lc--) {
    for (bool moved = true; moved; ) {
      moved = false;
      uint32_t nb[512];
      const uint32_t* l = pLinks(ep, lc);
      vNodeLock(ep); uint32_t n = l[0]; memcpy(nb, l + 1, n * 4); vNodeUnlock(ep);
      for (uint32_t i = 0; i < n; i++) { float f = score(nb[i]); if (f > fe) { fe = f; ep = nb[i]; moved = true; } }
    }
  }
  std::vector<Cand> entries{{fe, ep}}, found, sel, c2;
  for (int lc = std::min(level, maxL); lc >= 0; lc--) {
    vis.vNext();
    vis.bSeen(r);
    if (gSq8 && ! gLowMem) for (Cand& e : entries) e.first = score(e.second);
    vSearchLevel(score, entries, gEfC, lc, vis, true, 0, found);
    if (gSq8 && ! gLowMem) {
      for (Cand& e : found) e.first = fSimRows(r, e.second);
      std::sort(found.begin(), found.end(), std::greater<Cand>());
    }
    vSelect(found, gHnswM, sel);
    uint32_t* mine = pLinks(r, lc);
    vNodeLock(r);
    mine[0] = (uint32_t) sel.size();
    for (size_t i = 0; i < sel.size(); i++) mine[1 + i] = sel[i].second;
    vNodeUnlock(r);
    uint32_t cap = lc == 0 ? 2 * gHnswM : gHnswM;
    for (const Cand& s : sel) {
      uint32_t o = s.second;
      uint32_t* l = pLinks(o, lc);
      vNodeLock(o);
      if (l[0] < cap) l[1 + l[0]++] = r;
      else {
        c2.clear();
        c2.push_back({s.first, r});
        for (uint32_t i = 0; i < l[0]; i++) c2.push_back({fSimRows(o, l[1 + i]), l[1 + i]});
        std::sort(c2.begin(), c2.end(), std::greater<Cand>());
        std::vector<Cand> keep;
        vSelect(c2, (int) cap, keep);
        l[0] = (uint32_t) keep.size();
        for (size_t i = 0; i < keep.size(); i++) l[1 + i] = keep[i].second;
      }
      vNodeUnlock(o);
    }
    entries = found;
  }
  if (level > maxL) { gEntry = r; gMaxLevel = level; }
}

// --graph-file: the graph is kept in a file and read back when it fits the rows (a build takes minutes)
static std::string gGraphFile;
static bool bGraphLoad(void)
{
  FILE* f = gGraphFile.empty() ? nullptr : fopen(gGraphFile.c_str(), "rb");
  if (! f) return false;
  i8 h[6];
  bool ok = fread(h, 8, 6, f) == 6 && h[0] == 0x4853564553ll && h[1] == gN && h[2] == gHnswM && h[5] == gDim;
  if (ok) {
    gL0Bytes = (size_t) gN * (1 + 2 * gHnswM) * 4;
    gL0 = (uint32_t*) mmap(nullptr, gL0Bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok = gL0 != MAP_FAILED && fread(gL0, 1, gL0Bytes, f) == gL0Bytes;
    gUp.assign((size_t) gN, {});
    uint32_t e[2];
    while (ok && fread(e, 4, 2, f) == 2) {
      if (e[0] >= (uint32_t) gN) { ok = false; break; }
      gUp[e[0]].resize(e[1]);
      ok = fread(gUp[e[0]].data(), 4, e[1], f) == e[1];
    }
    if (ok) { gMaxLevel = (int) h[3]; gEntry = (uint32_t) h[4]; printf("sevecd: graph read from %s\n", gGraphFile.c_str()); }
  }
  fclose(f);
  return ok;
}
static void vGraphSave(void)
{
  FILE* f = gGraphFile.empty() ? nullptr : fopen((gGraphFile + ".tmp").c_str(), "wb");
  if (! f) return;
  i8 h[6] = {0x4853564553ll, gN, gHnswM, gMaxLevel.load(), gEntry.load(), gDim};
  bool ok = fwrite(h, 8, 6, f) == 6 && fwrite(gL0, 1, gL0Bytes, f) == gL0Bytes;
  for (i8 r = 0; ok && r < gN; r++)
    if (! gUp[r].empty()) { uint32_t e[2] = {(uint32_t) r, (uint32_t) gUp[r].size()}; ok = fwrite(e, 4, 2, f) == 2 && fwrite(gUp[r].data(), 4, e[1], f) == e[1]; }
  ok = fclose(f) == 0 && ok;
  if (ok) rename((gGraphFile + ".tmp").c_str(), gGraphFile.c_str());
}

static bool bHnswBuild(void)
{
  auto t0 = std::chrono::steady_clock::now();
  if (gHnswM > 200) gHnswM = 200;
  if (gL0) { munmap(gL0, gL0Bytes); gL0 = nullptr; }
  if (bGraphLoad()) return true;
  if (gL0) munmap(gL0, gL0Bytes);
  gL0Bytes = (size_t) gN * (1 + 2 * gHnswM) * 4;
  gL0 = (uint32_t*) mmap(nullptr, gL0Bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (gL0 == MAP_FAILED) { perror("mmap"); return false; }
  gUp.assign((size_t) gN, {});
  gNodeLock.reset(new std::atomic<uint8_t>[gN]);
  for (i8 r = 0; r < gN; r++) gNodeLock[r].store(0);
  gMaxLevel = -1;
  // (the level of a row comes from its number: the same graph shape whatever the thread count)
  std::vector<uint8_t> level((size_t) gN);
  double mult = 1.0 / log((double) gHnswM);
  uint64_t x = 0x9e3779b97f4a7c15ull;
  for (i8 r = 0; r < gN; r++) {
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    double u = ((double) (x >> 11) + 1.0) / 9007199254740993.0;
    int l = (int) (-log(u) * mult);
    level[r] = (uint8_t) std::min(l, 30);
    gUp[r].assign((size_t) level[r] * (1 + gHnswM), 0);
  }
  std::atomic<i8> next{0};
  std::vector<std::thread> th;
  for (int t = 0; t < gThreads; t++) th.emplace_back([&] {
    Visited vis;
    for (;;) {
      i8 r = next.fetch_add(1);
      if (r >= gN) break;
      vHnswInsert((uint32_t) r, level[r], vis);
      if (r > 0 && r % std::max<i8>(1, gN / 20) == 0) {     // (a build can take an hour: say where it is)
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        printf("sevecd: graph %lld of %lld rows, %.0f s, about %.0f s to go\n", (long long) r, (long long) gN, el, el * (double) (gN - r) / (double) r);
        fflush(stdout);
      }
    }
  });
  for (auto& t : th) t.join();
  gNodeLock.reset();
  vGraphSave();
  printf("sevecd: graph of %d links a row built in %.1f s (%d levels)\n", gHnswM, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), gMaxLevel.load() + 1);
  return true;
}

// all threads work on the items; the caller is one of them
static void vRunJob(i8 n, const std::function<void(i8, int)>& f)
{
  if (n <= 0) return;
  if (n == 1) { f(0, gThreads - 1); return; }
  Job j; j.n = n; j.f = f;
  gJob = &j;
  gWorking.store(gThreads - 1, std::memory_order_release);
  gPassNo.fetch_add(1, std::memory_order_release);
  if (gSleepers.load() > 0) { std::lock_guard<std::mutex> l(gPoolMu); gPoolCv.notify_all(); }
  vJobWork(&j, gThreads - 1);
  for (int spin = 0; gWorking.load(std::memory_order_acquire) != 0; spin++) {
    if (spin < 20000) _mm_pause(); else std::this_thread::yield();
  }
}

// the requests of a batch have the same k and filter
static void vRunBatch(std::vector<Request*>& v)
{
  i8 t0 = iNowUs();
  Pass p;
  p.k = v[0]->k;
  p.kScan = gSq8 ? std::max(p.k * gRerank, p.k) : p.k;
  p.r0 = std::max<i8>(0, v[0]->idGe);
  std::vector<float> q;
  for (Request* r : v) q.insert(q.end(), r->q.begin(), r->q.end());
  p.nq = (int) (q.size() / gDim);
  p.qn2.assign(p.nq, 0);
  for (int j = 0; j < p.nq; j++) {
    float* x = q.data() + (size_t) j * gDim;
    float n2 = fDot(x, x, gDim);
    if (gMetric == 0 && n2 > 0) { float s = 1.0f / sqrtf(n2); for (int d = 0; d < gDim; d++) x[d] *= s; }
    p.qn2[j] = n2;
  }
  p.q = q.data();
  if (gSq8) {
    // score of a row = sum over d of q_d * (lo_d + step_d * c_d): the part with c_d ranks the rows.
    // (l2 adds |x|^2 of the row to it, vScan)
    p.q8.assign((size_t) p.nq * gDimC, 0);
    for (int j = 0; j < p.nq; j++) {
      const float* x = q.data() + (size_t) j * gDim;
      float m = 1e-30f;
      for (int d = 0; d < gDim; d++) m = std::max(m, fabsf(x[d] * gStep[d]));
      for (int d = 0; d < gDim; d++)
        p.q8[(size_t) j * gDimC + d] = (int8_t) lrintf(x[d] * gStep[d] * 63.0f / m);
      float bias = 0;
      for (int d = 0; d < gDim; d++) bias += x[d] * gLo[d];
      p.q8bias.push_back(bias); p.q8scale.push_back(m / 63.0f);
    }
  }
  if (gBq) {
    p.kBits = p.k * gBqOver;
    p.qb.assign((size_t) p.nq * gW, 0);
    for (int j = 0; j < p.nq; j++) {
      const float* x = q.data() + (size_t) j * gDim;
      for (int d = 0; d < gDim; d++) if (x[d] > gMean[d]) p.qb[(size_t) j * gW + d / 64] |= 1ull << (d % 64);
    }
  }
  p.top.resize(gThreads);
  for (auto& t : p.top) { t.resize(p.nq); for (Top& T : t) T.vInit(gBq ? p.kBits : p.kScan); }
  p.allQ.resize(p.nq);
  for (int j = 0; j < p.nq; j++) p.allQ[j] = j;
  p.bound.reset(new std::atomic<float>[p.nq]);
  for (int j = 0; j < p.nq; j++) p.bound[j].store(-3.0e38f, std::memory_order_relaxed);
  i8 t1 = iNowUs();
  if (gHnswM && gN - p.r0 > gN / 20) {
    // the walk of the graph, one query an item; the bytes rank the rows passed, the floats the best
    int ef = std::max(v[0]->nprobe > 0 ? v[0]->nprobe : gEf, p.k);
    double keep = (double) (gN - p.r0) / (double) gN;
    int efWalk = (int) std::min<double>(ef / keep + 1, 4.0 * ef);
    std::vector<i8*> oid(p.nq); std::vector<float*> od(p.nq);
    int j = 0;
    for (Request* r : v) {
      r->ids.assign((size_t) r->nq * p.k, -1);
      r->dist.assign((size_t) r->nq * p.k, 0);
      for (int i = 0; i < r->nq; i++, j++) { oid[j] = r->ids.data() + (size_t) i * p.k; od[j] = r->dist.data() + (size_t) i * p.k; }
    }
    static std::vector<Visited> vis;
    if ((int) vis.size() != gThreads) vis.assign(gThreads, Visited());
    vRunJob(p.nq, [&](i8 j, int t) {
      const float* x = q.data() + (size_t) j * gDim;
      const int8_t* q8 = gSq8 ? p.q8.data() + (size_t) j * gDimC : nullptr;
      float qn2 = p.qn2[j], bias = gSq8 ? p.q8bias[j] : 0, scale = gSq8 ? p.q8scale[j] : 0;
      auto score = [&](uint32_t r) -> float {
        if (! gSq8) return fScore(x, qn2, r);
        float f = (float) iDotU8S8(gCode + (size_t) r * gDimC, q8, gDimC);
        return gMetric == 2 ? 2 * (bias + scale * f) - gNorm2[r] : f;
      };
      uint32_t ep = gEntry.load(std::memory_order_relaxed);
      float fe = score(ep);
      for (int lc = gMaxLevel.load(std::memory_order_relaxed); lc > 0; lc--)
        for (bool moved = true; moved; ) {
          moved = false;
          const uint32_t* l = pLinks(ep, lc);
          for (uint32_t i = 0; i < l[0]; i++) { float f = score(l[1 + i]); if (f > fe) { fe = f; ep = l[1 + i]; moved = true; } }
        }
      std::vector<Cand> entries{{fe, ep}}, found;
      vis[t].vNext();
      vSearchLevel(score, entries, efWalk, 0, vis[t], false, p.r0, found);
      if (found.size() > (size_t) ef) found.resize(ef);
      if (gSq8 && gRerank <= 0) { if (gMetric != 2) for (Cand& c : found) c.first = bias + scale * c.first; }
      else if (gSq8) {
        for (Cand& c : found) c.first = fScore(x, qn2, c.second);
        std::sort(found.begin(), found.end(), [](const Cand& a, const Cand& b) { return a.first > b.first || (a.first == b.first && a.second < b.second); });
      }
      for (size_t i = 0; i < found.size() && i < (size_t) p.k; i++) {
        oid[j][i] = found[i].second;
        od[j][i] = gMetric == 0 ? 1.0f - found[i].first : -found[i].first;
      }
    });
    i8 t2 = iNowUs();
    gStBatch++; gStQuery += p.nq; gStPrep += t1 - t0; gStScan += t2 - t1;
    return;
  }
  if (gNlist) {
    // the groups of every query: its nearest centres. A filter that keeps a part f of the rows reads
    // 1 / f times the groups (all of them when few rows are kept: that is the exact answer).
    double keep = (double) std::max<i8>(1, gN - p.r0) / (double) gN;
    int np = v[0]->nprobe > 0 ? v[0]->nprobe : gNprobe;
    np = (int) std::min<double>(gNlist, ceil(np / keep));
    std::vector<std::vector<int>> pick(p.nq), ofList(gNlist);
    if (np < gNlist)
      vRunJob(p.nq, [&](i8 j, int) {
        std::vector<std::pair<float, int>> sc(gNlist);
        const float* x = q.data() + (size_t) j * gDim;
        for (int L = 0; L < gNlist; L++) sc[L] = {fDot(gCent.data() + (size_t) L * gDim, x, gDim) - gCentHalf[L], L};
        std::partial_sort(sc.begin(), sc.begin() + np, sc.end(), [](const std::pair<float, int>& a, const std::pair<float, int>& b) { return a.first > b.first; });
        pick[j].resize(np);
        for (int i = 0; i < np; i++) pick[j][i] = sc[i].second;
      });
    for (int j = 0; j < p.nq; j++) {
      if (np >= gNlist) { for (int L = 0; L < gNlist; L++) ofList[L].push_back(j); continue; }
      for (int L : pick[j]) ofList[L].push_back(j);
    }
    for (int L = 0; L < gNlist; L++)
      if (! ofList[L].empty() && gListStart[L + 1] > gListStart[L]) { p.lists.push_back(L); p.listQ.push_back(std::move(ofList[L])); }
  }
  Pass* pp = &p;
  i8 t2 = iNowUs();
  i8 items = gNlist ? (i8) p.lists.size() : (gN - (p.r0 - p.r0 % TILE) + TILE - 1) / TILE;
  vRunJob(items, [pp](i8 x, int t) { vScanItem(pp, x, t); });
  i8 t3 = iNowUs();
  // merge: the best of all threads by the scan's score, then (bytes) compared exactly
  std::vector<i8*> oid(p.nq); std::vector<float*> od(p.nq);
  int j = 0;
  for (Request* r : v) {
    r->ids.assign((size_t) r->nq * p.k, -1);
    r->dist.assign((size_t) r->nq * p.k, 0);
    for (int i = 0; i < r->nq; i++, j++) { oid[j] = r->ids.data() + (size_t) i * p.k; od[j] = r->dist.data() + (size_t) i * p.k; }
  }
  vRunJob(p.nq, [&](i8 j, int) {
    std::vector<std::pair<float, i8>> c;
    for (int t = 0; t < gThreads; t++) {
      Top& T = p.top[t][j];
      for (int x = 0; x < T.n; x++) c.push_back({T.s[x], T.id[x]});
    }
    auto better = [](const std::pair<float, i8>& a, const std::pair<float, i8>& b) { return a.first > b.first || (a.first == b.first && (gNlist ? gRowId[a.second] < gRowId[b.second] : a.second < b.second)); };
    if (gBq) {                          // the best by bits, scored by the bytes
      if (c.size() > (size_t) p.kBits) { std::nth_element(c.begin(), c.begin() + p.kBits, c.end(), better); c.resize(p.kBits); }
      const int8_t* q8 = p.q8.data() + (size_t) j * gDimC;
      for (auto& e : c) {
        float f = (float) iDotU8S8(gCode + (size_t) e.second * gDimC, q8, gDimC);
        e.first = gMetric == 2 ? 2 * (p.q8bias[j] + p.q8scale[j] * f) - gNorm2[e.second] : f;
      }
    }
    if (gSq8 && gRerank <= 0) { if (gMetric != 2) for (auto& e : c) e.first = p.q8bias[j] + p.q8scale[j] * e.first; }
    else if (gSq8) {
      if (c.size() > (size_t) p.kScan) { std::nth_element(c.begin(), c.begin() + p.kScan, c.end(), better); c.resize(p.kScan); }
      for (auto& e : c) e.first = fScore(q.data() + (size_t) j * gDim, p.qn2[j], e.second);
    }
    size_t kk = std::min<size_t>(p.k, c.size());
    std::partial_sort(c.begin(), c.begin() + kk, c.end(), better);
    for (size_t x = 0; x < kk; x++) {
      oid[j][x] = gNlist ? (i8) gRowId[c[x].second] : c[x].second;
      od[j][x] = gMetric == 0 ? 1.0f - c[x].first : -c[x].first;
    }
  });
  i8 t4 = iNowUs();
  gStBatch++; gStQuery += p.nq; gStPrep += t1 - t0; gStSelect += t2 - t1; gStScan += t3 - t2; gStMerge += t4 - t3;
}

// the queue of requests, and the thread that makes batches of what waits
static std::mutex gQMu;
static std::mutex gBuildMu;             // a build or a drop, against the passes
static std::condition_variable gQCv;
static std::deque<Request*> gQueue;

static void vDispatcher(void)
{
  for (;;) {
    std::vector<Request*> v;
    {
      std::unique_lock<std::mutex> l(gQMu);
      gQCv.wait(l, [] { return ! gQueue.empty(); });
      Request* first = gQueue.front();
      int nq = 0;
      for (auto it = gQueue.begin(); it != gQueue.end() && nq < gMaxBatch; ) {
        if ((*it)->k == first->k && (*it)->idGe == first->idGe && (*it)->nprobe == first->nprobe) { v.push_back(*it); nq += (*it)->nq; it = gQueue.erase(it); }
        else ++it;
      }
    }
    { std::lock_guard<std::mutex> l(gBuildMu); vRunBatch(v); }
    for (Request* r : v) { r->done.store(1, std::memory_order_release); r->done.notify_one(); }
  }
}

static bool bReadAll(int fd, void* p, size_t n)
{
  char* c = (char*) p;
  while (n) { ssize_t r = recv(fd, c, n, 0); if (r <= 0) return false; c += r; n -= (size_t) r; }
  return true;
}
static bool bWriteAll(int fd, const void* p, size_t n)
{
  const char* c = (const char*) p;
  while (n) { ssize_t r = send(fd, c, n, MSG_NOSIGNAL); if (r <= 0) return false; c += r; n -= (size_t) r; }
  return true;
}

static size_t gBaseBytes = 0, gCodeBytes = 0;
static i8 gCapacity = 0;                // rows that can be inserted (no --data)
static std::atomic<i8> gInserted{0};    // highest id + 1
static bool gBuilt = false;

// what a search needs from the rows [0, gN) of gBase
static bool bBuild(void)
{
  // (the rows are prepared by all threads: unit length for cos, |x|^2 for l2, the bytes)
  auto vAll = [](const std::function<void(i8, i8, int)>& f) {
    std::vector<std::thread> th;
    for (int t = 0; t < gThreads; t++) th.emplace_back([&, t] { f(gN * t / gThreads, gN * (t + 1) / gThreads, t); });
    for (auto& x : th) x.join();
  };
  if (gMetric == 0)
    vAll([](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) { float* x = gBase + (size_t) r * gDim; float n2 = fDot(x, x, gDim); if (n2 > 0) { float s = 1.0f / sqrtf(n2); for (int d = 0; d < gDim; d++) x[d] *= s; } } });
  if (gMetric == 2) {
    free(gNorm2); gNorm2 = (float*) malloc((size_t) gN * 4);
    vAll([](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; gNorm2[r] = fDot(x, x, gDim); } });
  }
  if (gNlist > 0) {
    auto t0 = std::chrono::steady_clock::now();
    if (gNlist > gN) gNlist = (int) gN;
    // centres from a sample (k-means), then every row to its nearest centre
    i8 ns = std::min<i8>(gN, std::max<i8>((i8) gNlist * 64, 100000));
    std::vector<i8> samp(ns);
    for (i8 i = 0; i < ns; i++) samp[i] = (i8) ((__int128) i * gN / ns);
    gCent.assign((size_t) gNlist * gDim, 0); gCentHalf.assign(gNlist, 0);
    for (int L = 0; L < gNlist; L++) memcpy(gCent.data() + (size_t) L * gDim, gBase + (size_t) samp[(i8) L * ns / gNlist] * gDim, (size_t) gDim * 4);
    auto vHalf = [] { for (int L = 0; L < gNlist; L++) { const float* c = gCent.data() + (size_t) L * gDim; gCentHalf[L] = gMetric == 0 ? 0 : 0.5f * fDot(c, c, gDim); } };
    auto iNearest = [](const float* x) { int best = 0; float fb = -3e38f; for (int L = 0; L < gNlist; L++) { float f = fDot(gCent.data() + (size_t) L * gDim, x, gDim) - gCentHalf[L]; if (f > fb) { fb = f; best = L; } } return best; };
    auto vPar = [](i8 n, const std::function<void(i8, i8, int)>& f) {
      std::vector<std::thread> th;
      for (int t = 0; t < gThreads; t++) th.emplace_back([&, t] { f(n * t / gThreads, n * (t + 1) / gThreads, t); });
      for (auto& x : th) x.join();
    };
    vHalf();
    std::vector<int> as(ns);
    for (int it = 0; it < gKmIter; it++) {
      vPar(ns, [&](i8 a, i8 b, int) { for (i8 i = a; i < b; i++) as[i] = iNearest(gBase + (size_t) samp[i] * gDim); });
      std::vector<double> sum((size_t) gNlist * gDim, 0); std::vector<i8> cnt(gNlist, 0);
      for (i8 i = 0; i < ns; i++) { const float* x = gBase + (size_t) samp[i] * gDim; double* o = sum.data() + (size_t) as[i] * gDim; for (int d = 0; d < gDim; d++) o[d] += x[d]; cnt[as[i]]++; }
      for (int L = 0; L < gNlist; L++) {
        float* c = gCent.data() + (size_t) L * gDim;
        if (cnt[L] == 0) {                // (an empty centre moves next to a row of the largest group)
          int big = (int) (std::max_element(cnt.begin(), cnt.end()) - cnt.begin());
          for (i8 i = (i8) L * 7919 % ns, n = 0; n < ns; i = (i + 1) % ns, n++) if (as[i] == big) { memcpy(c, gBase + (size_t) samp[i] * gDim, (size_t) gDim * 4); break; }
          continue;
        }
        for (int d = 0; d < gDim; d++) c[d] = (float) (sum[(size_t) L * gDim + d] / (double) cnt[L]);
        if (gMetric == 0) { float n2 = fDot(c, c, gDim); if (n2 > 0) { float s = 1.0f / sqrtf(n2); for (int d = 0; d < gDim; d++) c[d] *= s; } }
      }
      vHalf();
    }
    std::vector<int> list(gN);
    vPar(gN, [&](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) list[r] = iNearest(gBase + (size_t) r * gDim); });
    gListStart.assign(gNlist + 1, 0);
    for (i8 r = 0; r < gN; r++) gListStart[list[r] + 1]++;
    for (int L = 0; L < gNlist; L++) gListStart[L + 1] += gListStart[L];
    std::vector<i8> at(gListStart.begin(), gListStart.end() - 1);
    gRowId.resize(gN);
    for (i8 r = 0; r < gN; r++) gRowId[at[list[r]]++] = (int32_t) r;
    size_t bytes = (size_t) gN * gDim * 4;
    float* nb = (float*) mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (nb == MAP_FAILED) { perror("mmap"); return false; }
    madvise(nb, bytes, MADV_HUGEPAGE);
    vPar(gN, [&](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) memcpy(nb + (size_t) r * gDim, gBase + (size_t) gRowId[r] * gDim, (size_t) gDim * 4); });
    munmap(gBase, gBaseBytes); gBase = nb; gBaseBytes = bytes;
    if (gNorm2) vPar(gN, [](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; gNorm2[r] = fDot(x, x, gDim); } });
    i8 big = 0; for (int L = 0; L < gNlist; L++) big = std::max(big, gListStart[L + 1] - gListStart[L]);
    printf("sevecd: %d groups (largest %lld rows) in %.1f s, %d read by default\n", gNlist, (long long) big, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), gNprobe);
  }
  if (gSq8) {
    gDimC = (gDim + 31) / 32 * 32;
    std::vector<std::vector<float>> lo(gThreads, std::vector<float>(gDim, 3e38f)), hi(gThreads, std::vector<float>(gDim, -3e38f));
    vAll([&](i8 a, i8 b, int t) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; for (int d = 0; d < gDim; d++) { lo[t][d] = std::min(lo[t][d], x[d]); hi[t][d] = std::max(hi[t][d], x[d]); } } });
    gLo.assign(gDim, 3e38f); gStep.assign(gDim, 0);
    for (int d = 0; d < gDim; d++) { float h = -3e38f; for (int t = 0; t < gThreads; t++) { gLo[d] = std::min(gLo[d], lo[t][d]); h = std::max(h, hi[t][d]); } gStep[d] = std::max((h - gLo[d]) / 255.0f, 1e-20f); }
    size_t cb = (size_t) gN * gDimC;
    if (gCode) munmap(gCode, gCodeBytes);
    gCodeBytes = cb;
    gCode = (uint8_t*) mmap(nullptr, cb, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    madvise(gCode, cb, MADV_HUGEPAGE);
    vAll([](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; uint8_t* c = gCode + (size_t) r * gDimC; for (int d = 0; d < gDim; d++) { long v = lrintf((x[d] - gLo[d]) / gStep[d]); c[d] = (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v); } } });
  }
  if (gBq) {
    gW = (gDim + 63) / 64;
    std::vector<std::vector<double>> sum(gThreads, std::vector<double>(gDim, 0));
    vAll([&](i8 a, i8 b, int t) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; for (int d = 0; d < gDim; d++) sum[t][d] += x[d]; } });
    gMean.assign(gDim, 0);
    for (int d = 0; d < gDim; d++) { double m = 0; for (int t = 0; t < gThreads; t++) m += sum[t][d]; gMean[d] = (float) (m / (double) gN); }
    if (gBits) munmap(gBits, gBitsBytes);
    gBitsBytes = (size_t) gN * gW * 8;
    gBits = (uint64_t*) mmap(nullptr, gBitsBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    madvise(gBits, gBitsBytes, MADV_HUGEPAGE);
    vAll([](i8 a, i8 b, int) { for (i8 r = a; r < b; r++) { const float* x = gBase + (size_t) r * gDim; uint64_t* o = gBits + (size_t) r * gW; for (int d = 0; d < gDim; d++) if (x[d] > gMean[d]) o[d / 64] |= 1ull << (d % 64); } });
  }
  if (gHnswM > 0 && gNlist == 0 && ! bHnswBuild()) return false;
  gBuilt = true;
  return true;
}

static bool bBuildLowMem(void)
{
  auto t0 = std::chrono::steady_clock::now();
  if (gMetric != 0) { fprintf(stderr, "sevecd: --lowmem is for cos\n"); return false; }
  gSq8 = true; gNlist = 0; gBq = false;
  gDimC = (gDim + 31) / 32 * 32;
  auto vAll = [](const std::function<void(i8, i8, int)>& f) {
    std::vector<std::thread> th;
    for (int t = 0; t < gThreads; t++) th.emplace_back([&, t] { f(gN * t / gThreads, gN * (t + 1) / gThreads, t); });
    for (auto& x : th) x.join();
  };
  gInv = (float*) malloc((size_t) gN * 4); gRowT = (float*) malloc((size_t) gN * 4); gRowS = (int32_t*) malloc((size_t) gN * 4);
  std::vector<std::vector<float>> lo(gThreads, std::vector<float>(gDim, 3e38f)), hi(gThreads, std::vector<float>(gDim, -3e38f));
  vAll([&](i8 a, i8 b, int t) {
    for (i8 r = a; r < b; r++) {
      const float* x = gBase + (size_t) r * gDim;
      float n2 = fDot(x, x, gDim), s = n2 > 0 ? 1.0f / sqrtf(n2) : 0;
      gInv[r] = s;
      for (int d = 0; d < gDim; d++) { float v = x[d] * s; lo[t][d] = std::min(lo[t][d], v); hi[t][d] = std::max(hi[t][d], v); }
    }
  });
  gLo.assign(gDim, 3e38f); gStep.assign(gDim, 0);
  float range = 1e-20f;
  for (int d = 0; d < gDim; d++) { float h = -3e38f; for (int t = 0; t < gThreads; t++) { gLo[d] = std::min(gLo[d], lo[t][d]); h = std::max(h, hi[t][d]); } range = std::max(range, h - gLo[d]); }
  gStepU = range / 255.0f; gC0 = 0;
  for (int d = 0; d < gDim; d++) { gStep[d] = gStepU; gC0 += gLo[d] * gLo[d]; }
  gCodeBytes = (size_t) gN * gDimC;
  gCode = (uint8_t*) mmap(nullptr, gCodeBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (gCode == MAP_FAILED) { perror("mmap"); return false; }
  madvise(gCode, gCodeBytes, MADV_HUGEPAGE);
  vAll([](i8 a, i8 b, int) {
    for (i8 r = a; r < b; r++) {
      const float* x = gBase + (size_t) r * gDim; uint8_t* c = gCode + (size_t) r * gDimC;
      float s = gInv[r], T = 0; int S = 0;
      for (int d = 0; d < gDim; d++) { long v = lrintf((x[d] * s - gLo[d]) / gStepU); v = v < 0 ? 0 : v > 255 ? 255 : v; c[d] = (uint8_t) v; T += gLo[d] * (float) v; S += (int) v; }
      gRowT[r] = T; gRowS[r] = S;
    }
  });
  madvise(gBase, gBaseBytes, MADV_RANDOM);
  printf("sevecd: bytes of %lld rows from the file in %.1f s\n", (long long) gN, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
  fflush(stdout);
  if (gHnswM > 0 && ! bHnswBuild()) return false;
  gBuilt = true;
  return true;
}

static bool bMapBase(i8 rows)
{
  gBaseBytes = (size_t) rows * gDim * 4;
  gBase = (float*) mmap(nullptr, gBaseBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (gBase == MAP_FAILED) { perror("mmap"); return false; }
  madvise(gBase, gBaseBytes, MADV_HUGEPAGE);
  return true;
}

// the rows are forgotten (the insert starts again)
static bool bDrop(void)
{
  if (gBase) munmap(gBase, gBaseBytes);
  if (gCode) { munmap(gCode, gCodeBytes); gCode = nullptr; }
  if (gBits) { munmap(gBits, gBitsBytes); gBits = nullptr; }
  gListStart.clear(); gRowId.clear(); gCent.clear();
  if (gL0) { munmap(gL0, gL0Bytes); gL0 = nullptr; }
  gUp.clear(); gMaxLevel = -1;
  gN = 0; gInserted = 0; gBuilt = false; gNlist = 0;
  return bMapBase(gCapacity);
}

static void vConnection(int fd)
{
  int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  for (;;) {
    uint32_t h[5];
    i8 idGe;
    if (! bReadAll(fd, h, sizeof(h)) || ! bReadAll(fd, &idGe, 8) || h[0] != 0x51564553u) break;
    int nprobe = (int) (h[1] >> 16);     // (0: the server's --nprobe)
    h[1] &= 0xffff;
    if (h[1] == 2) {
      i8 info[4] = {gN, gDim, gMetric, gSq8 ? 1 : 0};
      if (! bWriteAll(fd, info, sizeof(info))) break;
      continue;
    }
    if (h[1] == 3) {                    // insert: nq rows, their ids, their vectors (before the build)
      i8 nr = h[3];
      std::vector<i8> ids((size_t) nr);
      std::vector<float> x((size_t) nr * gDim);
      if ((int) h[4] != gDim || ! bReadAll(fd, ids.data(), ids.size() * 8) || ! bReadAll(fd, x.data(), x.size() * 4)) break;
      uint32_t ok = 0;
      if (! gBuilt && gCapacity > 0) {
        i8 top = 0;
        for (i8 i = 0; i < nr; i++)
          if (ids[i] >= 0 && ids[i] < gCapacity) { memcpy(gBase + (size_t) ids[i] * gDim, x.data() + (size_t) i * gDim, (size_t) gDim * 4); top = std::max(top, ids[i] + 1); ok++; }
        for (i8 cur = gInserted.load(); cur < top && ! gInserted.compare_exchange_weak(cur, top); ) { }
      }
      if (! bWriteAll(fd, &ok, 4)) break;
      continue;
    }
    if (h[1] == 4 || h[1] == 5) {       // build (k: groups, nq: one byte a dimension, dim: rerank factor), drop
      uint32_t ok;
      {
        std::lock_guard<std::mutex> l(gBuildMu);
        if (h[1] == 5) ok = gCapacity > 0 && bDrop();
        else if (gBuilt) ok = 1;
        else { gN = gInserted.load(); gNlist = (int) h[2]; if (idGe > 0) { gHnswM = (int) (idGe & 0xffff); if (idGe >> 16) gEfC = (int) (idGe >> 16); } else gHnswM = 0; gSq8 = (h[3] & 3) != 0; gBq = (h[3] & 2) != 0; if (h[4] & 0xffff) gRerank = (int) (h[4] & 0xffff); if (h[4] >> 16) gBqOver = (int) (h[4] >> 16); ok = gN > 0 && bBuild(); }
      }
      if (! bWriteAll(fd, &ok, 4)) break;
      continue;
    }
    if (h[1] != 1 || (int) h[4] != gDim || ! gBuilt || h[2] == 0 || h[2] > 10000 || h[3] == 0 || h[3] > 65536) break;
    Request r;
    r.k = (int) h[2]; r.nq = (int) h[3]; r.idGe = idGe; r.nprobe = nprobe;
    r.q.resize((size_t) r.nq * gDim);
    if (! bReadAll(fd, r.q.data(), r.q.size() * 4)) break;
    {
      std::lock_guard<std::mutex> l(gQMu);
      gQueue.push_back(&r);
    }
    gQCv.notify_one();
    // (the reply is looked for before the thread sleeps: a wake-up through the kernel costs more
    // than a short pass does)
    for (int spin = 0; spin < 300 && ! r.done.load(std::memory_order_acquire); spin++) _mm_pause();
    while (! r.done.load(std::memory_order_acquire)) r.done.wait(0);
    uint32_t o[2] = {(uint32_t) r.nq, (uint32_t) r.k};
    if (! bWriteAll(fd, o, 8) || ! bWriteAll(fd, r.ids.data(), r.ids.size() * 8) || ! bWriteAll(fd, r.dist.data(), r.dist.size() * 4)) break;
  }
  close(fd);
}

int main(int argc, char** argv)
{
  std::string data, metric = "cos";
  for (int i = 1; i + 1 < argc; i += 2) {
    std::string a = argv[i], b = argv[i + 1];
    if (a == "--data") data = b; else if (a == "--dim") gDim = atoi(b.c_str()); else if (a == "--n") gN = atoll(b.c_str());
    else if (a == "--metric") metric = b; else if (a == "--port") gPort = atoi(b.c_str()); else if (a == "--threads") gThreads = atoi(b.c_str());
    else if (a == "--lowmem") gLowMem = atoi(b.c_str()) != 0; else if (a == "--graph-file") gGraphFile = b; else if (a == "--hnsw") gHnswM = atoi(b.c_str()); else if (a == "--efc") gEfC = atoi(b.c_str()); else if (a == "--ef") gEf = atoi(b.c_str());
    else if (a == "--bq") gBq = atoi(b.c_str()) != 0; else if (a == "--bq-over") gBqOver = atoi(b.c_str());
    else if (a == "--capacity") gCapacity = atoll(b.c_str()); else if (a == "--ivf") gNlist = atoi(b.c_str()); else if (a == "--nprobe") gNprobe = atoi(b.c_str()); else if (a == "--kmeans-iter") gKmIter = atoi(b.c_str());
    else if (a == "--sq8") gSq8 = atoi(b.c_str()) != 0; else if (a == "--rerank") gRerank = atoi(b.c_str()); else if (a == "--max-batch") gMaxBatch = atoi(b.c_str());
    else { fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; }
  }
  if (gBq) gSq8 = true;
  gMetric = metric == "cos" ? 0 : metric == "ip" ? 1 : 2;
  if (gThreads <= 0) gThreads = (int) std::thread::hardware_concurrency();
  if (data.empty()) {
    if (gDim <= 0 || gCapacity <= 0) { fprintf(stderr, "sevecd: --data <file of float32> --dim <d>, or --dim <d> --capacity <rows> and the rows are inserted\n"); return 2; }
    if (! bMapBase(gCapacity)) return 1;
  }
  else {
    struct stat st;
    int fd = open(data.c_str(), O_RDONLY);
    if (fd < 0 || fstat(fd, &st) != 0 || gDim <= 0) { fprintf(stderr, "sevecd: --data <file of float32> --dim <d>\n"); return 2; }
    i8 nFile = st.st_size / ((i8) gDim * 4);
    if (gN <= 0 || gN > nFile) gN = nFile;
    if (gLowMem) {
      gBaseBytes = (size_t) gN * gDim * 4;
      gBase = (float*) mmap(nullptr, gBaseBytes, PROT_READ, MAP_SHARED, fd, 0);
      if (gBase == MAP_FAILED) { perror("mmap"); return 1; }
      madvise(gBase, gBaseBytes, MADV_SEQUENTIAL);
      if (! bBuildLowMem()) return 1;
    }
    else {
    if (! bMapBase(gN)) return 1;
    size_t bytes = gBaseBytes;
    for (size_t o = 0; o < bytes; ) { ssize_t r = pread(fd, (char*) gBase + o, std::min<size_t>(bytes - o, 1 << 30), (off_t) o); if (r <= 0) { perror("read"); return 1; } o += (size_t) r; }
    close(fd);
    if (! bBuild()) return 1;
    }
  }
  for (int t = 0; t < gThreads - 1; t++) std::thread(vWorker, t).detach();
  std::thread(vDispatcher).detach();
  if (getenv("SEVEC_STATS"))
    std::thread([] {
      i8 b0 = 0, q0 = 0, a0 = 0, s0 = 0, c0 = 0, m0 = 0;
      for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        i8 b = gStBatch, q = gStQuery, a = gStPrep, s = gStSelect, c = gStScan, m = gStMerge;
        if (b > b0)
          fprintf(stderr, "stats: %lld batches, %.1f queries a batch; ms a batch: prepare %.3f, groups %.3f, scan %.3f, merge %.3f\n", (long long) (b - b0), (double) (q - q0) / (double) (b - b0),
                  (double) (a - a0) / 1000.0 / (double) (b - b0), (double) (s - s0) / 1000.0 / (double) (b - b0), (double) (c - c0) / 1000.0 / (double) (b - b0), (double) (m - m0) / 1000.0 / (double) (b - b0));
        b0 = b; q0 = q; a0 = a; s0 = s; c0 = c; m0 = m;
      }
    }).detach();
  int ls = socket(AF_INET, SOCK_STREAM, 0), one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in sa{}; sa.sin_family = AF_INET; sa.sin_port = htons((uint16_t) gPort); sa.sin_addr.s_addr = htonl(INADDR_ANY);
  if (bind(ls, (sockaddr*) &sa, sizeof(sa)) != 0 || listen(ls, 1024) != 0) { perror("listen"); return 1; }
  printf("sevecd: %lld vectors of %d dimensions, %s, %d threads%s, port %d\n", (long long) gN, gDim, metric.c_str(), gThreads, gSq8 ? ", one byte a dimension and exact rerank" : "", gPort);
  fflush(stdout);
  for (;;) { int c = accept(ls, nullptr, nullptr); if (c >= 0) std::thread(vConnection, c).detach(); }
}
