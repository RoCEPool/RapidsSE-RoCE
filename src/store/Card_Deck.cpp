/*============================================================================*/
/* Card_Deck.cpp -- Board                                                    */
/*============================================================================*/

#include "Card_Deck.hpp"
#include "StatementCache.hpp"
namespace STORE { class Table; i8 iPtnDirectory(Table* pTable, i8 iIndexNo); }
#include <set>
#include <string>
#include "AM.hpp"
#include "Card_COLUMN.hpp"
#include "Card_TablePtn.hpp"
#include "Card_Cast.hpp"
#include "Card_Emit.hpp"
#include "Card_Expr.hpp"
#include "Card_Key.hpp"
#include "Card_Level.hpp"
#include "Card_StreamPtn.hpp"

#include "Card_OP.hpp"
#include "Card_Table.hpp"
#include "Card_Index.hpp"
#include "Card_TableNm.hpp"
#include "Card_Hash.hpp"
#include "Index.hpp"
#include "IndexDef.hpp"
#include "Table.hpp"
#include "CardIter.hpp"
#include "Grid.hpp"
#include "MY.hpp"
#include "Error.hpp"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction_Card(STORE, Card_Deck, CK_DECK)
__aNewFunction(Card_Deck, CN_CARD)
__vDeleteFunction(Card_Deck, CN_CARD)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Card_Deck::Card_Deck(void)
: Card_symbol(CK_DECK, C_UNKNOWN)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  _checkInitialised_(CN_CARD);

  _postcondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Card_Deck::~Card_Deck(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/*-- public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* add next casts                                                             */
/*----------------------------------------------------------------------------*/
// the column a GROUP BY emits for its key i_Key (by name) becomes a key of the stream
void Card_Deck::vAddEmittedKey(CardIter* pCI, Card_StreamPtn* p_streamPtn, Card_OP* p_OP, i8 i_Key)
{
  _static_

  Card_Emit* p_emit = p_OP->pSub_emit();
  for (i8 i = 0; p_emit && i < p_emit->nChildCards(); i++) {
    Card* p_child = p_emit->pGetChild(i);
    if (CK_EXPR != p_child->eCard() || 1 != p_child->nChildCards() ||
        ! p_child->pSymbol()->bHasFacet(SF_NMD_COL))
      continue;
    Symbol* pSymTerm = _pCard_Expr(p_child)->pGet_Symbol(0);
    if (pSymTerm && pSymTerm->bHasFacet(SF_KEY_COL) && pSymTerm->iTo_ordinal(SF_KEY_COL) == i_Key + 1)
      pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_child->pSymbol());
  }
}

void Card_Deck::vAddStageCasts(CardIter* pCI)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  Card_OP*         p_OP_prev          = nullptr;
  Card_Project*    p_project_prior    = nullptr;
  Card_Emit* p_arriving = nullptr;
  Card_Cast*       p_cast_prior       = nullptr;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

  eXK eStageCast;

  Card_StreamPtn* p_streamPtn = new Card_StreamPtn;

  pCI->vBeginEach();
  while (pCI->bEachOp()) {
    bool bKeysOfThis = false;   // this GROUP BY made keys of the stream by name

    if (CK_o_INDEXJOIN == pCI->E.e_Op ||
        CK_o_INDEXSCAN == pCI->E.e_Op ||
        CK_o_KEYEXISTS == pCI->E.e_Op ||
        CK_o_KEYNOTEXISTS == pCI->E.e_Op ||
        CK_o_CROSSJOIN == pCI->E.e_Op ||
        CK_o_SCAN == pCI->E.e_Op) {

      if (! p_OP_prev) {
        Card_Table* p_table_first = pCI->E.p_Op->pSub_table();
        //p_streamPtn->vAdd_streamKey(p_table_first->pSub_tablePtn()->pSymbol());
        pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_table_first->pSub_tablePtn()->pSymbol());
      }
      else {
        eStageCast = pCI->E.p_deck->eAddStageCast_toPrev_cast(pCI,
                                                              p_streamPtn,
                                                              p_project_prior,
                                                              p_cast_prior,
                                                              p_arriving,
                                                              pCI->E.p_Op);
        UNUSED(eStageCast);
        pCI->vRepositionOp();
       // pCI->PRINTBOARD_dbg();
        vDebugPoint();
      }

      p_OP_prev = pCI->E.p_Op;
      p_project_prior  = nullptr;
      p_cast_prior     = nullptr;
    }
    else if (CK_o_GBYAGG == pCI->E.e_Op && iRepartKey(pCI->E.p_Op) > 0) {
      // the rows of the GROUP BY go to the partition of the hash of its key
      // (bRepartition_gbyAgg): the groups of each partition are final
      Card_Key* p_key = pCI->E.p_Op->pSub_key();
      i8 i_Key = iRepartKey(pCI->E.p_Op) - 1;
      Symbol* pSym = p_key && i_Key < p_key->nChildCards() && CK_EXPR == p_key->pGetChild(i_Key)->eCard()
                       ? _pCard_Expr(p_key->pGetChild(i_Key))->pGet_Symbol(0) : nullptr;
      // (a key by its place in the row of the GROUP BY in front:
      // bRepartMerge_gbyAgg; it is hashed as it is)
      bool bPlace = pSym && ! pSym->bHasFacet(SF_TBL_COL) && pSym->bHasFacet(SF_EXP_COL);
      Card_Expr* p_expr = bPlace ? _pCard_Expr(p_key->pGetChild(i_Key))
                                 : pSym ? pCI->pBackSearch_expr_For_col(pSym, pCI->E.i_Op) : nullptr;
      if (! p_cast_prior || ! p_expr) {
        Error xError(EC_NOT_IMPLEMENTED, "the hash cast of a GROUP BY (repart_gbyagg)"_Stz,
                     (Stz*) __FILE__, __LINE__);
        throw xError;
      }
      p_cast_prior->SYM(SF_STG_CAST,"hashcast"_Stz);
      Card_Hash* p_hash = Card_Hash::pDerive(p_expr, bPlace ? nullptr : p_arriving, bPlace);
      pCI->vInsertBefore(p_hash, p_cast_prior);
      pCI->vRepositionOp();
      p_streamPtn->vDeleteAllChildren();
      if (! bPlace)
        pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, pSym);
      // and the column the GROUP BY emits for that key, by its name (a join on
      // it behind the GROUP BY, as on eagg_k0 of the eager aggregation, finds
      // its rows in their partition)
      // (not behind bRepartMerge_gbyAgg: a string key goes by the hash of all the keys)
      if (! bPlace) {
        vAddEmittedKey(pCI, p_streamPtn, pCI->E.p_Op, i_Key);
        bKeysOfThis = true;
      }
      p_project_prior  = nullptr;
      p_cast_prior     = nullptr;
    }
    else if (CK_o_GBYAGG == pCI->E.e_Op && pCI->E.p_Op->pSub_level() && AL_PARTITION == (eAL) pCI->E.p_Op->pSub_level()->pSymbol()->Y_iGet(P_Level) &&
             ! AM::JOB::bHasTag("<optimiser_off_repart_gbyagg>"_Stz) &&
             ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
      // A GROUP BY of the partitions on a key the stream is partitioned on (its
      // groups are final there): the column it emits for that key keeps the
      // partitioning, by its name. TPC-H Q02 groups the parts it keeps by
      // p_partkey (the DISTINCT of a decorrelated subquery) and joins partsupp
      // on that column: it was broadcast to every partition, each finding the
      // 1/48 of the keys it holds.
      Card_Key* p_key = pCI->E.p_Op->pSub_key();
      for (i8 i = 0; p_key && i < p_key->nChildCards(); i++) {
        if (CK_EXPR != p_key->pGetChild(i)->eCard())
          continue;
        Card_Expr* p_expr = _pCard_Expr(p_key->pGetChild(i));
        Symbol* pSym = 1 == p_expr->nChildCards() ? p_expr->pGet_Symbol(0) : nullptr;
        if (pSym && pSym->bHasFacet(SF_TBL_COL) && p_streamPtn->bHasSymbolRecursive(CK_p_STREAMKEY, pSym)) {
          vAddEmittedKey(pCI, p_streamPtn, pCI->E.p_Op, i);
          bKeysOfThis = true;
        }
      }
    }
    else if (CK_o_PROJECT == pCI->E.e_Op) {
      p_project_prior  = pCI->E.p_project;
      p_cast_prior     = nullptr;
    }
    else if (CK_o_CAST == pCI->E.e_Op) {
      p_cast_prior = pCI->E.p_cast;
    }

    // An operator that runs on the nodes or the origin (the merge of an aggregate, a sort)
    // takes the stream out of the partitions. What comes back is sent to every partition, so
    // the tables the stream was partitioned on say nothing any more: forget them, or
    // Card_Cast::eStageCast takes the stream for a partitioned one and broadcasts it again
    // (TPC-H Q11 with /optimiser_off_having_groups: every group once per partition).
    if (Card_Level* p_level = pCI->E.p_Op->pSub_level()) {
      eAL e_level = (eAL) p_level->pSymbol()->Y_iGet(P_Level);
      if (AL_NODE == e_level || AL_ORIGIN == e_level)
        p_streamPtn->vDeleteAllChildren();
    }

    // A key of the stream by the name of a column a GROUP BY emits holds for
    // the operator right behind the GROUP BY only: another one may emit
    // another column by that name (COL0).
    eCK e_this = pCI->E.e_Op;
    if (CK_o_PROJECT == e_this || CK_o_INDEXJOIN == e_this || CK_o_INDEXSCAN == e_this ||
        CK_o_KEYEXISTS == e_this || CK_o_KEYNOTEXISTS == e_this || CK_o_CROSSJOIN == e_this ||
        CK_o_SCAN == e_this || CK_o_AGGREG == e_this || CK_o_ORDAGG == e_this ||
        (CK_o_GBYAGG == e_this && ! bKeysOfThis))
      for (i8 i = p_streamPtn->nChildCards() - 1; i >= 0; i--) {
        Symbol* pSymKey = p_streamPtn->pGetChild(i)->pSymbol();
        if (pSymKey && pSymKey->bHasFacet(SF_NMD_COL) && ! pSymKey->bHasFacet(SF_TBL_COL)) {
          Card* p_k = p_streamPtn->pGetChild(i);
          p_streamPtn->vRemoveChild(p_k);
          delete p_k;
        }
      }

    // -- -- -- -- --
    if (pCI->E.p_Op->pSub_emit())
      p_arriving = pCI->E.p_Op->pSub_emit();
  }

  delete p_streamPtn;

 // pCI->PRINTBOARD_dbg();
  vDebugPoint();
}

