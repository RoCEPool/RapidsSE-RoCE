/*============================================================================*/
/* MathMacros.h -- Math Macros                                                */
/*============================================================================*/
#pragma once

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Utilities
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Overflow detection bcd
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _OF_BCDADD                                                         \
(                                                                          \
  (bcdArg1.m_iMantissa > 0 &&                                              \
  bcdArg2.m_iMantissa > C_BCD_MAX - bcdArg1.m_iMantissa) ?                 \
  EC_ARITHMETIC_OVERFLOW :                                                 \
  (bcdArg1.m_iMantissa < 0 &&                                              \
  bcdArg2.m_iMantissa < C_BCD_MIN - bcdArg1.m_iMantissa) ?                 \
  EC_ARITHMETIC_UNDERFLOW :                                                \
  EC_NONE                                                                  \
)

// TODO: OVERFLOW CHECK NOT WORKING WITH arg1 = 0 and arg2 is C_MIN
#define _OF_BCDSUB                                                         \
(                                                                          \
  (bcdArg1.m_iMantissa < 0 &&                                              \
  bcdArg2.m_iMantissa > C_BCD_MAX + bcdArg1.m_iMantissa) ?                 \
  EC_ARITHMETIC_OVERFLOW :                                                 \
  (bcdArg1.m_iMantissa > 0 &&                                              \
  bcdArg2.m_iMantissa < C_BCD_MIN + bcdArg1.m_iMantissa) ?                 \
  EC_ARITHMETIC_UNDERFLOW :                                                \
  EC_NONE                                                                  \
)

#define _OF_BCDMUL                                                         \
(                                                                          \
  EC_NONE                                                                  \
)

#define _OF_BCDDIV                                                         \
(                                                                          \
  (bcdArg2.m_iMantissa == 0) ?                                             \
  EC_DIVIDE_BY_ZERO :                                                      \
  (bcdArg1.m_iMantissa == C_BCD_MIN &&                                     \
  bcdArg2.m_iMantissa == -1) ?                                             \
  EC_ARITHMETIC_OVERFLOW :                                                 \
  EC_NONE                                                                  \
)

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// BCD helpers: exact arithmetic in 128 bits, then fit into the 56-bit
// mantissa by dropping fractional digits only when the exact result does
// not fit. Dropped digits are rounded half to even: a running SUM drops a
// digit on every row once it has outgrown the mantissa, and rounding half
// away from zero there adds up to a visible bias (TPC-H Q1 at SF1:
// +0.157 on sum_charge over 2.9 million rows).
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// the scale is an 8-bit signed field
#define C_BCD_SCALE_MAX_SYNTH 127

// x / 10^nDigits, rounded half to even in one step
static inline __int128 xBcd_dropDigits(__int128 x, int nDigits)
{
  __int128 p = 1;
  for (int i = 0; i < nDigits; i++) p *= 10;
  __int128 q = x / p;
  __int128 r = x % p;
  if (r < 0) r = -r;
  if (2 * r > p || (2 * r == p && (q & 1)))
    q += (x < 0) ? -1 : 1;
  return q;
}

static inline __int128 xBcd_dropDigit(__int128 x)
{
  return xBcd_dropDigits(x, 1);
}

// fit mantissa x at scale iScale into a Bcd; returns false on overflow
static inline bool bBcd_fit(__int128 x, i8 iScale, union Bcd_T* pResult)
{
  if (x > C_BCD_MAX || x < C_BCD_MIN) {
    // the number of digits that have to go, then one rounding of the exact value
    int nDrop = 0;
    for (__int128 y = x; (y > C_BCD_MAX || y < C_BCD_MIN) && nDrop < iScale; y /= 10)
      nDrop++;
    __int128 y = xBcd_dropDigits(x, nDrop);
    if ((y > C_BCD_MAX || y < C_BCD_MIN) && nDrop < iScale)   // rounded up past the limit
      y = xBcd_dropDigits(x, ++nDrop);
    x = y;
    iScale -= nDrop;
  }
  if (x > C_BCD_MAX || x < C_BCD_MIN)
    return false;
  pResult->m_iMantissa = (i8)x;
  pResult->m_iScale = iScale;
  return true;
}

