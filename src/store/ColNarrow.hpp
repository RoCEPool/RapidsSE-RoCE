#pragma once
/*============================================================================*/
/* ColNarrow.hpp -- narrow copies of cached columns for scan predicates       */
/*============================================================================*/
// A cell of the column cache takes 8 bytes. The cells of one buffer of a
// column lie close together: a date needs 2 bytes, a discount 1, a key 4, as
// an offset from the least cell of the buffer. What a scan tests for every
// row reads such a copy; what it takes from the rows that pass reads the
// cells. See doc/design/columnar-scan.md, 2.5.
#include "BASE.h"

namespace STORE {

  // cell k is iBase + ((i8) a[k] << nShift), a: unsigned integers of nBytes
  // bytes. No cell is NULL.
  struct ColNarrow {
    const void* a = nullptr;
    i8  iBase = 0;
    int nShift = 0;
    int nBytes = 0;                    // 1, 2 or 4
    bool bScale = false;               // the low 8 bits are the same in all cells
  };

  // the cells of a column as the readers of single rows see them
  template <class T> struct ColCells {
    const T* a;
    i8 iBase;
    int nShift;
    i8 operator[](i8 k) const { return iBase + (i8) ((u8) a[k] << nShift); }
  };
  template <> struct ColCells<i8> {
    const i8* a;
    i8 iBase;
    int nShift;
    i8 operator[](i8 k) const { return a[k]; }
  };

  // of the column that aColCacheColumn has pinned: made the first time, null
  // when its cells do not fit (NULLs, strings, too far apart) or the budget of
  // the cache is used up
  const ColNarrow* pColCacheNarrow(void* pPin);

  // abMask[k] = (first ? 1 : abMask[k]) & the cell is in [iLo, iHi] and not NULL
  void vMaskRange(const ColNarrow* pNarrow, const i8* aiCells, i8 nRows, i8 iLo, i8 iHi, bool bFirst, unsigned char* abMask);
}