/*----------------------------------------------------------------------------*/
/* local aggregation when the stream is partitioned on a group-by column      */
/*----------------------------------------------------------------------------*/
// A GROUP BY runs in three steps: each partition groups its own rows, each
// node merges the groups of its partitions, and the origin merges those of
// the nodes. When the stream is partitioned on a column it groups by, all the
// rows of a group are in one partition, so the groups of the partitions are
// already final and the two merges only cost time (Q18 groups lineitem on
// l_orderkey, its partition column, and merged 1.5M groups twice; Q16 groups
// on ps_suppkey after the stream is hash cast on it). DuckDB skips the merge
// the same way when the data is partitioned on the grouping keys
// (PhysicalPartitionedAggregate).
//
// This drops the node and origin merges, and lets the operators that work row
// by row on the groups (HAVING, a filter, a projection) run in the partitions
// too, so only the groups that pass leave them. The last operator of the deck
// stays at the origin, where the result is gathered. Job tag
// /optimiser_off_local_gbyagg leaves the plan as it was.

// the facets that make up a term of an emitted or key column
namespace
{
  struct ColShape
  {
    Stz* szAggFn = nullptr;   // aggregate function, if any
    i8   nAggFn  = 0;
    i8   nExpCol = 0;         // $n
    i8   iExpCol = 0;
    i8   nKeyCol = 0;         // $Kn
    i8   nOther  = 0;         // anything else but parentheses
  };

  // a GROUP BY behind a scalar subquery, which it carries as a key, is made
  // local or repartitioned like any other (bShapeOf, bRepartition_gbyAgg);
  // /optimiser_off_scalar_gbyagg: it keeps its merges, as before
  bool bScalarGbyAgg(void)
  {
    return ! AM::JOB::bHasTag("<optimiser_off_scalar_gbyagg>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
  }

  bool bShapeOf(Card* p_card, ColShape& rxShape)
  {
    if (! p_card || CK_EXPR != p_card->eCard())
      return false;
    Card_Expr* p_expr = _pCard_Expr(p_card);
    for (i8 i = 0; i < p_expr->nChildCards(); i++) {
      Card* p_child = p_expr->pGetChild(i);
      if (CK_TERM != p_child->eCard())
        return false;
      Symbol* pSym = p_child->pSymbol();
      if (pSym->bHasFacet(SF_AGG_FN)) {
        rxShape.szAggFn = pSym->szFacet(SF_AGG_FN);
        rxShape.nAggFn++;
      }
      // (a key first: the key that carries the value of a scalar subquery
      // through a GROUP BY, as in TPC-H Q11, is a $Kn that also names the
      // column $n it was made from)
      else if (pSym->bHasFacet(SF_KEY_COL) && (! pSym->bHasFacet(SF_EXP_COL) || bScalarGbyAgg()))
        rxShape.nKeyCol++;
      else if (pSym->bHasFacet(SF_EXP_COL)) {
        rxShape.iExpCol = pSym->iTo_ordinal(SF_EXP_COL);
        rxShape.nExpCol++;
      }
      else if (! pSym->bHasFacet(SF_PARENTHESIS))
        rxShape.nOther++;
    }
    return true;
  }

  // Is p_super a merge of the groups of p_part, column by column: the same
  // keys, and each aggregate of p_part merged by the matching function on the
  // same column (SUM of a SUM or COUNT, MIN of a MIN, MAX of a MAX)? Anything
  // else (an AVG put together from a SUM and a COUNT, say) is left alone.
  bool bMergesGroupsOf(Card_OP* p_super, Card_OP* p_part)
  {
    Card_Emit* p_emit_part  = p_part->pSub_emit();
    Card_Emit* p_emit_super = p_super->pSub_emit();
    Card_Key*  p_key_part   = p_part->pSub_key();
    Card_Key*  p_key_super  = p_super->pSub_key();
    if (! p_emit_part || ! p_emit_super || ! p_key_part || ! p_key_super)
      return false;
    if (p_emit_part->nChildCards() != p_emit_super->nChildCards() ||
        p_key_part->nChildCards()  != p_key_super->nChildCards())
      return false;

    for (i8 i = 0; i < p_emit_super->nChildCards(); i++) {
      ColShape xPart, xSuper;
      if (! bShapeOf(p_emit_part->pGetChild(i), xPart) ||
          ! bShapeOf(p_emit_super->pGetChild(i), xSuper))
        return false;

      if (0 == xSuper.nAggFn) {
        // a key column on both
        if (1 != xSuper.nKeyCol || xSuper.nExpCol || xSuper.nOther ||
            1 != xPart.nKeyCol  || xPart.nAggFn  || xPart.nOther)
          return false;
        continue;
      }

      if (1 != xSuper.nAggFn || 1 != xSuper.nExpCol || xSuper.iExpCol != i + 1 ||
          xSuper.nKeyCol || xSuper.nOther || 1 != xPart.nAggFn)
        return false;

      bool bMatch =
        (xSuper.szAggFn->bSame("SUM"_Stz) && (xPart.szAggFn->bSame("SUM"_Stz) ||
                                               xPart.szAggFn->bSame("COUNT"_Stz) ||
                                               xPart.szAggFn->bSame("COUNTALL"_Stz))) ||
        (xSuper.szAggFn->bSame("MIN"_Stz) && xPart.szAggFn->bSame("MIN"_Stz)) ||
        (xSuper.szAggFn->bSame("MAX"_Stz) && xPart.szAggFn->bSame("MAX"_Stz));
      if (! bMatch)
        return false;
    }
    return true;
  }

  eAL eLevelOf(Card* p_OP)
  {
    if (Card_Level* p_level = p_OP->pSub_level())
      return (eAL) p_level->pSymbol()->Y_iGet(P_Level);
    return AL_NONE;
  }

  // the groups of the statement must reach the origin (the HAVING over the
  // groups there, Steps_SqlCompiler.cpp); /optimiser_off_gbyagg_keep_origin:
  // as before, such a GROUP BY keeps all its merges
  bool bKeepOrigin(void)
  {
    return AM::JOB::bHasTag("<gbyagg_keep_origin>"_Stz);
  }

  // the op after i_Main, or C_UNKNOWN
  i8 iNextOp(Card_Deck* p_deck, i8 i_Main)
  {
    for (i8 i = i_Main + 1; i < p_deck->nChildCards(); i++)
      if (p_deck->pGetChild(i)->bIsOp())
        return i;
    return C_UNKNOWN;
  }
}

/*----------------------------------------------------------------------------*/
/* A scan of a replicated table that drives the partitions' stream reads the  */
/* whole table in every partition. That is what a join from it to a           */
/* partitioned table needs (each partition joins its own rows with its copy). */
/* When no inner join to a partitioned table follows before the stream leaves */
/* the partitions, every row came out once per partition:                     */
/*   select count(*) from nation          -> 25 x the number of partitions   */
/*   select ... from region, nation where ...                                */
/* Such a scan is marked; its table-buffer handler reads only in the first    */
/* partition of the grid (CombinedSrc, OpSketch::m_bScanOnce). Semi, anti and */
/* outer joins from such a stream to a partitioned table are not handled:     */
/* left as they were. Job tag /optimiser_off_replicated_scan_once.            */
/*----------------------------------------------------------------------------*/
thread_local std::set<std::string> Card_Deck::st_sScanOnce;

void Card_Deck::vMarkReplicatedScanOnce(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  st_sScanOnce.clear();
  if (AM::PTNMAP::nPtnsInGrid() <= 1 ||
      AM::JOB::bHasTag("<optimiser_off_replicated_scan_once>"_Stz))
    return;

  Card_OP* p_scan = nullptr;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp())
      continue;
    Card_OP* p_OP = (Card_OP*) p_main;
    eCK e_main = p_OP->eCard();

    // the stream has left the partitions
    if (AL_PARTITION != eLevelOf(p_OP))
      break;

    if (CK_o_SCAN != e_main && CK_o_INDEXSCAN != e_main && CK_o_INDEXJOIN != e_main &&
        CK_o_KEYEXISTS != e_main && CK_o_KEYNOTEXISTS != e_main && CK_o_CROSSJOIN != e_main)
      continue;
    Card_TablePtn* p_tablePtn = p_OP->pSub_tablePtn();
    if (! p_tablePtn)
      return;
    bool bReplicated = Card_COLUMN::bIsReplicated(p_tablePtn->pSymbol());

    if (! p_scan) {
      if (! bReplicated || (CK_o_SCAN != e_main && CK_o_INDEXSCAN != e_main))
        return;
      p_scan = p_OP;
      continue;
    }
    if (bReplicated)
      continue;
    // a partitioned table: an inner join makes the stream partitioned (each
    // partition joins its copy with its rows); the others are not handled
    return;
  }
  if (p_scan)
    st_sScanOnce.insert(std::string(p_scan->szCoord()->azChar()));
}

bool Card_Deck::bScanOnce(const char* azCoord)
{
  _static_

  return st_sScanOnce.count(std::string(azCoord)) != 0;
}