// a + iSign * b, exact; returns false on overflow
static inline bool bBcd_add(union Bcd_T a, union Bcd_T b, int iSign, union Bcd_T* pResult)
{
  // the usual case in 64 bits: equal scales (two values of a column, a
  // running SUM) and a result that fits; both mantissas are below 2^55
  if (a.m_iScale == b.m_iScale) {
    i8 iSum = iSign > 0 ? (i8)a.m_iMantissa + (i8)b.m_iMantissa : (i8)a.m_iMantissa - (i8)b.m_iMantissa;
    if (iSum <= C_BCD_MAX && iSum >= C_BCD_MIN) {
      pResult->m_iMantissa = iSum;
      pResult->m_iScale = a.m_iScale;
      return true;
    }
  }
  __int128 xA = a.m_iMantissa;
  __int128 xB = b.m_iMantissa;
  i8 iScaleA = a.m_iScale;
  i8 iScaleB = b.m_iScale;

  // keep the scale gap small enough for 128 bits (|mantissa| < 2^55)
  while (iScaleA > iScaleB + 20) { xA = xBcd_dropDigit(xA); iScaleA--; }
  while (iScaleB > iScaleA + 20) { xB = xBcd_dropDigit(xB); iScaleB--; }

  while (iScaleA < iScaleB) { xA *= 10; iScaleA++; }
  while (iScaleB < iScaleA) { xB *= 10; iScaleB++; }

  return bBcd_fit(iSign > 0 ? xA + xB : xA - xB, iScaleA, pResult);
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// A running SUM that has outgrown the mantissa.
//
// bBcd_add drops a digit of every row it adds once the sum no longer fits at
// the scale of the rows, and the rounding of each row stays in the sum:
// TPC-H Q01 at SF100 adds 3 million rows of scale 6 per group and partition
// into a sum of scale 5, about 0.004 off per partition and 0.03 over 48,
// where DuckDB (a 128-bit sum) is exact. The sum has one cell (the payload
// of the group), so what a rounding dropped is kept beside it: a small table
// of this thread, by the address of the cell, holds the part of the exact
// sum that the cell does not (below one unit of the cell's last digit) and
// the next add puts it back in. A cell whose entry another cell took, or
// that goes on in another thread, loses at most that one unit, once.
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
#define C_BCD_SUM_CELLS 64
struct BcdSumRest_T { i8* m_pCell; i8 m_iRest; i8 m_iScale; };
static __thread struct BcdSumRest_T gaxBcdSumRest[C_BCD_SUM_CELLS] __attribute__ ((unused));

// The table is found once per call of a handler (_SUM_AT keeps its address in
// paBcdSumRest): generated code is a shared library, where every access to a
// __thread variable is a call of __tls_get_addr. Made for every row, that call
// cost Q01 (one sum per row past the mantissa) as much as the rest of its
// aggregation.
static inline struct BcdSumRest_T* paxBcdSumRest(void)
{
  return gaxBcdSumRest;
}

// a new sum starts in the cell: what an earlier sum at this address left goes
static inline void vBcd_sumStart(i8* pCell, struct BcdSumRest_T* paxRest)
{
  struct BcdSumRest_T* pRest = &paxRest[((u8)pCell >> 3) & (C_BCD_SUM_CELLS - 1)];
  if (pRest->m_pCell == pCell)
    pRest->m_pCell = 0;
}

// sum + v into the cell's value; returns false on overflow
// the rest of bBcd_sumAt, out of line: inlined into every sum of a handler
// (Q01 has five per row) it made the handler's loop too large to be compiled
// well, and the rows that only take the 64-bit path above paid for it
static bool bBcd_sumAtSlow(union Bcd_T sum, union Bcd_T v, i8* pCell, struct BcdSumRest_T* paxRest, union Bcd_T* pResult)
{
  i8 iScaleA = sum.m_iScale;
  i8 iScaleB = v.m_iScale;
  // The usual case once the sum has outgrown the mantissa: the sum one or two
  // digits coarser than the rows (TPC-H Q01 at SF100: rows of scale 6, about 3
  // million of them per group and partition, the sum at scale 5) and its rest
  // kept at the scale of the rows. The same as below, in 64 bits with constant
  // divisors (|sum| < 2^55, so sum * 100 + v + rest fits); below, every such
  // row took several 128-bit divisions.
  if (iScaleB > iScaleA && iScaleB <= iScaleA + 2) {
    struct BcdSumRest_T* pRest = &paxRest[((u8)pCell >> 3) & (C_BCD_SUM_CELLS - 1)];
    bool bRest = pRest->m_pCell == pCell && pRest->m_iRest != 0;
    if (! bRest || pRest->m_iScale == iScaleB) {
      i8 x = (i8)sum.m_iMantissa * (iScaleB == iScaleA + 1 ? 10 : 100) + (i8)v.m_iMantissa;
      if (bRest)
        x += pRest->m_iRest;
      // the digits to drop, as bBcd_fit counts them
      int nDrop = 0;
      for (i8 y = x; (y > C_BCD_MAX || y < C_BCD_MIN) && nDrop < iScaleB; y /= 10)
        nDrop++;
      for (int iTry = 0; iTry < 2 && nDrop <= 2; iTry++, nDrop++) {
        i8 p = nDrop == 0 ? 1 : nDrop == 1 ? 10 : 100;
        i8 q = nDrop == 0 ? x : nDrop == 1 ? x / 10 : x / 100;
        i8 r = nDrop == 0 ? 0 : nDrop == 1 ? x % 10 : x % 100;
        i8 rAbs = r < 0 ? -r : r;
        if (2 * rAbs > p || (2 * rAbs == p && (q & 1)))   // half to even, as xBcd_dropDigits
          q += x < 0 ? -1 : 1;
        if (q > C_BCD_MAX || q < C_BCD_MIN) {
          if (nDrop < iScaleB)
            continue;                         // rounded up past the limit: one digit more
          break;
        }
        pResult->m_iMantissa = q;
        pResult->m_iScale = iScaleB - nDrop;
        i8 iRest = x - q * p;
        if (iRest != 0) {
          pRest->m_pCell = pCell;
          pRest->m_iRest = iRest;
          pRest->m_iScale = iScaleB;
        }
        else if (pRest->m_pCell == pCell)
          pRest->m_pCell = 0;
        return true;
      }
    }
  }
  if (iScaleA > iScaleB + 18 || iScaleB > iScaleA + 18)
    return bBcd_add(sum, v, 1, pResult);
  __int128 x = sum.m_iMantissa;
  __int128 xB = v.m_iMantissa;
  i8 iScale = iScaleA > iScaleB ? iScaleA : iScaleB;     // exact at the finer scale
  for (; iScaleA < iScale; iScaleA++) x *= 10;
  for (; iScaleB < iScale; iScaleB++) xB *= 10;
  x += xB;

  struct BcdSumRest_T* pRest = &paxRest[((u8)pCell >> 3) & (C_BCD_SUM_CELLS - 1)];
  if (pRest->m_pCell == pCell && pRest->m_iRest != 0) {
    __int128 xRest = pRest->m_iRest;
    i8 iScaleRest = pRest->m_iScale;
    if (iScaleRest > iScale)
      xRest = xBcd_dropDigits(xRest, (int)(iScaleRest - iScale));
    else
      for (; iScaleRest < iScale; iScaleRest++) xRest *= 10;
    x += xRest;
  }
  if (! bBcd_fit(x, iScale, pResult))
    return false;
  // what the cell does not hold of the exact sum
  __int128 xKept = pResult->m_iMantissa;
  for (i8 i = pResult->m_iScale; i < iScale; i++) xKept *= 10;
  i8 iRest = (i8)(x - xKept);
  if (iRest != 0) {
    pRest->m_pCell = pCell;
    pRest->m_iRest = iRest;
    pRest->m_iScale = iScale;
  }
  else if (pRest->m_pCell == pCell)
    pRest->m_pCell = 0;
  return true;
}

// The steady state of a sum past the mantissa, in line: the sum one digit
// coarser than its rows, its rest (if any) at the scale of the rows. The same
// result and rest as bBcd_sumAtSlow gives; C_DATUM_NULL: not this case.
static inline __attribute__((always_inline)) i8 iBcd_sumAtCoarse(i8 iSum, i8 iV, i8* pCell, struct BcdSumRest_T* paxRest)
{
  union Bcd_T sum, v, r;
  sum.m_iAsI8 = iSum;
  v.m_iAsI8 = iV;
  struct BcdSumRest_T* pRest = &paxRest[((u8)pCell >> 3) & (C_BCD_SUM_CELLS - 1)];
  bool bRest = pRest->m_pCell == pCell && pRest->m_iRest != 0;
  if ((i8)v.m_iScale != (i8)sum.m_iScale + 1 || (bRest && pRest->m_iScale != v.m_iScale))
    return C_DATUM_NULL;
  i8 x = (i8)sum.m_iMantissa * 10 + (i8)v.m_iMantissa + (bRest ? pRest->m_iRest : 0);
  i8 q = x / 10;
  i8 iRem = x % 10;
  i8 iRemAbs = iRem < 0 ? -iRem : iRem;
  if (iRemAbs > 5 || (iRemAbs == 5 && (q & 1)))         // half to even
    q += x < 0 ? -1 : 1;
  // one digit to drop, no more and no less
  if ((x <= C_BCD_MAX && x >= C_BCD_MIN) || q > C_BCD_MAX || q < C_BCD_MIN)
    return C_DATUM_NULL;
  r.m_iMantissa = q;
  r.m_iScale = sum.m_iScale;
  i8 iRest = x - q * 10;
  if (iRest != 0) {
    pRest->m_pCell = pCell;
    pRest->m_iRest = iRest;
    pRest->m_iScale = v.m_iScale;
  }
  else if (pRest->m_pCell == pCell)
    pRest->m_pCell = 0;
  return r.m_iAsI8;
}

// the call from the handler: values in and out, so that no local of the
// handler has its address taken (one that has is kept in memory in the whole
// handler, and the handler's loop slowed to half its speed)
static i8 __attribute__((noinline, unused)) iBcd_sumAtSlow(i8 iSum, i8 iV, i8* pCell, struct BcdSumRest_T* paxRest)
{
  union Bcd_T sum, v, r;
  sum.m_iAsI8 = iSum;
  v.m_iAsI8 = iV;
  return bBcd_sumAtSlow(sum, v, pCell, paxRest, &r) ? r.m_iAsI8 : C_DATUM_NULL;
}

static inline __attribute__((always_inline)) bool bBcd_sumAt(union Bcd_T sum, union Bcd_T v, i8* pCell, struct BcdSumRest_T* paxRest, union Bcd_T* pResult)
{
  // the usual case in 64 bits, as in bBcd_add
  if (sum.m_iScale == v.m_iScale) {
    i8 iSum = (i8)sum.m_iMantissa + (i8)v.m_iMantissa;
    if (iSum <= C_BCD_MAX && iSum >= C_BCD_MIN) {
      pResult->m_iMantissa = iSum;
      pResult->m_iScale = sum.m_iScale;
      return true;
    }
  }
  i8 iResult = iBcd_sumAtSlow(sum.m_iAsI8, v.m_iAsI8, pCell, paxRest);
  if (iResult == C_DATUM_NULL)
    return false;
  pResult->m_iAsI8 = iResult;
  return true;
}

// a * b, exact (scale s1 + s2); returns false on overflow
static inline bool bBcd_mul(union Bcd_T a, union Bcd_T b, union Bcd_T* pResult)
{
  // the usual case in 64 bits: the product and its scale fit
  {
    i8 iProduct;
    i8 iScale64 = (i8)a.m_iScale + (i8)b.m_iScale;
    if (iScale64 <= C_BCD_SCALE_MAX_SYNTH && iScale64 >= -128 &&
        ! __builtin_mul_overflow((i8)a.m_iMantissa, (i8)b.m_iMantissa, &iProduct) &&
        iProduct <= C_BCD_MAX && iProduct >= C_BCD_MIN) {
      pResult->m_iMantissa = iProduct;
      pResult->m_iScale = iScale64;
      return true;
    }
  }
  i8 iScale = a.m_iScale + b.m_iScale;
  __int128 x = (__int128)a.m_iMantissa * (__int128)b.m_iMantissa;
  while (iScale > C_BCD_SCALE_MAX_SYNTH) {
    x = xBcd_dropDigit(x);
    iScale--;
  }
  return bBcd_fit(x, iScale, pResult);
}

// a / b at the larger of the two scales, rounded half away from zero, exact
// in 128 bits. Returns 0 on success, 1 when the operands are out of its reach
// (the caller then divides as before), -1 on overflow. It was a division of
// the mantissas as doubles after scaling one of them up in 64 bits without a
// check: TPC-H Q14 at SF100 (100.00 * sum / sum, scales 6 and 4) overflowed
// there and gave -9.8528 instead of 16.6475.
static inline int iBcd_div(union Bcd_T a, union Bcd_T b, union Bcd_T* pResult)
{
  i8 iScale = a.m_iScale > b.m_iScale ? a.m_iScale : b.m_iScale;
  i8 nPow = iScale - (i8)a.m_iScale + (i8)b.m_iScale;   // a.m * 10^nPow / b.m at iScale
  if (b.m_iMantissa == 0 || nPow < 0 || nPow > 20)
    return 1;
  __int128 p = 1;
  for (i8 i = 0; i < nPow; i++) p *= 10;
  __int128 xNum = (__int128)a.m_iMantissa * p;      // |a.m| < 2^55, 10^20 < 2^67
  __int128 xDen = (__int128)b.m_iMantissa;
  __int128 q = xNum / xDen;
  __int128 r = xNum % xDen;
  if (r < 0) r = -r;
  __int128 d = xDen < 0 ? -xDen : xDen;
  if (2 * r >= d)
    q += ((xNum < 0) != (xDen < 0)) ? -1 : 1;
  return bBcd_fit(q, iScale, pResult) ? 0 : -1;
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Overflow detection i8
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _OF_I8ADD                                                          \
(                                                                          \
  (iArg1 > 0 && iArg2 > C_I8_MAX - iArg1) ? EC_ARITHMETIC_OVERFLOW :       \
  (iArg1 < 0 && iArg2 < C_I8_MIN - iArg1) ? EC_ARITHMETIC_UNDERFLOW :      \
  EC_NONE                                                                  \
)

#define _OF_I8SUB                                                          \
(                                                                          \
  (iArg1 < 0 && iArg2 > C_I8_MAX + iArg1) ? EC_ARITHMETIC_OVERFLOW :       \
  (iArg1 > 0 && iArg2 < C_I8_MIN + iArg1) ? EC_ARITHMETIC_UNDERFLOW :      \
  EC_NONE                                                                  \
)

//If one number is -1 and another is INT_MIN, multiplying them we get abs(INT_MIN) which is 1 higher than INT_MAX

#define _OF_I8MUL                                                          \
(                                                                          \
  (iArg1 == 0 || iArg2 == 0) ? EC_NONE :                                   \
  (iArg1 == -1 && iArg2 == C_I8_MIN) ? EC_ARITHMETIC_OVERFLOW :            \
  (iArg1 == C_I8_MIN && iArg2 == -1) ? EC_ARITHMETIC_OVERFLOW :            \
  (iArg1 > 0 && iArg2 > C_I8_MAX / iArg1) ? EC_ARITHMETIC_OVERFLOW :       \
  (iArg1 > 0 && iArg2 < C_I8_MIN / iArg1) ? EC_ARITHMETIC_UNDERFLOW :      \
  (iArg1 < 0 && iArg2 < C_I8_MAX / iArg1) ? EC_ARITHMETIC_OVERFLOW :       \
  (iArg1 < 0 && iArg2 > C_I8_MIN / iArg1) ? EC_ARITHMETIC_UNDERFLOW :      \
  EC_NONE                                                                  \
)

//For division (except for the INT_MIN and -1 special case), there isn't any possibility of going over INT_MIN or INT_MAX
#define _OF_I8DIV                                                          \
(                                                                          \
  (iArg1 == C_I8_MIN && iArg2 == -1) ? EC_ARITHMETIC_OVERFLOW :            \
  EC_NONE                                                                  \
)

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// BCD
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _ADD_BCDBCD(eErrorCode)                                            \
  {                                                                        \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE ||                                           \
        bcdArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        bcdArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if (! bBcd_add(bcdArg1, bcdArg2, 1, &bcdArg3)) {                  \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      *paW++ = bcdArg3.m_iAsI8;                                            \
    }                                                                      \
  }

#define _DIV_BCDBCD(eErrorCode)                                            \
  {                                                                        \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
      bcdArg1.m_iAsI8 == C_DATUM_NULL ||                                   \
      bcdArg2.m_iAsI8 == C_DATUM_NULL) {                                   \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if ((iBcdDivRc = 1, bcdArg2.m_iMantissa != 0) &&                  \
             0 == (iBcdDivRc = iBcd_div(bcdArg1, bcdArg2, &bcdArg3))) {   \
      *paW++ = bcdArg3.m_iAsI8;                                            \
    }                                                                      \
    else if (iBcdDivRc < 0) {                                              \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (bcdArg1.m_iScale != bcdArg2.m_iScale) {                          \
        *paW++ = bcdArg1.m_iAsI8;                                          \
        *paW++ = bcdArg2.m_iAsI8;                                          \
        _RESCALE_BCD_MAX_OF_TWO(eErrorCode)                                \
        bcdArg2.m_iAsI8 = *(--paW);                                        \
        bcdArg1.m_iAsI8 = *(--paW);                                        \
      }                                                                    \
                                                                           \
      if(eErrorCode != EC_NONE) {                                        \
        *paW++ = C_DATUM_NULL;                                           \
      }                                                                  \
      else {                                                             \
        eErrorCode = _OF_BCDDIV;                                         \
        if(eErrorCode != EC_NONE) {                                      \
          *paW++ = C_DATUM_NULL;                                         \
        }                                                                \
        else {                                                           \
          fltArg1.m_dFlt = ((d8)bcdArg1.m_iMantissa) / ((d8)bcdArg2.m_iMantissa); \
          *paW++ = bcdArg1.m_iScale + 1;                                 \
          _PSH_FLT(fltArg1.m_dFlt)                                       \
          _FLT_TOBCD_TO_SCALE(eErrorCode)                                \
          _ROUND_BCD(eErrorCode)                                         \
          if(eErrorCode != EC_NONE) {                                    \
            --paW;                                                       \
            *paW++ = C_DATUM_NULL;                                       \
          }                                                              \
        }                                                                \
     }                                                                   \
   }                                                                     \
 }

#define _MUL_BCDBCD(eErrorCode)                                            \
  {                                                                        \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE ||                                           \
        bcdArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        bcdArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if (! bBcd_mul(bcdArg1, bcdArg2, &bcdArg3)) {                     \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      *paW++ = bcdArg3.m_iAsI8;                                            \
    }                                                                      \
  }

#define _NEG_BCD(eErrorCode)                                               \
  {                                                                        \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE ||                                           \
       bcdArg1.m_iAsI8 == C_DATUM_NULL) {                                  \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      bcdArg1.m_iMantissa = - bcdArg1.m_iMantissa;                         \
      *paW++ = bcdArg1.m_iAsI8;                                            \
    }                                                                      \
  }

#define _SUB_BCDBCD(eErrorCode)                                            \
  {                                                                        \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE ||                                           \
        bcdArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        bcdArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if (! bBcd_add(bcdArg1, bcdArg2, -1, &bcdArg3)) {                 \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      *paW++ = bcdArg3.m_iAsI8;                                            \
    }                                                                      \
  }

#define _SUM_BCDBCD(eErrorCode)                                            \
  {                                                                        \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if (bcdArg1.m_iAsI8 == C_DATUM_NULL) {                            \
      *paW++ = bcdArg2.m_iAsI8;                                            \
    }                                                                      \
    else if (bcdArg2.m_iAsI8 == C_DATUM_NULL) {                            \
      if (paBcdSumCell) vBcd_sumStart(paBcdSumCell, (struct BcdSumRest_T*)paBcdSumRest); \
      *paW++ = bcdArg1.m_iAsI8;                                            \
    }                                                                      \
    else if (paBcdSumCell ? ! bBcd_sumAt(bcdArg2, bcdArg1, paBcdSumCell, (struct BcdSumRest_T*)paBcdSumRest, &bcdArg3) : \
                            ! bBcd_add(bcdArg1, bcdArg2, 1, &bcdArg3)) {   \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      *paW++ = bcdArg3.m_iAsI8;                                            \
    }                                                                      \
    paBcdSumCell = 0;                                                      \
  }

// the cell the next _SUM_BCDBCD adds into (its second operand, pushed last):
// OpSketch::vPushAggCol puts it in front of the sum of a DECIMAL
#define _SUM_AT(xCell)                                                     \
  paBcdSumCell = (i8*) &(xCell);                                           \
  if (! paBcdSumRest) paBcdSumRest = (void*) paxBcdSumRest();

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// Fixed precision in locals (CombinedSrc::vAggFixed): the aggregates of a
// GROUP BY in straight-line code on values that are known not to be NULL,
// with the arithmetic of the 64-bit paths of bBcd_add and bBcd_mul and
// nothing else. Whatever those paths do not cover (a NULL, operands of
// different scales, a result past the mantissa) jumps to xLabel, where the
// macros above compute the row as before. Nothing is stored before the last
// test of a row has passed.
#define _FX_BCD(xBcd, iCell, xLabel)                                       \
  xBcd.m_iAsI8 = (iCell);                                                  \
  if (xBcd.m_iAsI8 == C_DATUM_NULL) goto xLabel;

#define _FX_NOTNULL(iCell, xLabel)                                         \
  if ((iCell) == C_DATUM_NULL) goto xLabel;

#define _FX_ADD(xResult, xA, xB, xLabel)                                   \
  {                                                                        \
    i8 iFxSum = (i8)xA.m_iMantissa + (i8)xB.m_iMantissa;                   \
    if (xA.m_iScale != xB.m_iScale || iFxSum > C_BCD_MAX || iFxSum < C_BCD_MIN) goto xLabel; \
    xResult.m_iMantissa = iFxSum;                                          \
    xResult.m_iScale = xA.m_iScale;                                        \
  }

#define _FX_SUB(xResult, xA, xB, xLabel)                                   \
  {                                                                        \
    i8 iFxSum = (i8)xA.m_iMantissa - (i8)xB.m_iMantissa;                   \
    if (xA.m_iScale != xB.m_iScale || iFxSum > C_BCD_MAX || iFxSum < C_BCD_MIN) goto xLabel; \
    xResult.m_iMantissa = iFxSum;                                          \
    xResult.m_iScale = xA.m_iScale;                                        \
  }

// xCell + xV into a payload cell. A sum the 64-bit path does not cover (the
// sum past the mantissa and so of a coarser scale than its rows: TPC-H Q01 at
// SF100, every row of sum_charge) is noted in uSlow and made by
// iBcd_sumAtSlow after every other test of the row has passed, since that
// one keeps the rest of the sum in a table of its own.
#define _FX_SUM(xResult, xCell, xV, uSlow, uBit)                           \
  {                                                                        \
    i8 iFxSum = (i8)xCell.m_iMantissa + (i8)xV.m_iMantissa;                \
    if (xCell.m_iScale == xV.m_iScale && iFxSum <= C_BCD_MAX && iFxSum >= C_BCD_MIN) { \
      xResult.m_iMantissa = iFxSum;                                        \
      xResult.m_iScale = xCell.m_iScale;                                   \
    }                                                                      \
    else                                                                   \
      uSlow |= (uBit);                                                     \
  }

#define _FX_SUM_SLOW(xResult, xCell, xV, xCellRef, uSlow, uBit, xLabel)    \
  if (uSlow & (uBit)) {                                                    \
    if (! paBcdSumRest) paBcdSumRest = (void*) paxBcdSumRest();            \
    xResult.m_iAsI8 = iBcd_sumAtCoarse(xCell.m_iAsI8, xV.m_iAsI8, (i8*) &(xCellRef), (struct BcdSumRest_T*) paBcdSumRest); \
    if (xResult.m_iAsI8 == C_DATUM_NULL)                                   \
      xResult.m_iAsI8 = iBcd_sumAtSlow(xCell.m_iAsI8, xV.m_iAsI8, (i8*) &(xCellRef), (struct BcdSumRest_T*) paBcdSumRest); \
    if (xResult.m_iAsI8 == C_DATUM_NULL) goto xLabel;                      \
  }

#define _FX_MUL(xResult, xA, xB, xLabel)                                   \
  {                                                                        \
    i8 iFxProduct;                                                         \
    i8 iFxScale = (i8)xA.m_iScale + (i8)xB.m_iScale;                       \
    if (iFxScale > C_BCD_SCALE_MAX_SYNTH || iFxScale < -128 ||             \
        __builtin_mul_overflow((i8)xA.m_iMantissa, (i8)xB.m_iMantissa, &iFxProduct) || \
        iFxProduct > C_BCD_MAX || iFxProduct < C_BCD_MIN) goto xLabel;     \
    xResult.m_iMantissa = iFxProduct;                                      \
    xResult.m_iScale = iFxScale;                                           \
  }

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// DATE
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// Convert to a valid date
#define _CONVERT_TO_VALID_DATE \
{                              \
  if (iMonth <= 0) {                                                       \
    iMonth += 12;                                                          \
    iYearDelta--;                                                          \
  }                                                                        \
  if (iMonth > 12) {                                                       \
    iYearDelta = iYearDelta+iMonth/12;                                     \
    iMonth = iMonth%12;                                                    \
  }                                                                        \
  i8 iYear = iYearDelta + C_YEAR_BASE;                                     \
  i8 bIsLeapYear = ( (iYear % 4 == 0) && (iYear % 100 != 0) ) || (iYear % 400 == 0); \
  if (bIsLeapYear) {                                                       \
    if (iDay > iDaysPerMonthLeap[iMonth]) {                                \
      iDay = iDaysPerMonthLeap[iMonth];                                    \
    }                                                                      \
  }                                                                        \
  else {                                                                   \
    if (iDay > iDaysPerMonth[iMonth]) {                                    \
      iDay = iDaysPerMonth[iMonth];                                        \
    }                                                                      \
  }                                                                        \
}


#define _ADD_DTEIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xDte1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
    iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                           \
                                                                           \
    if (ivlArg2.m_xIvl.m_bIsNeg)                                           \
      iArg2 = (-1) * iArg2;                                                \
                                                                           \
    struct tm xDateTime = {0} ;                                            \
                                                                           \
    xDateTime.tm_year = xDte1.m_uYearDelta;                                \
    xDateTime.tm_mon  = xDte1.m_uMonth - 1;                                \
    xDateTime.tm_mday = xDte1.m_uDay;                                      \
    xDateTime.tm_hour = 0;                                                 \
    xDateTime.tm_min  = 0;                                                 \
    xDateTime.tm_sec  = iArg2/_C_1M;                                       \
                                                                           \
		time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                   \
                                                                           \
    i8 iMicroSeconds = iArg2%_C_1M;                                        \
                                                                           \
		if (iMicroSeconds < 0) {                                               \
      xDateTime.tm_sec--;                                                  \
      iMicroSeconds = _C_1M + iMicroSeconds;                               \
		}                                                                      \
    xTsp2.m_iAsI8 = 0;                                                     \
                                                                           \
    xTsp2.m_uYearDelta = xDateTime.tm_year;                                \
    xTsp2.m_uMonth     = xDateTime.tm_mon + 1;                             \
    xTsp2.m_uDay       = xDateTime.tm_mday;                                \
    xTsp2.m_uHour      = xDateTime.tm_hour;                                \
    xTsp2.m_uMinute    = xDateTime.tm_min;                                 \
    xTsp2.m_uSecond    = xDateTime.tm_sec;                                 \
    xTsp2.m_uMicro     = iMicroSeconds;                                    \
                                                                           \
    *paW++ = xTsp2.m_iAsI8;                                                \
  }                                                                        \
}

