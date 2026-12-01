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

static d8 dPredSel(Card* p_card, Table* pTable, char cTblSyn)
{
  if (p_card->bIsCard(CK_RLNCONJ)) {
    Card_RlnConj* p_rlnConj = _pCard_RlnConj(p_card);
    return p_rlnConj->bIsJoinConj() ? 1.0 : dConjSel(p_rlnConj, pTable, cTblSyn);
  }
  bool bOr = p_card->bIsCard(CK_ORCONJ), bNot = p_card->bIsCard(CK_NOTCONJ);
  if (! bOr && ! bNot && ! p_card->bIsCard(CK_ANDCONJ) && ! p_card->bIsCard(CK_PREDICATE))
    return C_FILTER_COEFF;
  d8 dSel = bOr ? 0.0 : 1.0;
  Kid xKid(p_card);
  while (xKid.bEach()) {
    d8 d = dPredSel(xKid.pChild(), pTable, cTblSyn);
    if (bOr)
      dSel += d;
    else
      dSel *= d;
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
