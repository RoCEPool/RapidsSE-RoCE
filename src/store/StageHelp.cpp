/*============================================================================*/
/* StageHelp.cpp -- idle threads help with the work of a stage                */
/*============================================================================*/

#include "BASE.h"
#include "StageHelp.hpp"

#include "AM.hpp"
#include "MY.hpp"
#include "CrwBuffer.hpp"
#include "Dynamic.hpp"
#include "LogicUnit.hpp"
#include "Pot.hpp"
#include "Tub.hpp"
#include "Task.hpp"
#include "LglPtnMap.hpp"

extern "C" void vExtern_GbyMerge(void* aDstT, void* aSrcT, void* aRest);
extern "C" i8 iExtern_GbyGroups(void* aT);
namespace STORE { i8 iColCacheDataEpoch(void); }

#include <thread>
#include <vector>
#include <chrono>

/*----------------------------------------------------------------------------*/
/* The pool: one thread per hardware thread of the machine, made when a stage */
/* first asks for help. They sleep while no stage does. A thread comes to a   */
/* stage only while fewer threads run stage code than the machine has, and    */
/* goes after the piece at hand when there are more: help is given out of     */
/* what is idle, it does not compete with the partitions.                     */
/*----------------------------------------------------------------------------*/
namespace {
  // A helper's groups go into the partition's table one after the other: about
  // 0.3 us each when the table is large. Helpers stop when their rows cost
  // less than C_GROUP_NS for each group they make, and the keys already repeat
  // (with one row for each group so far, later rows may still fall into the
  // same groups). Few groups never matter.
  const i8 C_GROUPS_MANY = 16384;
  const i8 C_GROUP_NS = 1000;

  struct Pool
  {
    std::mutex oLock;                  // vpOpen, bStarted
    std::condition_variable oWake;
    std::vector<STORE::StageHelp*> vpOpen;
    bool bStarted = false;
    bool bWatched = false;             // a thread looks every half millisecond whether there is room
    std::atomic<i8> nBusy{0};
    i8 nThreads = 0;

    Pool()
    {
      nThreads = (i8) std::thread::hardware_concurrency();
      const char* az = getenv("SE_STAGE_HELPERS");
      if (az && az[0])
        nThreads = atoll(az);
    }
  };

  // (never destroyed: its threads run until the process ends)
  Pool* gpPool = new Pool;

  // the stage with the most pieces left for each thread already on it; null
  // when none has enough. oLock is held.
  STORE::StageHelp* pChoose(void)
  {
    STORE::StageHelp* pBest = nullptr;
    i8 nBest = 0;
    for (STORE::StageHelp* p : gpPool->vpOpen) {
      if (p->nIn >= p->nMaxIn)
        continue;
      i8 nLeft = p->nPieces - p->iNext.load(std::memory_order_relaxed);
      i8 nEach = nLeft / (1 + p->nIn);
      if (nEach >= p->nMinEach && nEach > nBest) {
        nBest = nEach;
        pBest = p;
      }
    }
    return pBest;
  }

  void vLoop(void)
  {
    std::unique_lock<std::mutex> oGuard(gpPool->oLock);
    for (;;) {
      STORE::StageHelp* p = nullptr;
      // (reserve the place first: many threads look at the same time)
      if (! gpPool->vpOpen.empty()) {
        if (gpPool->nBusy.fetch_add(1) < gpPool->nThreads)
          p = pChoose();
        if (! p)
          gpPool->nBusy--;
      }
      if (! p) {
        if (gpPool->vpOpen.empty() || gpPool->bWatched)
          gpPool->oWake.wait(oGuard);
        else {
          gpPool->bWatched = true;
          gpPool->oWake.wait_for(oGuard, std::chrono::microseconds(500));
          gpPool->bWatched = false;
        }
        continue;
      }
      // (there may be room for one more: another thread looks)
      if (! gpPool->bWatched)
        gpPool->oWake.notify_one();
      {
        std::lock_guard<std::mutex> oHelp(p->oLock);
        p->nIn++;
        p->nCame++;
      }
      oGuard.unlock();

      std::chrono::steady_clock::time_point xT0 = std::chrono::steady_clock::now();
      p->fRun(p);
      i8 nNs = (i8) std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - xT0).count();

      gpPool->nBusy--;
      {
        // (the owner may free *p as soon as the lock is dropped)
        std::lock_guard<std::mutex> oHelp(p->oLock);
        p->nNs += nNs;
        if (--p->nIn == 0)
          p->oDone.notify_all();
      }
      oGuard.lock();
    }
  }
}