#define _ADD_DTEIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xDte1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg2 = iArg2/12;                                            \
      i8 iMonth_arg2 = iArg2%12;                                           \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg2 = -1 * iYear_arg2;                                      \
        iMonth_arg2 = (-1) * iMonth_arg2;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xDte1.m_uYearDelta + iYear_arg2;                        \
      iMonth = xDte1.m_uMonth + iMonth_arg2;                               \
      iDay = xDte1.m_uDay;                                                 \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
        xDte2.m_uYearDelta = iYearDelta;                                   \
        xDte2.m_uMonth = iMonth;                                           \
        xDte2.m_uDay = iDay;                                               \
        xDte2.m_uSpare = 0;                                                \
        *paW++ = xDte2.m_iAsI8;                                            \
      }                                                                    \
   }                                                                       \
 }

#define _ADD_IVDDTE(eErrorCode)                                            \
  {                                                                        \
    xDte2.m_iAsI8 = *(--paW);                                              \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte2.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
    iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                           \
                                                                           \
    if (ivlArg1.m_xIvl.m_bIsNeg)                                           \
      iArg1 = (-1) * iArg1;                                                \
                                                                           \
    struct tm xDateTime = {0} ;                                            \
                                                                           \
    xDateTime.tm_year = xDte2.m_uYearDelta;                                \
    xDateTime.tm_mon  = xDte2.m_uMonth - 1;                                \
    xDateTime.tm_mday = xDte2.m_uDay;                                      \
    xDateTime.tm_hour = 0;                                                 \
    xDateTime.tm_min  = 0;                                                 \
    xDateTime.tm_sec  = iArg1/_C_1M;                                       \
                                                                           \
    time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                   \
                                                                           \
    i8 iMicroSeconds = iArg1%_C_1M;                                        \
                                                                           \
		if (iMicroSeconds < 0) {                                               \
      xDateTime.tm_sec--;                                                  \
      iMicroSeconds = _C_1M + iMicroSeconds;                               \
    }                                                                      \
		                                                                       \
    xTsp2.m_iAsI8 = 0;                                                     \
    xTsp2.m_uYearDelta = xDateTime.tm_year;                                \
    xTsp2.m_uMonth     = xDateTime.tm_mon + 1;                             \
    xTsp2.m_uDay       = xDateTime.tm_mday;                                \
    xTsp2.m_uHour      = xDateTime.tm_hour;                                \
    xTsp2.m_uMinute    = xDateTime.tm_min;                                 \
    xTsp2.m_uSecond    = xDateTime.tm_sec;                                 \
    xTsp2.m_uMicro     = iMicroSeconds;                                    \
                                                                           \
    *paW++ = xTsp2.m_iAsI8;                                                \
  }                                                                        \
}

