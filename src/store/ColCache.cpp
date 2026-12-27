/*============================================================================*/
/* ColCache.cpp -- column cache of CRW buffers (columnar scan, phase 1)       */
/*============================================================================*/
// Next to each CRW buffer a scan has read, keep the columns it asked for as
// arrays of 8-byte cells, one per row, holding the value the CRW inflater
// puts in the cell (for a string column: the address of the string, which
// the cache keeps). A table scan whose columns are all cached
// reads the cells from the arrays instead of decoding each row (CombinedSrc
// vColCacheInflate). Index joins reach the rows of the joined table one at a
// time, by buffer number and row number, and read the same arrays.
// See doc/design/columnar-scan.md.
//
// No lock anywhere. The cache is a table of slots indexed by the number of the
// pool buffer. A slot points at a snapshot (Snap): the columns held for the
// buffer and what the buffer looked like when they were decoded. A snapshot is
// never changed once it is in its slot. Whoever needs columns the snapshot
// lacks decodes them on its own, makes a new snapshot (the old columns and the
// new ones) and puts it in the slot with a compare-and-swap; if another thread
// was faster it starts again from that thread's snapshot. Two threads that
// meet at a buffer may so decode it twice; neither waits for the other.
//
// Validity: a snapshot is used only while the write epoch (truncate), the
// generation of the slot (any change of the buffer: vColCacheDrop), the number
// of heads and the first head of the buffer are those it was built at, and the
// buffer has no deleted heads. A missing or invalid snapshot makes the reader
// use the CRW path, so results never depend on the cache.
//
// Lifetime: replaced snapshots go on a list and are freed when no Dynamic
// lives (g_nReaders): a handler reads the arrays of a snapshot for as long as
// its Dynamic lives, with nothing to pin.
#include "BASE.h"
#include "AM.hpp"
#include "IndexDef.hpp"
#include "RowCoder.hpp"
#include "HeadLine.hpp"
#include "TailLine.hpp"
#include "Crw.hpp"
#include "CrwBuffer.hpp"
#include "Row.hpp"
#include "RowSingle.hpp"
#include "RowInflator.hpp"
#include "StreamDef.hpp"
#include "Column.hpp"
#include "ClangDynamic.h"
#include "BufferPool.hpp"
#include "PoolBuffer.hpp"
#include "FileMap.hpp"
#include "ColNarrow.hpp"

#include <vector>
#include <atomic>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <unistd.h>

using namespace BASE;
using namespace STORE;

namespace {

  // the cells of one column; a string column also holds its strings, and its
  // cells point into them, as the CRW inflater's cells point into the string
  // area of the row (SI_STRAREA_ADR)
  std::atomic<i8> g_nColCacheBytes(0);

  struct ColData {
    std::vector<i8>   vCells;
    std::vector<char> vStrings;
    // the narrow copy (ColNarrow.hpp), made when a scan first asks for it
    std::once_flag    oNarrow;
    std::vector<char> vNarrow;
    ColNarrow         xNarrow;
    ~ColData() { g_nColCacheBytes.fetch_sub((i8) vNarrow.size()); }
    i8 nBytes(void) { return (i8)(vCells.size() * sizeof(i8) + vStrings.size()); }
  };

  // the results of a join constraint for the rows of a buffer (generated
  // vJoinPred_*, CombinedSrc::vJoinPred): a byte a row and one more, set when
  // they are all in
  struct JoinPred {
    u8 uId;
    unsigned char ab[1];
  };
  const int C_JOIN_PREDS = 4;

  struct Snap {
    ~Snap() { for (auto& r : apPred) free(r.load()); }
    std::atomic<JoinPred*> apPred[C_JOIN_PREDS] = {};
    std::atomic<i8> nTouch{0};    // pending (uMask 0): rows an index join asked for so far
    i8    iEpoch = 0;             // write epoch it was built at
    u8    uGen = 0;               // generation of its slot it was built at
    i8    nHeads = 0;             // heads of the buffer when built
    void* aHead0 = nullptr;       // first head of the buffer when built
    u8    uMask = 0;              // the columns it holds
    bool  bNever = false;         // not cacheable until the buffer changes
    i8    nBytes = 0;             // of its columns
    i8*   aaCells[64] = {};
    std::vector<std::shared_ptr<ColData>> vCols;   // by column; keep the arrays alive
    Snap* pNextRetired = nullptr;
  };

  // nBuilders: the threads decoding the buffer now. A change of a buffer that has no snapshot
  // and no builder has nothing to tell anybody and writes nothing here (vColCacheDrop is called
  // for every row a load appends).
  struct Slot {
    std::atomic<Snap*> pSnap;
    std::atomic<unsigned int> uGen;
    std::atomic<unsigned int> nBuilders;
  };

  const int C_PAGE_BITS = 16;
  std::atomic<Slot*> g_aapTab[(i8)1 << (32 - C_PAGE_BITS)];

  std::atomic<i8> g_iColCacheEpoch(0);
  std::atomic<i8> g_nReaders(0);
  std::atomic<Snap*> g_pRetired(nullptr);

