/*============================================================================*/
/* XF_Flatten_Reorder_join.cpp -- XF_Flatten_Reorder_join                                           */
/*============================================================================*/

#include "XF_Flatten_Reorder_join.hpp"

#include "Board.hpp"
#include "CardIter.hpp"
#include "Optimiser.hpp"

#include "XF_Flatten_Anchor_table.hpp"
#include "XF_Flatten_Derive_bounds.hpp"
#include "XF_Flatten_Purge_where.hpp"
#include "XF_Flatten_Pullup_rlnConj.hpp"
#include "XF_Flatten_Reposition_predicate.hpp"
#include "XF_Prolog_Analyse_emit.hpp"
#include "eOT.h"
#include "Job.hpp"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE, XF_Flatten_Reorder_join, CN_XF_FLATTEN_JOIN_ORDERING)
__aNewFunction(XF_Flatten_Reorder_join, CN_XF_FLATTEN_JOIN_ORDERING)
__vDeleteFunction(XF_Flatten_Reorder_join, CN_XF_FLATTEN_JOIN_ORDERING)
__aFooterFunction(XF_Flatten_Reorder_join)

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
XF_Flatten_Reorder_join::XF_Flatten_Reorder_join(CardIter* pCI)
: Object(CN_XF_FLATTEN_JOIN_ORDERING)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_FLATTEN_JOIN_ORDERING, _FOOTER_);

  m_pCI = pCI;

  _checkInitialised_(CN_XF_FLATTEN_JOIN_ORDERING);

  _postcondition_(_ADDRESS_, _MAGIC_, CN_XF_FLATTEN_JOIN_ORDERING, _FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
XF_Flatten_Reorder_join::~XF_Flatten_Reorder_join(void) noexcept(false)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_FLATTEN_JOIN_ORDERING, _FOOTER_);
}


/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void XF_Flatten_Reorder_join::vXF_Reorder_join(CardIter* pCI)
{
  _static_

  XF_Flatten_Reorder_join* pXF_Join_Ordering = new XF_Flatten_Reorder_join(pCI);

  try {
    pXF_Join_Ordering->vJoinOrdering();
    delete pXF_Join_Ordering;
  }
  catch (Error xError) {
    delete pXF_Join_Ordering;
    throw xError;
  }

}


/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void XF_Flatten_Reorder_join::vJoinOrdering(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_FLATTEN_JOIN_ORDERING, _FOOTER_);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Predicate Pull Up : move suitable where predicates to table filter

  m_pCI->vValidateBench();

  XF_Flatten_Pullup_rlnConj::vXF_Pullup_rlnConj(m_pCI);
  m_pCI->vValidateBench();

  // delete empty where
  XF_Flatten_Purge_where::vXF_Delete_Empty_where(m_pCI);
  m_pCI->vValidateBench();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Index Bounds : move table filter predicates to table index bounds

  // derive index bounds from table filter
  XF_Flatten_Derive_bounds::vXF_Derive_bounds(m_pCI);
  m_pCI->vValidateBench();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // fix position of table which uses subquery result as pos 0
  XF_Flatten_Anchor_table::vXF_Fix_table_Pos(m_pCI);
  m_pCI->vValidateBench();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Join Ordering Proper

//  if (AM::JOB::bHasTag(C_JO_DISABLE)) {
//    XF_Prolog_Analyse_emit::vAnalyse(m_pCI);
//    return;
//  }

#if 1
  // original
  if (Card_Table::nTables_reverse_foldBreak(m_pCI) < 2)
    return;

  // reorder the tables
  vReorderTables();
#else
  // attempted correction
  if (Card_Table::nTables_reverse_foldBreak(m_pCI) >= 2)
    vReorderTables();
#endif

  XF_Prolog_Analyse_emit::vAnalyse(m_pCI);

  XF_Flatten_Reposition_predicate::vXF_Predicate_Reposition(m_pCI);
  m_pCI->vValidateBench();

  XF_Flatten_Pullup_rlnConj::vXF_Pullup_rlnConj(m_pCI);
  m_pCI->vValidateBench();

  // re-derive bounds from filter after join ordering
  XF_Flatten_Derive_bounds::vXF_Derive_bounds(m_pCI);
  m_pCI->vValidateBench();
}