#define _ADD_IVYDTE(eErrorCode)                                            \
  {                                                                        \
    xDte2.m_iAsI8 = *(--paW);                                              \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte2.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg1 = iArg1/12;                                            \
      i8 iMonth_arg1 = iArg1%12;                                           \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg1 = (-1) * iYear_arg1;                                    \
        iMonth_arg1 = (-1) * iMonth_arg1;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xDte2.m_uYearDelta + iYear_arg1;                        \
      iMonth = xDte2.m_uMonth + iMonth_arg1;                               \
      iDay = xDte2.m_uDay;                                                 \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
        xDte1.m_uYearDelta = iYearDelta;                                   \
        xDte1.m_uMonth = iMonth;                                           \
        xDte1.m_uDay = iDay;                                               \
        xDte1.m_uSpare = 0;                                                \
        *paW++ = xDte1.m_iAsI8;                                            \
      }                                                                    \
   }                                                                       \
 }

#define _SUB_DTEDTE(eErrorCode)                                            \
  {                                                                        \
    xDte2.m_iAsI8 = *(--paW);                                              \
    xDte1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte1.m_iAsI8 == C_DATUM_NULL ||                                   \
        xDte2.m_iAsI8 == C_DATUM_NULL) {                                   \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      struct tm xDateTime1 = {0} ;                                         \
                                                                           \
      xDateTime1.tm_year = xDte1.m_uYearDelta;                             \
      xDateTime1.tm_mon  = xDte1.m_uMonth - 1;                             \
      xDateTime1.tm_mday = xDte1.m_uDay;                                   \
      xDateTime1.tm_hour = 0;                                              \
      xDateTime1.tm_min  = 0;                                              \
      xDateTime1.tm_sec  = 0;                                              \
                                                                           \
      time_t iSecondsSincePosixEpoch1 = timegm(&xDateTime1);               \
                                                                           \
      struct tm xDateTime2 = {0} ;                                         \
                                                                           \
      xDateTime2.tm_year = xDte2.m_uYearDelta;                             \
      xDateTime2.tm_mon  = xDte2.m_uMonth - 1;                             \
      xDateTime2.tm_mday = xDte2.m_uDay;                                   \
      xDateTime2.tm_hour = 0;                                              \
      xDateTime2.tm_min  = 0;                                              \
      xDateTime2.tm_sec  = 0;                                              \
                                                                           \
      time_t iSecondsSincePosixEpoch2 = timegm(&xDateTime2);               \
                                                                           \
      i8 iSeconds = iSecondsSincePosixEpoch1 - iSecondsSincePosixEpoch2;   \
                                                                           \
      wIvlResult.m_iAsI8 = 0;                                              \
      wIvlResult.m_xIvl.m_eType = IVL_DAY;                                 \
                                                                           \
      if (iSeconds < 0) {                                                  \
        wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros =  -1 * iSeconds * _C_1M;   \
        wIvlResult.m_xIvl.m_bIsNeg = 1;                                    \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros =  iSeconds*_C_1M;          \
        wIvlResult.m_xIvl.m_bIsNeg = 0;                                    \
      }                                                                    \
      *paW++ = wIvlResult.m_iAsI8;                                         \
  }                                                                        \
}

#define _SUB_DTEIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xDte1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
    iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                           \
                                                                           \
    if ( ! ivlArg2.m_xIvl.m_bIsNeg)                                        \
      iArg2 = (-1) * iArg2;                                                \
                                                                           \
    struct tm xDateTime = {0} ;                                            \
                                                                           \
    xDateTime.tm_year = xDte1.m_uYearDelta;                                \
    xDateTime.tm_mon  = xDte1.m_uMonth - 1;                                \
    xDateTime.tm_mday = xDte1.m_uDay;                                      \
    xDateTime.tm_hour = 0;                                                 \
    xDateTime.tm_min  = 0;                                                 \
    xDateTime.tm_sec  = iArg2/_C_1M;                                       \
                                                                           \
    i8 iMicroSeconds = iArg2%_C_1M;                                        \
                                                                           \
    if (iMicroSeconds < 0) {                                               \
      xDateTime.tm_sec--;                                                  \
      iMicroSeconds = _C_1M + iMicroSeconds;                               \
    }                                                                      \
                                                                           \
    time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                   \
    xTsp2.m_iAsI8 = 0;                                                     \
    xTsp2.m_uYearDelta = xDateTime.tm_year;                                \
    xTsp2.m_uMonth     = xDateTime.tm_mon + 1;                             \
    xTsp2.m_uDay       = xDateTime.tm_mday;                                \
    xTsp2.m_uHour      = xDateTime.tm_hour;                                \
    xTsp2.m_uMinute    = xDateTime.tm_min;                                 \
    xTsp2.m_uSecond    = xDateTime.tm_sec;                                 \
    xTsp2.m_uMicro     = iMicroSeconds;                                    \
                                                                           \
    *paW++ = xTsp2.m_iAsI8;                                                \
  }                                                                        \
}

#define _SUB_DTEIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xDte1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xDte1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg2 = iArg2/12;                                            \
      i8 iMonth_arg2 = iArg2%12;                                           \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg2 = (-1) * iYear_arg2;                                    \
        iMonth_arg2 = (-1) * iMonth_arg2;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xDte1.m_uYearDelta - iYear_arg2;                        \
      iMonth = xDte1.m_uMonth - iMonth_arg2;                               \
      iDay = xDte1.m_uDay;                                                 \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
        xDte2.m_uYearDelta = iYearDelta;                                   \
        xDte2.m_uMonth = iMonth;                                           \
        xDte2.m_uDay = iDay;                                               \
        xDte1.m_uSpare = 0;                                                \
        *paW++ = xDte2.m_iAsI8;                                            \
      }                                                                    \
   }                                                                       \
 }


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// FLOAT
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -



#define _ADD_FLTFLT(eErrorCode) \
{                                                                        \
  fltArg2.m_iAsI8 = *(--paW);                                            \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE ||                                           \
    fltArg1.m_iAsI8 == C_DATUM_NULL ||                                   \
    fltArg2.m_iAsI8 == C_DATUM_NULL) {                                   \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else {                                                                 \
    eErrorCode = EC_NONE;                                                \
    if(eErrorCode != EC_NONE)                                            \
    {                                                                    \
      *paW++ = C_DATUM_NULL;                                             \
    }                                                                    \
    else {                                                               \
      if(fltArg1.m_dFlt >= C_FLT_MAX ||                                  \
        fltArg2.m_dFlt >= C_FLT_MAX) {                                   \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
        *paW++ = C_DATUM_NULL;                                           \
      }                                                                  \
      else if(fltArg1.m_dFlt <  (d8)-C_FLT_MAX ||                        \
        fltArg2.m_dFlt < (d8)-C_FLT_MAX) {                               \
          eErrorCode = EC_ARITHMETIC_UNDERFLOW;                          \
          *paW++ = C_DATUM_NULL;                                         \
      }                                                                  \
      else                                                               \
      {                                                                  \
        fltArg1.m_dFlt += fltArg2.m_dFlt;                                \
        if(fltArg1.m_dFlt > C_FLT_MAX) {                                 \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
          *paW++ = C_DATUM_NULL;                                         \
        }                                                                \
        else                                                             \
          *paW++ = fltArg1.m_iAsI8;                                      \
      }                                                                  \
    }                                                                    \
  }                                                                      \
}


#define _SUM_FLTFLT(eErrorCode)                                          \
{                                                                        \
  fltArg2.m_iAsI8 = *(--paW);                                            \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE) {                                           \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else if (fltArg1.m_iAsI8 == C_DATUM_NULL) {                            \
    *paW++ = fltArg2.m_iAsI8;                                            \
  }                                                                      \
  else if (fltArg2.m_iAsI8 == C_DATUM_NULL) {                            \
     *paW++ = fltArg1.m_iAsI8;                                           \
  }                                                                      \
  else {                                                                 \
    if (fltArg1.m_dFlt >= C_FLT_MAX ||                                   \
        fltArg2.m_dFlt >= C_FLT_MAX) {                                   \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
      *paW++ = C_DATUM_NULL;                                             \
    }                                                                    \
    else if (fltArg1.m_dFlt <  (d8)C_FLT_MIN ||                          \
      fltArg2.m_dFlt < (d8)C_FLT_MIN) {                                  \
      eErrorCode = EC_ARITHMETIC_UNDERFLOW;                              \
      *paW++ = C_DATUM_NULL;                                             \
    }                                                                    \
    else {                                                               \
      fltArg1.m_dFlt += fltArg2.m_dFlt;                                  \
      if(fltArg1.m_dFlt > C_FLT_MAX) {                                   \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
        *paW++ = C_DATUM_NULL;                                           \
      }                                                                  \
      else                                                               \
        *paW++ = fltArg1.m_iAsI8;                                        \
    }                                                                    \
  }                                                                      \
}


#define _DIV_FLTFLT(eErrorCode)                                          \
{                                                                        \
  fltArg2.m_iAsI8 = *(--paW);                                            \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE ||                                           \
    fltArg1.m_iAsI8 == C_DATUM_NULL ||                                   \
    fltArg2.m_iAsI8 == C_DATUM_NULL) {                                   \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else {                                                                 \
    if (fltArg2.m_iAsI8 == 0) {                                          \
      *paW++ = C_DATUM_NULL;                                             \
      eErrorCode = EC_DIVIDE_BY_ZERO;                                    \
    }                                                                    \
    else {                                                               \
      if(fltArg1.m_dFlt > C_FLT_MAX ||                                   \
        fltArg2.m_dFlt > C_FLT_MAX) {                                    \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
        *paW++ = C_DATUM_NULL;                                           \
      }                                                                  \
      else if(fltArg1.m_dFlt <  C_FLT_MIN ||                             \
        fltArg2.m_dFlt < C_FLT_MIN) {                                    \
          eErrorCode = EC_ARITHMETIC_UNDERFLOW;                          \
          *paW++ = C_DATUM_NULL;                                         \
      }                                                                  \
      else {                                                             \
        fltArg1.m_dFlt /= fltArg2.m_dFlt;                                \
        *paW++ = fltArg1.m_iAsI8;                                        \
      }                                                                  \
    }                                                                    \
  }                                                                      \
}

#define _NEG_FLT(eErrorCode)                                             \
{                                                                        \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE ||                                           \
    fltArg1.m_iAsI8 == C_DATUM_NULL) {                                   \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else {                                                                 \
    fltArg1.m_dFlt = (double)(-1)*fltArg1.m_dFlt;                        \
    *paW++ = fltArg1.m_iAsI8;                                            \
  }                                                                      \
}

#define _SUB_FLTFLT(eErrorCode)                                          \
{                                                                        \
  fltArg2.m_iAsI8 = *(--paW);                                            \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE ||                                           \
    fltArg1.m_iAsI8 == C_DATUM_NULL ||                                   \
    fltArg2.m_iAsI8 == C_DATUM_NULL) {                                   \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else {                                                                 \
    if(fltArg1.m_dFlt > C_FLT_MAX ||                                     \
      fltArg2.m_dFlt > C_FLT_MAX) {                                      \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                               \
      *paW++ = C_DATUM_NULL;                                             \
    }                                                                    \
    else if(fltArg1.m_dFlt <  C_FLT_MIN ||                               \
    fltArg2.m_dFlt < C_FLT_MIN) {                                        \
      eErrorCode = EC_ARITHMETIC_UNDERFLOW;                              \
      *paW++ = C_DATUM_NULL;                                             \
    }                                                                    \
    else {                                                               \
      fltArg1.m_dFlt -= fltArg2.m_dFlt;                                  \
      *paW++ = fltArg1.m_iAsI8;                                          \
    }                                                                    \
  }                                                                      \
}



#define _MUL_FLTFLT(eErrorCode)                                          \
{                                                                        \
  fltArg2.m_iAsI8 = *(--paW);                                            \
  fltArg1.m_iAsI8 = *(--paW);                                            \
  if (eErrorCode != EC_NONE ||                                           \
    fltArg1.m_iAsI8 == C_DATUM_NULL ||                                   \
    fltArg2.m_iAsI8 == C_DATUM_NULL) {                                   \
    *paW++ = C_DATUM_NULL;                                               \
  }                                                                      \
  else {                                                                 \
    if(fltArg1.m_dFlt > C_FLT_MAX ||                                   \
      fltArg2.m_dFlt > C_FLT_MAX) {                                    \
      eErrorCode = EC_ARITHMETIC_OVERFLOW;                             \
      *paW++ = C_DATUM_NULL;                                           \
    }                                                                  \
    else if(fltArg1.m_dFlt <  (d8)-C_FLT_MAX ||                        \
    fltArg2.m_dFlt < (d8)-C_FLT_MAX) {                                 \
      eErrorCode = EC_ARITHMETIC_UNDERFLOW;                            \
      *paW++ = C_DATUM_NULL;                                           \
    }                                                                  \
    else {                                                             \
      fltArg1.m_dFlt *= fltArg2.m_dFlt;                                \
      if(fltArg1.m_dFlt > C_FLT_MAX) {                                 \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                           \
        *paW++ = C_DATUM_NULL;                                         \
      }                                                                \
      else                                                             \
      if(fltArg1.m_dFlt < C_FLT_MIN) {                                 \
        eErrorCode = EC_ARITHMETIC_OVERFLOW;                           \
        *paW++ = C_DATUM_NULL;                                         \
      }                                                                \
      else                                                             \
        *paW++ = fltArg1.m_iAsI8 ;                                     \
    }                                                                  \
  }                                                                    \
}


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// INTEGER
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

// inc arg1
#define _INC_INT(eErrorCode)                                               \
  {                                                                        \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      *paW++ =  ++iArg1;                                                   \
    }                                                                      \
  }

// inc arg1 if arg2 is not null
#define _INC_IFNOTNULL(eErrorCode)                                         \
  {                                                                        \
    iArg1 = *(--paW);                                                      \
    iArg2 = *(--paW);                                                      \
    if (eErrorCode == EC_NONE &&                                           \
        iArg2 != C_DATUM_NULL) {                                           \
      *paW++ = ++iArg1;                                                    \
    }                                                                      \
    else {                                                                 \
      *paW++ =  iArg1;                                                     \
    }                                                                      \
  }

#define _ADD_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      eErrorCode = _OF_I8ADD;                                              \
      if(eErrorCode != EC_NONE)                                            \
      {                                                                    \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else                                                                 \
      {                                                                    \
        *paW++ = iArg1 + iArg2;                                            \
      }                                                                    \
    }                                                                      \
  }

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// INTERVALS
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _OUT_OF_RANGE_IVY                                                 \
(                                                                         \
  (iMonths > 0 &&  iMonths > _C_IVL_MONTH_MAX ) ? EC_INTERVAL_OUT_OF_RANGE :      \
  (iMonths < 0 &&  (-1*iMonths) > _C_IVL_MONTH_MAX ) ? EC_INTERVAL_OUT_OF_RANGE : \
  EC_NONE                                                                 \
)

#define _OUT_OF_RANGE_IVD \
(                                                                         \
  (iMicros > 0 &&  iMicros > _C_IVL_USEC_MAX ) ? EC_INTERVAL_OUT_OF_RANGE :      \
  (iMicros < 0 &&  (-1*iMicros) > _C_IVL_USEC_MAX ) ? EC_INTERVAL_OUT_OF_RANGE : \
  EC_NONE                                                                 \
  )



#define _ADD_IVDIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      i8 iMicros = iArg1 + iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVD;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
                                                                           \
        wIvlResult.m_iAsI8 = 0;                                            \
                                                                           \
        if (iMicros < 0) {                                                 \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
          wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = -1*iMicros;             \
        }                                                                  \
        else {                                                             \
          wIvlResult.m_xIvl.m_bIsNeg = 0;                                  \
          wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = iMicros;                \
        }                                                                  \
        wIvlResult.m_xIvl.m_eType =                                        \
        eMacro_AddSubResultIVL[ivlArg1.m_xIvl.m_eType][ivlArg2.m_xIvl.m_eType];\
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
   }                                                                       \
 }