  // the slot of a pool buffer; nullptr when bMake is false and its page was never needed
  Slot* pSlotOf(u8 uBuffer, bool bMake)
  {
    if (uBuffer >> 32)
      return nullptr;
    std::atomic<Slot*>& rPage = g_aapTab[uBuffer >> C_PAGE_BITS];
    Slot* aPage = rPage.load(std::memory_order_acquire);
    if (! aPage) {
      if (! bMake)
        return nullptr;
      Slot* aNew = new Slot[(i8)1 << C_PAGE_BITS]();
      if (rPage.compare_exchange_strong(aPage, aNew))
        aPage = aNew;
      else
        delete[] aNew;            // another thread made the page: aPage is it
    }
    return &aPage[uBuffer & (((u8)1 << C_PAGE_BITS) - 1)];
  }

  // the number of the pool buffer an address lies in; false when it is not in the pool
  bool bBufferNoOf(void* p, u8* puBuffer)
  {
    if (! gpBufferPool || ! gpBufferPool->bValidAddress(p))
      return false;
    static char* ayBase = (char*)FileMap::pToPoolBuffer(0);   // the pool does not move
    *puBuffer = (u8)((char*)p - ayBase) / C_SIZE_POOL_BUFFER;
    return true;
  }

  CrwBuffer* pCrwBufferOf(u8 uBuffer)
  {
    HeapBuffer* pHeapBuffer = reinterpret_cast<HeapBuffer*>(FileMap::pToPoolBuffer((i8)uBuffer));
    if (! pHeapBuffer)
      return nullptr;
    CrwBuffer* pCrwBuffer = reinterpret_cast<CrwBuffer*>(pHeapBuffer->aFirstChunk());
    if (! pCrwBuffer || pCrwBuffer->eGetClassNo() != CN_CRWBUFFER)
      return nullptr;
    return pCrwBuffer;
  }

  // A snapshot taken out of its slot: on the list until no Dynamic lives.
  void vRetire(Snap* pSnap)
  {
    if (! pSnap)
      return;
    Snap* pHead = g_pRetired.load();
    do
      pSnap->pNextRetired = pHead;
    while (! g_pRetired.compare_exchange_weak(pHead, pSnap));
  }

  // Frees the retired snapshots if no Dynamic lives. Whoever reads a snapshot took it from its
  // slot while it was counted in g_nReaders; the snapshots on the list left their slots before
  // the list was taken here, so a reader counted after the test below cannot hold one of them.
  void vFreeRetired(void)
  {
    if (g_nReaders.load() != 0)
      return;
    Snap* pList = g_pRetired.exchange(nullptr);
    if (! pList)
      return;
    if (g_nReaders.load() != 0) {
      while (pList) {             // somebody came in: back on the list
        Snap* pNext = pList->pNextRetired;
        vRetire(pList);
        pList = pNext;
      }
      return;
    }
    while (pList) {
      Snap* pNext = pList->pNextRetired;
      delete pList;
      pList = pNext;
    }
  }

  // byte budget of the cache: environment variable SE_COLCACHE_MB, by default
  // a quarter of the physical memory; a column that does not fit is not
  // cached (its scans keep the CRW path)
  i8 nColCacheBudget(void)
  {
    static i8 nBudget = -1;
    if (nBudget < 0) {
      const char* az = getenv("SE_COLCACHE_MB");
      if (az) {
        i8 nMB = atoll(az);
        nBudget = (nMB < 0 ? 0 : nMB) * 1024 * 1024;
      }
      else {
        long nPages = sysconf(_SC_PHYS_PAGES);
        long nPageSize = sysconf(_SC_PAGESIZE);
        nBudget = (nPages > 0 && nPageSize > 0) ? (i8)nPages * nPageSize / 4
                                                : (i8)1024 * 1024 * 1024;
      }
    }
    return nBudget;
  }

  // the narrow copy of a column of a buffer, if its cells lie close enough
  void vNarrow(ColData* p)
  {
    const i8 n = (i8) p->vCells.size();
    if (n == 0 || ! p->vStrings.empty())
      return;
    const i8* ai = p->vCells.data();
    i8 iMin = ai[0], iMax = ai[0];
    for (i8 k = 0; k < n; k++) {
      iMin = ai[k] < iMin ? ai[k] : iMin;
      iMax = ai[k] > iMax ? ai[k] : iMax;
    }
    if (iMin == C_DATUM_NULL || iMax == C_DATUM_NULL)
      return;
    // (a DECIMAL has its scale in the low 8 bits: they are the same in all)
    u8 uBits = 0;
    for (i8 k = 0; k < n; k++)
      uBits |= (u8) ai[k] - (u8) iMin;
    const int nShift = uBits ? __builtin_ctzll(uBits) : 0;
    const u8 uMax = ((u8) iMax - (u8) iMin) >> nShift;
    const int nBytes = uMax < (1ull << 8) ? 1 : uMax < (1ull << 16) ? 2 : uMax < (1ull << 32) ? 4 : 8;
    if (nBytes == 8 || g_nColCacheBytes.load() + n * nBytes > nColCacheBudget())
      return;
    p->vNarrow.resize(n * nBytes);
    char* a = p->vNarrow.data();
    for (i8 k = 0; k < n; k++) {
      const u8 u = ((u8) ai[k] - (u8) iMin) >> nShift;
      if (nBytes == 1)
        ((unsigned char*) a)[k] = (unsigned char) u;
      else if (nBytes == 2)
        ((unsigned short*) a)[k] = (unsigned short) u;
      else
        ((unsigned int*) a)[k] = (unsigned int) u;
    }
    g_nColCacheBytes.fetch_add((i8) p->vNarrow.size());
    p->xNarrow.a = a;
    p->xNarrow.iBase = iMin;
    p->xNarrow.nShift = nShift;
    p->xNarrow.nBytes = nBytes;
    p->xNarrow.bScale = uBits == 0 || nShift >= 8;
  }

