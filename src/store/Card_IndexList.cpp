/*============================================================================*/
/* Card_IndexList.cpp -- Index List                                           */
/*============================================================================*/

#include "Card_IndexList.hpp"
#include "Card_TablePtn.hpp"
#include "AM.hpp"

#include "Index.hpp"
#include "Card_Index.hpp"
#include "Table.hpp"
#include "Card_IndexNm.hpp"
#include "Card_IdxColList.hpp"
#include "Card_IdxCol.hpp"
#include "CardIter.hpp"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction_Card(STORE, Card_IndexList, CK_INDEXLIST)
__aNewFunction(Card_IndexList,CN_CARD)
__vDeleteFunction(Card_IndexList,CN_CARD)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Card_IndexList::Card_IndexList(void)
: Card_symbol(CK_INDEXLIST, 3)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  _checkInitialised_(CN_CARD);

  _postcondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Card_IndexList::~Card_IndexList(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* produce composite <indexList> of table                                     */
/*----------------------------------------------------------------------------*/
Card_IndexList* Card_IndexList::pDerive(Table* pTable)
{
  _static_

  if (!pTable)
    return nullptr;

  IdxVec* pIdxVec = pTable->pIdxVec();
  if (! pIdxVec)
    return nullptr;

  Card_IndexList* p_indexList = new Card_IndexList;

  i8 nIndexes = pIdxVec->nItems();
  for (i8 i_Index = 0; i_Index < nIndexes; i_Index++) {
    Index* pIndex = pIdxVec->pGet(i_Index);

    Card_Index* p_index = Card_Index::pDerive(pIndex);
    p_indexList->vAppendChild(p_index);
  }

  return p_indexList;
}

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* delete all bounds (within this indexList)                                  */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vDeleteAll_bounds(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX))
    _pCard_Index(xIndexList.pChild())->vDeleteBounds();
}


/*----------------------------------------------------------------------------*/
/* find chosen index                                                          */
/*----------------------------------------------------------------------------*/
Card_Index* Card_IndexList::pFindChosenIndex(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {
    if (xIndexList.pChild()->pSymbol()->Y_bHas(P_ChosenIndex))
      return _pCard_Index(xIndexList.pChild());
  }

  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* choose appropriate index for crossJoin                                     */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vChoose_index_For_crossJoin(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {
    Card_Index* p_index = _pCard_Index(xIndexList.pChild());
    Card_Bounds* p_bounds = xIndexList.pChild()->pSub_bounds();
    if (! p_bounds)
      continue;
    Card_Bound* p_bound = p_bounds->pSub_bound();
    if (! p_bound)
      continue;
    p_index->vSet_Choose_index();
    p_bound->pSymbol()->Y_vSet(P_ChosenBound);
    return;
  }

}

/*----------------------------------------------------------------------------*/
/* choose appropriate index for indexJoin                                     */
/*----------------------------------------------------------------------------*/
// Of the indexes with an "==" bound, the one with the fewest rows per key
// (P_FanOut): a join on two columns, as partsupp on ps_partkey and ps_suppkey
// in TPC-H Q9, reads about 4 rows per arriving row through ps_partkey and 80
// through ps_suppkey; the other comparison stays a filter. Without fan-outs the
// first such index is taken, as before.
//
// The fan-out is the rows per key in one partition of the table. A join on the
// column the table is partitioned on reads one partition; a join on another
// column is broadcast and reads every partition (Card_Cast::eStageCast), so
// its rows per arriving row are the fan-out times the partitions. With lazy
// indexes the fan-out of ps_suppkey in one partition at SF100 (96 partitions)
// is 1 against 4 for ps_partkey, and Q09 took ps_suppkey: every lineitem row
// was broadcast to the 96 partitions of partsupp (52 s of the 104 s of the 22
// queries). Job tag /optimiser_off_join_ptn: the fan-out alone, as before.
void Card_IndexList::vChoose_index_For_indexJoin(Card_TablePtn* p_tablePtn)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  i8 nPtns = AM::PTNMAP::nPtnsInGrid();
  bool bPtnCost = nPtns > 1 && p_tablePtn && p_tablePtn->pSymbol() &&
                  ! AM::JOB::bHasTag("<optimiser_off_join_ptn>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);

  Card_Index* p_index_best = nullptr;
  Card_Bound* p_bound_best = nullptr;
  i8 nFanOut_best = 0;
  bool bFirst = AM::JOB::bHasTag("<optimiser_off_join_rows>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {
    if (! xIndexList.pChild()->pSub_bounds())
      continue;
    Card_Index* p_index = _pCard_Index(xIndexList.pChild());
    Kid xCI_bounds(p_index->pSub_bounds());
    while (xCI_bounds.bEach(CK_BOUND)) {
      Card_Bound* p_bound = _pCard_Bound(xCI_bounds.pChild());

      if (p_bound->bIsEBound()) {
        i8 nFanOut = p_index->pSymbol()->Y_bHas(P_FanOut) ? p_index->pSymbol()->Y_iGet(P_FanOut) : 0;
        if (bPtnCost && nFanOut > 0) {
          bool bOnPtn = false;
          if (Card_IdxColList* p_idxColList = p_index->pSub_idxColList()) {
            Kid xIdxCol(p_idxColList);
            if (xIdxCol.bEach(CK_IDXCOL))
              bOnPtn = Card_TablePtn::bColumnMatchesPtn(p_tablePtn->pSymbol(), xIdxCol.pChild()->pSymbol());
          }
          if (! bOnPtn)
            nFanOut *= nPtns;
        }
        if (! p_index_best ||
            (! bFirst && nFanOut > 0 && (nFanOut_best <= 0 || nFanOut < nFanOut_best))) {
          p_index_best = p_index;
          p_bound_best = p_bound;
          nFanOut_best = nFanOut;
        }
        break;
      }
    }
  }

  if (p_index_best) {
    p_index_best->vSet_Choose_index();
    p_bound_best->pSymbol()->Y_vSet(P_ChosenBound);
  }
}

/*----------------------------------------------------------------------------*/
/* choose the index for keyExists / keyNotExists                              */
/*----------------------------------------------------------------------------*/
// The lookup is made with a column of the arriving row: choose the index that
// has an "==" bound to a column. Taking the first index of the table could
// pick one that only has a bound to a literal (e.g. "ps_partkey < 10"), which
// left the comparison with the arriving column as a constraint on the table,
// where the arriving column is not known.
bool Card_IndexList::bChoose_index_For_keyExists(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {

    if (! xIndexList.pChild()->pSub_bounds())
      continue;

    Card_Index* p_index = _pCard_Index(xIndexList.pChild());

    Kid xCI_bounds(p_index->pSub_bounds());
    while (xCI_bounds.bEach(CK_BOUND)) {
      Card_Bound* p_bound = _pCard_Bound(xCI_bounds.pChild());
      if (! p_bound->bIsEBound())
        continue;
      Card_Term* p_term = p_bound->pGet_IfNot_idxCol();
      if (! p_term || ! p_term->pSymbol()->bIs_Col())
        continue;

      p_index->vSet_Choose_index();
      p_bound->pSymbol()->Y_vSet(P_ChosenBound);
      return true;
    }
  }

  return false;
}

/*----------------------------------------------------------------------------*/
/* choose appropriate index for indexScan                                     */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vChoose_index_For_indexScan(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {
    if (! xIndexList.pChild()->pSub_bounds())
      continue;

    Kid xCI_bounds(xIndexList.pChild()->pSub_bounds());
    while (xCI_bounds.bEach(CK_BOUND)) {
      if (_pCard_Bound(xCI_bounds.pChild())->bIsLBound() ||
          _pCard_Bound(xCI_bounds.pChild())->bIsUBound()) {
        _pCard_Index(xIndexList.pChild())->vSet_Choose_index();
        xCI_bounds.pChild()->pSymbol()->Y_vSet(P_ChosenBound);
        return;
      }
    }
  }

}

/*----------------------------------------------------------------------------*/
/* does this index-list have a bound logically equivalent to given compare?   */
/*----------------------------------------------------------------------------*/
bool Card_IndexList::bHasEquivalentBound(Card_RlnConj* p_rlnConj)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX)) {
    if (xIndexList.p_index()->bHasEquivalentBound(p_rlnConj))
      return true;
  }
  return false;
}