/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void XF_Flatten_Reorder_join::vReorderTables(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_FLATTEN_JOIN_ORDERING, _FOOTER_);

  m_pCI->vTransform(__FILE__, __func__, XF_FLATTEN_JOIN_ORDERING);

  File* pFile = nullptr;

  if (AM::JOB::bHasTag(C_JOWRITE)) {
    pFile = new File(this);
    RASSERT(pFile->bOpenAppend("/tmp/optimiser.txt"_Stz));
  }


  Optimiser* pOptimiser = m_pCI->m_pBench->pOptimiser();

  if (pFile) {
    s256 sBar;
    StrLib::vPad(sBar.azChar(), sBar.nAreaBytes(), 120,'-');
    pFile->vPrint("%s\n"_Stz,sBar.azChar());
    pFile->vPrint("Query %s"_Stz,pOptimiser->szQueryNm());
    pFile->vPrint(" (Ec %.2f Fc %.2f Jc %.2f Jl%.2f)"_Stz,
                  C_EXPANSION_COEFF,C_FILTER_COEFF,C_JOIN_COEFF,C_JOIN_LONGER);
    if (AM::JOB::bHasTag(C_FILTERPRED))
      pFile->vPrint(" /filterPred"_Stz);
    pFile->vPrint("\n"_Stz,pOptimiser->szQueryNm());
    pFile->vPrint("%s\n"_Stz,sBar.azChar());
    pFile->vPrint("\n"_Stz);
  }

  Card_Deck* pPipeline = m_pCI->E.p_deck;

  // The permutations are copied into the join ordering board only to be seen
  // in a trace: the board is deleted below. With 8 tables (TPC-H Q8) there
  // are thousands of them and copying them took most of the join ordering.
  bool bShow = AM::JOB::bHasTag("<optimiser_trace>"_Stz) || pFile;

  Board* pBoard = new Board(C_UNKNOWN,
                            BK_JOINORDERING,
                            aBK[BK_JOINORDERING],
                            m_pCI->m_pBench);
  m_pCI->vPushEach();
  m_pCI->vUseBoard(pBoard);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 1) Extract tableList from pipeline

  m_pCI->E.p_tableList = Card_TableList::pExtractList(pPipeline);
  //m_pCI->G.p_tableList->vDump(__func__);

  m_pCI->E.p_deck->vAppendChild(m_pCI->E.p_tableList);

  // 2) Extract joinPredList from pipeline

  m_pCI->E.p_joinPredList = Card_JoinPredList::pExtractList(pPipeline);
  //m_pCI->G.p_joinPredList->vDump(__func__);
  m_pCI->E.p_deck->vAppendChild(m_pCI->E.p_joinPredList);

  if (! m_pCI->E.p_joinPredList->nChildCards()) {
    s4K sTableList;
    Card_JoinPredList::vTablesWithNoIndexes(pPipeline,sTableList);

    Error xError(EC_MISSING_JOIN_INDEX,sTableList.szStz());
    throw xError;
  }

  // 3) Extract filtPredList from pipeline

  m_pCI->E.p_filtPredList = Card_FiltPredList::pExtractList(pPipeline);
  //m_pCI->G.p_filtPredList->vDump(__func__);
  m_pCI->E.p_deck->vAppendChild(m_pCI->E.p_filtPredList);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 4) Compute all possible join permutations

  // Only the connected orders, and on one node only the cheapest way to join
  // each set of tables (Card_StreamSet::pComputeConnectedPermutations). Job
  // tag /optimiser_off_join_dp walks every order as before.
  bool bJoinDp = ! AM::JOB::bHasTag("<optimiser_off_join_dp>"_Stz) &&
                 ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
  // The row estimates are those of the grid (Table::vGetGridEstimates, the fan-out scaled by the
  // partitions of the grid), so the cheapest order by rows holds on several nodes too. Without it
  // Job tags /jo_costs and /jo_pick keep every connected order: the first lists them all with
  // their costs, the second can then take any of them by its number.
  // a cluster kept every connected order and took the first by the network cost model: TPC-H Q05
  // on two nodes joined supplier to customer on the nation first (12 million rows at SF1).
  // Job tag /optimiser_off_join_rows_cluster: several nodes as before.
  bool bOneNode = AM::PTNMAP::nKnownNodes() <= 1 ||
                  ! AM::JOB::bHasTag("<optimiser_off_join_rows_cluster>"_Stz);
  Card_StreamSet* p_streamPrmAll = bJoinDp
      ? Card_StreamSet::pComputeConnectedPermutations(m_pCI->E.p_tableList, m_pCI->E.p_joinPredList,
                                                      m_pCI->E.p_filtPredList, pPipeline,
                                                      bOneNode && ! AM::JOB::bHasTag("<optimiser_off_join_rows>"_Stz) &&
                                                      ! AM::JOB::bHasTag("<jo_costs>"_Stz) && ! AM::JOB::bHasTag(C_JO_PICK))
      : Card_StreamSet::pComputeAllPermutations(m_pCI->E.p_tableList, m_pCI->E.p_joinPredList);
  //p_streamPrmAll->vDump(__func__);

  Kid xStreamPrmAll(p_streamPrmAll);
  if (bShow) {
    m_pCI->E.p_deck->vAppendChild((new Card_Section) ->SYM(SF_NOTE, "All Permutations"_Stz));
    while (xStreamPrmAll.bEach())
      m_pCI->E.p_deck->vAppendChild(xStreamPrmAll.p_streamPer()->pDupCardRecursive());
  }

  // 5) Remove invalid permutations

  p_streamPrmAll->vRemoveInvalid();
  //p_streamPrmAll->vDump(__func__);
  if (bShow) {
    m_pCI->E.p_deck->vAppendChild((new Card_Section) ->SYM(SF_NOTE, "Valid Permutations"_Stz));

    xStreamPrmAll.vEnded();
    xStreamPrmAll.vBegin();
    while (xStreamPrmAll.bEach())
      m_pCI->E.p_deck->vAppendChild(xStreamPrmAll.p_streamPer()->pDupCardRecursive());
  }

  if (! p_streamPrmAll->nChildCards()) {
    s4K sTableList;
    Card_JoinPredList::vTablesWithNoIndexes(pPipeline,sTableList);

    Error xError(EC_MISSING_JOIN_INDEX,sTableList.szStz());
    throw xError;
  }
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 5) Calculate join load

  p_streamPrmAll->vEstCostsForAllPermutations(m_pCI,m_pCI->E.p_tableList, m_pCI->E.p_filtPredList, pPipeline, m_pCI->E.p_joinPredList);
  if (bShow) {
    m_pCI->E.p_deck->vAppendChild((new Card_Section) ->SYM(SF_NOTE, "Join Cost Est."_Stz));

    xStreamPrmAll.vEnded();
    xStreamPrmAll.vBegin();
    while (xStreamPrmAll.bEach())
      m_pCI->E.p_deck->vAppendChild(xStreamPrmAll.p_streamPer()->pDupCardRecursive());
  }

  // get the join permutations strings

  // (the strings are only seen in a trace: nothing reads them back)
  xStreamPrmAll.vEnded();
  xStreamPrmAll.vBegin();
  i8 iJoinPermutations = 0;
  while (bShow && xStreamPrmAll.bEach(CK_STREAMPER)) {
    Card_JoinOrdering* p_joinOrdering = Card_JoinOrdering::pDerive(xStreamPrmAll.p_streamPer());
    //p_joinOrdering->vDump();
    s4K sJoinOrder;
    if (pFile) {
      p_joinOrdering->vJoinOrderString(sJoinOrder, m_pCI->E.p_tableList, true);
      //vTrace("JoinOrder %lld :%s\n"_Stz, iJoinPermutations, sJoinOrder.szStz());
      pFile->vPrint("%s\n"_Stz, sJoinOrder.szStz());
    }
    p_joinOrdering->vJoinOrderString(sJoinOrder,m_pCI->E.p_tableList);
    //vTrace("JoinOrder %lld :%s\n"_Stz, iJoinPermutations, sJoinOrder.szStz());
    pOptimiser->vJoinPermutation(iJoinPermutations, sJoinOrder);
    iJoinPermutations++;
    DELETE_CARD(p_joinOrdering);
  }
  pOptimiser->vJoinPermutations(iJoinPermutations);


  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 6) Pick final join ordering

  Card_JoinOrdering* p_joinOrdering = nullptr;
  Stz* sJoinOrder = ""_Stz;

  // Specific join order /jo ?
  if (AM::JOB::bHasTag(C_JO_PICK)) {
    // "/jo_pick = 7" stores a number, "/jo_pick" alone no value: a number is
    // not read as a string (that crashed the node)
    i8 iJoinOrder = -1;
    TagSet* pJobTags = MY::pJob()->pJobTags();
    i8 i_Tag = pJobTags ? pJobTags->i_Find(C_JO_PICK) : -1;
    if (i_Tag >= 0 && pJobTags->bIsInteger(i_Tag))
      iJoinOrder = pJobTags->iValue(i_Tag);
    else
    if (i_Tag >= 0 && pJobTags->bIsString(i_Tag) && pJobTags->szValue(i_Tag))
      iJoinOrder = StrLib::iToI8((char*) pJobTags->szValue(i_Tag));
    p_joinOrdering =
        Card_JoinOrdering::pPick(p_streamPrmAll, iJoinOrder);

    if ( ! p_joinOrdering ) {
      vTrace("\n\nWARNING: INVALID JOIN ORDER IN /JO, PICKING THE BEST!!!\n\n"_Stz);
    }

  }

  if (! p_joinOrdering) {
    p_joinOrdering =
        Card_JoinOrdering::pPick(p_streamPrmAll,true);
  }

  if (! p_joinOrdering)  {

    Error xError(EC_MISSING_JOIN_INDEX,"Missing INDEX on TABLE"_Stz);

    throw xError;
  }

    m_pCI->E.p_deck->vAppendChild((new Card_Section) ->SYM(SF_NOTE, "Picked Ordering"_Stz));
  m_pCI->E.p_deck->vAppendChild(p_joinOrdering->pDupCardRecursive());

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 7) get the final join ordering string

  s4K sJoinOrdering;
  if (pFile) {
    p_joinOrdering->vJoinOrderString(sJoinOrdering, m_pCI->E.p_tableList, true);
    //vTrace("JoinOrder: %s\n"_Stz,sJoinOrder.szStz());
    pFile->vPrint("\nPicked:\n%s\n\n"_Stz, sJoinOrdering.szStz());
  }
  p_joinOrdering->vJoinOrderString(sJoinOrdering,m_pCI->E.p_tableList);
  //vTrace("JoinOrder: %s\n"_Stz,sJoinOrdering.szStz());
  pOptimiser->vJoinOrder(sJoinOrdering);

  if (pFile) {
    pFile->vClose();
    delete pFile;
    pFile = nullptr;
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

  DELETE_CARD(p_streamPrmAll);

  pBoard = m_pCI->E.pBoard;
  m_pCI->vPopEach();
  m_pCI->m_pBench->vRemove(pBoard);
  delete pBoard;

  m_pCI->vValidateBench();

 // m_pCI->PRINTBOARD_dbg();
  p_joinOrdering->vReorder(m_pCI->E.p_deck);
 // m_pCI->PRINTBOARD_dbg();


  DELETE_CARD(p_joinOrdering);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

  m_pCI->vValidateBench();

  //m_pCI->PRINTBOARD_dbg();

  //m_pCI->G.p_deck->vProjectionUpdate(m_pCI);

  m_pCI->pBoard()->pState()->vInsert(aOT[OT_JOIN_ORDERING]);

 // m_pCI->PRINTBOARD_dbg();

  m_pCI->vEndTransform(__LINE__);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
