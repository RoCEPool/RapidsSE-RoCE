// Random row buffers through WirePack: every value, string and link in use comes
// back as it was, the bytes written stay inside nBound, and damaged input is
// refused or read without touching memory outside (build with -fsanitize=address).
//   g++ -O1 -g -fsanitize=address -Isrc/base -o /tmp/t tests/wire_pack/wire_pack_test.cpp src/base/WirePack.cpp && /tmp/t
#include "WirePack.hpp"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

typedef unsigned char U;
static std::mt19937_64 g(12345);
static uint64_t uRnd(uint64_t n) { return n ? g() % n : 0; }

int main()
{
  const int C_L = 7;
  size_t nIn = 0, nOut = 0, nKept = 0;
  for (int t = 0; t < 4000; t++) {
    WIREPACK::Shape s;
    const size_t nCols = 1 + uRnd(uRnd(20) ? 12 : 200);
    s.nStride = (32 + nCols * 8 + 15) / 16 * 16;
    const size_t nRows = uRnd(4) ? uRnd(300) : uRnd(9000);
    const size_t nFoot = 16 * uRnd(5);
    s.nBlocks = nRows + 2;
    s.nBack = s.nBlocks * s.nStride + nFoot;
    s.nFront = uRnd(5) ? uRnd(3000) : uRnd(200000);
    if (s.nFront + s.nBack + 1024 > 1 << 20)
      continue;
    s.iBack = (1 << 20) - s.nBack;
    // (exact sizes: a byte too far is seen)
    std::unique_ptr<U[]> pF(new U[s.nFront]), pB(new U[s.nBack]);
    const int iText = (int) uRnd(3);
    static const char* const asz[] = {"ALGERIA", "UNITED STATES", "KENYA", "x", ""};
    for (size_t i = 0; i < s.nFront; ) {
      if (iText == 0) pF[i++] = (U) g();
      else if (iText == 1) pF[i++] = 0;
      else for (const char* c = asz[uRnd(5)]; i < s.nFront; c++) { pF[i++] = (U) *c; if (! *c) break; }
    }
    for (size_t i = 0; i < s.nBack; i++) pB[i] = (U) g();          // what is never set
    std::vector<int> aiKind(nCols);
    for (int& k : aiKind) k = (int) uRnd(7);
    auto pAt = [&](size_t r) { return pB.get() + r * s.nStride; };
    auto vPut = [](U* p, uint64_t u) { memcpy(p, &u, 8); };
    for (size_t r = 0; r < nRows; r++) {
      vPut(pAt(r) + 16, nRows - 1 - r);
      vPut(pAt(r) + 24, 0x0000054B696A4DULL);
      for (size_t c = 0; c < nCols; c++) {
        uint64_t u = 0;
        switch (aiKind[c]) {
          case 0: u = g(); break;
          case 1: u = 42; break;
          case 2: u = uRnd(1000); break;
          case 3: u = (uint64_t) -(int64_t) (r * 88); break;
          case 4: u = uRnd(3) ? uRnd(1u << 30) : 0x8000000000000000ULL; break;   // NULLs
          case 5: if (c) memcpy(&u, pAt(r) + 32 + (c - 1) * 8, 8); break;
          default: u = (uint64_t) -(int64_t) uRnd(70000);
        }
        vPut(pAt(r) + 32 + c * 8, u);
      }
    }
    // links: rows appended downwards; now and then one is taken out again
    const bool bTakenOut = nRows > 3 && ! uRnd(6);
    std::vector<int> aiHeight(nRows + 1);
    std::vector<uint16_t> auNext(C_L, 0);
    auto uOf = [&](size_t r) { return (uint16_t) ((s.iBack + r * s.nStride) / 16); };
    const size_t iOut = bTakenOut ? uRnd(nRows) : nRows + 9;
    for (size_t r = 0; r <= nRows; r++) {
      int h = r == nRows ? C_L - 1 : 0;
      while (h < C_L - 1 && ! uRnd(4)) h++;
      aiHeight[r] = r == iOut ? -1 : h;
      for (int l = 0; l <= aiHeight[r]; l++) { memcpy(pAt(r) + 2 * l, &auNext[l], 2); auNext[l] = uOf(r); }
    }
    if (! WIREPACK::bUsable(s))
      continue;
    const size_t nBound = WIREPACK::nBound(s);
    std::unique_ptr<U[]> pO(new U[nBound]), pF2(new U[s.nFront]), pB2(new U[s.nBack]);
    size_t n = WIREPACK::nPack(s, pF.get(), pB.get(), pO.get());
    bool bOk = n <= nBound && WIREPACK::bUnpack(s, pO.get(), n, pF2.get(), pB2.get()) &&
               0 == memcmp(pF.get(), pF2.get(), s.nFront);
    for (size_t r = 0; bOk && r < nRows; r++) {
      const U* a = pAt(r); const U* b = pB2.get() + r * s.nStride;
      bOk = 0 == memcmp(a + 16, b + 16, 14) && 0 == memcmp(a + 32, b + 32, nCols * 8);
      for (int l = 0; bOk && l <= aiHeight[r]; l++) bOk = 0 == memcmp(a + 2 * l, b + 2 * l, 2);
    }
    bOk = bOk && 0 == memcmp(pAt(nRows), pB2.get() + nRows * s.nStride, s.nBack - nRows * s.nStride);
    if (! bOk) { printf("FAILED: buffer %d: %zu rows of %zu bytes, %zu of strings\n", t, nRows, s.nStride, s.nFront); return 1; }
    nIn += s.nFront + s.nBack; nOut += n; nKept++;
    if (t % 4 == 0)
      for (int z = 0; z < 20; z++) {
        const size_t nCut = z % 3 ? n : uRnd(n);
        std::unique_ptr<U[]> pD(new U[nCut]);
        memcpy(pD.get(), pO.get(), nCut);
        for (int q = 0; nCut && q < 3; q++) pD[uRnd(nCut)] ^= (U) (1 << uRnd(8));
        WIREPACK::bUnpack(s, pD.get(), nCut, pF2.get(), pB2.get());
      }
  }
  printf("wire pack: %zu buffers the same, %.1f MB in %.1f MB\n", nKept, nIn / 1e6, nOut / 1e6);
  return nKept > 2000 ? 0 : 1;
}
