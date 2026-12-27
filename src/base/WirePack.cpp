/*============================================================================*/
/* WirePack.cpp -- a row buffer (Pds) packed for the way to another node      */
/*============================================================================*/

#include <stdint.h>
#include <string.h>

#include "WirePack.hpp"

namespace
{
  typedef unsigned char U1;

  const size_t C_GROUP = 64;                 // rows whose words of one column have one width
  const size_t C_SLACK = 16;                 // bytes that may be written or read past a piece

  inline uint64_t uGet(const U1* p) { uint64_t u; memcpy(&u, p, 8); return u; }
  inline void vPut(U1* p, uint64_t u) { memcpy(p, &u, 8); }
  inline uint64_t uZig(uint64_t u) { return (u << 1) ^ (uint64_t) ((int64_t) u >> 63); }
  inline uint64_t uZag(uint64_t u) { return (u >> 1) ^ (0 - (u & 1)); }
  inline int nBytesOf(uint64_t u) { return u ? (71 - __builtin_clzll(u)) >> 3 : 0; }
  inline uint64_t uMask(int nBytes) { return nBytes >= 8 ? ~0ULL : (1ULL << (8 * nBytes)) - 1; }

  // ---- the links ----------------------------------------------------------------
  // A block starts with the offsets of the next block on each of 7 levels. Rows
  // are appended at falling addresses, so the next block on a level is the last
  // one that a walk up the addresses met on it: the height of each block (levels
  // less one, 0 to 6) says it all. Heights go as 4 bits each. A buffer whose
  // links are not so (rows were taken out again) keeps the words.
  const size_t C_LEVELS = 7;

  inline uint16_t uLink(const U1* pBlock, size_t iLevel) { uint16_t u; memcpy(&u, pBlock + 2 * iLevel, 2); return u; }

  // the heights of the nRows blocks in front of the two roots, or false
  bool bHeights(const WIREPACK::Shape& s, const U1* pBack, size_t nRows, U1* auHeight)
  {
    memset(auHeight, 0, nRows);
    const size_t nStep = s.nStride / 16, iFirst = s.iBack / 16;
    const U1* pRoot = pBack + nRows * s.nStride;            // the root of the rows
    for (size_t l = 1; l < C_LEVELS; l++) {
      size_t iBefore = nRows;                               // the chain goes to lower blocks only
      for (uint16_t u = uLink(pRoot, l); u; ) {
        if (u < iFirst || (u - iFirst) % nStep)
          return false;
        size_t r = (u - iFirst) / nStep;
        if (r >= iBefore || auHeight[r] != l - 1)
          return false;
        auHeight[r] = (U1) l;
        iBefore = r;
        u = uLink(pBack + r * s.nStride, l);
      }
    }
    // on level 0: every block, one after the other
    uint16_t u = 0;
    for (size_t r = 0; r <= nRows; r++) {
      if (uLink(pBack + r * s.nStride, 0) != u)
        return false;
      u = (uint16_t) (iFirst + r * nStep);
    }
    return true;
  }