i8 STORE::STAGEHELP::nThreads(void)
{
  return gpPool->nThreads;
}

bool STORE::STAGEHELP::bOn(void)
{
  return gpPool->nThreads > 1;
}

void STORE::STAGEHELP::vBusy(i8 iBy)
{
  gpPool->nBusy.fetch_add(iBy, std::memory_order_relaxed);
}

bool STORE::STAGEHELP::bMustLeave(void)
{
  return gpPool->nBusy.load(std::memory_order_relaxed) > gpPool->nThreads;
}

bool STORE::STAGEHELP::bRoom(void)
{
  return gpPool->nBusy.load(std::memory_order_relaxed) < gpPool->nThreads;
}

// A label is the key of the stage's code and the epoch of the data, in the slot
// of the key. Another stage may take the slot: it is found out again then.
static const i8 C_LABELS = 4096;
static std::atomic<i8> gaiLabel[C_LABELS];

static i8 iLabelOf(Dynamic_T* aDynamicT)
{
  return aDynamicT->m_iHelpKey ^ (STORE::iColCacheDataEpoch() << 40);
}

bool STORE::STAGEHELP::bLabelled(Dynamic_T* aDynamicT)
{
  const i8 iKey = aDynamicT->m_iHelpKey;
  return iKey != 0 && gaiLabel[iKey & (C_LABELS - 1)].load(std::memory_order_relaxed) == iLabelOf(aDynamicT);
}

bool STORE::STAGEHELP::bLabel(Dynamic_T* aDynamicT)
{
  const i8 iKey = aDynamicT->m_iHelpKey, iLabel = iLabelOf(aDynamicT);
  return iKey != 0 && gaiLabel[iKey & (C_LABELS - 1)].exchange(iLabel, std::memory_order_relaxed) != iLabel;
}

// a helper is wanted for a stage that is open
static void vWake(void)
{
  gpPool->oWake.notify_one();
}

void STORE::StageHelp::vOpen(void)
{
  {
    std::lock_guard<std::mutex> oGuard(gpPool->oLock);
    if (! gpPool->bStarted) {
      gpPool->bStarted = true;
      for (i8 i = 0; i < gpPool->nThreads; i++)
        std::thread(vLoop).detach();
    }
    gpPool->vpOpen.push_back(this);
  }
  i8 nRoom = gpPool->nThreads - gpPool->nBusy.load();
  for (i8 i = 0; i < nRoom && i < nPieces - nMinEach + 1; i++)
    gpPool->oWake.notify_one();
  if (nRoom <= 0)
    gpPool->oWake.notify_one();        // (it watches for room)
}

void STORE::StageHelp::vCloseAndWait(void)
{
  {
    std::lock_guard<std::mutex> oGuard(gpPool->oLock);
    for (size_t i = 0; i < gpPool->vpOpen.size(); i++)
      if (gpPool->vpOpen[i] == this) {
        gpPool->vpOpen.erase(gpPool->vpOpen.begin() + i);
        break;
      }
  }
  // (nobody finds this list any more; those who did have counted themselves
  // in under the pool's lock). The owner is not at work while it waits.
  std::unique_lock<std::mutex> oGuard(oLock);
  bClosed = true;
  if (nIn > 0) {
    STAGEHELP::vBusy(-1);
    oDone.wait(oGuard, [this]() { return nIn == 0; });
    STAGEHELP::vBusy(1);
  }
}

/*----------------------------------------------------------------------------*/
/* the input of a handler of a stage: a table buffer or a buffer of rows      */
/*----------------------------------------------------------------------------*/
void STORE::STAGEHELP::vSetBuffer(Dynamic_T* aDynamicT, DataBuffer* pDataBuffer)
{
  if (pDataBuffer->eGetClassNo() == CN_CRWBUFFER) {
    CrwBuffer* pCrwBuffer = _pCrwBuffer(pDataBuffer);

    aDynamicT->m_aHeadLine0 = (HeadLine_T *) pCrwBuffer->aGetHead(0);
    aDynamicT->m_iHeadSize  = pCrwBuffer->nHeadSize();
    aDynamicT->m_nRows      = pCrwBuffer->nRows();
    aDynamicT->m_pCrwBuffer = pCrwBuffer;
  }
  else {
    RASSERT(pDataBuffer->eGetClassNo() == CN_PDS);
    Pds* pPdsRowBuffer = _pPds(pDataBuffer);

    aDynamicT->m_xRowInfoIT[0].m_aPdsRowBuffer = pPdsRowBuffer;
    aDynamicT->m_nRows       = pPdsRowBuffer->nItems();
    aDynamicT->m_pCrwBuffer  = nullptr;
  }
}