  const ColNarrow* pNarrowOf(ColData* p)
  {
    std::call_once(p->oNarrow, [p] { vNarrow(p); });
    return p->xNarrow.a ? &p->xNarrow : nullptr;
  }

  bool bFixedWidth(eCT eType)
  {
    switch (eType) {
      case CT_INTEGER:
      case CT_DECIMAL:
      case CT_DATE:
      case CT_TIME:
      case CT_TIMESTAMP:
      case CT_FLOAT:
      case CT_BOOLEAN:
      case CT_CHAR:
      case CT_VARCHAR:
        return true;
      default:
        return false;
    }
  }

  // Decodes the columns in uMissing of the rows of a buffer: the cells, and the strings of a
  // string column with the cells pointing into them. Touches nothing of the cache: no lock.
  void vDecodeCols(CrwBuffer* pCrwBuffer, StreamDef* pStreamDef, i8 nHeads, u8 uMissing,
                   std::vector<std::shared_ptr<ColData>>& vNew)
  {
    i8 nColumns = pStreamDef->nColumns();
    vNew.assign(nColumns, nullptr);
    std::vector<std::vector<i8>> vStrOfs(nColumns);
    for (i8 i_Col = 0; i_Col < nColumns && i_Col < 64; i_Col++)
      if (uMissing & ((u8)1 << i_Col)) {
        vNew[i_Col] = std::make_shared<ColData>();
        vNew[i_Col]->vCells.resize(nHeads);
      }
    HV_RowSingle hvRowSingle(pStreamDef);
    for (i8 i_Crw = 0; i_Crw < nHeads; i_Crw++) {
      Crw* aCrw = (Crw*)pCrwBuffer->aGetHead(i_Crw);
      RowInflator::vInflate_AllColumns_into_RowSingle(hvRowSingle, aCrw);
      Row* pRow = hvRowSingle->pRowCurrent();
      for (i8 i_Col = 0; i_Col < nColumns && i_Col < 64; i_Col++) {
        if (! (uMissing & ((u8)1 << i_Col)))
          continue;
        eCT eType = pStreamDef->pGetColumn(i_Col)->eColumnType();
        if (eType == CT_VARCHAR || eType == CT_CHAR) {
          // the offset in the strings for now, the address once they are all in
          if (pRow->bIsColNull(i_Col)) {
            vNew[i_Col]->vCells[i_Crw] = C_DATUM_NULL;
            vStrOfs[i_Col].push_back(-1);
          }
          else {
            const char* az = (const char*)pRow->szColVal_ofs(i_Col)->azChar();
            size_t n = strlen(az) + 1;
            std::vector<char>& rStrings = vNew[i_Col]->vStrings;
            vStrOfs[i_Col].push_back((i8)rStrings.size());
            rStrings.insert(rStrings.end(), az, az + n);
          }
        }
        else
          vNew[i_Col]->vCells[i_Crw] = ((i8*)hvRowSingle->ayCellArray())[i_Col];
      }
    }
    for (i8 i_Col = 0; i_Col < nColumns && i_Col < 64; i_Col++) {
      if (! (uMissing & ((u8)1 << i_Col)))
        continue;
      if (! vStrOfs[i_Col].empty()) {
        char* azBase = vNew[i_Col]->vStrings.data();
        for (i8 i_Crw = 0; i_Crw < nHeads; i_Crw++)
          if (vStrOfs[i_Col][i_Crw] >= 0)
            vNew[i_Col]->vCells[i_Crw] = (i8)(azBase + vStrOfs[i_Col][i_Crw]);
      }
    }
  }

  // is the snapshot the one of the buffer as it is now?
  inline bool bCurrent(Snap* pSnap, Slot* pSlot, i8 nHeads, void* aHead0)
  {
    return pSnap && pSnap->iEpoch == g_iColCacheEpoch.load(std::memory_order_relaxed) &&
           pSnap->uGen == pSlot->uGen.load(std::memory_order_acquire) &&
           pSnap->nHeads == nHeads && pSnap->aHead0 == aHead0;
  }