bool Card_Deck::bLocalise_gbyAgg(CardIter* pCI)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  if (AM::PTNMAP::nPtnsInGrid() <= 1)
    return false;

  // The columns the stream is partitioned on, as the stage casts will make it
  // (vAddStageCasts): the first table's partition column, then after each
  // join the partition column of the joined table, and on a hash cast the
  // column it is hashed on, which has the same values.
  Card_StreamPtn* p_streamPtn = new Card_StreamPtn;
  bool bStarted = false;
  bool bDone = false;
  bool bChanged = false;

  for (i8 i_Main = 0; i_Main < nChildCards() && ! bDone; i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp())
      continue;
    Card_OP* p_OP = (Card_OP*) p_main;
    eCK e_main = p_OP->eCard();

    // the stream has left the partitions
    if (AL_PARTITION != eLevelOf(p_OP))
      break;

    switch (e_main) {

      case CK_o_SCAN:
      case CK_o_INDEXSCAN:
      case CK_o_INDEXJOIN:
      case CK_o_KEYEXISTS:
      case CK_o_KEYNOTEXISTS:
      case CK_o_CROSSJOIN: {
        Card_TablePtn* p_tablePtn = p_OP->pSub_tablePtn();
        if (! p_tablePtn) {
          bDone = true;
          break;
        }
        Symbol* p_Y_tablePtn = p_tablePtn->pSymbol();

        if (! bStarted) {
          if (Card_COLUMN::bIsReplicated(p_Y_tablePtn)) {
            bDone = true;
            break;
          }
          pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_Y_tablePtn);
          bStarted = true;
          break;
        }

        if (CK_o_CROSSJOIN == e_main) {
          if (! Card_COLUMN::bIsReplicated(p_Y_tablePtn)) {
            p_streamPtn->vDeleteAllChildren();
            pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_Y_tablePtn);
          }
          break;
        }

        Card_IndexList* p_indexList = p_OP->pSub_indexList();
        Card_Index* p_index = p_indexList ? p_indexList->pFindChosenIndex() : nullptr;
        Card_Bound* p_bound = (p_index && p_index->pSub_bounds())
                                ? p_index->pSub_bounds()->pSub_bound() : nullptr;
        if (! p_bound || ! p_bound->pGet_idxCol() || ! p_index->pSub_idxColList()) {
          bDone = true;
          break;
        }
        Card_IdxCol* p_idxCol = p_index->pSub_idxColList()->pGetIdxCol_byIdxCol(
                                  p_bound->pGet_idxCol()->szFacet(SF_IDX_COL));
        Symbol* p_Y_tblCol_prior = p_bound->pGet_tblCol()
                                     ? p_bound->pGet_tblCol()->pSymbol() : nullptr;
        if (! p_idxCol) {
          bDone = true;
          break;
        }

        eXK eCast = Card_Cast::eStageCast(pCI, p_streamPtn, p_Y_tblCol_prior,
                                          p_Y_tablePtn, p_idxCol->pSymbol());
        if (XK_HASHCAST == eCast && p_Y_tblCol_prior &&
            ! Card_COLUMN::bIsReplicated(p_Y_tblCol_prior))
          pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_Y_tblCol_prior);
        break;
      }

      case CK_o_PROJECT:
      case CK_o_WHERE:
      case CK_o_FILTER:
      case CK_o_HASH:
      case CK_o_INFLATE:
      case CK_o_SORT:
        break;

      case CK_o_GBYAGG: {
        bDone = true;
        if (! bStarted)
          break;

        // no merges behind it: its groups are final in their partitions (made
        // local here before, or hash cast on a key by bRepartition_gbyAgg, whose
        // rows are then partitioned on that key); look on behind it
        {
          i8 i_n = iNextOp(this, i_Main);
          Card* p_n = C_UNKNOWN == i_n ? nullptr : pGetChild(i_n);
          bool bMerged = p_n && CK_o_GBYAGG == p_n->eCard() && AL_PARTITION != eLevelOf(p_n);
          if (! bMerged && C_UNKNOWN != i_n) {
            if (i8 iKey = iRepartKey(p_OP)) {
              Card_Key* p_key = p_OP->pSub_key();
              Symbol* pSym = p_key && iKey - 1 < p_key->nChildCards() && CK_EXPR == p_key->pGetChild(iKey - 1)->eCard()
                               ? _pCard_Expr(p_key->pGetChild(iKey - 1))->pGet_Symbol(0) : nullptr;
              if (! pSym)
                break;
              p_streamPtn->vDeleteAllChildren();
              pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, pSym);
            }
            bDone = false;
            break;
          }
        }

        // grouped on a column the stream is partitioned on?
        bool bOnPtnCol = false;
        if (Card_Key* p_key = p_OP->pSub_key()) {
          for (i8 i = 0; i < p_key->nChildCards() && ! bOnPtnCol; i++) {
            Card* p_child = p_key->pGetChild(i);
            if (CK_EXPR != p_child->eCard())
              continue;
            Card_Expr* p_expr = _pCard_Expr(p_child);
            if (1 != p_expr->nChildCards())
              continue;
            Symbol* pSym = p_expr->pGet_Symbol(0);
            if (pSym && pSym->bHasFacet(SF_TBL_COL) &&
                ! Card_COLUMN::bIsReplicated(pSym) &&
                p_streamPtn->bHasSymbolRecursive(CK_p_STREAMKEY, pSym))
              bOnPtnCol = true;
          }
        }
        if (! bOnPtnCol)
          break;

        // followed by the node and origin merges of its groups?
        i8 i_node   = iNextOp(this, i_Main);
        i8 i_origin = C_UNKNOWN == i_node ? C_UNKNOWN : iNextOp(this, i_node);
        if (C_UNKNOWN == i_origin)
          break;
        Card_OP* p_node   = (Card_OP*) pGetChild(i_node);
        Card_OP* p_origin = (Card_OP*) pGetChild(i_origin);
        if (CK_o_GBYAGG != p_node->eCard()   || AL_NODE   != eLevelOf(p_node) ||
            CK_o_GBYAGG != p_origin->eCard() || AL_ORIGIN != eLevelOf(p_origin) ||
            ! bMergesGroupsOf(p_node, p_OP) || ! bMergesGroupsOf(p_origin, p_OP))
          break;
        // the ORDER BY relies on the key order of the origin's merge (its sort was cut)
        if (p_origin->pSub_level()->pSymbol()->Y_bHas(P_OrderKept))
          break;

        // The groups must reach the origin (HAVING over the groups, job tag
        // <gbyagg_keep_origin>): the plan stays. Without the merge of the
        // nodes the origin took the groups of every partition one by one and
        // was slower than both merges together (TPC-H Q11, measured).
        if (bKeepOrigin())
          break;

        // drop the merges
        vRemoveChild(p_origin);
        delete p_origin;
        vRemoveChild(p_node);
        delete p_node;

        // the row-by-row operators on the groups run in the partitions too
        for (i8 i = iNextOp(this, i_Main); C_UNKNOWN != i; i = iNextOp(this, i)) {
          Card_OP* p_next = (Card_OP*) pGetChild(i);
          eCK e_next = p_next->eCard();
          if (AL_ORIGIN != eLevelOf(p_next) ||
              (CK_o_HAVING != e_next && CK_o_WHERE != e_next &&
               CK_o_FILTER != e_next && CK_o_PROJECT != e_next) ||
              C_UNKNOWN == iNextOp(this, i))
            break;
          p_next->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
        }

        // (a later GROUP BY on the same stream is looked at too, with the
        // repartitioning of GROUP BYs, Card_Deck::bRepartition_gbyAgg; before
        // that only the first one was)
        bChanged = true;
        if (AM::JOB::bHasTag("<optimiser_off_repart_gbyagg>"_Stz))
          break;
        bDone = false;
        break;
      }

      default:
        bDone = true;
        break;
    }
  }

  delete p_streamPtn;
  return bChanged;
}

/*----------------------------------------------------------------------------*/
/* A GROUP BY whose stream is not partitioned on a column it groups by: send  */
/* its rows to the partition of a key column (a hash cast) and group there.   */
/*----------------------------------------------------------------------------*/
// The groups of the partitions are then final, as in bLocalise_gbyAgg, and the
// node and origin merges go. They were one thread per node and one at the
// origin merging every group: TPC-H Q10 at SF100 on two nodes merged about
// 3.8 million groups by customer there, then sent each of them to all 48
// partitions (the join of customer behind it) and merged them twice more.
// DuckDB partitions the groups of a large aggregate by the hash of the key
// and finishes each partition in its own thread (radix-partitioned hash
// aggregate); the hash cast does that across partitions and nodes.
//
// Only a key column of an integer column of a table (a hash cast needs it in
// the arriving row, see Card_Hash), only merges that merge the groups column
// by column (bMergesGroupsOf). The GROUP BY gets P_Repart = the place of that
// key + 1 on its level card: Card_Stage starts a stage at it, vAddStageCasts
// makes the cast in front of it a hash cast on the key. Job tag
// /optimiser_off_repart_gbyagg leaves the merges.
namespace STORE { i8 nColumnDistinct(Table* pTable, i8 iCol); }

namespace
{
  // the symbol of the key column of a GROUP BY to hash on, and its place, or null
  Symbol* pRepartKey(CardIter* pCI, Card_OP* p_OP, i8 i_Main, i8& ri_Key, bool& rbThere)
  {
    rbThere = false;
    Card_Key* p_key = p_OP->pSub_key();
    if (! p_key)
      return nullptr;
    for (i8 i = 0; i < p_key->nChildCards(); i++) {
      Card* p_child = p_key->pGetChild(i);
      if (CK_EXPR != p_child->eCard())
        continue;
      Card_Expr* p_expr = _pCard_Expr(p_child);
      if (1 != p_expr->nChildCards())
        continue;
      Card_Term* p_term = p_expr->pGet_term(0);
      Symbol* pSym = p_expr->pGet_Symbol(0);
      if (! p_term || ! pSym || ! pSym->bHasFacet(SF_TBL_COL) || ! pSym->bIs_Col() ||
          Card_COLUMN::bIsReplicated(pSym) || CT_INTEGER != p_term->eCTVal())
        continue;
      // the arriving row has it (the hash is made from the row in front)
      if (! pCI->pBackSearch_expr_For_col(pSym, i_Main))
        continue;
      // Many groups only: few groups (a GROUP BY on c_nationkey) leave each
      // partition as a handful of rows that the merges take no time over,
      // while the hash cast would send every row and leave most partitions
      // without a group. The distinct values of the column in its table
      // (STORE::nColumnDistinct, sampled): at least 64 per partition.
      Table* pTable = nullptr;
      for (i8 j = i_Main - 1; j >= 0 && ! pTable; j--) {
        Card* p_c = pCI->E.p_deck->pGetChild(j);
        Card_Table* p_table = p_c->bIsOp() ? p_c->pSub_table() : nullptr;
        if (p_table && p_table->pSymbol()->cTblSyn() == pSym->cTblSyn() && p_table->pSub_tableNm())
          pTable = Card_Table::pAccess_Table(p_table->pSub_tableNm()->szFacet(SF_TBL_NM));
      }
      i8 nDistinct = pTable ? STORE::nColumnDistinct(pTable, pSym->iTo_ordinal(SF_TBL_COL) - 1) : -1;
      // Groups that stay at the origin (bKeepOrigin) and whose key is the
      // partition column of its table: the rows of a key are in one partition
      // already (the table was joined where its rows are), so the hash cast
      // would move every row to where it is. TPC-H Q11 groups partsupp by
      // ps_partkey; its plan is left as it was.
      if (bKeepOrigin() && pTable && pTable->pStreamDef() &&
          pTable->pStreamDef()->pGetColumn(pSym->iTo_ordinal(SF_TBL_COL) - 1)->bIsPtnKey())
        continue;
      bool bThereKey = false;
      // The key is the partition column of the table joined last: its rows
      // were joined where they are and nothing has moved them since, so the
      // rows of a key are in one partition and the groups are final there
      // without a hash cast (rbThere). TPC-H Q11 with its subquery kept:
      // partsupp is reached through ps_suppkey and grouped by ps_partkey.
      // (/optimiser_off_gbyagg_there: hash cast as before.)
      if (pTable && pTable->pStreamDef() &&
          pTable->pStreamDef()->pGetColumn(pSym->iTo_ordinal(SF_TBL_COL) - 1)->bIsPtnKey() &&
          ! AM::JOB::bHasTag("<optimiser_off_gbyagg_there>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
        bool bLast = false, bSeen = false;
        for (i8 j = i_Main - 1; j >= 0 && ! bSeen; j--) {
          Card* p_c = pCI->E.p_deck->pGetChild(j);
          if (! p_c->bIsOp())
            continue;
          eCK e_c = p_c->eCard();
          if (CK_o_HASH == e_c || CK_o_GBYAGG == e_c || CK_o_AGGREG == e_c || CK_o_ORDAGG == e_c ||
              CK_o_SORT == e_c || CK_o_LIMIT == e_c || CK_o_TOP == e_c)
            bSeen = true;
          else if (CK_o_SCAN == e_c || CK_o_INDEXSCAN == e_c || CK_o_INDEXJOIN == e_c || CK_o_CROSSJOIN == e_c ||
                   CK_o_KEYEXISTS == e_c || CK_o_KEYNOTEXISTS == e_c) {
            Card_Table* p_table = p_c->pSub_table();
            bLast = (CK_o_SCAN == e_c || CK_o_INDEXSCAN == e_c || CK_o_INDEXJOIN == e_c) &&
                    AL_PARTITION == eLevelOf(p_c) &&
                    p_table && p_table->pSymbol()->cTblSyn() == pSym->cTblSyn();
            bSeen = true;
          }
        }
        bThereKey = bLast;
      }
      // (job tag /repart_gbyagg_any: any number, for tests on small tables)
      if (nDistinct < 64 * AM::PTNMAP::nPtnsInGrid() && ! AM::JOB::bHasTag("<repart_gbyagg_any>"_Stz))
        continue;
      ri_Key = i;
      rbThere = bThereKey;
      return pSym;
    }
    return nullptr;
  }
}

bool Card_Deck::bRepartition_gbyAgg(CardIter* pCI)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  bool bTrace = AM::JOB::bHasTag(C_OPTIMISER_TRACE);