/*----------------------------------------------------------------------------*/
/* does an index in this indexList use sql result?                            */
/*----------------------------------------------------------------------------*/
bool Card_IndexList::bUsesSqyRsl(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  for (Kid xIndexList(this); xIndexList.bEach(CK_INDEX); /**/) {
    if (xIndexList.p_index()->bUsesSqlRsl())
      return true;
  }

  return false;
}

/*----------------------------------------------------------------------------*/
/* ensure types for all stream-columns                                        */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vApplyCast(CardIter *pCI, Card_Emit* p_Dic_expr)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  for (Kid xIndexList(this); xIndexList.bEach(CK_INDEX); /**/)
    xIndexList.p_index()->vApplyCast(pCI,/*??*/p_Dic_expr);
}

/*----------------------------------------------------------------------------*/
/* convert tblCol to stmCol                                                   */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vX_tblCol_To_expCol(CardIter* pCI)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xIndexList(this);
  while (xIndexList.bEach(CK_INDEX))
    xIndexList.p_index()->vX_tblCol_To_expCol(pCI);
}

/*----------------------------------------------------------------------------*/
/* validate                                                                   */
/*----------------------------------------------------------------------------*/
void Card_IndexList::vValidate(CardIter* pCI, i8 iDepth, Card* pParent)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  (void)Card::eValidate_parent_either(pCI, CK_p_TABLE, CK_NONE);

  // todo: why can indexList be empty? [295]
  vValidate_child_mayBe(CK_INDEX,CK_NONE);

  i8 nChosenIndexes = 0;
  for (Kid xIndexList(this); xIndexList.bEach(CK_INDEX); /**/) {
    pCI->E.p_index = xIndexList.p_index();
    if (pCI->E.p_index->pSymbol()->Y_bHas(P_ChosenIndex))
      nChosenIndexes++;
  }
  RASSERT(nChosenIndexes <= 1);

  UNUSED(pParent);
  Card::vValidate(pCI,iDepth,pParent);
  pCI->vValidateChildren(this,iDepth+1);
  vValidationPassed();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