#define _ADD_IVYIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      i8 iMonths = iArg1 + iArg2;                                          \
      eErrorCode = _OUT_OF_RANGE_IVY;                                      \
                                                                           \
      if(eErrorCode != EC_NONE)  {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
                                                                           \
        wIvlResult.m_iAsI8 = 0;                                            \
                                                                           \
        if (iMonths < 0) {                                                 \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
          wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = -1*iMonths;             \
        }                                                                  \
        else {                                                             \
          wIvlResult.m_xIvl.m_bIsNeg = 0;                                  \
          wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = iMonths;                \
        }                                                                  \
        wIvlResult.m_xIvl.m_eType =                                        \
        eMacro_AddSubResultIVL[ivlArg1.m_xIvl.m_eType][ivlArg2.m_xIvl.m_eType];\
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
   }                                                                       \
 }

#define _DIV_IVDINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (iArg2 == 0) {                                                    \
        *paW++ = C_DATUM_NULL;                                             \
        eErrorCode = EC_DIVIDE_BY_ZERO;                                    \
      }                                                                    \
      else {                                                               \
                                                                           \
       wIvlResult.m_iAsI8 = 0;                                             \
       wIvlResult.m_xIvl.m_eType = ivlArg1.m_xIvl.m_eType;                 \
                                                                           \
       iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                        \
                                                                           \
       if ( (iArg2 < 0 && ! ivlArg1.m_xIvl.m_bIsNeg) ||                    \
            (iArg2 > 0 && ivlArg1.m_xIvl.m_bIsNeg) )                       \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
                                                                           \
       if (iArg2 < 0)                                                      \
         iArg2 = (-1) * iArg2;                                             \
                                                                           \
       d8 dMicros = (d8)iArg1 / (d8)iArg2;                                 \
       i8 iMicros = 0;                                                     \
       i8 iRound = (dMicros * 10);                                         \
       iRound %= 10;                                                       \
       if ( iRound >= 5)                                                   \
         iMicros = dMicros + 1;                                            \
       else                                                                \
         iMicros = dMicros;                                                \
                                                                           \
        wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = iMicros;                  \
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
    }                                                                      \
                                                                           \
  }

#define _DIV_IVYINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (iArg2 == 0) {                                                    \
        *paW++ = C_DATUM_NULL;                                             \
        eErrorCode = EC_DIVIDE_BY_ZERO;                                    \
      }                                                                    \
      else {                                                               \
                                                                           \
       wIvlResult.m_iAsI8 = 0;                                             \
       wIvlResult.m_xIvl.m_eType = ivlArg1.m_xIvl.m_eType;                 \
                                                                           \
       iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                        \
                                                                           \
       if ( (iArg2 < 0 && ! ivlArg1.m_xIvl.m_bIsNeg) ||                    \
            (iArg2 > 0 && ivlArg1.m_xIvl.m_bIsNeg) )                       \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
                                                                           \
       if (iArg2 < 0)                                                      \
         iArg2 = (-1) * iArg2;                                             \
                                                                           \
       i8 iMonths = iArg1 / iArg2;                                         \
                                                                           \
       wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = iMonths;                   \
       *paW++ = wIvlResult.m_iAsI8;                                        \
     }                                                                     \
   }                                                                       \
 }


#define _MUL_INTIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    iArg1 = *(--paW);                                                      \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg2.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg1 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      wIvlResult.m_iAsI8 = 0;                                              \
      wIvlResult.m_xIvl.m_eType = ivlArg2.m_xIvl.m_eType;                  \
                                                                           \
      if (iArg1 < 0 || ivlArg2.m_xIvl.m_bIsNeg)                            \
         wIvlResult.m_xIvl.m_bIsNeg = 1;                                   \
                                                                           \
      if (iArg1 < 0)                                                       \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      i8 iMicros = iArg1 * iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVD;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = iMicros;                  \
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
    }                                                                      \
  }

#define _MUL_INTIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    iArg1 = *(--paW);                                                      \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg2.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg1 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      wIvlResult.m_iAsI8 = 0;                                              \
      wIvlResult.m_xIvl.m_eType = ivlArg2.m_xIvl.m_eType;                  \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      if (iArg1 < 0 || ivlArg2.m_xIvl.m_bIsNeg)                            \
         wIvlResult.m_xIvl.m_bIsNeg = 1;                                   \
                                                                           \
      if (iArg1 < 0)                                                       \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      i8 iMonths = iArg1 * iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVY;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = iMonths;                  \
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
    }                                                                      \
  }

#define _MUL_IVDINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      wIvlResult.m_iAsI8 = 0;                                              \
      wIvlResult.m_xIvl.m_eType = ivlArg1.m_xIvl.m_eType;                  \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (iArg2 < 0 || ivlArg1.m_xIvl.m_bIsNeg)                            \
         wIvlResult.m_xIvl.m_bIsNeg = 1;                                   \
                                                                           \
      if (iArg2 < 0)                                                       \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      i8 iMicros = iArg1 * iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVD;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = iMicros;                  \
        *paW++ = wIvlResult.m_iAsI8;                                       \
      }                                                                    \
    }                                                                      \
  }

#define _MUL_IVYINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      wIvlResult.m_iAsI8 = 0;                                              \
      wIvlResult.m_xIvl.m_eType = ivlArg1.m_xIvl.m_eType;                  \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      if (iArg2 < 0 || ivlArg1.m_xIvl.m_bIsNeg)                            \
         wIvlResult.m_xIvl.m_bIsNeg = 1;                                   \
                                                                           \
      if (iArg2 < 0)                                                       \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      i8 iMonths = iArg1 * iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVY;                                      \
                                                                           \
      if(eErrorCode != EC_NONE)  {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = (u8)iMonths;              \
        *paW++ = wIvlResult.m_iAsI8;                                       \
     }                                                                     \
   }                                                                       \
  }

#define _NEG_IVD(eErrorCode)                                               \
  {                                                                        \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        ivlArg1.m_xIvl.m_bIsNeg = 0;                                       \
      else                                                                 \
        ivlArg1.m_xIvl.m_bIsNeg = 1;                                       \
                                                                           \
      *paW++ = ivlArg1.m_iAsI8;                                            \
   }                                                                       \
 }

#define _NEG_IVY(eErrorCode)                                               \
  {                                                                        \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        ivlArg1.m_xIvl.m_bIsNeg = 0;                                       \
      else                                                                 \
        ivlArg1.m_xIvl.m_bIsNeg = 1;                                       \
                                                                           \
      *paW++ = ivlArg1.m_iAsI8;                                            \
   }                                                                       \
 }

#define _SUB_IVDIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      i8 iMicros = iArg1 - iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVD;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_iAsI8 = 0;                                            \
                                                                           \
        if (iMicros < 0) {                                                 \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
          wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = -1*iMicros;             \
        }                                                                  \
        else {                                                             \
          wIvlResult.m_xIvl.m_bIsNeg = 0;                                  \
          wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros = iMicros;                \
       }                                                                   \
       wIvlResult.m_xIvl.m_eType =                                         \
        eMacro_AddSubResultIVL[ivlArg1.m_xIvl.m_eType][ivlArg2.m_xIvl.m_eType]; \
       *paW++ = wIvlResult.m_iAsI8;                                         \
     }                                                                      \
    }                                                                       \
  }



#define _SUB_IVYIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        ivlArg1.m_iAsI8 == C_DATUM_NULL ||                                 \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                \
                                                                           \
      i8 iMonths = iArg1 - iArg2;                                          \
                                                                           \
      eErrorCode = _OUT_OF_RANGE_IVY;                                      \
                                                                           \
      if (eErrorCode != EC_NONE) {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        wIvlResult.m_iAsI8 = 0;                                            \
                                                                           \
        if (iMonths < 0) {                                                 \
          wIvlResult.m_xIvl.m_bIsNeg = 1;                                  \
          wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = -1*iMonths;             \
        }                                                                  \
        else {                                                             \
          wIvlResult.m_xIvl.m_bIsNeg = 0;                                  \
          wIvlResult.m_xIvl.u.m_xIvlYM.m_uMonths = iMonths;                \
       }                                                                   \
       wIvlResult.m_xIvl.m_eType =                                         \
        eMacro_AddSubResultIVL[ivlArg1.m_xIvl.m_eType][ivlArg2.m_xIvl.m_eType]; \
       *paW++ = wIvlResult.m_iAsI8;                                         \
     }                                                                      \
    }                                                                       \
  }

// ignore NULLS
//
#define _SUM_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else if (iArg1 == C_DATUM_NULL) {                                      \
      *paW++ = iArg2;                                                      \
    }                                                                      \
    else if (iArg2 == C_DATUM_NULL) {                                      \
      *paW++ = iArg1;                                                      \
    }                                                                      \
    else {                                                                 \
      eErrorCode = _OF_I8ADD;                                              \
      if(eErrorCode != EC_NONE)  {                                         \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        *paW++ = iArg1 + iArg2;                                            \
      }                                                                    \
    }                                                                      \
  }

#define _DIV_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (iArg2 == 0) {                                                    \
         *paW++ = C_DATUM_NULL;                                            \
         eErrorCode = EC_DIVIDE_BY_ZERO;                                   \
      }                                                                    \
      else {                                                               \
        eErrorCode = _OF_I8DIV;                                            \
        if(eErrorCode != EC_NONE) {                                        \
          *paW++ = C_DATUM_NULL;                                           \
        }                                                                  \
        else {                                                             \
          *paW++ = iArg1 / iArg2;                                          \
        }                                                                  \
      }                                                                    \
    }                                                                      \
  }

//TODO: OVERFLOW/UNDERFLOW
#define _MOD_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      if (iArg2 == 0) {                                                    \
         *paW++ = C_DATUM_NULL;                                            \
         eErrorCode = EC_DIVIDE_BY_ZERO;                                   \
      }                                                                    \
      else {                                                               \
        *paW++ = iArg1 % iArg2;                                            \
      }                                                                    \
    }                                                                      \
  }

#define _MOD_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _MOD_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    bcdArg1.m_iAsI8 = *(--paW);                                            \
    bcdArg2.m_iAsI8 = *(--paW);                                            \
    *paW++ = C_DATUM_NULL;                                                 \
  }