  if (AM::PTNMAP::nPtnsInGrid() <= 1)
    return false;

  bool bChanged = false;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp() || CK_o_GBYAGG != p_main->eCard() || AL_PARTITION != eLevelOf(p_main))
      continue;
    Card_OP* p_OP = (Card_OP*) p_main;

    // followed by the node and origin merges of its groups, and something after them
    i8 i_node   = iNextOp(this, i_Main);
    i8 i_origin = C_UNKNOWN == i_node ? C_UNKNOWN : iNextOp(this, i_node);
    if (C_UNKNOWN == i_origin || C_UNKNOWN == iNextOp(this, i_origin))
      continue;
    Card_OP* p_node   = (Card_OP*) pGetChild(i_node);
    Card_OP* p_origin = (Card_OP*) pGetChild(i_origin);
    if (CK_o_GBYAGG != p_node->eCard()   || AL_NODE   != eLevelOf(p_node) ||
        CK_o_GBYAGG != p_origin->eCard() || AL_ORIGIN != eLevelOf(p_origin) ||
        ! bMergesGroupsOf(p_node, p_OP) || ! bMergesGroupsOf(p_origin, p_OP)) {
      if (bTrace) vTrace("repart_gbyagg: GROUP BY %lld: not followed by its node and origin merges\n"_Stz, i_Main);
      continue;
    }

    // Behind it a join in the partitions: the merged groups are sent to every
    // partition for it, where each finds the few it holds. Hash cast on the
    // key, the groups are in one partition, and the join on that key of a
    // table partitioned on it needs no cast (vAddEmittedKey). TPC-H Q20 at
    // SF100 on 48 partitions: the DISTINCT of ps_suppkey behind a semi join
    // was merged on the nodes and the origin, 117 of 390 ms, and its 447,508
    // keys sent to 48 partitions for the join of supplier. Job tag
    // /optimiser_off_repart_before_join.
    bool bBeforeJoin = false;
    if (! AM::JOB::bHasTag("<optimiser_off_repart_before_join>"_Stz) &&
        ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz) && ! bKeepOrigin()) {
      Card* p_after = pGetChild(iNextOp(this, i_origin));
      bBeforeJoin = CK_o_INDEXJOIN == p_after->eCard() && AL_PARTITION == eLevelOf(p_after);
    }

    // the ORDER BY relies on the key order of the origin's merge (its sort was cut)
    // (no order outlives a join in the partitions: XF_Optimise_Cut_sort marks
    // the last GROUP BY in front of the sort, whatever is between them)
    if (! bBeforeJoin && p_origin->pSub_level()->pSymbol()->Y_bHas(P_OrderKept)) {
      if (bTrace) vTrace("repart_gbyagg: GROUP BY %lld: the ORDER BY relies on the order of its merge\n"_Stz, i_Main);
      continue;
    }

    // Only rows straight from the scans and joins: behind another GROUP BY or
    // a semi or anti join (IN, EXISTS) they are few, and the stage of the hash
    // cast costs more than the merges it saves (TPC-H Q18 at SF2 on two
    // nodes: 117 groups of the orders kept by the IN, 186 -> 236 ms).
    // A GROUP BY of the partitions whose groups are final there and that no
    // HAVING or filter cuts down (the DISTINCT of the keys a decorrelated
    // subquery joins on, TPC-H Q02) leaves the rows as many: it does not count.
    bool bStraight = true;
    bool bScalarAhead = false;
    for (i8 j = 0; j < i_Main; j++) {
      Card* p_c = pGetChild(j);
      eCK e_c = p_c->bIsOp() ? p_c->eCard() : CK_NONE;
      if (CK_o_GBYAGG == e_c && AL_PARTITION == eLevelOf(p_c)) {
        i8 j_n = iNextOp(this, j);
        Card* p_n = C_UNKNOWN == j_n ? nullptr : pGetChild(j_n);
        eCK e_n = p_n ? p_n->eCard() : CK_NONE;
        bool bFinal = ! (p_n && CK_o_GBYAGG == e_n && AL_PARTITION != eLevelOf(p_n));
        if (bFinal && CK_o_HAVING != e_n && CK_o_FILTER != e_n && CK_o_WHERE != e_n)
          continue;
      }
      if (CK_o_GBYAGG == e_c || CK_o_AGGREG == e_c || CK_o_ORDAGG == e_c ||
          CK_o_KEYEXISTS == e_c || CK_o_KEYNOTEXISTS == e_c ||
          CK_o_LIMIT == e_c || CK_o_TOP == e_c)
        bStraight = false;
      // The one row of a scalar subquery (an aggregate without keys) that is
      // cross joined with a table: behind it the rows are those of scans and
      // joins again, as many as without the subquery. TPC-H Q11 with its
      // subquery kept (/optimiser_off_having_groups or bHavingTwoPass): the
      // GROUP BY by ps_partkey behind the second pass over partsupp.
      if (CK_o_CROSSJOIN == e_c && bScalarAhead && bScalarGbyAgg())
        bStraight = true;
      if (CK_o_AGGREG == e_c)
        bScalarAhead = true;
      else if (CK_o_GBYAGG == e_c || CK_o_ORDAGG == e_c || CK_o_KEYEXISTS == e_c ||
               CK_o_KEYNOTEXISTS == e_c || CK_o_LIMIT == e_c || CK_o_TOP == e_c)
        bScalarAhead = false;
    }
    if (bBeforeJoin)
      bStraight = true;
    if (! bStraight && ! AM::JOB::bHasTag("<repart_gbyagg_any>"_Stz)) {
      if (bTrace) vTrace("repart_gbyagg: GROUP BY %lld: behind a GROUP BY or a semi join\n"_Stz, i_Main);
      continue;
    }

    i8 i_Key = -1;
    bool bThere = false;
    if (! pRepartKey(pCI, p_OP, i_Main, i_Key, bThere)) {
      if (bTrace) vTrace("repart_gbyagg: GROUP BY %lld: no integer key column with many values in the arriving row\n"_Stz, i_Main);
      continue;
    }
    if (bTrace) vTrace("repart_gbyagg: GROUP BY %lld: %s key %lld\n"_Stz, i_Main,
                       bThere ? "its rows are in the partition of" : "hash cast on", i_Key + 1);

    // The groups must reach the origin (job tag <gbyagg_keep_origin>, see
    // bLocalise_gbyAgg): the origin level stays and reads the final groups of
    // the partitions. TPC-H Q15 at SF100: each node merged 9 million rows of
    // the partitions into a million groups in one thread, a second of 1.7.
    if (bKeepOrigin()) {
      vRemoveChild(p_node);
      delete p_node;
      p_OP->pSub_level()->pSymbol()->Y_vSet(P_Repart, i_Key + 1);
      bChanged = true;
      break;
    }

    vRemoveChild(p_origin);
    delete p_origin;
    vRemoveChild(p_node);
    delete p_node;
    if (! bThere)
      p_OP->pSub_level()->pSymbol()->Y_vSet(P_Repart, i_Key + 1);

    // the row-by-row operators on the groups run in the partitions too
    for (i8 i = iNextOp(this, i_Main); C_UNKNOWN != i; i = iNextOp(this, i)) {
      Card_OP* p_next = (Card_OP*) pGetChild(i);
      eCK e_next = p_next->eCard();
      if (AL_ORIGIN != eLevelOf(p_next) ||
          (CK_o_HAVING != e_next && CK_o_WHERE != e_next &&
           CK_o_FILTER != e_next && CK_o_PROJECT != e_next) ||
          C_UNKNOWN == iNextOp(this, i))
        break;
      p_next->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    }
    return true;   // one at a time: bLocalise_gbyAgg then looks on behind it (XF.cpp)
  }
  return bChanged;
}

/*----------------------------------------------------------------------------*/
/* A GROUP BY at the origin straight behind final groups of the partitions:   */
/* each partition groups its rows first, the nodes and the origin merge.      */
/*----------------------------------------------------------------------------*/
// A COUNT(DISTINCT x) GROUP BY g is planned as a GROUP BY g, x and behind it
// a GROUP BY g with COUNT(x) at the origin. When the groups of g, x are final
// in the partitions (the stream is partitioned on x, bLocalise_gbyAgg, or hash
// cast on a key, bRepartition_gbyAgg), every row of them is in one partition
// only, so the GROUP BY g can count in the partitions and the nodes and the
// origin add the counts up, as for any GROUP BY. TPC-H Q16 at SF100: the
// origin grouped 11.9 million rows in one thread, 1.1 s of 2.0.
// Only COUNT, SUM, MIN and MAX of a column (each the column of its own place),
// keys that are columns in the same places, not when the groups must reach
// the origin (bKeepOrigin) or the ORDER BY relies on the order of the GROUP BY.
// Job tag /optimiser_off_split_origin_gbyagg leaves it.
namespace
{
  // the emitted columns of p_OP fit (see above): keys in place, one aggregate
  // of the column in its own place each
  bool bSplittable(Card_OP* p_OP)
  {
    Card_Emit* p_emit = p_OP->pSub_emit();
    Card_Key*  p_key  = p_OP->pSub_key();
    if (! p_emit || ! p_key || 0 == p_key->nChildCards())
      return false;
    i8 nAgg = 0;
    for (i8 i = 0; i < p_emit->nChildCards(); i++) {
      ColShape x;
      if (! bShapeOf(p_emit->pGetChild(i), x))
        return false;
      if (0 == x.nAggFn) {
        if (1 != x.nKeyCol || x.nExpCol || x.nOther)
          return false;
        continue;
      }
      if (1 != x.nAggFn || 1 != x.nExpCol || x.iExpCol != i + 1 || x.nKeyCol || x.nOther)
        return false;
      if (! x.szAggFn->bSame("COUNT"_Stz) && ! x.szAggFn->bSame("SUM"_Stz) &&
          ! x.szAggFn->bSame("MIN"_Stz) && ! x.szAggFn->bSame("MAX"_Stz))
        return false;
      nAgg++;
    }
    // each key is the column in the place the GROUP BY emits that key at
    for (i8 j = 0; j < p_key->nChildCards(); j++) {
      Card* p_child = p_key->pGetChild(j);
      if (CK_EXPR != p_child->eCard())
        return false;
      ColShape x;
      if (! bShapeOf(p_child, x) || 1 != x.nExpCol || x.nAggFn || x.nKeyCol || x.nOther)
        return false;
      i8 i_Emit = x.iExpCol - 1;
      if (i_Emit < 0 || i_Emit >= p_emit->nChildCards())
        return false;
      ColShape y;
      if (! bShapeOf(p_emit->pGetChild(i_Emit), y) || 1 != y.nKeyCol || y.nAggFn)
        return false;
    }
    return nAgg > 0;
  }