/*----------------------------------------------------------------------------*/
/* HelperState                                                                */
/*----------------------------------------------------------------------------*/
STORE::HelperState::HelperState(Dynamic_T* aOwner, LogicUnit* pLogicUnit)
{
  pDynamic = new Dynamic(pLogicUnit);
  aT = pDynamic->aDynamicT();
  for (i8 k = 0; k < C_MAX_DUP_OPS; k++) {
    IndexInfo* apInfo[] = {&aT->m_xIndexInfoT[k], &aT->m_xIndexInfoJ[k], &aT->m_xIndexInfoPL[k]};
    EntWrk* apWrk[] = {&oEntWrkT, &oEntWrkJ, &oEntWrkPL};
    for (i8 m = 0; m < 3; m++) {
      apInfo[m]->m_aEntWrk = apWrk[m];
      apInfo[m]->m_aEntKey = apWrk[m]->aKey();
      apInfo[m]->m_aEntInt = (Ent_int*) apWrk[m]->aEnt();
    }
  }
  // the functions the generated code calls and the layout of the rows it
  // makes, set up by the stage for the owner
  memcpy((void*) &aT->m_fp_vExtern_EntWrkAppendElementStz, (void*) &aOwner->m_fp_vExtern_EntWrkAppendElementStz,
         (char*) &aOwner->m_pCrwBuffer - (char*) &aOwner->m_fp_vExtern_EntWrkAppendElementStz);
  aT->m_fp_iExtern_ColCache = aOwner->m_fp_iExtern_ColCache;
  aT->m_fp_aExtern_ColCacheJoin = aOwner->m_fp_aExtern_ColCacheJoin;
  aT->m_aStreamDefOut = aOwner->m_aStreamDefOut;
  aT->m_afGbyMerge = aOwner->m_afGbyMerge;
  aT->m_afSumRest = aOwner->m_afSumRest;
  aT->m_iOpLglPtn = aOwner->m_iOpLglPtn;
  aT->m_eStrInflateRule = SI_STRAREA_ADR;
  if (aOwner->m_pTub)
    aT->m_pTub = pTub = new Tub;
  if (aOwner->m_pPot)
    aT->m_pPot = pPot = new Pot;
}

STORE::HelperState::~HelperState()
{
  std::vector<DataBuffer*> vTub;
  std::vector<std::pair<i8, DataBuffer*>> vPot;
  vTakeOutput(true, vTub, vPot);           // (left over: the query failed)
  for (DataBuffer* p : vTub)
    AM::vDeleteOperand(p, nullptr);
  for (const std::pair<i8, DataBuffer*>& x : vPot)
    AM::vDeleteOperand(x.second, nullptr);
  delete pTub;
  delete pPot;
  aT->m_aStreamDefOut = nullptr;           // the owner's
  delete pDynamic;
}

void STORE::HelperState::vRest(bool bSave)
{
  if (aT->m_afSumRest)
    ((void (*)(void*, i8, i8)) aT->m_afSumRest)(aRest, sizeof(aRest), bSave ? 1 : 0);
}

void STORE::HelperState::vTakeOutput(bool bAll, std::vector<DataBuffer*>& rvTub, std::vector<std::pair<i8, DataBuffer*>>& rvPot)
{
  if (pTub) {
    while (DataBuffer* p = pTub->pCompletedBuffer())
      rvTub.push_back(p);
    if (bAll)
      if (DataBuffer* p = pTub->pDanglingBuffer())
        rvTub.push_back(p);
  }
  if (pPot && pPot->nBuffers() > 0) {
    const i8 nPtns = AM::pLglPtnMap()->nPtnsInGrid();
    for (i8 i_Ptn = 0; i_Ptn < nPtns; i_Ptn++) {
      while (DataBuffer* p = pPot->pCompleted(i_Ptn))
        rvPot.push_back(std::make_pair(i_Ptn, p));
      if (bAll)
        while (DataBuffer* p = pPot->pDangling(i_Ptn))
          rvPot.push_back(std::make_pair(i_Ptn, p));
    }
  }
}

