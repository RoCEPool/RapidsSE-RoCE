/*============================================================================*/
/* Steps_Dynamic.cpp - Dynamic code                                           */
/*============================================================================*/

#include <chrono>
#include "BASE.h"
#include "Step.hpp"
#include "EnterExit.h"
#include "StepAccum.hpp"
#include "Steps.hpp"
#include "Index.hpp"
#include "Op.hpp"
#include "Op.hpp"
#include "Stream.hpp"
#include "Stage.hpp"

#include "LogicUnit.hpp"
#include "StageHelp.hpp"

extern "C" void* aExtern_HashJoinNodeOf(void* aStage);

/*----------------------------------------------------------------------------*/
/* add primitives                                                             */
/*----------------------------------------------------------------------------*/
void Step::vAddSteps_Dynamic(void)
{
  vAddStep("Dynamic[]"_Stz,               &Step::vDynamicGet);
  vAddStep("Dynamic[].delete"_Stz,        &Step::vDynamicDelete);
  vAddStep("Dynamic[].execute"_Stz,       &Step::vDynamicExecute);
  vAddStep("Dynamic[].hashRows@"_Stz,     &Step::vDynamicHashRowsFetch);
  vAddStep("Dynamic[].nodeJoinMissed@"_Stz, &Step::vDynamicNodeJoinMissedFetch);
  vAddStep("Dynamic[].IsIndexScan@"_Stz,  &Step::vDynamicIsIndexScanFetch);
  vAddStep("Dynamic[].IsIndexScan!"_Stz,  &Step::vDynamicIsIndexScanStore);
  vAddStep("Dynamic[].new"_Stz,           &Step::vDynamicNew);
  vAddStep("Dynamic[].streamDefOut"_Stz,  &Step::vDynamicStreamDefOut);
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].delete -- delete the Dynamic                                   */
/*----------------------------------------------------------------------------*/
void Step::vDynamicDelete(void)
{
  ENTRY();
  
  // with /stageTimes: what freeing takes, when it is more than a fifth of a millisecond
  if (m_pOp.bIsNotNull() && AM::JOB::bHasTag("<stageTimes>"_Stz)) {
    struct timespec xA, xB;
    clock_gettime(CLOCK_MONOTONIC, &xA);
    m_pLogicUnit->m_xpDynamic.vDeleteComponent();
    clock_gettime(CLOCK_MONOTONIC, &xB);
    i8 nUs = (i8) (xB.tv_sec - xA.tv_sec) * 1000000 + (xB.tv_nsec - xA.tv_nsec) / 1000;
    if (nUs >= 200)
      vTrace("opFree dynamic %s ptn %lld took %lld us\n"_Stz, m_pOp->pStream()->pStage()->szStageNm(),
             (long long) m_pOp->tLglPtn().iAsI8(), (long long) nUs);
  }
  else
    m_pLogicUnit->m_xpDynamic.vDeleteComponent();
  
  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].get -- get the Dynamic                                         */