  // the merge of p_OP's groups at e_Level: COUNT added up, SUM, MIN, MAX as they are
  Card_OP* pMergeOf(Card_OP* p_OP, eAL e_Level)
  {
    Card_OP* p_merge = (Card_OP*) p_OP->pDupCardRecursive();
    p_merge->pSub_level()->pSymbol()->Y_vSet(P_Level, e_Level);
    Card_Emit* p_emit = p_merge->pSub_emit();
    for (i8 i = 0; i < p_emit->nChildCards(); i++) {
      Card_Expr* p_expr = _pCard_Expr(p_emit->pGetChild(i));
      for (i8 k = 0; k < p_expr->nChildCards(); k++) {
        Symbol* pSym = p_expr->pGetChild(k)->pSymbol();
        if (pSym->bHasFacet(SF_AGG_FN) && pSym->szFacet(SF_AGG_FN)->bSame("COUNT"_Stz))
          { pSym->aFacet(SF_AGG_FN)->m_sFacet = "SUM"_Stz; pSym->vChanged(true); }
      }
    }
    return p_merge;
  }
}

bool Card_Deck::bSplitOrigin_gbyAgg(CardIter* pCI)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
  UNUSED(pCI);

  bool bTrace = AM::JOB::bHasTag(C_OPTIMISER_TRACE);

  if (AM::PTNMAP::nPtnsInGrid() <= 1 || bKeepOrigin())
    return false;

  bool bChanged = false;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp() || CK_o_GBYAGG != p_main->eCard() || AL_PARTITION != eLevelOf(p_main))
      continue;
    Card_OP* p_part = (Card_OP*) p_main;

    // straight behind it a GROUP BY at the origin that is not its merge, and
    // something behind that
    i8 i_next  = iNextOp(this, i_Main);
    i8 i_after = C_UNKNOWN == i_next ? C_UNKNOWN : iNextOp(this, i_next);
    if (C_UNKNOWN == i_after)
      continue;
    Card_OP* p_next = (Card_OP*) pGetChild(i_next);
    if (CK_o_GBYAGG != p_next->eCard() || AL_ORIGIN != eLevelOf(p_next) ||
        bMergesGroupsOf(p_next, p_part))
      continue;
    if (p_next->pSub_level()->pSymbol()->Y_bHas(P_OrderKept) || ! bSplittable(p_next)) {
      if (bTrace) vTrace("split_origin_gbyagg: GROUP BY %lld: its columns do not split\n"_Stz, i_next);
      continue;
    }

    Card_OP* p_node   = pMergeOf(p_next, AL_NODE);
    Card_OP* p_origin = pMergeOf(p_next, AL_ORIGIN);
    if (! bMergesGroupsOf(p_node, p_next) || ! bMergesGroupsOf(p_origin, p_next)) {
      delete p_node;
      delete p_origin;
      if (bTrace) vTrace("split_origin_gbyagg: GROUP BY %lld: no merge made\n"_Stz, i_next);
      continue;
    }
    if (bTrace) vTrace("split_origin_gbyagg: GROUP BY %lld: in the partitions, merged on the nodes and the origin\n"_Stz, i_next);
    p_next->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    Card* p_after = pGetChild(i_after);
    vInsertChildBefore(p_node, p_after);
    vInsertChildBefore(p_origin, p_after);
    bChanged = true;
  }
  return bChanged;
}

namespace
{
  // the column of a table that key i_Key of the GROUP BY at i_Op stands for:
  // the key names a table's column, or a place in the row in front, which a
  // projection, or a GROUP BY as one of its own keys, made from one; else null
  Symbol* pTableColOfKey(Card_Deck* p_deck, i8 i_Op, i8 i_Key)
  {
    Card* p_expr = p_deck->pGetChild(i_Op)->pSub_key()->pGetChild(i_Key);
    for (i8 nSteps = 0; nSteps < 32; nSteps++) {
      if (CK_EXPR != p_expr->eCard() || 1 != p_expr->nChildCards())
        return nullptr;
      Symbol* pSym = _pCard_Expr(p_expr)->pGet_Symbol(0);
      if (! pSym)
        return nullptr;
      if (pSym->bHasFacet(SF_TBL_COL))
        return pSym;
      if (pSym->bHasFacet(SF_KEY_COL)) {
        Card_Key* p_key = p_deck->pGetChild(i_Op)->pSub_key();
        i8 k = pSym->iTo_ordinal(SF_KEY_COL) - 1;
        if (! p_key || k < 0 || k >= p_key->nChildCards())
          return nullptr;
        p_expr = p_key->pGetChild(k);
        continue;
      }
      if (! pSym->bHasFacet(SF_EXP_COL))
        return nullptr;
      i8 n = pSym->iTo_ordinal(SF_EXP_COL) - 1;
      Card_Emit* p_emit = nullptr;
      while (! p_emit && --i_Op >= 0)
        if (p_deck->pGetChild(i_Op)->bIsOp())
          p_emit = p_deck->pGetChild(i_Op)->pSub_emit();
      if (! p_emit || n < 0 || n >= p_emit->nChildCards())
        return nullptr;
      p_expr = p_emit->pGetChild(n);
    }
    return nullptr;
  }
}

/*----------------------------------------------------------------------------*/
/* The groups of the partitions are merged in the partitions, not by one      */
/* thread a node and one at the origin.                                       */
/*----------------------------------------------------------------------------*/
// What bLocalise_gbyAgg and bRepartition_gbyAgg leave merges on each node and
// at the origin: a GROUP BY whose keys are strings, or behind a semi join,
// and the COUNT of a COUNT(DISTINCT) that bSplitOrigin_gbyAgg put in the
// partitions. With many groups those merges are the single threads that the
// rest of the grid waits for. TPC-H Q16 at SF100 on 48 partitions: each
// partition has a row for nearly each of the 27,840 groups, the nodes merged
// 1,336,076 rows in one thread each and the origin 55,680, 60 of 626 ms;
// Q21: 805,600 rows by s_name, and its top 100 sorted at the origin.
//
// Here the partitions still group their own rows first (few rows then leave
// them), send each group to the partition of the hash of one of its keys, and
// merge there; the groups are final, the origin merge goes, and what works
// row by row on the groups runs in the partitions too. DuckDB merges the
// tables of its threads one radix partition a thread the same way.
//
// The key: a column of a table (integer or string) with at least two values
// a partition; many groups: the product of the distinct values of the keys at
// least 64 a partition. Job tag /optimiser_off_repart_merge; /repart_merge_any:
// any number of groups, for tests on small tables.
bool Card_Deck::bRepartMerge_gbyAgg(CardIter* pCI)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  bool bTrace = AM::JOB::bHasTag(C_OPTIMISER_TRACE);
  bool bAny = AM::JOB::bHasTag("<repart_merge_any>"_Stz);
  const i8 nPtns = AM::PTNMAP::nPtnsInGrid();

  if (nPtns <= 1 || bKeepOrigin())
    return false;

  bool bChanged = false;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp() || CK_o_GBYAGG != p_main->eCard() || AL_PARTITION != eLevelOf(p_main))
      continue;
    Card_OP* p_OP = (Card_OP*) p_main;
    i8 i_node   = iNextOp(this, i_Main);
    i8 i_origin = C_UNKNOWN == i_node ? C_UNKNOWN : iNextOp(this, i_node);
    if (C_UNKNOWN == i_origin || C_UNKNOWN == iNextOp(this, i_origin))
      continue;
    Card_OP* p_node   = (Card_OP*) pGetChild(i_node);
    Card_OP* p_origin = (Card_OP*) pGetChild(i_origin);
    if (CK_o_GBYAGG != p_node->eCard()   || AL_NODE   != eLevelOf(p_node) ||
        CK_o_GBYAGG != p_origin->eCard() || AL_ORIGIN != eLevelOf(p_origin) ||
        ! bMergesGroupsOf(p_node, p_OP) || ! bMergesGroupsOf(p_origin, p_OP) ||
        p_origin->pSub_level()->pSymbol()->Y_bHas(P_OrderKept)) {
      if (bTrace) vTrace("repart_merge: GROUP BY %lld: not followed by merges that can go%s\n"_Stz, i_Main,
                         p_origin->pSub_level() && p_origin->pSub_level()->pSymbol()->Y_bHas(P_OrderKept) ? " (order)" : "");
      continue;
    }

    Card_Key* p_key = p_node->pSub_key();
    d8 dGroups = 1.0;
    i8 i_Best = -1, nBest = 0;
    for (i8 i = 0; p_key && i < p_key->nChildCards(); i++) {
      if (CK_EXPR != p_key->pGetChild(i)->eCard())
        continue;
      Card_Expr* p_expr = _pCard_Expr(p_key->pGetChild(i));
      if (1 != p_expr->nChildCards())
        continue;
      Card_Term* p_term = p_expr->pGet_term(0);
      Symbol* pSym = pTableColOfKey(this, i_node, i);
      if (! p_term || ! pSym)
        continue;
      Table* pTable = nullptr;
      for (i8 j = i_Main - 1; j >= 0 && ! pTable; j--) {
        Card* p_c = pGetChild(j);
        Card_Table* p_table = p_c->bIsOp() ? p_c->pSub_table() : nullptr;
        if (p_table && p_table->pSymbol()->cTblSyn() == pSym->cTblSyn() && p_table->pSub_tableNm())
          pTable = Card_Table::pAccess_Table(p_table->pSub_tableNm()->szFacet(SF_TBL_NM));
      }
      i8 nDistinct = pTable ? STORE::nColumnDistinct(pTable, pSym->iTo_ordinal(SF_TBL_COL) - 1) : -1;
      if (bTrace) vTrace("repart_merge: GROUP BY %lld: key %lld has %lld values\n"_Stz, i_Main, i + 1, nDistinct);
      if (nDistinct <= 0)
        continue;
      dGroups *= (d8) nDistinct;
      if ((CT_INTEGER == p_term->eCTVal() || CT_VARCHAR == p_term->eCTVal()) && nDistinct > nBest &&
          p_expr->pGet_Symbol(0)->bHasFacet(SF_EXP_COL)) {
        i_Best = i;
        nBest = nDistinct;
      }
    }
    if (i_Best < 0 || (! bAny && (nBest < 2 * nPtns || dGroups < 64.0 * nPtns)))
      continue;
    if (bTrace) vTrace("repart_merge: GROUP BY %lld: its groups merged in the partition of key %lld\n"_Stz, i_Main, i_Best + 1);

    vRemoveChild(p_origin);
    delete p_origin;
    p_node->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    p_node->pSub_level()->pSymbol()->Y_vSet(P_Repart, i_Best + 1);
    for (i8 i = iNextOp(this, i_node); C_UNKNOWN != i; i = iNextOp(this, i)) {
      Card_OP* p_next = (Card_OP*) pGetChild(i);
      eCK e_next = p_next->eCard();
      if (AL_ORIGIN != eLevelOf(p_next) ||
          (CK_o_HAVING != e_next && CK_o_WHERE != e_next &&
           CK_o_FILTER != e_next && CK_o_PROJECT != e_next) ||
          C_UNKNOWN == iNextOp(this, i))
        break;
      p_next->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    }
    bChanged = true;
    i_Main = i_node;
  }
  return bChanged;
}