  // The snapshot of the buffer with the columns in uMask, decoding those it lacks; nullptr when
  // they cannot be cached (deleted heads, a type that is not 8 bytes wide, the budget) or the
  // buffer changed meanwhile. bJoin (an index join asks, row by row): a buffer that cannot be
  // cached gets a snapshot that says so, and one that says so is believed.
  // The caller is counted in g_nReaders.
  Snap* pBuild(Slot* pSlot, CrwBuffer* pCrwBuffer, u8 uMask, bool bJoin)
  {
    struct Builder {              // counted while it reads the buffer (see Slot)
      Slot* p;
      Builder(Slot* pS) : p(pS) { p->nBuilders.fetch_add(1); }
      ~Builder() { p->nBuilders.fetch_sub(1); }
    } oBuilder(pSlot);

    for (int nTry = 0; nTry < 8; nTry++) {
      u8 uGen = pSlot->uGen.load();
      i8 iEpoch = g_iColCacheEpoch.load();
      Snap* pOld = pSlot->pSnap.load();

      RowNub* pNub = pCrwBuffer->pRowTray()->pNub();
      StreamDef* pStreamDef = pNub->pDesc();
      i8 nHeads = pNub->nHeads();
      void* aHead0 = nHeads > 0 ? (void*)pCrwBuffer->aGetHead(0) : nullptr;
      bool bOldCurrent = pOld && pOld->iEpoch == iEpoch && pOld->uGen == uGen &&
                         pOld->nHeads == nHeads && pOld->aHead0 == aHead0;
      if (bOldCurrent && (pOld->uMask & uMask) == uMask)
        return pOld;
      if (bOldCurrent && pOld->bNever && bJoin)
        return nullptr;

      u8 uHave = bOldCurrent ? pOld->uMask : 0;
      u8 uMissing = uMask & ~uHave;
      bool bCacheable = pNub->nHeadsDeleted() == 0 && pStreamDef && nHeads > 0;
      if (bCacheable) {
        i8 nColumns = pStreamDef->nColumns();
        for (i8 i_Col = 0; i_Col < 64 && bCacheable; i_Col++)
          if ((uMask & ((u8)1 << i_Col)) &&
              (i_Col >= nColumns || ! bFixedWidth(pStreamDef->pGetColumn(i_Col)->eColumnType())))
            bCacheable = false;
      }
      if (bCacheable &&
          g_nColCacheBytes.load() + nHeads * 8 * __builtin_popcountll(uMissing) > nColCacheBudget())
        bCacheable = false;
      if (! bCacheable && ! bJoin)
        return nullptr;

      Snap* pNew = new Snap;
      pNew->iEpoch = iEpoch;
      pNew->uGen = uGen;
      pNew->nHeads = nHeads;
      pNew->aHead0 = aHead0;
      if (bOldCurrent) {          // what the buffer already has stays
        pNew->uMask = pOld->uMask;
        pNew->vCols = pOld->vCols;
        pNew->nBytes = pOld->nBytes;
        for (i8 i_Col = 0; i_Col < 64; i_Col++)
          pNew->aaCells[i_Col] = pOld->aaCells[i_Col];
      }
      if (! bCacheable)
        pNew->bNever = true;
      else {
        std::vector<std::shared_ptr<ColData>> vNew;
        vDecodeCols(pCrwBuffer, pStreamDef, nHeads, uMissing, vNew);
        if (pNew->vCols.size() < vNew.size())
          pNew->vCols.resize(vNew.size());
        for (i8 i_Col = 0; i_Col < (i8)vNew.size() && i_Col < 64; i_Col++)
          if (vNew[i_Col]) {
            pNew->vCols[i_Col] = vNew[i_Col];
            pNew->aaCells[i_Col] = vNew[i_Col]->vCells.data();
            pNew->uMask |= (u8)1 << i_Col;
            pNew->nBytes += vNew[i_Col]->nBytes();
          }
      }

      Snap* pExpected = pOld;
      if (! pSlot->pSnap.compare_exchange_strong(pExpected, pNew)) {
        delete pNew;              // another thread put one in meanwhile: start again from it
        continue;
      }
      g_nColCacheBytes.fetch_add(pNew->nBytes - (pOld ? pOld->nBytes : 0));
      vRetire(pOld);
      // the buffer changed while it was decoded: nobody takes this snapshot (bCurrent), the
      // next one to ask builds another
      if (pSlot->uGen.load() != uGen || g_iColCacheEpoch.load() != iEpoch)
        return nullptr;
      if (pNew->bNever || (pNew->uMask & uMask) != uMask)
        return nullptr;
      return pNew;
    }
    return nullptr;
  }
}

namespace STORE {

  // counts the changes of table data (every hook of CrwBuffer.cpp that drops
  // a buffer's entry, and truncate) and of the catalogue (a Table or an Index
  // made or deleted): a cached statement is as old as the count it was
  // compiled at (Steps_SqlCompiler.cpp)
  // The count moves only when it was read since it last moved: what was made at a value has to
  // be told from what is made after the next change, and a change nobody looked between needs
  // no new value. A load appends hundreds of millions of rows and nobody reads the count
  // meanwhile; with one increment per row every loading thread wrote the same cache line.
  // (Read: say so first, then read. Change: move only if somebody said so.)
  std::atomic<i8> g_iDataEpoch(0);
  std::atomic<bool> g_bDataEpochRead(true);
  i8 iColCacheDataEpoch(void)
  {
    for (;;) {
      if (! g_bDataEpochRead.load(std::memory_order_seq_cst))
        g_bDataEpochRead.store(true, std::memory_order_seq_cst);
      i8 iEpoch = g_iDataEpoch.load(std::memory_order_seq_cst);
      // still said so after the read: the next change moves the count. (A change that took the
      // mark between the two lines above has moved it or is about to, after this value or not:
      // read again.)
      if (g_bDataEpochRead.load(std::memory_order_seq_cst))
        return iEpoch;
    }
  }
  inline void vDataChanged(void)
  {
    if (g_bDataEpochRead.load(std::memory_order_seq_cst)) {
      g_bDataEpochRead.store(false, std::memory_order_seq_cst);
      g_iDataEpoch.fetch_add(1, std::memory_order_seq_cst);
    }
  }
  // a table or an index was made or dropped
  void vColCacheCatalogueChanged(void) { vDataChanged(); }