/*----------------------------------------------------------------------------*/
/* StageArrivals                                                              */
/*----------------------------------------------------------------------------*/
STORE::StageArrivals::StageArrivals(Dynamic_T* aOwnerT, LogicUnit* pLU)
{
  aOwner = aOwnerT;
  pLogicUnit = pLU;
  pTask = MY::pTask();
  iErrorCode = (i8) EC_NONE;
  fRun = vHelp;
  aContext = this;
  nMinEach = 1;
  nMaxIn = 8;
  vOpen();
}

// (after vFinish nothing is left; else the stage goes in the middle: the
// query failed or was cancelled)
STORE::StageArrivals::~StageArrivals()
{
  {
    std::lock_guard<std::mutex> oGuard(oLock);
    for (DataBuffer* p : xQueue)
      AM::vDeleteOperand(p, nullptr);
    xQueue.clear();
    iNext = nPieces.load();
    bClosed = true;
  }
  oWork.notify_all();
  vCloseAndWait();
  for (HelperState* p : vpAll)
    delete p;
  for (DataBuffer* p : vpTub)
    AM::vDeleteOperand(p, nullptr);
  for (const std::pair<i8, DataBuffer*>& x : vPot)
    AM::vDeleteOperand(x.second, nullptr);
}

// a helper: buffers from the queue until there are none for a while
void STORE::StageArrivals::vHelp(StageHelp* pHelp)
{
  StageArrivals* pA = (StageArrivals*) pHelp->aContext;
  Task::vHelpTask(pA->pTask);
  i8 iError = (i8) EC_NONE;
  HelperState* pState = nullptr;
  try {
    {
      std::lock_guard<std::mutex> oGuard(pA->oLock);
      if (! pA->vpIdle.empty()) {
        pState = pA->vpIdle.back();
        pA->vpIdle.pop_back();
      }
    }
    if (! pState) {
      pState = new HelperState(pA->aOwner, pA->pLogicUnit);
      std::lock_guard<std::mutex> oGuard(pA->oLock);
      pA->vpAll.push_back(pState);
    }
    pState->vRest(false);
    for (;;) {
      DataBuffer* pBuffer = nullptr;
      {
        std::unique_lock<std::mutex> oGuard(pA->oLock);
        if (pA->xQueue.empty() && ! pA->bClosed)
          pA->oWork.wait_for(oGuard, std::chrono::microseconds(200));
        if (pA->xQueue.empty() || pA->iErrorCode != (i8) EC_NONE || STAGEHELP::bMustLeave())
          break;
        pBuffer = pA->xQueue.front();
        pA->xQueue.pop_front();
        pA->iNext++;
      }
      Dynamic_T* aT = pState->aT;
      aT->m_iErrorCode = (i8) EC_NONE;
      STAGEHELP::vSetBuffer(aT, pBuffer);
      const i8 nBufferRows = aT->m_nRows;
      std::chrono::steady_clock::time_point xT0 = std::chrono::steady_clock::now();
      bool (*afFun)(void*) = pBuffer->eGetClassNo() == CN_CRWBUFFER ? pA->pLogicUnit->m_afCrwHandler
                                                                    : pA->pLogicUnit->m_afPdsHandler;
      bool bOk = afFun(aT);
      if (bOk && pBuffer->eGetClassNo() == CN_CRWBUFFER)
        bOk = bGbyEarly(aT, pBuffer, pA->pLogicUnit->m_afEosHandler);
      if (! bOk)
        iError = aT->m_iErrorCode != (i8) EC_NONE ? aT->m_iErrorCode : (i8) EC_INTERNAL_ERROR;
      pState->nNs += (i8) std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - xT0).count();
      pState->nRows += nBufferRows;
      AM::vDeleteOperand(pBuffer, nullptr);
      const i8 nGroups = iExtern_GbyGroups(aT);
      if (nGroups >= C_GROUPS_MANY && 2 * pState->nRows >= 3 * nGroups && pState->nNs < C_GROUP_NS * nGroups) {
        // (what is in the queue is still run)
        if (STAGEHELP::bLabel(aT))
          vTrace("stage helpers: no more help, %lld groups of %lld rows\n"_Stz, nGroups, pState->nRows);
      }
      std::vector<DataBuffer*> vTub;
      std::vector<std::pair<i8, DataBuffer*>> vPotOut;
      pState->vTakeOutput(false, vTub, vPotOut);
      if (! vTub.empty() || ! vPotOut.empty()) {
        std::lock_guard<std::mutex> oGuard(pA->oLock);
        pA->vpTub.insert(pA->vpTub.end(), vTub.begin(), vTub.end());
        pA->vPot.insert(pA->vPot.end(), vPotOut.begin(), vPotOut.end());
      }
      if (iError != (i8) EC_NONE)
        break;
    }
    pState->vRest(true);
  }
  catch (LowMemory xLowMemory) {
    iError = (i8) EC_LOW_MEMORY;
  }
  catch (...) {
    iError = (i8) EC_INTERNAL_ERROR;
  }
  {
    std::lock_guard<std::mutex> oGuard(pA->oLock);
    if (pState)
      pA->vpIdle.push_back(pState);
    if (iError != (i8) EC_NONE && pA->iErrorCode == (i8) EC_NONE)
      pA->iErrorCode = iError;
  }
  Task::vHelpTask(nullptr);
}