/*----------------------------------------------------------------------------*/
/* ORDER BY ... LIMIT n at the origin straight behind rows of the partitions: */
/* each partition sorts its rows and keeps n first.                           */
/*----------------------------------------------------------------------------*/
// The planner gives a sort of partitioned rows three levels (partitions,
// nodes, origin, each sorting and keeping n: TPC-H Q02). A sort behind a
// GROUP BY whose groups end at the origin got one, at the origin. When
// bLocalise_gbyAgg or bRepartition_gbyAgg take the merges away, the groups
// are final in the partitions and come to that one sort: TPC-H Q10 at SF100
// on two nodes sorted 3.9 million groups at the origin in one thread (9.8 s)
// to keep 20. Here a copy of the sort and of the limit runs in the
// partitions in front of them: the origin sorts 20 per partition. DuckDB
// does the same with its parallel top-N (each thread keeps n, then merge).
// Ties at the n-th row may keep another of the tied rows, as any top-n may.
// Optimisation name: topn_partitions.
bool Card_Deck::bTopN_toPartitions(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  if (AM::PTNMAP::nPtnsInGrid() <= 1)
    return false;

  bool bTrace = AM::JOB::bHasTag(C_OPTIMISER_TRACE);
  bool bChanged = false;
  i8 i_prev = C_UNKNOWN;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp())
      continue;
    i8 i_before = i_prev;
    i_prev = i_Main;
    if (CK_o_SORT != p_main->eCard() || AL_ORIGIN != eLevelOf(p_main) || C_UNKNOWN == i_before ||
        AL_PARTITION != eLevelOf(pGetChild(i_before)))
      continue;
    i8 i_limit = iNextOp(this, i_Main);
    Card* p_limit = C_UNKNOWN == i_limit ? nullptr : pGetChild(i_limit);
    if (! p_limit || CK_o_LIMIT != p_limit->eCard() || AL_ORIGIN != eLevelOf(p_limit))
      continue;
    Card* p_sortPtn  = p_main->pDupCardRecursive();
    Card* p_limitPtn = p_limit->pDupCardRecursive();
    p_sortPtn->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    p_limitPtn->pSub_level()->pSymbol()->Y_vSet(P_Level, AL_PARTITION);
    vInsertChildBefore(p_sortPtn, p_main);
    vInsertChildBefore(p_limitPtn, p_main);
    if (bTrace) vTrace("topn_partitions: sort %lld: each partition sorts and keeps %s first\n"_Stz,
                       i_Main, p_limit->szFacet(SF_INT_LIT));
    i_Main += 2;
    i_prev = i_Main;
    bChanged = true;
  }
  return bChanged;
}

// the place + 1 of the key a GROUP BY is hash cast on (bRepartition_gbyAgg), else 0
i8 Card_Deck::iRepartKey(Card* p_OP)
{
  _static_

  Card_Level* p_level = p_OP && p_OP->bIsOp() && CK_o_GBYAGG == p_OP->eCard() ? p_OP->pSub_level() : nullptr;
  return p_level && p_level->pSymbol()->Y_bHas(P_Repart) ? p_level->pSymbol()->Y_iGet(P_Repart) : 0;
}