  // A CRW buffer was made, changed, paged in or freed: what the cache holds of it goes.
  void vColCacheDrop(void* pCrwBuffer)
  {
    vDataChanged();
    u8 uBuffer;
    if (! bBufferNoOf(pCrwBuffer, &uBuffer))
      return;
    Slot* pSlot = pSlotOf(uBuffer, false);
    if (! pSlot)
      return;                     // no buffer near this one was ever cached
    if (! pSlot->pSnap.load() && ! pSlot->nBuilders.load())
      return;                     // nothing cached for this buffer, nobody decoding it
    pSlot->uGen.fetch_add(1);
    Snap* pOld = pSlot->pSnap.exchange(nullptr);
    if (pOld) {
      g_nColCacheBytes.fetch_sub(pOld->nBytes);
      vRetire(pOld);
      vFreeRetired();
    }
  }

  // Drops the whole cache (truncate).
  void vColCacheBumpEpoch(void)
  {
    vDataChanged();
    g_iColCacheEpoch++;           // snapshots built before now are not taken any more
    for (i8 i_Page = 0; i_Page < ((i8)1 << (32 - C_PAGE_BITS)); i_Page++) {
      Slot* aPage = g_aapTab[i_Page].load();
      if (! aPage)
        continue;
      for (i8 i = 0; i < ((i8)1 << C_PAGE_BITS); i++) {
        if (! aPage[i].pSnap.load(std::memory_order_relaxed))
          continue;
        Snap* pOld = aPage[i].pSnap.exchange(nullptr);
        if (pOld) {
          g_nColCacheBytes.fetch_sub(pOld->nBytes);
          vRetire(pOld);
        }
      }
    }
    vFreeRetired();
  }

  // Dynamic counts the handlers that may read snapshots.
  void vColCacheJoinReaderEnter(void) { g_nReaders.fetch_add(1); }
  void vColCacheJoinReaderLeave(void)
  {
    if (g_nReaders.fetch_sub(1) == 1)
      vFreeRetired();
  }

  // The cells of column iCol of a CRW buffer, built if missing; nullptr when
  // it cannot be cached (deleted heads, not 8 bytes wide, the budget). *ppPin
  // keeps the array alive until vColCacheUnpin, whatever happens to the cache
  // meanwhile. For a hash join that scans the joined table's key column.
  const i8* aColCacheColumn(void* pCrwBuffer, i8 iCol, void** ppPin)
  {
    if (iCol < 0 || iCol >= 64)
      return nullptr;
    u8 uBuffer;
    if (! bBufferNoOf(pCrwBuffer, &uBuffer) || pCrwBufferOf(uBuffer) != (CrwBuffer*)pCrwBuffer)
      return nullptr;
    Slot* pSlot = pSlotOf(uBuffer, true);
    if (! pSlot)
      return nullptr;
    const i8* aiCells = nullptr;
    vColCacheJoinReaderEnter();   // the snapshot stays while its column is taken
    Snap* pSnap = pBuild(pSlot, (CrwBuffer*)pCrwBuffer, (u8)1 << iCol, false);
    if (pSnap && iCol < (i8)pSnap->vCols.size() && pSnap->vCols[iCol]) {
      auto* pPin = new std::shared_ptr<ColData>(pSnap->vCols[iCol]);
      *ppPin = pPin;
      aiCells = (*pPin)->vCells.data();
    }
    vColCacheJoinReaderLeave();
    return aiCells;
  }

  const ColNarrow* pColCacheNarrow(void* pPin)
  {
    return pPin ? pNarrowOf(((std::shared_ptr<ColData>*) pPin)->get()) : nullptr;
  }

  void vColCacheUnpin(void* pPin)
  {
    delete (std::shared_ptr<ColData>*) pPin;
  }
}

/*----------------------------------------------------------------------------*/
/* point m_aaColCache[c] at the cached cells of each column c in uColMask of  */
/* the CRW buffer being scanned; decoding the missing ones in one pass over   */
/* the rows. Returns false (CRW path) if a column cannot be cached.          */
/*----------------------------------------------------------------------------*/
extern "C" i8 iExtern_ColCache(void* aDynamic, u8 uColMask)
{
  Dynamic_T* aDynamicT = (Dynamic_T*)aDynamic;
  CrwBuffer* pCrwBuffer = (CrwBuffer*)aDynamicT->m_pCrwBuffer;
  if (! pCrwBuffer || ! uColMask)
    return 0;
  u8 uBuffer;
  if (! bBufferNoOf((void*)pCrwBuffer, &uBuffer))
    return 0;
  Slot* pSlot = pSlotOf(uBuffer, true);
  if (! pSlot)
    return 0;

  Snap* pSnap = pSlot->pSnap.load(std::memory_order_acquire);
  RowNub* pNub = pCrwBuffer->pRowTray()->pNub();
  i8 nHeads = pNub->nHeads();
  if (! (pSnap && (pSnap->uMask & uColMask) == uColMask && nHeads > 0 &&
         pNub->nHeadsDeleted() == 0 &&
         bCurrent(pSnap, pSlot, nHeads, (void*)pCrwBuffer->aGetHead(0)))) {
    if (pCrwBufferOf(uBuffer) != pCrwBuffer)
      return 0;                   // not the table buffer of this pool buffer
    pSnap = pBuild(pSlot, pCrwBuffer, uColMask, false);
    if (! pSnap)
      return 0;
  }
  // (the arrays live as long as this Dynamic: see vFreeRetired)
  for (i8 i_Col = 0; i_Col < 64; i_Col++)
    if (uColMask & ((u8)1 << i_Col))
      aDynamicT->m_aaColCache[i_Col] = pSnap->aaCells[i_Col];
  aDynamicT->m_aColCacheSnap = pSnap;
  return 1;
}

