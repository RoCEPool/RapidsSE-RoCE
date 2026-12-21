/*============================================================================*/
/* Card_FiltPredList.cpp -- Table List                                        */
/*============================================================================*/

#include "Card_FiltPredList.hpp"

#include "CardIter.hpp"

#include "Card_Predicate.hpp"
#include "Card_RlnConj.hpp"
#include "Card_Deck.hpp"
#include "Card_Filter.hpp"
#include "Card_Term.hpp"
#include "Card_Table.hpp"
#include "Card_TableNm.hpp"
#include "AM.hpp"

#include "CardIter.hpp"
#include "Card_StreamPer.hpp"
#include <string.h>

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction_Card(STORE,Card_FiltPredList,CK_FILTPREDLIST)
__aNewFunction(Card_FiltPredList,CN_CARD)
__vDeleteFunction(Card_FiltPredList,CN_CARD)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Card_FiltPredList::Card_FiltPredList(void)
: Card_symbol(CK_FILTPREDLIST, C_UNKNOWN)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  _checkInitialised_(CN_CARD);

  _postcondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Card_FiltPredList::~Card_FiltPredList(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
// The share of the rows of a table that its filter keeps. Every comparison
// was taken to keep C_FILTER_COEFF (0.3) of the rows, whatever it compares:
// TPC-H Q08's p_type = 'ECONOMY ANODIZED STEEL' keeps 1 part in 150, yet
// part-first orders were costed as if a third of the parts came through, and
// the plan went from region through customer and orders to 360K lineitems
// (from part: 40K). As DuckDB's cardinality estimator divides by the
// distinct count of the column, column = constant now keeps 1/NDV of the
// rows, column IN (k constants) k/NDV and column <> constant 1 - 1/NDV, with NDV counted on the table's data
// (STORE::nColumnDistinct; one node only). AND multiplies, OR adds (up to
// all the rows), NOT takes the rest; any other comparison keeps 0.3 as
// before. Job tag /optimiser_off_filter_sel: 0.3 for each comparison.
namespace STORE { i8 nColumnDistinct(Table* pTable, i8 iCol); }

static const d8 C_LIKE_COEFF = 0.10;

static bool bIsLike(Card* p_card)
{
  Symbol* pY = p_card->pSymbol();
  if (! pY)
    return false;
  for (i8 i = 0; i < pY->nFacets(); i++) {
    Stz* sz = pY->szFacet(i);
    if (sz && 0 == strncmp((char*) sz, "match", 5))
      return true;
  }
  return false;
}

static d8 dConjSel(Card_RlnConj* p_rlnConj, Table* pTable, char cTblSyn)
{
  if (! pTable)
    return C_FILTER_COEFF;
  Stz* szOp = p_rlnConj->szFacet(SF_RLN_OP);
  // column IN (k constants): the constants, the count (#k), the column last
  // (TPC-H Q07's n1.n_name in ('FRANCE', 'GERMANY'), made by OrFactor)
  if (p_rlnConj->pSymbol()->bHasFacet("inList"_Stz)) {
    i8 nKids = p_rlnConj->nChildCards();
    if (nKids < 3)
      return C_FILTER_COEFF;
    Symbol* pY_col = p_rlnConj->pGetChild(nKids - 1)->pSymbol();
    if (! pY_col->bHasFacet(SF_TBL_COL) || pY_col->cTblSyn() != cTblSyn)
      return C_FILTER_COEFF;
    for (i8 i = 0; i < nKids - 1; i++) {
      Symbol* pY = p_rlnConj->pGetChild(i)->pSymbol();
      if (pY->bHasFacet(SF_TBL_COL) || pY->bHasFacet(SF_EXP_COL))
        return C_FILTER_COEFF;
    }
    i8 nDistinct = nColumnDistinct(pTable, pY_col->iTo_ordinal(SF_TBL_COL) - 1);
    if (nDistinct <= 0)
      return C_FILTER_COEFF;
    d8 dSel = (d8) (nKids - 2) / (d8) nDistinct;
    return dSel > 1.0 ? 1.0 : dSel;
  }
  // LIKE (matchStart, matchMiddle, matchEnd, ...): a pattern keeps fewer rows
  // than a comparison of numbers. With the cost of more than one node
  // (Card_StreamPer::bClusterCost) a tenth, as other optimisers assume without
  // statistics of the strings; p_name like '%green%' of TPC-H Q9 keeps 5.4%,
  // and counted as 30% the order that reads all of partsupp before part cost
  // the same as the order that starts from part.
  if (bIsLike(p_rlnConj) && Card_StreamPer::bClusterCost())
    return C_LIKE_COEFF;
  if (p_rlnConj->nChildCards() != 2)
    return C_FILTER_COEFF;
  bool bEq = szOp && szOp->bSame("=="_Stz);
  bool bNe = szOp && szOp->bSame("!="_Stz);
  if (! bEq && ! bNe)
    return C_FILTER_COEFF;
  Symbol* pY_0 = p_rlnConj->pGetTerm_0()->pSymbol();
  Symbol* pY_1 = p_rlnConj->pGetTerm_1()->pSymbol();
  auto bCol = [](Symbol* pY) { return pY->bHasFacet(SF_TBL_COL) || pY->bHasFacet(SF_EXP_COL); };
  Symbol* pY_col = nullptr;
  if (pY_0->bHasFacet(SF_TBL_COL) && pY_0->cTblSyn() == cTblSyn && ! bCol(pY_1))
    pY_col = pY_0;
  else if (pY_1->bHasFacet(SF_TBL_COL) && pY_1->cTblSyn() == cTblSyn && ! bCol(pY_0))
    pY_col = pY_1;
  if (! pY_col)
    return C_FILTER_COEFF;
  i8 nDistinct = nColumnDistinct(pTable, pY_col->iTo_ordinal(SF_TBL_COL) - 1);
  if (nDistinct <= 0)
    return C_FILTER_COEFF;
  return bEq ? 1.0 / (d8) nDistinct : 1.0 - 1.0 / (d8) nDistinct;
}

// A bound of a range: column < literal (or <=, >, >=) with a whole number or
// a date 'YYYY-MM-DD' as the literal. Returns 0 (none), -1 (the column is at
// most the value) or 1 (at least); the column's ordinal and the value, a date
// as its day number.
static i8 iRangeBound(Card* p_card, char cTblSyn, i8& riOrdinal, d8& rdValue)
{
  if (! p_card->bIsCard(CK_RLNCONJ))
    return 0;
  Card_RlnConj* p_rlnConj = _pCard_RlnConj(p_card);
  // (two terms, or three when the literal is a date: column, DATE, 'YYYY-MM-DD')
  i8 nKids = p_rlnConj->nChildCards();
  if (p_rlnConj->bIsJoinConj() || nKids < 2 || nKids > 3)
    return 0;
  Stz* szOp = p_rlnConj->szFacet(SF_RLN_OP);
  if (! szOp)
    return 0;
  i8 iDir = (szOp->bSame("<"_Stz) || szOp->bSame("<="_Stz)) ? -1 : (szOp->bSame(">"_Stz) || szOp->bSame(">="_Stz)) ? 1 : 0;
  if (! iDir)
    return 0;
  Symbol* pY_first = p_rlnConj->pGetChild(0)->pSymbol();
  Symbol* pY_last = p_rlnConj->pGetChild(nKids - 1)->pSymbol();
  Symbol* pY_col = nullptr;
  Symbol* pY_lit = nullptr;
  if (pY_first->bHasFacet(SF_TBL_COL) && pY_first->cTblSyn() == cTblSyn) {
    pY_col = pY_first; pY_lit = pY_last;
  }
  else if (pY_last->bHasFacet(SF_TBL_COL) && pY_last->cTblSyn() == cTblSyn) {
    pY_col = pY_last; pY_lit = pY_first; iDir = -iDir;      // literal < column: the column is at least the value
  }
  if (! pY_col || pY_lit->bHasFacet(SF_TBL_COL) || pY_lit->bHasFacet(SF_EXP_COL))
    return 0;
  if (pY_lit->bHasFacet(SF_INT_LIT))
    rdValue = (d8) pY_lit->iTo_integer(SF_INT_LIT);
  else {
    // a date: DATE 'YYYY-MM-DD', in whichever facet of the literal the text is
    int iY = 0, iM = 0, iD = 0;
    bool bDate = false;
    for (i8 i = 0; i < pY_lit->nFacets() && ! bDate; i++) {
      Stz* sz = pY_lit->szFacet(i);
      const char* az = sz ? (const char*) sz : "";
      while (*az && (*az < '0' || *az > '9'))
        az++;
      bDate = 3 == sscanf(az, "%4d-%2d-%2d", &iY, &iM, &iD) && iY > 0 && iM >= 1 && iM <= 12 && iD >= 1 && iD <= 31;
    }
    if (! bDate)
      return 0;
    // (days from civil: the number of the day, proleptic Gregorian)
    iY -= iM <= 2;
    i8 iEra = (iY >= 0 ? iY : iY - 399) / 400;
    i8 iYoe = iY - iEra * 400;
    i8 iDoy = (153 * (iM + (iM > 2 ? -3 : 9)) + 2) / 5 + iD - 1;
    rdValue = (d8) (iEra * 146097 + iYoe * 365 + iYoe / 4 - iYoe / 100 + iDoy);
  }
  riOrdinal = pY_col->iTo_ordinal(SF_TBL_COL);
  return iDir;
}

static d8 dPredSel(Card* p_card, Table* pTable, char cTblSyn)
{
  if (p_card->bIsCard(CK_RLNCONJ)) {
    Card_RlnConj* p_rlnConj = _pCard_RlnConj(p_card);
    return p_rlnConj->bIsJoinConj() ? 1.0 : dConjSel(p_rlnConj, pTable, cTblSyn);
  }
  bool bOr = p_card->bIsCard(CK_ORCONJ), bNot = p_card->bIsCard(CK_NOTCONJ);
  if (! bOr && ! bNot && ! p_card->bIsCard(CK_ANDCONJ) && ! p_card->bIsCard(CK_PREDICATE))
    return bIsLike(p_card) && Card_StreamPer::bClusterCost() ? C_LIKE_COEFF : C_FILTER_COEFF;
  d8 dSel = bOr ? 0.0 : 1.0;
  // A column between two literals (both bounds under one AND), with the cost of
  // more than one node: the values between them over the distinct values of the
  // column, as if those were next to each other, which days are (TPC-H Q14's
  // month of l_shipdate keeps 1.2% of lineitem: 30 of 2526 days; two bounds
  // counted as 0.3 each kept 9%, and the order that starts from part and scans
  // lineitem whole looked cheaper than the month read through the index).
  struct { i8 iOrdinal; d8 dLow, dHigh; bool bLow, bHigh; } axRange[8];
  i8 nRanges = 0;
  bool bRanges = ! bOr && ! bNot && pTable && Card_StreamPer::bClusterCost();
  Kid xKid(p_card);
  while (xKid.bEach()) {
    i8 iOrdinal = 0;
    d8 dValue = 0.0;
    i8 iDir = bRanges ? iRangeBound(xKid.pChild(), cTblSyn, iOrdinal, dValue) : 0;
    if (iDir) {
      i8 k = 0;
      while (k < nRanges && axRange[k].iOrdinal != iOrdinal)
        k++;
      if (k < 8) {
        if (k == nRanges)
          axRange[nRanges++] = { iOrdinal, 0.0, 0.0, false, false };
        if (iDir > 0 && ! axRange[k].bLow) {
          axRange[k].bLow = true; axRange[k].dLow = dValue;
          continue;
        }
        if (iDir < 0 && ! axRange[k].bHigh) {
          axRange[k].bHigh = true; axRange[k].dHigh = dValue;
          continue;
        }
      }
    }
    d8 d = dPredSel(xKid.pChild(), pTable, cTblSyn);
    if (bOr)
      dSel += d;
    else
      dSel *= d;
  }
  for (i8 k = 0; k < nRanges; k++) {
    i8 nDistinct = (axRange[k].bLow && axRange[k].bHigh) ? nColumnDistinct(pTable, axRange[k].iOrdinal - 1) : 0;
    if (nDistinct > 0 && axRange[k].dHigh >= axRange[k].dLow) {
      d8 d = (axRange[k].dHigh - axRange[k].dLow + 1.0) / (d8) nDistinct;
      dSel *= d > 1.0 ? 1.0 : (d < 1.0 / (d8) nDistinct ? 1.0 / (d8) nDistinct : d);
    }
    else
      dSel *= (axRange[k].bLow ? C_FILTER_COEFF : 1.0) * (axRange[k].bHigh ? C_FILTER_COEFF : 1.0);
  }
  if (bNot)
    dSel = 1.0 - dSel;
  if (dSel > 1.0)
    dSel = 1.0;
  if (dSel < 1e-9)
    dSel = 1e-9;
  return dSel;
}

Card_FiltPredList* Card_FiltPredList::pExtractList(Card_Deck* p_deck)
{
  _static_

  i8 nFilters = 0;

  auto bLambda = [&nFilters] (Card* p_card) {

    if (!_pCard_RlnConj(p_card)->bIsJoinConj())
      nFilters++;

    return C_CONTINUE_RECURSION;
  };

  Card_FiltPredList* p_filtPredList = new Card_FiltPredList;

  // the filters of the tables of the <from>s of the deck (the deck's cards are
  // <from>s holding a <table> and maybe a <filter>; iterating <table> cards of
  // the deck found none, so join ordering never saw a filter)
  Kid xDeck(p_deck);
  while (xDeck.bEach(CK_o_FROM, CK_p_TABLE)) {

    Card_Table* p_table = _pCard_Table(xDeck.pSub1());
    Card_Filter* p_filter = xDeck.pChild()->pSub_filter();
    if (! p_filter)
      p_filter = p_table->pSub_filter();
    if (! p_filter)
      continue;

    Card_Predicate* p_predicate = p_filter->pSub_predicate();
    if (! p_predicate)
      continue;

    nFilters = 0;
    p_predicate->bLambdaWalk(CK_RLNCONJ, bLambda);

    if (nFilters) {
      Card_FiltPred* p_filtPred = new Card_FiltPred;
      char azTblSyn[4] = { '$', 'T', p_table->pSymbol()->cTblSyn(), '\0' };
      p_filtPred->SYM(SF_TBL_SYN, (Stz*)azTblSyn);
      p_filtPred->pSymbol()->Y_vSet(P_Count,nFilters);
      if (! AM::JOB::bHasTag("<optimiser_off_filter_sel>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
        Table* pTable = p_table->pSub_tableNm() ? Card_Table::pAccess_Table(p_table->pSub_tableNm()->szFacet(SF_TBL_NM)) : nullptr;
        d8 dSel = dPredSel(p_predicate, pTable, p_table->pSymbol()->cTblSyn());
        p_filtPred->pSymbol()->Y_vSet(P_FiltSel, (i8) (dSel * 1e9));
        if (AM::JOB::bHasTag("<filter_sel_trace>"_Stz))
          vTrace("filter sel %c: %lld comparisons, keeps %.6f\n"_Stz, p_table->pSymbol()->cTblSyn(), (long long) nFilters, dSel);
      }
      p_filtPredList->vAppendChild(p_filtPred);
    }
  }

  return p_filtPredList;
}


/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/


/*----------------------------------------------------------------------------*/
/* find the first cmpPred which uses given table                              */
/*----------------------------------------------------------------------------*/
i8 Card_FiltPredList::nFiltersFor(char cTblSyn)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xCI_filtPred(this);
  while (xCI_filtPred.bEach()) {
    Card_FiltPred* p_filtPred = _pCard_FiltPred(xCI_filtPred.pChild());

    if (p_filtPred->pSymbol()->cTblSyn() == cTblSyn) {
      i8 nFilter = p_filtPred->pSymbol()->Y_iGet(P_Count);
      return nFilter;
    }
  }

  return 0;

}

/*----------------------------------------------------------------------------*/
/* share of the rows of a table its filter keeps (pExtractList)               */
/*----------------------------------------------------------------------------*/
d8 Card_FiltPredList::dFilterSelFor(char cTblSyn)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xCI_filtPred(this);
  while (xCI_filtPred.bEach()) {
    Card_FiltPred* p_filtPred = _pCard_FiltPred(xCI_filtPred.pChild());
    if (p_filtPred->pSymbol()->cTblSyn() != cTblSyn)
      continue;
    if (p_filtPred->pSymbol()->Y_bHas(P_FiltSel))
      return (d8) p_filtPred->pSymbol()->Y_iGet(P_FiltSel) / 1e9;
    d8 dSel = 1.0;
    for (i8 n = p_filtPred->pSymbol()->Y_iGet(P_Count); n > 0; n--)
      dSel *= C_FILTER_COEFF;
    return dSel;
  }
  return 1.0;
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void Card_FiltPredList::vValidate(CardIter* pCI, i8 iDepth, Card* pParent)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  UNUSED(pParent);
  Card::vValidate(pCI,iDepth,pParent);
  pCI->vValidateChildren(this,iDepth+1);
  vValidationPassed();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