/*----------------------------------------------------------------------------*/
/* A GROUP BY that runs in the partitions is merged twice: on each node (one  */
/* row per group leaves the node instead of one per group and partition) and  */
/* at the origin. On a cluster of one node the node merge saves no traffic,   */
/* and the origin merge repeats it on the same groups (TPC-H Q10: 38,000      */
/* groups with long string keys were merged, written out and read twice).     */
/* The node merge is dropped there; the origin merges the partitions. Only    */
/* when both merge the groups column by column (bMergesGroupsOf), so that the */
/* origin reads the rows of the partitions as it read those of the node.      */
/* Optimisation name: single_node_gbyagg.                                     */
/*----------------------------------------------------------------------------*/
bool Card_Deck::bDropNodeMerge_gbyAgg(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  if (AM::GRID::nKnownNodes() > 1)
    return false;

  bool bDropped = false;
  for (i8 i_Main = 0; i_Main < nChildCards(); i_Main++) {
    Card* p_main = pGetChild(i_Main);
    if (! p_main->bIsOp() || CK_o_GBYAGG != p_main->eCard() || AL_PARTITION != eLevelOf(p_main))
      continue;
    Card_OP* p_OP = (Card_OP*) p_main;
    i8 i_node   = iNextOp(this, i_Main);
    i8 i_origin = C_UNKNOWN == i_node ? C_UNKNOWN : iNextOp(this, i_node);
    if (C_UNKNOWN == i_origin)
      continue;
    Card_OP* p_node   = (Card_OP*) pGetChild(i_node);
    Card_OP* p_origin = (Card_OP*) pGetChild(i_origin);
    if (CK_o_GBYAGG != p_node->eCard()   || AL_NODE   != eLevelOf(p_node) ||
        CK_o_GBYAGG != p_origin->eCard() || AL_ORIGIN != eLevelOf(p_origin) ||
        ! bMergesGroupsOf(p_node, p_OP) || ! bMergesGroupsOf(p_origin, p_OP))
      continue;
    vRemoveChild(p_node);
    delete p_node;
    bDropped = true;
  }
  return bDropped;
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
eXK Card_Deck::eAddStageCast_toPrev_cast(CardIter*        pCI,
                                         Card_StreamPtn*  p_streamPtn,
                                         Card_Project*    p_project_prev,
                                         Card_Cast*       p_cast_prev,
                                         Card_Emit* p_emitted_prev,
                                         Card_OP*         p_OP_curr)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  UNUSED(p_project_prev);

  RASSERT(CK_o_INDEXJOIN == p_OP_curr->eCard() ||
          CK_o_INDEXSCAN == p_OP_curr->eCard() ||
          CK_o_KEYEXISTS == p_OP_curr->eCard() ||
          CK_o_KEYNOTEXISTS == p_OP_curr->eCard() ||
          CK_o_CROSSJOIN == p_OP_curr->eCard() ||
          CK_o_SCAN == p_OP_curr->eCard());

  RASSERT(p_streamPtn);

  // A cross join (a join without an index on its column, read in full) pairs
  // every arriving row with every row of the table: each arriving row must
  // reach every partition, unless the table is replicated, or every partition
  // has all the arriving rows (they come from replicated tables). It had no stage
  // cast, so each partition paired only its own rows (rows were lost when the
  // join order put such a join after the first table).
  if (CK_o_CROSSJOIN == p_OP_curr->eCard()) {
    Card_TablePtn* p_tablePtn_cross = p_OP_curr->pSub_tablePtn();
    bool bReplicated = p_tablePtn_cross &&
                       Card_COLUMN::bIsReplicated(p_tablePtn_cross->pSymbol());
    if (bReplicated || AM::PTNMAP::nPtnsInGrid() <= 1 || ! p_cast_prev || Card_Cast::bAllReplicated(p_streamPtn)) {
      if (p_tablePtn_cross)
        pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_tablePtn_cross->pSymbol());
      return XK_UNICAST;
    }
    p_cast_prev->SYM(SF_STG_CAST,"broadcast"_Stz);
    p_streamPtn->vDeleteAllChildren();
    if (p_tablePtn_cross)
      pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_tablePtn_cross->pSymbol());
    return XK_BROADCAST;
  }

  //Card_Table*      p_table_join      = p_OP_curr->pSub_table();
  //Card_From*       p_from_join       = p_OP_curr->pSub_from();
  Card_TablePtn*   p_tablePtn_join   = p_OP_curr->pSub_tablePtn();
  Card_IndexList*  p_indexList_join  = p_OP_curr->pSub_indexList();
  Card_Index*      p_index_join      = p_indexList_join->pFindChosenIndex();
  Card_IdxColList* p_idxColList_join = p_index_join->pSub_idxColList();
  Card_Bounds*     p_bounds_join     = p_index_join->pSub_bounds();
  Card_Bound*      p_bound_join      = p_bounds_join->pSub_bound();

  Card_Term* p_term_tblCol_hash      = p_bound_join->pGet_tblCol();
  Card_Term* p_term_idxCol_join   = p_bound_join->pGet_idxCol();

  Card_IdxCol* p_idxCol_join =
      p_idxColList_join->pGetIdxCol_byIdxCol(p_term_idxCol_join->szFacet(SF_IDX_COL));
  Symbol* p_Y_idxCol_join = p_idxCol_join->pSymbol();

  Symbol* p_Y_tblCol_prior = p_bound_join->pGet_tblCol()
                               ? p_bound_join->pGet_tblCol()->pSymbol()
                               : nullptr;

  Symbol* p_Y_tablePtn_join = p_tablePtn_join->pSymbol();

  // The arriving column is a column a GROUP BY emits for the key its rows were
  // hash cast on (bRepartition_gbyAgg, a key of the stream by its name), and
  // the table is partitioned on the joined column: its rows are already in the
  // partition of their key, as after a hash cast to the table.
  if (! p_Y_tblCol_prior && Card_TablePtn::bColumnMatchesPtn(p_Y_tablePtn_join, p_Y_idxCol_join) &&
      ! AM::JOB::bHasTag("<optimiser_off_repart_gbyagg>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
    Card_Term* p_term_other = p_bound_join->pGet_IfNot_idxCol();
    Symbol* pSymOther = p_term_other ? p_term_other->pSymbol() : nullptr;
    // the name of the arriving column: its own, or (renamed on the way, as the
    // key of a decorrelated subquery, _CRLKEY_Q2_ for COL0) the name of the
    // column at its place in the row in front
    Stz* szOther = pSymOther && pSymOther->bHasFacet(SF_NMD_COL) ? pSymOther->szFacet(SF_NMD_COL) : nullptr;
    Stz* szAtPlace = nullptr;
    if (pSymOther && pSymOther->bHasFacet(SF_EXP_COL) && p_emitted_prev) {
      i8 iPlace = pSymOther->iTo_ordinal(SF_EXP_COL);
      if (iPlace >= 1 && iPlace <= p_emitted_prev->nChildCards()) {
        Symbol* pSymAt = p_emitted_prev->pGetChild(iPlace - 1)->pSymbol();
        if (pSymAt && pSymAt->bHasFacet(SF_NMD_COL))
          szAtPlace = pSymAt->szFacet(SF_NMD_COL);
      }
    }
    bool bKey = false;
    for (i8 i = 0; (szOther || szAtPlace) && ! bKey && i < p_streamPtn->nChildCards(); i++) {
      Symbol* pSymKey = p_streamPtn->pGetChild(i)->pSymbol();
      if (CK_p_STREAMKEY != p_streamPtn->pGetChild(i)->eCard() || ! pSymKey->bHasFacet(SF_NMD_COL))
        continue;
      Stz* szKey = pSymKey->szFacet(SF_NMD_COL);
      bKey = (szOther && szKey->bSame(szOther)) || (szAtPlace && szKey->bSame(szAtPlace));
    }
    if (bKey) {
      p_streamPtn->vDeleteAllChildren();
      pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_Y_tablePtn_join);
      return XK_UNICAST;
    }
  }

  eXK eStageCast = Card_Cast::eStageCast(pCI,
                                         p_streamPtn,
                                         p_Y_tblCol_prior,
                                         p_Y_tablePtn_join,
                                         p_Y_idxCol_join);
  Card_Hash* p_hash_prior_new;
  switch (eStageCast) {

    // -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- --
    case XK_BROADCAST:
      // A broadcast sends each arriving row to every partition of the table,
      // and each partition answers for the rows it holds. That is right for
      // an inner join. It is wrong for the operators below: whether a row
      // has a match, or none, is a fact about all partitions together.
      //   keyExists    (IN, EXISTS)         one result row per partition
      //                                     that has a match
      //   keyNotExists (NOT IN, NOT EXISTS) one result row per partition
      //                                     that has no match
      //   left outer join                   one null-extended row per
      //                                     partition that has no match
      // These need the table to be partitioned on the column that is looked
      // up (PARTITION BY), so that one partition holds all matches. Refuse
      // the query instead of returning a wrong result.
      // The partition directory (IndexTree.cpp): when every key of the
      // joined index is in one partition and the table is all in this
      // process, each row goes to the partition that holds its key, as a
      // hash cast goes to the partition of its hash (TPC-H Q09 broadcast 320
      // thousand lineitem rows to every partition of orders, joined by
      // o_orderkey and partitioned by o_custkey). All the matches of a row
      // are then in the partition it reaches, so the operators below are
      // right too. Job tag /optimiser_off_ptn_directory: broadcast.
      if (AM::PTNMAP::nPtnsInGrid() > 1 && p_cast_prev && p_term_tblCol_hash &&
          p_term_tblCol_hash->eCTVal() == CT_INTEGER &&
          ! AM::JOB::bHasTag("<optimiser_off_ptn_directory>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
        i8 iDir = -1;
        Card_Table* p_table_dir = p_OP_curr->pSub_table();
        if (p_table_dir && p_table_dir->pSub_tableNm() && p_idxColList_join->nChildCards() == 1) {
          Index* pIndex = p_index_join->pGetIndex(p_table_dir->pSub_tableNm());
          Table* pTable = Card_Table::pAccess_Table(p_table_dir->pSub_tableNm()->szFacet(SF_TBL_NM));
          if (pIndex && pTable && pIndex->pIndexDef()->eKeyKind() == KE_INT && pIndex->pIndexDef()->nColumns() == 1)
            iDir = STORE::iPtnDirectory(pTable, pIndex->iIndexNo());
        }
        if (iDir >= 0) {
          p_cast_prev->SYM(SF_STG_CAST,"hashcast"_Stz);
          pCI->E.p_expr = pCI->pBackSearch_expr_For_col(p_term_tblCol_hash->pSymbol(), pCI->E.i_Op);
          p_hash_prior_new = Card_Hash::pDerive(pCI->E.p_expr, p_emitted_prev);
          p_hash_prior_new->pSymbol()->Y_vSet(P_PtnDir, iDir);
          pCI->vInsertBefore(p_hash_prior_new, p_cast_prev);
          return XK_HASHCAST;
        }
      }

      // An outer join, EXISTS or NOT EXISTS over a table that is not
      // partitioned on the joined column: the rows of that table are
      // redistributed. Stages in front of the query send each of its rows to
      // the partition of the hash of the joined column and store it there
      // (Steps_Optimiser.cpp writes them, IndexTree.cpp vExtern_RedistDonate
      // keeps the rows); the arriving rows are sent by the same hash, so the
      // partition a row reaches holds every row of its key, and the operator
      // reads them in place of the table (CombinedSrc::vRedistInflate). One
      // integer key, at most eight such joins a statement; otherwise the
      // query is refused as before. Job tag /optimiser_off_redist: refused (not
      // /optimiser_off_all: without it these queries have no plan at all).
      if (AM::PTNMAP::nPtnsInGrid() > 1 && p_cast_prev && p_term_tblCol_hash &&
          p_term_tblCol_hash->eCTVal() == CT_INTEGER && ! STORE::rbRedistNested() &&
          (CK_o_KEYEXISTS == p_OP_curr->eCard() || CK_o_KEYNOTEXISTS == p_OP_curr->eCard() ||
           (CK_o_INDEXJOIN == p_OP_curr->eCard() && p_OP_curr->pSub_outerJoin())) &&
          ! AM::JOB::bHasTag("<optimiser_off_redist>"_Stz)) {
        Card_Table* p_table_rd = p_OP_curr->pSub_table();
        std::vector<STORE::RedistPlan>* pvPlan = STORE::pRedistPlans(true);
        if (p_table_rd && p_table_rd->pSub_tableNm() && p_idxColList_join->nChildCards() == 1 &&
            p_tablePtn_join && p_tablePtn_join->pSymbol() && pvPlan->size() < 8) {
          Index* pIndex = p_index_join->pGetIndex(p_table_rd->pSub_tableNm());
          if (pIndex && pIndex->pIndexDef()->eKeyKind() == KE_INT && pIndex->pIndexDef()->nColumns() == 1) {
            STORE::RedistPlan xPlan;
            xPlan.sTable = (const char*) p_table_rd->pSub_tableNm()->szFacet(SF_TBL_NM)->azChar();
            xPlan.sIndex = (const char*) pIndex->pIndexDef()->szIndexNm()->azChar();
            xPlan.sKeyCol = (const char*) pIndex->pIndexDef()->pGetColumn(0)->szColNm()->azChar();
            xPlan.sTblSyn = std::string(1, p_tablePtn_join->pSymbol()->cTblSyn());
            pvPlan->push_back(xPlan);
            p_cast_prev->SYM(SF_STG_CAST,"hashcast"_Stz);
            pCI->E.p_expr = pCI->pBackSearch_expr_For_col(p_term_tblCol_hash->pSymbol(), pCI->E.i_Op);
            p_hash_prior_new = Card_Hash::pDerive(pCI->E.p_expr, p_emitted_prev);
            pCI->vInsertBefore(p_hash_prior_new, p_cast_prev);
            return XK_HASHCAST;
          }
        }
      }

      if (AM::PTNMAP::nPtnsInGrid() > 1) {
        bool bOuterJoin = CK_o_INDEXJOIN == p_OP_curr->eCard() && p_OP_curr->pSub_outerJoin();
        if (CK_o_KEYEXISTS    == p_OP_curr->eCard() ||
            CK_o_KEYNOTEXISTS == p_OP_curr->eCard() ||
            bOuterJoin) {
          Error xError(EC_NOT_IMPLEMENTED,
                       bOuterJoin
                         ? "an outer join needs its inner table to be partitioned on the join column"_Stz
                         : "IN, EXISTS and their negations over one table need that table to be partitioned on the column that is compared"_Stz,
                       (Stz*) __FILE__, __LINE__);
          throw xError;
        }
      }

      p_cast_prev->SYM(SF_STG_CAST,"broadcast"_Stz);

      break;

    // -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- --
    case XK_HASHCAST:
      p_cast_prev->SYM(SF_STG_CAST,"hashcast"_Stz);

      pCI->E.p_expr = pCI->pBackSearch_expr_For_col(p_term_tblCol_hash->pSymbol(), pCI->E.i_Op);
      p_hash_prior_new = Card_Hash::pDerive(pCI->E.p_expr, p_emitted_prev);

      pCI->vInsertBefore(p_hash_prior_new, p_cast_prev);

      break;

    // -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- -- --
    case XK_UNICAST:
      // no change to next card; default is unicast
      break;

    default:
      NEVER_REACH
  }

  return eStageCast;
}