/*----------------------------------------------------------------------------*/
/* tests of a scan on cached columns, a buffer at a time                      */
/*----------------------------------------------------------------------------*/
// The loops are compiled for AVX2 too and taken where the processor has it:
// the compiler makes vector compares of them.
namespace {
#define KERNEL(name, params, args, body)                                                                      \
  template <class T> static inline __attribute__((always_inline)) void name##_body params body                \
  template <class T> __attribute__((target("avx2"), optimize("O3"), noinline)) void name##_avx2 params { name##_body<T> args; } \
  template <class T> __attribute__((optimize("O3"), noinline)) void name##_any params { name##_body<T> args; } \
  template <class T> void name params { if (g_bAvx2) name##_avx2<T> args; else name##_any<T> args; }

  const bool g_bAvx2 = __builtin_cpu_supports("avx2");

  // in [uLo, uLo + uSpan]
  KERNEL(vRangeOf, (const T* __restrict a, i8 n, T uLo, T uSpan, bool bFirst, unsigned char* __restrict ab), (a, n, uLo, uSpan, bFirst, ab), {
    if (bFirst)
      for (i8 k = 0; k < n; k++)
        ab[k] = (unsigned char) ((T) (a[k] - uLo) <= uSpan);
    else
      for (i8 k = 0; k < n; k++)
        ab[k] &= (unsigned char) ((T) (a[k] - uLo) <= uSpan);
  })

  // cells of 8 bytes: in [iLo, iHi] and not NULL
  KERNEL(vRangeCells, (const T* __restrict a, i8 n, i8 iLo, i8 iHi, bool bFirst, unsigned char* __restrict ab), (a, n, iLo, iHi, bFirst, ab), {
    if (bFirst)
      for (i8 k = 0; k < n; k++)
        ab[k] = (unsigned char) ((a[k] != C_DATUM_NULL) & (a[k] >= iLo) & (a[k] <= iHi));
    else
      for (i8 k = 0; k < n; k++)
        ab[k] &= (unsigned char) ((a[k] != C_DATUM_NULL) & (a[k] >= iLo) & (a[k] <= iHi));
  })

  // a[k] + iAdd < b[k] (offsets of one or two bytes from two bases)
  KERNEL(vLessOf, (const T* __restrict a, const T* __restrict b, i8 n, int iAdd, bool bFirst, unsigned char* __restrict ab), (a, b, n, iAdd, bFirst, ab), {
    if (bFirst)
      for (i8 k = 0; k < n; k++)
        ab[k] = (unsigned char) ((int) a[k] + iAdd < (int) b[k]);
    else
      for (i8 k = 0; k < n; k++)
        ab[k] &= (unsigned char) ((int) a[k] + iAdd < (int) b[k]);
  })

  KERNEL(vLessCells, (const T* __restrict a, const T* __restrict b, i8 n, bool bEqual, bool bFirst, unsigned char* __restrict ab), (a, b, n, bEqual, bFirst, ab), {
    for (i8 k = 0; k < n; k++) {
      const unsigned char x = (unsigned char) ((a[k] != C_DATUM_NULL) & (b[k] != C_DATUM_NULL) & ((a[k] < b[k]) | (bEqual & (a[k] == b[k]))));
      ab[k] = bFirst ? x : ab[k] & x;
    }
  })
#undef KERNEL

  template <class T> void vRangeNarrow(const ColNarrow& x, i8 n, u8 uLo, u8 uHi, bool bFirst, unsigned char* ab)
  {
    vRangeOf<T>((const T*) x.a, n, (T) uLo, (T) (uHi - uLo), bFirst, ab);
  }
}

// The literals of a range of a DECIMAL as cells of scale iScale (mantissa and
// scale are the upper 56 and the lower 8 bits), so that a cell is in the range
// when it lies between them as an integer. False: a literal has more digits.
static bool bDecimalRange(i8 iScale, bool bAbove, bool bBelow, i8& riLo, i8& riHi)
{
  auto bCell = [iScale](i8& ri, i8 iAdd) {
    __int128 i = ri >> 8;
    i8 n = iScale - (ri & 0xFF);
    if (n < 0 || n > 17)
      return false;
    for (; n > 0; n--)
      i *= 10;
    i += iAdd;
    if (i > ((__int128) 1 << 54) || i < -((__int128) 1 << 54))
      return false;
    ri = (i8) ((u8) (i8) i << 8 | (u8) iScale);
    return true;
  };
  return (riLo == C_DATUM_NULL + 1 || bCell(riLo, bAbove ? 1 : 0)) &&
         (riHi == 0x7FFFFFFFFFFFFFFFll || bCell(riHi, bBelow ? -1 : 0));
}

namespace STORE {
  void vMaskRange(const ColNarrow* pNarrow, const i8* aiCells, i8 nRows, i8 iLo, i8 iHi, bool bFirst, unsigned char* abMask)
  {
    if (! pNarrow) {
      vRangeCells<i8>(aiCells, nRows, iLo, iHi, bFirst, abMask);
      return;
    }
    // the range as offsets: the least one at or above iLo, the greatest at or
    // below iHi
    const ColNarrow& x = *pNarrow;
    const u8 uMax = x.nBytes == 4 ? 0xFFFFFFFFull : (1ull << (8 * x.nBytes)) - 1;
    const __int128 iFrom = (__int128) iLo - x.iBase, iTo = (__int128) iHi - x.iBase;
    const __int128 iUnit = (__int128) 1 << x.nShift;
    __int128 uLo = iFrom <= 0 ? 0 : (iFrom + iUnit - 1) >> x.nShift;
    __int128 uHi = iTo < 0 ? -1 : iTo >> x.nShift;
    if (uHi > (__int128) uMax)
      uHi = uMax;
    if (uLo > uHi) {
      memset(abMask, 0, nRows);
      return;
    }
    if (x.nBytes == 1)
      vRangeNarrow<unsigned char>(x, nRows, (u8) uLo, (u8) uHi, bFirst, abMask);
    else if (x.nBytes == 2)
      vRangeNarrow<unsigned short>(x, nRows, (u8) uLo, (u8) uHi, bFirst, abMask);
    else
      vRangeNarrow<unsigned int>(x, nRows, (u8) uLo, (u8) uHi, bFirst, abMask);
  }
}

// The rows of the buffer being scanned that pass nTests tests on cached
// columns, to aiSel (at most 65536 rows a buffer); their number. A test is
// five numbers: kind (0: column iA is in [iLo, iHi], 1: iA < iB, 2: iA <= iB),
// iA, iB, iLo, iHi; none passes a NULL; kind 3: iA is a DECIMAL column, iLo and
// iHi are literals with scales of their own, iB & 1: above iLo, & 2: below iHi;
// -1 when its cells do not all have one scale). Called by the filter of a scan
// (CombinedSrc::vVecFilter) after iExtern_ColCache has found the columns.
extern "C" i8 nExtern_VecSelect(void* aDynamic, i8 nRows, unsigned short* aiSel, i8 nTests, const i8* aiTest)
{
  static thread_local unsigned char abMask[65536 + 8];
  Dynamic_T* aDynamicT = (Dynamic_T*) aDynamic;
  Snap* pSnap = (Snap*) aDynamicT->m_aColCacheSnap;
  for (i8 t = 0; t < nTests; t++, aiTest += 5) {
    const i8 iA = aiTest[1], iB = aiTest[2];
    const ColNarrow* pA = pNarrowOf(pSnap->vCols[iA].get());
    if (aiTest[0] == 3) {
      i8 iLo = aiTest[3], iHi = aiTest[4];
      if (! pA || ! pA->bScale || ! bDecimalRange(pA->iBase & 0xFF, (iB & 1) != 0, (iB & 2) != 0, iLo, iHi))
        return -1;
      vMaskRange(pA, pSnap->aaCells[iA], nRows, iLo, iHi, t == 0, abMask);
      continue;
    }
    if (aiTest[0] == 0) {
      vMaskRange(pA, pSnap->aaCells[iA], nRows, aiTest[3], aiTest[4], t == 0, abMask);
      continue;
    }
    const ColNarrow* pB = pNarrowOf(pSnap->vCols[iB].get());
    const bool bEqual = aiTest[0] == 2;
    if (pA && pB && pA->nBytes == pB->nBytes && pA->nBytes <= 2 && pA->nShift == 0 && pB->nShift == 0) {
      // a + base of a < b + base of b, both offsets below 65536
      __int128 iAdd = (__int128) pA->iBase - pB->iBase - (bEqual ? 1 : 0);
      iAdd = iAdd > 100000 ? 100000 : iAdd < -100000 ? -100000 : iAdd;
      if (pA->nBytes == 1)
        vLessOf<unsigned char>((const unsigned char*) pA->a, (const unsigned char*) pB->a, nRows, (int) iAdd, t == 0, abMask);
      else
        vLessOf<unsigned short>((const unsigned short*) pA->a, (const unsigned short*) pB->a, nRows, (int) iAdd, t == 0, abMask);
    }
    else
      vLessCells<i8>(pSnap->aaCells[iA], pSnap->aaCells[iB], nRows, bEqual, t == 0, abMask);
  }
  memset(abMask + nRows, 0, 8);
  i8 nIn = 0;
  for (i8 k = 0; k < nRows; k++)
    nIn += abMask[k];
  i8 nSel = 0;
  if (4 * nIn < nRows)
    // few: eight rows at a time, most of them nothing
    for (i8 k = 0; k < nRows; k += 8) {
      u8 u;
      memcpy(&u, abMask + k, 8);
      for (; u; u &= u - 1)
        aiSel[nSel++] = (unsigned short) (k + (__builtin_ctzll(u) >> 3));
    }
  else
    for (i8 k = 0; k < nRows; k++) {
      aiSel[nSel] = (unsigned short) k;
      nSel += abMask[k];
    }
  return nSel;
}

/*============================================================================*/
/* index joins: the cells of a row reached by buffer and row number          */
/*============================================================================*/
// A buffer is cached for joins only once its rows have been asked for often
// enough (nTouchToBuild): a selective join that reads a few rows of many
// buffers would otherwise decode whole buffers for them.
namespace {