#define _MUL_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      eErrorCode = _OF_I8MUL;                                              \
      if(eErrorCode != EC_NONE) {                                          \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else {                                                               \
        *paW++ = iArg1 * iArg2;                                            \
      }                                                                    \
    }                                                                      \
  }

#define _NEG_INT(eErrorCode)                                               \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      iArg1 = 0;                                                           \
      eErrorCode = _OF_I8SUB;                                              \
      if(eErrorCode != EC_NONE)                                            \
      {                                                                    \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else                                                                 \
      {                                                                    \
        *paW++ = -iArg2;                                                   \
      }                                                                    \
    }                                                                      \
  }


#define _SUB_INTINT(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE ||                                           \
        iArg1 == C_DATUM_NULL ||                                           \
        iArg2 == C_DATUM_NULL) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
      eErrorCode = _OF_I8SUB;                                              \
      if(eErrorCode != EC_NONE)                                            \
      {                                                                    \
        *paW++ = C_DATUM_NULL;                                             \
      }                                                                    \
      else                                                                 \
      {                                                                    \
        *paW++ = iArg1 - iArg2;                                            \
      }                                                                    \
    }                                                                      \
  }


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// TIME
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _MICROS_TO_TIME                                                    \
  {                                                                        \
                                                                           \
    xTme2.m_uHour   = (iMicros / (_C_SECS_PER_HR  * _C_1M)) % _C_HOURS_PER_DAY; \
    xTme2.m_uMinute = (iMicros % (_C_SECS_PER_HR  * _C_1M)) / (_C_SECS_PER_MIN * _C_1M);   \
    xTme2.m_uSecond = (iMicros % (_C_SECS_PER_MIN * _C_1M)) / _C_1M;       \
    xTme2.m_uMicro  = iMicros % _C_1M;                                     \
    xTme2.m_uSpare = 0;                                                    \
                                                                           \
    if (xTme2.m_uHour > 24)                                                \
      xTme2.m_uHour   = xTme2.m_uHour % 24;                                \
                                                                           \
    *paW++ = xTme2.m_iAsI8;                                                \
  }

#define _ADD_TMEIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTme1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTme1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ((xTme1.m_uHour%24)*_C_SECS_PER_HR*_C_1M) +                  \
              (xTme1.m_uMinute*_C_SECS_PER_MIN*_C_1M) +                    \
              (xTme1.m_uSecond*_C_1M) +                                    \
              xTme1.m_uMicro;                                              \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
     iArg2 %= _C_SECS_PER_DAY  * _C_1M;                                    \
     i8 iMicros = iArg1 + iArg2;                                           \
                                                                           \
    _MICROS_TO_TIME;                                                       \
  }                                                                        \
}

#define _ADD_IVDTME(eErrorCode)                                            \
  {                                                                        \
    xTme2.m_iAsI8 = *(--paW);                                              \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTme2.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ((xTme2.m_uHour%24)*_C_SECS_PER_HR*_C_1M) +                  \
              (xTme2.m_uMinute*_C_SECS_PER_MIN*_C_1M) +                    \
              (xTme2.m_uSecond*_C_1M) +                                    \
              xTme2.m_uMicro;                                              \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                                              \
      else                                                                 \
                                                                           \
     iArg1 %= _C_SECS_PER_DAY  * _C_1M;                                    \
     i8 iMicros = iArg1 + iArg2;                                           \
                                                                           \
    _MICROS_TO_TIME;                                                       \
  }                                                                        \
}

#define _SUB_TMEIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTme1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTme1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ((xTme1.m_uHour%24)*_C_SECS_PER_HR*_C_1M) +                  \
              (xTme1.m_uMinute*_C_SECS_PER_MIN*_C_1M) +                    \
              (xTme1.m_uSecond*_C_1M) +                                    \
              xTme1.m_uMicro;                                              \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
      else                                                                 \
        iArg2 %= _C_SECS_PER_DAY  * _C_1M;                                 \
                                                                           \
     if (iArg2 > iArg1)                                                    \
      iArg1 += _C_SECS_PER_DAY *  _C_1M;                                   \
                                                                           \
     i8 iMicros = iArg1 - iArg2;                                           \
    _MICROS_TO_TIME;                                                       \
  }                                                                        \
}

#define _SUB_TMETME(eErrorCode)                                            \
  {                                                                        \
    xTme2.m_iAsI8 = *(--paW);                                              \
    xTme1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTme1.m_iAsI8 == C_DATUM_NULL ||                                   \
        xTme2.m_iAsI8 == C_DATUM_NULL) {                                   \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ((xTme1.m_uHour%24)*_C_SECS_PER_HR*_C_1M) +                  \
              (xTme1.m_uMinute*_C_SECS_PER_MIN*_C_1M) +                    \
              (xTme1.m_uSecond*_C_1M) +                                    \
              xTme1.m_uMicro;                                              \
                                                                           \
      iArg2 = ((xTme2.m_uHour%24)*_C_SECS_PER_HR*_C_1M) +                  \
              (xTme2.m_uMinute*_C_SECS_PER_MIN*_C_1M) +                    \
              (xTme2.m_uSecond*_C_1M) +                                    \
              xTme2.m_uMicro;                                              \
                                                                           \
     if (iArg1 < iArg2) {                                                  \
       ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros = iArg2 - iArg1;                \
       ivlArg1.m_xIvl.m_bIsNeg = 1;                                        \
     }                                                                     \
     else {                                                                \
       ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros = iArg1 - iArg2;                \
       ivlArg1.m_xIvl.m_bIsNeg = 0;                                        \
     }                                                                     \
     ivlArg1.m_xIvl.m_eType =  IVL_HS;                                     \
                                                                           \
    *paW++ = ivlArg1.m_iAsI8;                                              \
  }                                                                        \
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// TIMESTAMP
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _ADJUST_SECS_MICROS_                                           \
{                                                                      \
  if (iMicroSecs < 0) {                                                \
     iSecs = iSecs - 1;                                                \
     iMicroSecs = _C_1M + iMicroSecs;                                  \
  }                                                                    \
  if (iMicroSecs > _C_1M) {                                            \
      iMicroSecs -= _C_1M;                                             \
      iSecs++;                                                         \
  }                                                                    \
}

#define _ADD_TSPIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTsp1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg)                                         \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      struct tm xDateTime = {0} ;                                          \
                                                                           \
      xDateTime.tm_year = xTsp1.m_uYearDelta;                              \
      xDateTime.tm_mon  = xTsp1.m_uMonth - 1;                              \
      xDateTime.tm_mday = xTsp1.m_uDay;                                    \
      xDateTime.tm_hour = xTsp1.m_uHour;                                   \
      xDateTime.tm_min  = xTsp1.m_uMinute;                                 \
      xDateTime.tm_isdst  = 0;                                             \
                                                                           \
      i8 iSecs = iArg2/_C_1M;                                              \
      i8 iMicroSecs = iArg2%_C_1M + xTsp1.m_uMicro;                        \
                                                                           \
      _ADJUST_SECS_MICROS_                                                 \
                                                                           \
      xDateTime.tm_sec  = xTsp1.m_uSecond + iSecs;                         \
      time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                 \
                                                                           \
     if (xDateTime.tm_year > C_YEAR_RANGE) {                               \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
                                                                           \
      xTsp2.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp2.m_uYearDelta = xDateTime.tm_year;                              \
      xTsp2.m_uMonth     = xDateTime.tm_mon + 1;                           \
      xTsp2.m_uDay       = xDateTime.tm_mday;                              \
      xTsp2.m_uHour      = xDateTime.tm_hour;                              \
      xTsp2.m_uMinute    = xDateTime.tm_min;                               \
      xTsp2.m_uSecond    = xDateTime.tm_sec;                               \
      xTsp2.m_uMicro     = iMicroSecs;                                     \
                                                                           \
      *paW++ = xTsp2.m_iAsI8;                                              \
  }                                                                        \
}

#define _ADD_IVDTSP(eErrorCode)                                            \
  {                                                                        \
    xTsp2.m_iAsI8 = *(--paW);                                              \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp2.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
      \
      if (ivlArg1.m_xIvl.m_bIsNeg)                                         \
        iArg1 = (-1) * iArg1;                                              \
                                                                           \
      struct tm xDateTime = {0} ;                                          \
                                                                           \
      xDateTime.tm_year = xTsp2.m_uYearDelta;                              \
      xDateTime.tm_mon  = xTsp2.m_uMonth - 1;                              \
      xDateTime.tm_mday = xTsp2.m_uDay;                                    \
      xDateTime.tm_hour = xTsp2.m_uHour;                                   \
      xDateTime.tm_min  = xTsp2.m_uMinute;                                 \
      xDateTime.tm_isdst  = 0;                                             \
                                                                           \
      i8 iSecs = iArg1/_C_1M;                                              \
      i8 iMicroSecs = iArg1%_C_1M + xTsp2.m_uMicro;                        \
                                                                           \
      _ADJUST_SECS_MICROS_                                                 \
                                                                           \
      xDateTime.tm_sec  = xTsp2.m_uSecond + iSecs;                         \
      time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                 \
                                                                           \
      xTsp1.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp1.m_uYearDelta = xDateTime.tm_year;                              \
      xTsp1.m_uMonth     = xDateTime.tm_mon + 1;                           \
      xTsp1.m_uDay       = xDateTime.tm_mday;                              \
      xTsp1.m_uHour      = xDateTime.tm_hour;                              \
      xTsp1.m_uMinute    = xDateTime.tm_min;                               \
      xTsp1.m_uSecond    = xDateTime.tm_sec;                               \
      xTsp1.m_uMicro     = iMicroSecs;                                     \
                                                                           \
      *paW++ = xTsp1.m_iAsI8;                                              \
  }                                                                        \
}