/*----------------------------------------------------------------------------*/
/* find i_fold (reverse)                                                      */
/*----------------------------------------------------------------------------*/
Card_Expr* Card_Deck::p_expr_fold(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  if (Card_Emit* p_emitted_fold = this->p_emit_fold())
    return p_emitted_fold->pSub_expr();

  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* find i_fold (reverse)                                                      */
/*----------------------------------------------------------------------------*/
i8 Card_Deck::i_Fold(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  i8 nChildren = nChildCards();
  for (i8 i_Main = nChildren - 1; i_Main >= 0; i_Main--) {
    Card *pMain = pGetChild(i_Main);
    if (pMain->bIsCard(CK_o_FOLD))
      return i_Main;
  }

  return C_UNKNOWN;
}

/*----------------------------------------------------------------------------*/
/* find p_fold (reverse)                                                      */
/*----------------------------------------------------------------------------*/
Card_Fold* Card_Deck::p_fold(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  i8 nChildren = nChildCards();
  for (i8 i_Main = nChildren - 1; i_Main >= 0; i_Main--) {
    Card *pMain = pGetChild(i_Main);
    if (pMain->bIsCard(CK_o_FOLD))
      return _pCard_Fold(pMain);
  }

  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* find emit prior to fold (reverse)                                          */
/*----------------------------------------------------------------------------*/
Card_Emit* Card_Deck::p_emit_fold(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  i8 i_Fold = this->i_Fold();
  for (i8 i_Main = i_Fold - 1; i_Main >= 0; i_Main--) {
    Card *pMain = pGetChild(i_Main);
    if (Card_Emit* p_emit = pMain->pSub_emit())
      return p_emit;
  }

  return nullptr;
}


/*----------------------------------------------------------------------------*/
/* validate children                                                          */
/*----------------------------------------------------------------------------*/
void Card_Deck::vValidate(CardIter* pCI)
{
  _precondition_(_MAGIC_, _FOOTER_);

  //vMarksTestRecursive();

  vMarksClearRecursive();
  vMark1Recursive(MARK_UNVALID);

  RASSERT(0 == pCI->nAncestors());

  for (Kid xDeck(this); xDeck.bEach(); /**/) {

    Card* pChild = xDeck.pChild();

    eCK eChild = pChild->eCard();

    pCI->vMember(eChild,pChild);

    switch (eChild) {

      case CK_o_ABSJOIN:      pCI->E.p_absJoin->vValidate(pCI, 1, this); break;
      case CK_o_AGGREG:       pCI->E.p_aggreg->vValidate(pCI, 1, this); break;
      case CK_ANDCONJ:      pCI->E.p_andConj->vValidate(pCI, 1, this); break;

      case CK_PREDICATE:     pCI->E.p_predicate->vValidate(pCI, 1, this); break;
      case CK_BOUND:        pCI->E.p_bound->vValidate(pCI, 1, this); break;
      case CK_BOUNDS:       pCI->E.p_bounds->vValidate(pCI, 1, this); break;

      case CK_o_CALL:         pCI->E.p_call->vValidate(pCI, 1, this); break;
      case CK_o_CAST:         pCI->E.p_cast->vValidate(pCI, 1, this); break;

      case CK_p_CONSTRAINT:   pCI->E.p_constraint->vValidate(pCI, 1, this); break;
      case CK_CORRCOLS:     pCI->E.p_corrCols->vValidate(pCI, 1, this); break;
      case CK_o_CORRELATION:  pCI->E.p_correlation->vValidate(pCI, 1, this); break;
      case CK_COSTJOINING:  pCI->E.p_costJoining->vValidate(pCI, 1, this); break;
      case CK_COSTNETWORK:  pCI->E.p_costNetwork->vValidate(pCI, 1, this); break;
      case CK_COSTSTREAM:   pCI->E.p_costQuery->vValidate(pCI, 1, this); break;
      case CK_COSTUNICAST:  pCI->E.p_costUnicast->vValidate(pCI, 1, this); break;
      case CK_COUNT:        pCI->E.p_count->vValidate(pCI, 1, this); break;
      case CK_o_CROSSJOIN:    pCI->E.p_crossJoin->vValidate(pCI, 1, this); break;

      case CK_p_EMIT:         pCI->E.p_emit->vValidate(pCI, 1, this); break;
      case CK_EXPR:         pCI->E.p_expr->vValidate(pCI, 1, this); break;

      case CK_o_FILTER:       pCI->E.p_filter->vValidate(pCI, 1, this); break;
      case CK_FILTPRED:     pCI->E.p_filtPred->vValidate(pCI, 1, this); break;
      case CK_FILTPREDLIST: pCI->E.p_filtPredList->vValidate(pCI, 1, this); break;
      case CK_o_FOLD:         pCI->E.p_fold->vValidate(pCI, 1, this); break;
      case CK_o_FROM:         pCI->E.p_from->vValidate(pCI, 1, this); break;

      case CK_o_GBYAGG:       pCI->E.p_gbyAgg->vValidate(pCI, 1, this); break;

      case CK_o_HASH:         pCI->E.p_hash->vValidate(pCI, 1, this); break;
      case CK_o_HAVING:       pCI->E.p_having->vValidate(pCI, 1, this); break;
      case CK_HSHCOL:       pCI->E.p_hshCol->vValidate(pCI, 1, this); break;

      case CK_IDXCOL:       pCI->E.p_idxCol->vValidate(pCI, 1, this); break;
      case CK_IDXCOLLIST:   pCI->E.p_idxColList->vValidate(pCI, 1, this); break;
      case CK_INDEX:        pCI->E.p_index->vValidate(pCI, 1, this); break;
      case CK_o_INDEXJOIN:    pCI->E.p_indexJoin->vValidate(pCI, 1, this); break;
      case CK_INDEXLIST:    pCI->E.p_indexList->vValidate(pCI, 1, this); break;
      case CK_INDEXNM:      pCI->E.p_indexNm->vValidate(pCI, 1, this); break;
      case CK_o_INDEXSCAN:    pCI->E.p_indexScan->vValidate(pCI, 1, this); break;
      case CK_o_INFLATE:      pCI->E.p_inflate->vValidate(pCI, 1, this); break;
      case CK_p_INJECTABLE:     pCI->E.p_injectable->vValidate(pCI, 1, this); break;

      case CK_JOINCAST:     pCI->E.p_joinCast->vValidate(pCI, 1, this); break;
      case CK_JOINESTIMATE: pCI->E.p_joinEstimate->vValidate(pCI, 1, this); break;
      case CK_JOINORDER:    pCI->E.p_joinOrder->vValidate(pCI, 1, this); break;
      case CK_JOINORDERING: pCI->E.p_joinOrdering->vValidate(pCI, 1, this); break;
      case CK_JOINPREDLIST:   pCI->E.p_joinPredList->vValidate(pCI, 1, this); break;

      case CK_p_KEY:          pCI->E.p_key->vValidate(pCI, 1, this); break;
      case CK_KEYCELLS:       pCI->E.p_keyCells->vValidate(pCI, 1, this); break;
      case CK_o_KEYEXISTS:    pCI->E.p_keyExists->vValidate(pCI, 1, this); break;
      case CK_o_KEYNOTEXISTS: pCI->E.p_keyNotExists->vValidate(pCI, 1, this); break;

      case CK_p_LEVEL:        pCI->E.p_level->vValidate(pCI, 1, this); break;
      case CK_o_LIMIT:        pCI->E.p_limit->vValidate(pCI, 1, this); break;

      case CK_MAP:            pCI->E.p_map->vValidate(pCI, 1, this); break;
      case CK_p_MAPPING:      pCI->E.p_mapping->vValidate(pCI, 1, this); break;

      case CK_p_NEEDED:       pCI->E.p_needed->vValidate(pCI, 1, this); break;
      case CK_NOTE:           pCI->E.p_note->vValidate(pCI, 1, this); break;
      case CK_NOTCONJ:        pCI->E.p_notConj->vValidate(pCI, 1, this); break;

      case CK_ON:             pCI->E.p_on->vValidate(pCI, 1, this); break;
      case CK_o_ORDAGG:       pCI->E.p_ordAgg->vValidate(pCI, 1, this); break;
      case CK_ORCONJ:         pCI->E.p_orConj->vValidate(pCI, 1, this); break;
      case CK_OUTERCOLNM:     pCI->E.p_outerColNm->vValidate(pCI, 1, this); break;
      case CK_OUTERJOIN:      pCI->E.p_outerJoin->vValidate(pCI, 1, this); break;

      case CK_PAYLOADCELLS:   pCI->E.p_payloadCells->vValidate(pCI, 1, this); break;
      case CK_o_PDSROW:       pCI->E.p_pdsRow->vValidate(pCI, 1, this); break;
      case CK_o_PROJECT:      pCI->E.p_project->vValidate(pCI, 1, this); break;

      case CK_RLNCONJ:        pCI->E.p_rlnConj->vValidate(pCI, 1, this); break;
      case CK_ROWCOUNT:       pCI->E.p_rowCount->vValidate(pCI, 1, this); break;
      case CK_ROWSIZE:        pCI->E.p_rowSize->vValidate(pCI, 1, this); break;

      case CK_o_SCAN:         pCI->E.p_scan->vValidate(pCI, 1, this); break;
      case CK_SECTION:        pCI->E.p_section->vValidate(pCI, 1, this); break;
      case CK_o_SEND:         pCI->E.p_send->vValidate(pCI, 1, this); break;
      case CK_o_SORT:         pCI->E.p_sort->vValidate(pCI, 1, this); break;
      case CK_o_STAGE:        pCI->E.p_stage->vValidate(pCI, 1, this); break;
      case CK_STREAMHEAD:     pCI->E.p_streamHead->vValidate(pCI, 1, this); break;
      case CK_STREAMJOIN:     pCI->E.p_streamJoin->vValidate(pCI, 1, this); break;
      case CK_p_STREAMKEY:    pCI->E.p_streamKey->vValidate(pCI, 1, this); break;
      case CK_STREAMPER:      pCI->E.p_streamPer->vValidate(pCI, 1, this); break;
      case CK_STREAMPTN:      pCI->E.p_streamPtn->vValidate(pCI, 1, this); break;
      case CK_STREAMSET:      pCI->E.p_streamSet->vValidate(pCI, 1, this); break;
      case CK_SUBQUERY:       pCI->E.p_subQuery->vValidate(pCI, 1, this); break;
      case CK_SUBSET:         pCI->E.p_subSet->vValidate(pCI, 1, this); break;

      case CK_p_TABLE:        pCI->E.p_table->vValidate(pCI, 1, this); break;
      case CK_TABLELIST:      pCI->E.p_tableList->vValidate(pCI, 1, this); break;
      case CK_TABLENM:        pCI->E.p_tableNm->vValidate(pCI, 1, this); break;
      case CK_TABLEPTN:       pCI->E.p_tablePtn->vValidate(pCI, 1, this); break;
      case CK_TABLESIZE:      pCI->E.p_tableSize->vValidate(pCI, 1, this); break;
      case CK_TERM:           pCI->E.p_term->vValidate(pCI, 1, this); break;
      case CK_o_TOP:          pCI->E.p_top->vValidate(pCI, 1, this); break;
      case CK_TOPOLOGY:       pCI->E.p_topology->vValidate(pCI, 1, this); break;

      case CK_UNIQUE:         pCI->E.p_unique->vValidate(pCI, 1, this); break;

      case CK_o_WHERE:        pCI->E.p_where->vValidate(pCI, 1, this); break;

      default:
        NEVER_REACH
    }

  }

  RASSERT(0 == pCI->nAncestors());

  vValidationPassed();

  vMark1RecursiveIf(MARK_BLANK, MARK_VALID);

  if (Card* pCard_notValidate = pFindMark1Recursive(MARK_UNVALID)) {
   // pCI->PRINTBOARD_dbg();
    pCard_notValidate->vDump(__func__);
    vDebugPoint();
    NEVER_REACH
  }

  if (Card* pCard_notValidate = pFindMark1Recursive(MARK_DUPLICATE)) {
   // pCI->PRINTBOARD_dbg();
    pCard_notValidate->vDump(__func__);
    vDebugPoint();
    NEVER_REACH
  }

  vMarksClearRecursive();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