  i8 nTouchToBuild(i8 nHeads) { return nHeads / 16 > 16 ? nHeads / 16 : 16; }

  i8** aaJoinSlow(u8 uBuffer, i8 iItem, u8 uMask)
  {
    CrwBuffer* pCrwBuffer = pCrwBufferOf(uBuffer);
    if (! pCrwBuffer)
      return nullptr;
    Slot* pSlot = pSlotOf(uBuffer, true);
    if (! pSlot)
      return nullptr;
    Snap* pSnap = pSlot->pSnap.load();
    RowNub* pNub = pCrwBuffer->pRowTray()->pNub();
    i8 nHeads = pNub->nHeads();
    void* aHead0 = nHeads > 0 ? (void*)pCrwBuffer->aGetHead(0) : nullptr;

    if (! bCurrent(pSnap, pSlot, nHeads, aHead0)) {
      // first rows of this buffer (or it changed): count them before building
      Snap* pNew = new Snap;
      pNew->iEpoch = g_iColCacheEpoch.load();
      pNew->uGen = pSlot->uGen.load();
      pNew->nHeads = nHeads;
      pNew->aHead0 = aHead0;
      pNew->nTouch.store(1);
      Snap* pExpected = pSnap;
      if (pSlot->pSnap.compare_exchange_strong(pExpected, pNew)) {
        if (pSnap) {
          g_nColCacheBytes.fetch_sub(pSnap->nBytes);
          vRetire(pSnap);
        }
      }
      else
        delete pNew;
      return nullptr;
    }
    if ((pSnap->uMask & uMask) == uMask && iItem < pSnap->nHeads)
      return pSnap->aaCells;
    if (pSnap->bNever)
      return nullptr;
    if (pSnap->uMask == 0 && pSnap->nTouch.load() < nTouchToBuild(nHeads))
      return nullptr;

    // the columns asked for and those the snapshot holds
    Snap* pNew = pBuild(pSlot, pCrwBuffer, uMask | pSnap->uMask, true);
    if (pNew && (pNew->uMask & uMask) == uMask && iItem < pNew->nHeads)
      return pNew->aaCells;
    return nullptr;
  }
}

/*----------------------------------------------------------------------------*/
/* the arrays of the cached columns of buffer uBuffer if they hold the columns*/
/* in uMask and row iItem, else nullptr (decode the row).                     */
/*----------------------------------------------------------------------------*/
extern "C" void* aExtern_ColCacheJoin(i8 iBuffer, i8 iItem, u8 uMask)
{
  u8 uBuffer = (u8)iBuffer;
  Slot* pSlot = pSlotOf(uBuffer, false);
  Snap* pSnap = pSlot ? pSlot->pSnap.load(std::memory_order_acquire) : nullptr;
  if (pSnap && pSnap->iEpoch == g_iColCacheEpoch.load(std::memory_order_relaxed) &&
      pSnap->uGen == pSlot->uGen.load(std::memory_order_relaxed)) {
    if ((pSnap->uMask & uMask) == uMask && iItem < pSnap->nHeads)
      return pSnap->aaCells;
    if (pSnap->bNever)
      return nullptr;
    if (pSnap->uMask == 0 &&
        pSnap->nTouch.fetch_add(1, std::memory_order_relaxed) + 1 < nTouchToBuild(pSnap->nHeads))
      return nullptr;
  }
  if (uBuffer >> 32)
    return nullptr;
  return aaJoinSlow(uBuffer, iItem, uMask);
}

// The bytes of a join constraint for the rows of a CRW buffer (see JoinPred):
// kept with the buffer's snapshot, made empty the first time a constraint
// asks; *pnRows the rows. nullptr: no snapshot, or no slot left.
extern "C" unsigned char* aExtern_ColCacheJoinPred(i8 iBuffer, u8 uPredId, i8* pnRows)
{
  u8 uBuffer = (u8)iBuffer;
  Slot* pSlot = pSlotOf(uBuffer, false);
  Snap* pSnap = pSlot ? pSlot->pSnap.load(std::memory_order_acquire) : nullptr;
  if (! pSnap || pSnap->uMask == 0 || pSnap->iEpoch != g_iColCacheEpoch.load(std::memory_order_relaxed) ||
      pSnap->uGen != pSlot->uGen.load(std::memory_order_relaxed))
    return nullptr;
  *pnRows = pSnap->nHeads;
  for (int i = 0; i < C_JOIN_PREDS; i++) {
    JoinPred* p = pSnap->apPred[i].load(std::memory_order_acquire);
    if (p && p->uId == uPredId)
      return p->ab;
    if (! p) {
      JoinPred* pNew = (JoinPred*) calloc(1, sizeof(JoinPred) + (size_t) pSnap->nHeads + 1);
      if (! pNew)
        return nullptr;
      pNew->uId = uPredId;
      JoinPred* pNull = nullptr;
      if (pSnap->apPred[i].compare_exchange_strong(pNull, pNew, std::memory_order_acq_rel))
        return pNew->ab;
      free(pNew);
      if (pNull->uId == uPredId)
        return pNull->ab;
    }
  }
  return nullptr;
}