/*----------------------------------------------------------------------------*/
void Step::vDynamicGet(void)
{
  ENTRY();
  
  Dynamic* pDynamic = * m_pLogicUnit->m_xpDynamic;
  
  m_oDataStack.vPushPtr(pDynamic);

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].Execute -- execute Dynamic code                                  */
/*----------------------------------------------------------------------------*/
void Step::vDynamicExecute(void)
{
  ENTRY();

  i8 iResult;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // get DynamicT
  Dynamic* pDynamic = * m_pLogicUnit->m_xpDynamic;
  Dynamic_T* aDynamicT = pDynamic->aDynamicT();

  //vTrace("Stage: %s %p \n"_Stz, m_pOp->pStage()->szStageNm(), aDynamicT);


  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // get the trace flag
  bool bTrace = m_oDataStack.iPopBol(__func__);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // get the function pointer
  bool (*afFun)(void*);
  afFun = (bool (*)(void*))m_oDataStack.iPopInt(__func__);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // get the data buffer
  DataBuffer* pDataBuffer = _pDataBuffer(m_oDataStack.pPopPtr(__func__));

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // setup DynamicT
  aDynamicT->m_pPot = * m_pLogicUnit->m_xpPot;
  aDynamicT->m_pTub = * m_pLogicUnit->m_xpTub;
  aDynamicT->m_iErrorCode = (i8)EC_NONE;
  aDynamicT->m_iOpLglPtn = m_pOp ? m_pOp->tLglPtn().iAsI8() : 0;
  // (a stage whose broadcast rows the node stores once: IndexTree.cpp, NodeJoin)
  if (! aDynamicT->m_xIndexInfoJ[0].m_aHjNode && m_pOp.bIsNotNull() && m_pOp->pStage())
    aDynamicT->m_xIndexInfoJ[0].m_aHjNode = aExtern_HashJoinNodeOf(m_pOp->pStage());
  aDynamicT->m_eStrInflateRule = SI_STRAREA_ADR;
  aDynamicT->m_bTrace     = bTrace;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // DataBuffer ?
  if (pDataBuffer) {

    STAGEHELP::vSetBuffer(aDynamicT, pDataBuffer);
  }

  /***************************************************
  if ( afFun ==  m_pLogicUnit->EosHandler ) {
    // invoke with null databuffer (ordAgg)
    if (aDynamicT->m_iHasOrdAggRow) {
      aDynamicT->m_iOrdAggDone = 1;
      if (aDynamicT->m_iIndexScan)
        iResult = m_pLogicUnit->m_afIndexHandler(aDynamicT);
      else
        iResult = m_pLogicUnit->m_afPdsHandler(aDynamicT);
    }
  }
  *******************************************************/

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // fault injection for tests: job tag /test_low_memory_rows (or _scan) makes
  // the handler of a row buffer (table buffer) report low memory without
  // running, as a handler does that runs out of region memory
  // (Regression/lowMemory.test)
  if (pDataBuffer &&
      AM::JOB::bHasTag(pDataBuffer->eGetClassNo() == CN_CRWBUFFER ? "<test_low_memory_scan>"_Stz
                                                                  : "<test_low_memory_rows>"_Stz)) {
    m_oDataStack.vPushInt((i8) EC_LOW_MEMORY);
    m_oDataStack.vPushInt(0);
    EXIT();
    return;
  }

  // a buffer of a kind the stage has no handler for (rows sent to a stage that
  // scans a table): an internal error with the stage's name, not a jump to null
  if (! afFun) {
    s256 sMsg;
    sMsg.vSprint("stage %s has no handler for the %s it was sent"_Stz,
                 m_pOp && m_pOp->pStage() ? m_pOp->pStage()->szStageNm() : "?"_Stz,
                 ! pDataBuffer ? "marker"_Stz : pDataBuffer->eGetClassNo() == CN_CRWBUFFER ? "table buffer"_Stz : "rows"_Stz);
    vTrace("%s\n"_Stz, sMsg.szStz());
    m_oDataStack.vPushInt((i8) EC_INTERNAL_ERROR);
    m_oDataStack.vPushInt(0);
    EXIT();
    return;
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Idle threads may help (StageHelp.cpp): the buffer goes to one of them, or
  // this thread runs it as ever. The first buffers are always its own: they
  // tell whether the stage's code allows it, and a short stage needs no help.
  StageArrivals* pArrivals = (StageArrivals*) pDynamic->m_pArrivals;
  // A stage with little to do takes none at all: at SF100 the helpers of such
  // stages worked ten times what they saved. Nor does one that is labelled
  // (too many small groups), in any partition.
  static const i8 C_BEFORE_HELP_NS = 3000000;
  const bool bMayHelp = pDataBuffer && aDynamicT->m_iStageHelp && ++pDynamic->m_nArrivals > 2 && STAGEHELP::bOn();
  if (bMayHelp && (pArrivals || (pDynamic->m_nBeforeHelpNs >= C_BEFORE_HELP_NS && ! STAGEHELP::bLabelled(aDynamicT)))) {
    if (! pArrivals)
      pDynamic->m_pArrivals = pArrivals = new StageArrivals(aDynamicT, m_pLogicUnit);
    pArrivals->vCollect();
    const i8 nRows = aDynamicT->m_nRows;
    const bool bCrw = pDataBuffer->eGetClassNo() == CN_CRWBUFFER;   // (once taken it may be gone)
    if (aDynamicT->m_iErrorCode == (i8) EC_NONE && pArrivals->bTake(pDataBuffer)) {
      if (bCrw)
        m_pLogicUnit->m_xpCrwBuffer = nullptr;
      else
        m_pLogicUnit->m_xpPds = nullptr;
      if (pDynamic->m_bStageTimes) {
        pDynamic->m_nStageCalls++;
        pDynamic->m_nStageRows += nRows;
      }
      m_oDataStack.vPushInt(1);
      EXIT();
      return;
    }
    if (aDynamicT->m_iErrorCode != (i8) EC_NONE) {
      m_oDataStack.vPushInt(aDynamicT->m_iErrorCode);
      m_oDataStack.vPushInt(0);
      EXIT();
      return;
    }
  }
  // (at the end of the rows: what the helpers have and made comes first)
  auto fRun = [&]() -> i8 {
    if (! pDataBuffer && pArrivals && afFun == m_pLogicUnit->m_afEosHandler) {
      pArrivals->vFinish();
      pDynamic->m_nStageHelpers += pArrivals->nCame;
      pDynamic->m_nStageHelpNs += pArrivals->nNs;
      if (aDynamicT->m_iErrorCode != (i8) EC_NONE)
        return 0;
    }
    i8 iOk = afFun(aDynamicT);
    if (iOk && pDataBuffer && aDynamicT->m_iGbyKeyCol && pDataBuffer->eGetClassNo() == CN_CRWBUFFER &&
        ! bGbyEarly(aDynamicT, pDataBuffer, m_pLogicUnit->m_afEosHandler))
      iOk = 0;
    if (iOk && pDataBuffer && aDynamicT->m_iGbyDistinct && ! bGbyNew(aDynamicT, m_pLogicUnit->m_afEosHandler))
      iOk = 0;
    return iOk;
  };

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // execute the dynamic function
  STAGEHELP::vBusy(1);
  pDynamic->vSumRest(false);
  std::chrono::steady_clock::time_point xBefore;
  const bool bBefore = pDataBuffer && ! pArrivals && pDynamic->m_nBeforeHelpNs < C_BEFORE_HELP_NS;
  if (bBefore)
    xBefore = std::chrono::steady_clock::now();
  if (pDynamic->m_bStageTimes) {
    if (pDynamic->m_nStageCalls == 0 && m_pOp && m_pOp->pStage())
      pDynamic->m_sStageName.vCopy(m_pOp->pStage()->szStageNm());
    struct timespec xT0, xT1;
    clock_gettime(CLOCK_MONOTONIC, &xT0);
    iResult = fRun();
    clock_gettime(CLOCK_MONOTONIC, &xT1);
    pDynamic->m_nStageNs += (i8) (xT1.tv_sec - xT0.tv_sec) * 1000000000 + (xT1.tv_nsec - xT0.tv_nsec);
    // when the stage ran, on the wall clock (comparable across the nodes to
    // their clock sync): the first call's start and the last call's end
    {
      struct timespec xW;
      clock_gettime(CLOCK_REALTIME, &xW);
      i8 nW = (i8) xW.tv_sec * 1000000000 + xW.tv_nsec;
      i8 nDur = (i8) (xT1.tv_sec - xT0.tv_sec) * 1000000000 + (xT1.tv_nsec - xT0.tv_nsec);
      if (pDynamic->m_nStageCalls == 0)
        pDynamic->m_nStageFirstNs = nW - nDur;
      pDynamic->m_nStageLastNs = nW;
      // (a hash join probes at the marker that ends its rows: that time, and
      // when the last rows came, tell a late marker from a long one)
      if (pDataBuffer)
        pDynamic->m_nStageRowsLastNs = nW;
      else
        pDynamic->m_nStageMarkNs += nDur;
    }
    pDynamic->m_nStageCalls++;
    if (pDataBuffer)
      pDynamic->m_nStageRows += aDynamicT->m_nRows;
  }
  else
    iResult = fRun();

  if (bBefore)
    pDynamic->m_nBeforeHelpNs += (i8) std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - xBefore).count();
  pDynamic->vSumRest(true);
  STAGEHELP::vBusy(-1);

  // EOS marker handler done ?
  if ( afFun ==  m_pLogicUnit->m_afEosHandler ) {
    IndexTree* pIndexTree = _pIndexTree(aDynamicT->m_xIndexInfoPL[0].m_aIndexTree);
    delete pIndexTree;
    aDynamicT->m_xIndexInfoPL[0].m_aIndexTree = nullptr;

    IndexDef* pIndexDef = _pIndexDef(aDynamicT->m_xIndexInfoPL[0].m_aIndexDef);
    delete pIndexDef;
    aDynamicT->m_xIndexInfoPL[0].m_aIndexDef = nullptr;
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // push error
  if ( !iResult )
    m_oDataStack.vPushInt(aDynamicT->m_iErrorCode);

  m_oDataStack.vPushInt(iResult);

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].hashRows@ -- fetch hashRows                                      */
/*----------------------------------------------------------------------------*/
void Step::vDynamicHashRowsFetch(void) {
  ENTRY();

  Dynamic *pDynamic = *m_pLogicUnit->m_xpDynamic;
  Dynamic_T *aDynamicT = pDynamic->aDynamicT();

  m_oDataStack.vPushInt(aDynamicT->m_bGeneratePot);
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].nodeJoinMissed@ -- the rows of the stage were stored once for    */
/* the node (IndexTree.cpp, NodeJoin) and its end-of-rows code did not take   */
/* them: the stage's code is not that of a hash join, its rows would be lost  */
/*----------------------------------------------------------------------------*/
void Step::vDynamicNodeJoinMissedFetch(void) {
  ENTRY();

  Dynamic *pDynamic = *m_pLogicUnit->m_xpDynamic;
  Dynamic_T *aDynamicT = pDynamic->aDynamicT();

  bool bMissed = aDynamicT->m_xIndexInfoJ[0].m_aHjNode && ! aDynamicT->m_xIndexInfoJ[0].m_bHjNodeDone;
  if (bMissed)
    vTrace("stage %s: its rows were stored once for the node, and its code is not a hash join\n"_Stz,
           m_pOp.bIsNotNull() && m_pOp->pStage() ? m_pOp->pStage()->szStageNm() : "?"_Stz);
  m_oDataStack.vPushInt(bMissed ? 1 : 0);
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].IsIndexScan! -- store the Dynamic IsIndexScan                    */
/*----------------------------------------------------------------------------*/
void Step::vDynamicIsIndexScanStore(void)
{
  ENTRY();

  Dynamic* pDynamic = * m_pLogicUnit->m_xpDynamic;
  bool bIndexScan = m_oDataStack.iPopBol(__func__);

  pDynamic->aDynamicT()->m_bIndexScan = bIndexScan;

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].IsIndexScan@ -- fetch the Dynamic IsIndexScan                    */
/*----------------------------------------------------------------------------*/
void Step::vDynamicIsIndexScanFetch(void)
{
  ENTRY();

  Dynamic* pDynamic = * m_pLogicUnit->m_xpDynamic;

  m_oDataStack.vPushBol(pDynamic->aDynamicT()->m_bIndexScan);

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].new -- new an Dynamic                                            */
/*----------------------------------------------------------------------------*/
void Step::vDynamicNew(void)
{
  ENTRY();
  
  m_pLogicUnit->m_xpDynamic = new Dynamic(m_pLogicUnit);
  
  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Dynamic[].streamDefOut -- get the streamDefOut                             */
/*----------------------------------------------------------------------------*/
void Step::vDynamicStreamDefOut(void)
{
  ENTRY();

  Dynamic* pDynamic = *m_pLogicUnit->m_xpDynamic;

  StreamDef* pStreamDef = new StreamDef((StreamDef*)pDynamic->aDynamicT()->m_aStreamDefOut);
  m_oDataStack.vPushPtr(pStreamDef);

  EXIT();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