  void vLinks(const WIREPACK::Shape& s, U1* pBack, size_t nRows, const U1* pNibbles)
  {
    uint16_t auNext[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    const size_t nStep = s.nStride / 16;
    size_t iAt = s.iBack / 16;
    U1* p = pBack;
    for (size_t r = 0; r < nRows; r++, p += s.nStride, iAt += nStep) {
      memcpy(p, auNext, 16);
      size_t h = (pNibbles[r >> 1] >> ((r & 1) * 4)) & 7;
      for (size_t l = 0; l <= h; l++)
        auNext[l] = (uint16_t) iAt;
    }
  }

  // ---- the rows: words of 8 bytes in columns of nStride -----------------------
  // For a group of rows and a column one byte, how the words are written: the
  // high 4 bits the kind, the low 4 the bytes of a word.
  const int K_RAW = 0;                       // as they are
  const int K_DIFF = 1;                      // the difference to the row before
  const int K_STEP = 2;                      // one difference for the whole group, once
  const int K_SAME = 3;                      // the words of an earlier column, its number once

  size_t nPackRows(const U1* p, size_t nRows, size_t nStride, size_t iFromWord, U1* pOut)
  {
    U1* o = pOut;
    const size_t nWords = nStride / 8;
    uint64_t auBefore[256] = {0};
    for (size_t r = 0; r < nRows; r += C_GROUP) {
      const size_t n = nRows - r < C_GROUP ? nRows - r : C_GROUP;
      const U1* g = p + r * nStride;
      for (size_t w = iFromWord; w < nWords; w++) {
        const U1* c = g + w * 8;
        // (the row header: 6 bytes, and 2 that are never set)
        const uint64_t uKeep = w == 3 ? 0x0000FFFFFFFFFFFFULL : ~0ULL;
        uint64_t auV[C_GROUP], auD[C_GROUP] = {0}, uRaw = 0, uDif = 0, uOther = 0, uBefore = auBefore[w];
        for (size_t i = 0; i < n; i++) {
          uint64_t u = uGet(c + i * nStride) & uKeep;
          auV[i] = u;
          auD[i] = uZig(u - uBefore);
          uBefore = u;
          uRaw |= u;
          uDif |= auD[i];
          uOther |= auD[i] ^ auD[0];
        }
        auBefore[w] = uBefore;
        if (! uOther) {
          int nB = nBytesOf(auD[0]);
          *o++ = (U1) (K_STEP << 4 | nB);
          vPut(o, auD[0]);
          o += nB;
          continue;
        }
        int nRaw = nBytesOf(uRaw), nDif = nBytesOf(uDif);
        if (nRaw > 1 && nDif > 1 && w > 4) {
          size_t e = 4;
          for (; e < w; e++) {
            size_t i = 0;
            while (i < n && uGet(g + i * nStride + e * 8) == auV[i]) i++;
            if (i == n) break;
          }
          if (e < w) {
            *o++ = (U1) (K_SAME << 4);
            *o++ = (U1) e;
            continue;
          }
        }
        const uint64_t* au = nDif < nRaw ? auD : auV;
        const int nB = nDif < nRaw ? nDif : nRaw;
        *o++ = (U1) ((nDif < nRaw ? K_DIFF : K_RAW) << 4 | nB);
        for (size_t i = 0; i < n; i++, o += nB)
          vPut(o, au[i]);
      }
    }
    return (size_t) (o - pOut);
  }

  const U1* pUnpackRows(const U1* q, const U1* pEnd, U1* p, size_t nRows, size_t nStride, size_t iFromWord)
  {
    const size_t nWords = nStride / 8;
    uint64_t auBefore[256] = {0};
    for (size_t r = 0; r < nRows; r += C_GROUP) {
      const size_t n = nRows - r < C_GROUP ? nRows - r : C_GROUP;
      U1* g = p + r * nStride;
      for (size_t w = iFromWord; w < nWords; w++) {
        if (q >= pEnd)
          return nullptr;
        U1* c = g + w * 8;
        const int nHow = *q >> 4, nB = *q & 15;
        q++;
        const size_t nNeed = nHow == K_STEP ? (size_t) nB : nHow == K_SAME ? 1 : n * nB;
        if (nHow > K_SAME || nB > 8 || (size_t) (pEnd - q) < nNeed)
          return nullptr;
        const uint64_t uM = uMask(nB);
        uint64_t u = auBefore[w];
        if (nHow == K_STEP) {
          const uint64_t uStep = uZag(uGet(q) & uM);
          for (size_t i = 0; i < n; i++)
            vPut(c + i * nStride, u += uStep);
          q += nB;
        }
        else if (nHow == K_DIFF)
          for (size_t i = 0; i < n; i++, q += nB)
            vPut(c + i * nStride, u += uZag(uGet(q) & uM));
        else if (nHow == K_SAME) {
          const size_t e = *q++;
          if (e < 4 || e >= w)
            return nullptr;
          for (size_t i = 0; i < n; i++)
            vPut(c + i * nStride, u = uGet(g + i * nStride + e * 8));
        }
        else
          for (size_t i = 0; i < n; i++, q += nB)
            vPut(c + i * nStride, u = uGet(q) & uM);
        auBefore[w] = u;
      }
    }
    return q;
  }

  // ---- the strings: copies of what came before, found by a hash of 4 bytes ----
  // A token (literals in the high 4 bits, length of the copy - 4 in the low; 15:
  // more bytes follow, each added, until one below 255), the literals, 2 bytes
  // of distance. The last token has literals only (its copy: 0 bytes of
  // distance are missing, the text is complete).
  inline U1* pPutLen(U1* o, size_t n)
  {
    for (; n >= 255; n -= 255) *o++ = 255;
    *o++ = (U1) n;
    return o;
  }

  size_t nPackText(const U1* p, size_t n, U1* pOut)
  {
    uint32_t aiAt[1 << 12];
    memset(aiAt, 0, sizeof(aiAt));
    U1* o = pOut;
    size_t i = 0, a = 0;                     // a: the first literal not yet written
    auto uFour = [p](size_t x) { uint32_t u; memcpy(&u, p + x, 4); return u; };
    auto vToken = [&](size_t nCopy, size_t nDist) {
      const size_t nLit = i - a;
      U1* pToken = o++;
      *pToken = (U1) ((nLit < 15 ? nLit : 15) << 4);
      if (nLit >= 15) o = pPutLen(o, nLit - 15);
      memcpy(o, p + a, nLit);
      o += nLit;
      if (! nCopy)
        return;
      *o++ = (U1) nDist;
      *o++ = (U1) (nDist >> 8);
      nCopy -= 4;
      *pToken |= (U1) (nCopy < 15 ? nCopy : 15);
      if (nCopy >= 15) o = pPutLen(o, nCopy - 15);
    };
    while (i + 12 <= n) {
      uint32_t u = uFour(i);
      uint32_t h = (u * 2654435761U) >> 20;
      size_t j = aiAt[h];                    // position + 1
      aiAt[h] = (uint32_t) i + 1;
      if (! j || i - (j - 1) > 65535 || uFour(j - 1) != u) {
        i += 1 + ((i - a) >> 6);             // (text without repeats: longer steps)
        continue;
      }
      j--;
      size_t nCopy = 4;
      while (i + nCopy + 8 <= n) {
        uint64_t x = uGet(p + i + nCopy) ^ uGet(p + j + nCopy);
        if (x) { nCopy += __builtin_ctzll(x) >> 3; break; }
        nCopy += 8;
      }
      while (i + nCopy < n && p[i + nCopy] == p[j + nCopy]) nCopy++;
      vToken(nCopy, i - j);
      i += nCopy;
      a = i;
    }
    i = n;
    vToken(0, 0);
    return (size_t) (o - pOut);
  }

  const U1* pUnpackText(const U1* q, const U1* pEnd, U1* p, size_t n)
  {
    size_t i = 0;
    auto bLen = [&](size_t& rn) {
      if (rn < 15) return true;
      for (;;) {
        if (q >= pEnd) return false;
        U1 u = *q++;
        rn += u;
        if (u != 255) return true;
      } };
    for (;;) {
      if (q >= pEnd)
        return nullptr;
      const U1 uToken = *q++;
      size_t nLit = uToken >> 4;
      if (! bLen(nLit) || nLit > (size_t) (pEnd - q) || nLit > n - i)
        return nullptr;
      memcpy(p + i, q, nLit);
      q += nLit;
      i += nLit;
      if (i == n)
        return q;
      if (pEnd - q < 2)
        return nullptr;
      const size_t nDist = q[0] | (size_t) q[1] << 8;
      q += 2;
      size_t nCopy = uToken & 15;
      if (! bLen(nCopy))
        return nullptr;
      nCopy += 4;
      if (! nDist || nDist > i || nCopy > n - i)
        return nullptr;
      if (nDist >= 8 && nCopy + 8 <= n - i)
        for (size_t k = 0; k < nCopy; k += 8) vPut(p + i + k, uGet(p + i + k - nDist));
      else
        for (size_t k = 0; k < nCopy; k++) p[i + k] = p[i + k - nDist];
      i += nCopy;
      // (a copy that ends the text: the last token follows, without literals)
    }
  }
}

bool WIREPACK::bUsable(const Shape& s)
{
  return s.nStride >= 32 && s.nStride % 16 == 0 && s.nStride / 8 <= 256 && s.iBack % 16 == 0 &&
         s.nBlocks >= 2 && s.nBlocks * s.nStride <= s.nBack && s.nBack - s.nBlocks * s.nStride < 4096 &&
         (s.iBack + s.nBack) / 16 <= 65536;
}

size_t WIREPACK::nBound(const Shape& s)
{
  const size_t nGroups = s.nBlocks / C_GROUP + 1;
  return s.nFront + s.nFront / 200 + s.nBack + nGroups * (s.nStride / 8) * 2 + s.nBlocks / 2 + 1024;
}

// one byte: whether heights stand for the links; the strings; the heights; the
// rows; the two roots and what is behind them as they are
size_t WIREPACK::nPack(const Shape& s, const U1* pFront, const U1* pBack, U1* pOut)
{
  const size_t nRows = s.nBlocks - 2;
  U1* o = pOut;
  U1 auHeight[65536 / 2 + 8];
  const bool bLinks = nRows < sizeof(auHeight) - 8 && bHeights(s, pBack, nRows, auHeight);
  *o++ = bLinks;
  o += nPackText(pFront, s.nFront, o);
  if (bLinks) {
    auHeight[nRows] = 0;
    for (size_t r = 0; r < nRows; r += 2)
      *o++ = (U1) (auHeight[r] | auHeight[r + 1] << 4);
  }
  o += nPackRows(pBack, nRows, s.nStride, bLinks ? 2 : 0, o);
  const size_t nRest = s.nBack - nRows * s.nStride;
  memcpy(o, pBack + nRows * s.nStride, nRest);
  return (size_t) (o + nRest - pOut) + C_SLACK;
}

bool WIREPACK::bUnpack(const Shape& s, const U1* pIn, size_t nIn, U1* pFront, U1* pBack)
{
  if (nIn < C_SLACK + 1 || ! bUsable(s))
    return false;
  const U1* pEnd = pIn + nIn - C_SLACK;
  const size_t nRows = s.nBlocks - 2, nRest = s.nBack - nRows * s.nStride;
  const bool bLinks = *pIn != 0;
  const U1* q = pUnpackText(pIn + 1, pEnd, pFront, s.nFront);
  if (! q)
    return false;
  const U1* pNibbles = q;
  if (bLinks) {
    if ((size_t) (pEnd - q) < (nRows + 1) / 2)
      return false;
    q += (nRows + 1) / 2;
  }
  q = pUnpackRows(q, pEnd, pBack, nRows, s.nStride, bLinks ? 2 : 0);
  if (! q || (size_t) (pEnd - q) != nRest)
    return false;
  if (bLinks)
    vLinks(s, pBack, nRows, pNibbles);
  memcpy(pBack + nRows * s.nStride, q, nRest);
  return true;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