#define _ADD_TSPIVY(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTsp1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg2 = iArg2/12;                                            \
      i8 iMonth_arg2 = iArg2%12;                                           \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg2 = -1 * iYear_arg2;                                      \
        iMonth_arg2 = (-1) * iMonth_arg2;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xTsp1.m_uYearDelta + iYear_arg2;                        \
      iMonth     = xTsp1.m_uMonth + iMonth_arg2;                           \
      iDay       = xTsp1.m_uDay;                                           \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
                                                                           \
      xTsp2.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp2.m_uYearDelta = iYearDelta;                                     \
      xTsp2.m_uMonth     = iMonth;                                         \
      xTsp2.m_uDay       = iDay;                                           \
      xTsp2.m_uHour      = xTsp1.m_uHour;                                  \
      xTsp2.m_uMinute    = xTsp1.m_uMinute;                                \
      xTsp2.m_uSecond    = xTsp1.m_uSecond;                                \
      xTsp2.m_uMicro     = xTsp1.m_uMicro;                                 \
                                                                           \
      *paW++ = xTsp2.m_iAsI8;                                              \
    }                                                                      \
  }                                                                        \
}


#define _ADD_IVYTSP(eErrorCode)                                            \
  {                                                                        \
    xTsp2.m_iAsI8 = *(--paW);                                              \
    ivlArg1.m_iAsI8 = *(--paW);                                            \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp2.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg1.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg1 = ivlArg1.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg1 = iArg1/12;                                            \
      i8 iMonth_arg1 = iArg1%12;                                           \
                                                                           \
      if (ivlArg1.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg1 = -1 * iYear_arg1;                                      \
        iMonth_arg1 = (-1) * iMonth_arg1;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xTsp2.m_uYearDelta + iYear_arg1;                        \
      iMonth     = xTsp2.m_uMonth + iMonth_arg1;                           \
      iDay       = xTsp2.m_uDay;                                           \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
                                                                           \
      xTsp1.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp1.m_uYearDelta = iYearDelta;                                     \
      xTsp1.m_uMonth     = iMonth;                                         \
      xTsp1.m_uDay       = iDay;                                           \
      xTsp1.m_uHour      = xTsp2.m_uHour;                                  \
      xTsp1.m_uMinute    = xTsp2.m_uMinute;                                \
      xTsp1.m_uSecond    = xTsp2.m_uSecond;                                \
      xTsp1.m_uMicro     = xTsp2.m_uMicro;                                 \
                                                                           \
      *paW++ = xTsp1.m_iAsI8;                                              \
    }                                                                      \
  }                                                                        \
}

#define _SUB_TSPIVD(eErrorCode)                                            \
  {                                                                        \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTsp1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlDT.m_uMicros;                         \
      if ( ! ivlArg2.m_xIvl.m_bIsNeg )                                     \
        iArg2 = (-1) * iArg2;                                              \
                                                                           \
      struct tm xDateTime = {0} ;                                          \
                                                                           \
      xDateTime.tm_year = xTsp1.m_uYearDelta;                              \
      xDateTime.tm_mon  = xTsp1.m_uMonth - 1;                              \
      xDateTime.tm_mday = xTsp1.m_uDay;                                    \
      xDateTime.tm_hour = xTsp1.m_uHour;                                   \
      xDateTime.tm_min  = xTsp1.m_uMinute;                                 \
      xDateTime.tm_isdst  = 0;                                             \
                                                                           \
      i8 iSecs = iArg2/_C_1M;                                              \
      i8 iMicroSecs = iArg2%_C_1M + xTsp1.m_uMicro;                        \
      _ADJUST_SECS_MICROS_                                                 \
                                                                           \
      xDateTime.tm_sec  = xTsp1.m_uSecond + iSecs;                         \
      time_t iSecondsSincePosixEpoch = timegm(&xDateTime);                 \
                                                                           \
      if (xDateTime.tm_year > C_YEAR_RANGE) {                              \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
			                                                                     \
      xTsp2.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp2.m_uYearDelta = xDateTime.tm_year;                              \
      xTsp2.m_uMonth     = xDateTime.tm_mon + 1;                           \
      xTsp2.m_uDay       = xDateTime.tm_mday;                              \
      xTsp2.m_uHour      = xDateTime.tm_hour;                              \
      xTsp2.m_uMinute    = xDateTime.tm_min;                               \
      xTsp2.m_uSecond    = xDateTime.tm_sec;                               \
      xTsp2.m_uMicro     = iMicroSecs;                                     \
      xTsp2.m_uLocal     = _C_TSP_UTC;                                     \
                                                                           \
      *paW++ = xTsp2.m_iAsI8;                                              \
  }                                                                        \
}

#define _SUB_TSPIVY(eErrorCode)                                            \
 {                                                                         \
    ivlArg2.m_iAsI8 = *(--paW);                                            \
    xTsp1.m_iAsI8 = *(--paW);                                              \
                                                                           \
    if (eErrorCode != EC_NONE ||                                           \
        xTsp1.m_iAsI8 == C_DATUM_NULL ||                                   \
        ivlArg2.m_iAsI8 == C_DATUM_NULL) {                                 \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
      iArg2 = ivlArg2.m_xIvl.u.m_xIvlYM.m_uMonths;                         \
                                                                           \
      i8 iYear_arg2 = iArg2/12;                                            \
      i8 iMonth_arg2 = iArg2%12;                                           \
                                                                           \
      if (ivlArg2.m_xIvl.m_bIsNeg) {                                       \
        iYear_arg2 = (-1) * iYear_arg2;                                    \
        iMonth_arg2 = (-1) * iMonth_arg2;                                  \
      }                                                                    \
                                                                           \
      i8 iYearDelta;                                                       \
      i8 iMonth;                                                           \
      i8 iDay;                                                             \
      iYearDelta = xTsp1.m_uYearDelta - iYear_arg2;                        \
      iMonth     = xTsp1.m_uMonth - iMonth_arg2;                           \
      iDay       = xTsp1.m_uDay;                                           \
                                                                           \
      if (iYearDelta > C_YEAR_RANGE) {                                     \
        eErrorCode = EC_DATE_OUT_OF_RANGE;                                 \
      }                                                                    \
      else {                                                               \
        _CONVERT_TO_VALID_DATE                                             \
                                                                           \
      xTsp2.m_iAsI8 = 0;                                                   \
                                                                           \
      xTsp2.m_uYearDelta = iYearDelta;                                     \
      xTsp2.m_uMonth     = iMonth;                                         \
      xTsp2.m_uDay       = iDay;                                           \
      xTsp2.m_uHour      = xTsp1.m_uHour;                                  \
      xTsp2.m_uMinute    = xTsp1.m_uMinute;                                \
      xTsp2.m_uSecond    = xTsp1.m_uSecond;                                \
      xTsp2.m_uMicro     = xTsp1.m_uMicro;                                 \
                                                                           \
      *paW++ = xTsp2.m_iAsI8;                                              \
    }                                                                      \
  }                                                                        \
}


#define _SUB_TSPTSP(eErrorCode)                                            \
  {                                                                        \
    xTsp2.m_iAsI8 = *(--paW);                                              \
    xTsp1.m_iAsI8 = *(--paW);                                              \
                                                                           \
		if (eErrorCode != EC_NONE ||                                           \
        xTsp2.m_iAsI8 == C_DATUM_NULL ||                                   \
        xTsp1.m_iAsI8 == C_DATUM_NULL) {                                   \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    else {                                                                 \
                                                                           \
     struct tm xDateTime1 = {0} ;                                          \
                                                                           \
     struct tm xDateTime2 = {0} ;                                          \
                                                                           \
     xDateTime1.tm_year = xTsp1.m_uYearDelta;                              \
     xDateTime1.tm_mon  = xTsp1.m_uMonth - 1 ;                             \
     xDateTime1.tm_mday = xTsp1.m_uDay;                                    \
     xDateTime1.tm_hour = xTsp1.m_uHour;                                   \
     xDateTime1.tm_min  = xTsp1.m_uMinute;                                 \
     xDateTime1.tm_sec  = xTsp1.m_uSecond;                                 \
     xDateTime1.tm_isdst = 0;                                              \
                                                                           \
     time_t iSecondsSincePosixEpoch1 = timegm(&xDateTime1);                \
                                                                           \
     xDateTime2.tm_year = xTsp2.m_uYearDelta;                              \
     xDateTime2.tm_mon  = xTsp2.m_uMonth - 1;                              \
     xDateTime2.tm_mday = xTsp2.m_uDay;                                    \
     xDateTime2.tm_hour = xTsp2.m_uHour;                                   \
     xDateTime2.tm_min  = xTsp2.m_uMinute;                                 \
     xDateTime2.tm_sec  = xTsp2.m_uSecond;                                 \
     xDateTime2.tm_isdst = 0;                                              \
                                                                           \
    time_t iSecondsSincePosixEpoch2 = timegm(&xDateTime2);                 \
                                                                           \
    i8 iSeconds = iSecondsSincePosixEpoch1 - iSecondsSincePosixEpoch2;     \
                                                                           \
    wIvlResult.m_xIvl.m_eType = IVL_DS;                                    \
                                                                           \
    if (iSeconds < 0) {                                                    \
      wIvlResult.m_xIvl.m_bIsNeg = 1;                                      \
      wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros =  (-1)*iSeconds*_C_1M +      \
      (xTsp2.m_uMicro - xTsp1.m_uMicro);                                   \
      }                                                                    \
    else {                                                                 \
			wIvlResult.m_xIvl.m_bIsNeg = 0;                                      \
      wIvlResult.m_xIvl.u.m_xIvlDT.m_uMicros =  iSeconds*_C_1M +           \
      (xTsp1.m_uMicro - xTsp2.m_uMicro);                                   \
      }                                                                    \
    *paW++ = wIvlResult.m_iAsI8;                                           \
  }                                                                        \
}

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// UNKNOWN and ANY
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _ADD_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _DIV_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _MUL_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _SUB_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _SUM_ANYUNK(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    *paW++ = iArg1;                                                        \
  }


// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
//  ANY and UNKNOWN
// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#define _ADD_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _DIV_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _MUL_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _SUB_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    *paW++ = C_DATUM_NULL;                                                 \
  }

#define _SUM_UNKANY(eErrorCode)                                            \
  {                                                                        \
    iArg2 = *(--paW);                                                      \
    iArg1 = *(--paW);                                                      \
    if (eErrorCode != EC_NONE) {                                           \
      *paW++ = C_DATUM_NULL;                                               \
    }                                                                      \
    *paW++ = iArg2;                                                        \
  }

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