bool STORE::StageArrivals::bTake(DataBuffer* pDataBuffer)
{
  bool bMore;
  {
    std::lock_guard<std::mutex> oGuard(oLock);
    if (iErrorCode != (i8) EC_NONE || STAGEHELP::bLabelled(aOwner) || (i8) xQueue.size() >= 2 * (1 + nIn) || (nIn == 0 && ! STAGEHELP::bRoom()))
      return false;
    xQueue.push_back(pDataBuffer);
    nPieces++;
    bMore = nIn < nMaxIn && (i8) xQueue.size() > nIn;
  }
  oWork.notify_one();
  if (bMore && STAGEHELP::bRoom())
    vWake();
  return true;
}

void STORE::StageArrivals::vCollect(void)
{
  std::vector<DataBuffer*> vTub;
  std::vector<std::pair<i8, DataBuffer*>> vPotIn;
  {
    std::lock_guard<std::mutex> oGuard(oLock);
    vTub.swap(vpTub);
    vPotIn.swap(vPot);
    if (iErrorCode != (i8) EC_NONE && aOwner->m_iErrorCode == (i8) EC_NONE)
      aOwner->m_iErrorCode = iErrorCode;
  }
  for (DataBuffer* p : vTub)
    ((Tub*) aOwner->m_pTub)->vAddBuffer(p);
  for (const std::pair<i8, DataBuffer*>& x : vPotIn) {
    ((Pot*) aOwner->m_pPot)->vAddBuffer(x.first, x.second);
    aOwner->m_bGeneratePot = true;
  }
}

void STORE::StageArrivals::vFinish(void)
{
  // what no helper has come for
  for (;;) {
    DataBuffer* pBuffer = nullptr;
    {
      std::lock_guard<std::mutex> oGuard(oLock);
      if (xQueue.empty() || iErrorCode != (i8) EC_NONE)
        break;
      pBuffer = xQueue.front();
      xQueue.pop_front();
      iNext++;
    }
    STAGEHELP::vSetBuffer(aOwner, pBuffer);
    bool (*afFun)(void*) = pBuffer->eGetClassNo() == CN_CRWBUFFER ? pLogicUnit->m_afCrwHandler : pLogicUnit->m_afPdsHandler;
    bool bOk = afFun(aOwner);
    if (bOk && pBuffer->eGetClassNo() == CN_CRWBUFFER)
      bOk = bGbyEarly(aOwner, pBuffer, pLogicUnit->m_afEosHandler);
    AM::vDeleteOperand(pBuffer, nullptr);
    if (! bOk) {
      std::lock_guard<std::mutex> oGuard(oLock);
      iErrorCode = aOwner->m_iErrorCode != (i8) EC_NONE ? aOwner->m_iErrorCode : (i8) EC_INTERNAL_ERROR;
    }
  }
  {
    std::lock_guard<std::mutex> oGuard(oLock);
    bClosed = true;
  }
  oWork.notify_all();
  vCloseAndWait();

  if (iErrorCode == (i8) EC_NONE)
    for (HelperState* p : vpAll) {
      p->vTakeOutput(true, vpTub, vPot);
      if (p->aT->m_bGeneratePot)
        aOwner->m_bGeneratePot = true;
      if (aOwner->m_iErrorCode == (i8) EC_NONE)
        vExtern_GbyMerge(aOwner, p->aT, p->aRest);
    }
  vCollect();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
