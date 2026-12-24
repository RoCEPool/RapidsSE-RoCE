/*============================================================================*/
/* Card_StreamPer.cpp -- Join Permutation Sequence                          */
/*============================================================================*/

#include "Card_StreamPer.hpp"
#include <math.h>

#include "Card_Predicate.hpp"
#include "Card_RlnConj.hpp"
#include "Card_RlnConj.hpp"
#include "Card_FiltPred.hpp"
#include "Card_FiltPredList.hpp"
#include "Card_StreamSet.hpp"
#include "Card_JoinPredList.hpp"
#include "Card_Table.hpp"
#include "Card_TableList.hpp"
#include "Card_Term.hpp"
#include "CardIter.hpp"
#include "AM.hpp"
#include "Card_RowCount.hpp"
#include "Card_Index.hpp"
#include "Card_IndexList.hpp"
#include "Card_IdxColList.hpp"
#include "Card_TablePtn.hpp"
#include "Card_COLUMN.hpp"
#include "Card_Deck.hpp"
#include <string>
#include "Job.hpp"

// (the steps of the order costed last, for the lines of job tag /jo_costs)
static thread_local std::string gsCostSteps;


namespace STORE { class Table; i8 iPtnDirectoryLocal(Table* pTable, i8 iIndexNo); }


/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction_Card(STORE, Card_StreamPer, CK_STREAMPER)
__aNewFunction(Card_StreamPer, CN_CARD)
__vDeleteFunction(Card_StreamPer, CN_CARD)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Card_StreamPer::Card_StreamPer(void)
: Card_symbol(CK_STREAMPER, C_UNKNOWN)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  _checkInitialised_(CN_CARD);

  _postcondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Card_StreamPer::~Card_StreamPer(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

// added to the network cost of a join sequence whose intermediate result
// explodes (see bExplodes), so that it ranks after every other sequence
static const i8 C_EXPLOSION_PENALTY = (i8)1 << 50;

/*----------------------------------------------------------------------------*/
/* estimate the query cost of this join permutation sequence                  */
/*----------------------------------------------------------------------------*/
void Card_StreamPer::vEstStreamCost(CardIter* pCI,
                                    Card_TableList* p_tableList,
                                    Card_FiltPredList* p_filtPredList,
                                    Card_Deck* p_pipeline,
                                    Card_JoinPredList* p_joinPredList)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  i8 i_Permutation = pSymbol()->Y_iGet(P_Permutation);
  if (571 == i_Permutation)
    vDebugPoint();

  i8 nUnfiltBuff_prev_join  = 0;
  i8 nUnfiltBuff_producedBy_join = 0;

  i8 nSumNetworkCost = 0;
  i8 nSumUnicastCost = 0;

  i8 i_Join = 0;

  i8 nFilterPred_prev = 0;

  Card_StreamPtn* p_streamPtn = new Card_StreamPtn;

  Kid xStreamPer(this);
  while (xStreamPer.bEach()) {

    nUnfiltBuff_prev_join = nUnfiltBuff_producedBy_join;

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // stream head

    // calculate the buffers produced at the start of join sequence
    if (xStreamPer.pChild()->bIsCard(CK_STREAMHEAD)) {

      // get info of stream start
      char cTblSyn_head = xStreamPer.p_streamHead()->pSymbol()->cTblSyn();

      nUnfiltBuff_producedBy_join = p_tableList->nGetTableSize(cTblSyn_head) * C_EXPANSION_COEFF;

      nFilterPred_prev = p_filtPredList->nFiltersFor(cTblSyn_head);

      //p_streamPtn->vAdd_streamKey(p_tableList->pGetTablePtn(cTblSyn_head)->pSymbol());
      pCI->vAppendNewChild(p_streamPtn, CK_p_STREAMKEY, p_tableList->pGetTablePtn(cTblSyn_head)->pSymbol());
      continue;
    }

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // stream join

    if (!xStreamPer.pChild()->bIsCard(CK_STREAMJOIN))
      continue;

    // get info for this join
    char cTblSyn_join = xStreamPer.p_streamJoin()->pSymbol()->cTblSyn();

    eXK eJoinCast = this->eJoinCast(pCI,
                                    p_streamPtn,
                                    p_tableList,
                                    xStreamPer.p_streamJoin());

    // calculate the various costs of join sequence
    i8 nBuff_joining_with = p_tableList->nGetTableSize(cTblSyn_join);

    nUnfiltBuff_producedBy_join =
        xStreamPer.p_streamJoin()->nEstJoinCost(i_Permutation,
                                                i_Join,
                                                nUnfiltBuff_prev_join,
                                                nFilterPred_prev,
                                                eJoinCast,
                                                nBuff_joining_with
        );

    // running sum of the network and unicast costs
    Card_JoinEstimate* p_joinEstimate = xStreamPer.p_streamJoin()->pSub_joinEstimate();
    Card_CostNetwork* p_costNetwork = p_joinEstimate->pSub_costNetwork();
    nSumNetworkCost += p_costNetwork->pSymbol()->iTo_integer(SF_INT_LIT);
    Card_CostUnicast* p_costUnicast = p_joinEstimate->pSub_costUnicast();
    nSumUnicastCost += p_costUnicast->pSymbol()->iTo_integer(SF_INT_LIT);

    nFilterPred_prev = p_filtPredList->nFiltersFor(cTblSyn_join);

    i_Join++;
  }

  // The buffer model above does not see how many rows a join produces. A
  // join on a column that is not a key (e.g. customer to supplier on the
  // nation key) can multiply the stream by thousands and exhaust memory, so
  // rank any sequence whose estimated intermediate result explodes after
  // every sequence that does not.
  bool bExplodesEst = false;
  d8 dEstRowsRead = dEstRows(p_tableList, p_filtPredList, p_pipeline, p_joinPredList, bExplodesEst);
  if (bExplodesEst)
    nSumNetworkCost += C_EXPLOSION_PENALTY;

  // Job tag /jo_costs: one line an order in the log, to see why an order was
  // taken: its number (the one /jo_pick takes), the tables in the order of the
  // joins, the rows the order is estimated to read and its network cost.
  if (AM::JOB::bHasTag("<jo_costs>"_Stz)) {
    char acOrder[1024];
    size_t nUsed = 0;
    acOrder[0] = 0;
    Kid xOrder(this);
    while (xOrder.bEach()) {
      if (! xOrder.pChild()->bIsCard(CK_STREAMHEAD) && ! xOrder.pChild()->bIsCard(CK_STREAMJOIN))
        continue;
      Stz* szTable = p_tableList->szToTableNm(xOrder.pChild()->pSymbol()->cTblSyn());
      int n = snprintf(acOrder + nUsed, sizeof(acOrder) - nUsed, "%s%s", nUsed ? " > " : "", szTable ? (char*) szTable : "?");
      if (n > 0 && nUsed + (size_t) n < sizeof(acOrder))
        nUsed += (size_t) n;
    }
    vTrace("joCost %lld rows %.4e network %lld explodes %lld : %s%s\n"_Stz, i_Permutation, dEstRowsRead, nSumNetworkCost,
           (i8) bExplodesEst, (Stz*) acOrder, (Stz*) gsCostSteps.c_str());
  }

  // record the sum network and unicast costs
  Card_CostNetwork* p_costNetwork = new Card_CostNetwork;
  p_costNetwork->SYM(SF_INT_LIT,nSumNetworkCost);

  Card_CostUnicast* p_costUnicast = new Card_CostUnicast;
  p_costUnicast->SYM(SF_INT_LIT,nSumUnicastCost);

  Card_CostStream* p_costQuery = new Card_CostStream;
  p_costQuery->pSymbol()->Y_vSet(P_EstRows, (i8)(dEstRowsRead > 9.0e18 ? 9.0e18 : dEstRowsRead));
  p_costQuery->vAppendChild(p_costNetwork);
  p_costQuery->vAppendChild(p_costUnicast);

  vPushChild(p_costQuery);

  delete p_streamPtn;
}

/*----------------------------------------------------------------------------*/
/* does the estimated intermediate result of this sequence explode?           */
/*----------------------------------------------------------------------------*/
bool Card_StreamPer::bExplodes(Card_TableList* p_tableList,
                               Card_FiltPredList* p_filtPredList,
                               Card_Deck* p_pipeline,
                               Card_JoinPredList* p_joinPredList)
{
  bool bExplodes = false;
  dEstRows(p_tableList, p_filtPredList, p_pipeline, p_joinPredList, bExplodes);
  return bExplodes;
}

/*----------------------------------------------------------------------------*/
/* The cost of a join order on more than one node: is it in use, and how many  */
/* lookups or reads a moved row counts as                                     */
/*----------------------------------------------------------------------------*/
// EXISTS and NOT EXISTS keep at most this share of the rows that arrive, when
// nothing says more (the rows they find say how many they read, not how many
// arriving rows have a match)
static const d8 C_SEMI_KEEP = 0.5;

bool Card_StreamPer::bClusterCost(void)
{
  return AM::PTNMAP::nKnownNodes() > 1 &&
         ! AM::JOB::bHasTag("<optimiser_off_join_cost_move>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
}

// What a row costs, in lookups (a lookup in an index, or a row read next to
// the one before it, is 1; about 0.25 us at TPC-H SF100 on two machines of 24
// partitions, 2026-12-21: the join of Q9 with orders, 15.9 s of handlers for
// 32.6 million lookups and as many rows read).
//  - C_MOVE_HASH: a row sent to the partition of its key (hash cast). Q7,
//    14.6 million rows to supplier in 0.38 s of 48 partition threads: 1.25 us.
//  - C_MOVE_KEY: a row handed over by the directory of a key (broadcast by
//    key): every row is looked up in the directory and copied, on the sending
//    node and again where it arrives. Q9, 32.6 million rows to orders in
//    about 1.0 s of 48 threads with data connections: 1.5 us. (Through the one
//    connection there was before, Q7's 14.6 million rows took 1.5 s: 4.9 us,
//    and the order of Q7 that sends them was twice as slow as the one that
//    does not.)
//  - C_READ_RANDOM: a row read through an index on a column the table is not
//    partitioned by: its rows lie anywhere in the partition. Q21, lineitem by
//    l_suppkey: 0.8 us a row, four times a row read by l_orderkey (0.19 us).
//  - C_SCAN: a row of a table that is scanned whole with the arriving rows in
//    a hash table, which the engine does when a broadcast brings more rows
//    than lookups are worth. Q7, lineitem: 29.8 s for 600 million rows.
// The times above are of threads that also waited, so they bound the weights;
// the values are those with which the estimate puts the orders of three
// queries in the order they were measured in at SF100 (ms, best of three):
//   Q7   nation, customer, orders, lineitem, supplier 1557  <  the same from
//        customer 1788  <  supplier, nation, lineitem, orders, customer 3296
//   Q9   part, partsupp, supplier, lineitem, orders 6672  <  from partsupp
//        7409  <  from orders 8634
//   Q21  NOT EXISTS before the join with orders 1221  <  after it 1590
// Job tags /cost_move = <n> and /cost_move_key = <n> set the first two for a
// statement.
static const d8 C_MOVE_HASH   = 2.0;
static const d8 C_MOVE_KEY    = 8.0;
static const d8 C_READ_RANDOM = 4.0;
static const d8 C_SCAN        = 0.3;
static const d8 C_SCAN_HEAD   = 0.18;
// A table scanned whole against the arriving rows (job tag
// /optimiser_off_scan_cost: C_SCAN a row and a lookup for every arriving row,
// taken when that is less than the lookups). TPC-H Q19 at SF100, 2 x 24
// partitions, 2026-12-24: lineitem scanned against 0.72 million rows of part
// took 21.1 s of handlers, the scan of lineitem as the head table 20.2 s, and
// part first ran in 665 ms where lineitem first took 1068 ms; with C_SCAN a
// row, part first looked 36% dearer. So:
//  - a row of the scanned table costs what a row of a head table costs, and
//    the rows that are kept count once, as they do there;
//  - an arriving row is stored in the hash table of every partition, which
//    is not a lookup in an index: C_BUILD (with Q7's and Q9's scans of
//    lineitem, 29.8 s and 44 s for 3.8 and 48 million stored rows, the three
//    times give 0.03 us a stored row; a quarter of a lookup bounds it);
//  - the engine scans when the stored rows are at least one in
//    C_SCAN_ENTRIES entries of the partition's index (HJ_ENTRIES_PER_ROW in
//    IndexTree.cpp) and looks them up otherwise, whatever would be less: the
//    80 thousand suppliers of Q7 are below it, and their 29.8 s are those of
//    48 million rows read through l_suppkey.
// With these the estimate keeps the measured order of the orders of Q7, Q9
// and Q21 above, and puts part first for Q19 (24% cheaper; 23% less handler
// time was measured).
static const d8 C_BUILD        = 0.25;
static const d8 C_SCAN_ENTRIES = 150.0;

static d8 dCostTag(Stz* szTag, d8 dDefault)
{
  TagSet* pJobTags = MY::pJob() ? MY::pJob()->pJobTags() : nullptr;
  i8 i_Tag = pJobTags ? pJobTags->i_Find(szTag) : -1;
  if (i_Tag >= 0 && pJobTags->bIsInteger(i_Tag) && pJobTags->iValue(i_Tag) >= 0)
    return (d8) pJobTags->iValue(i_Tag);
  return dDefault;
}

d8 Card_StreamPer::dClusterMoveWeight(void)
{
  return dCostTag("<cost_move>"_Stz, C_MOVE_HASH);
}

/*----------------------------------------------------------------------------*/
/* estimated rows that this join sequence reads (C_out)                       */
/*----------------------------------------------------------------------------*/
// Rows are estimated as in index nested-loop execution: the head table's rows,
// then for every join the arriving rows times the rows per key of the join
// column on the joined table (Index::nEstKeyFanOut), using the join predicate
// to the stream with the fewest rows per key. Every other join predicate
// between the joined table and the stream is then checked on those rows:
// with keys and foreign keys each arriving row keeps at least one match, so
// it divides the rows by its own rows per key, down to one row per arriving
// row (TPC-H Q9: partsupp joins lineitem on partkey and suppkey). The filter
// of a table keeps Card_FiltPredList::dFilterSelFor of its rows.
//
// The cost of the sequence is the sum of the rows read by its steps (the head
// table: the rows it keeps and a tenth of the rows it scans), as
// DuckDB's join order optimiser sums the rows of intermediate results: on one
// node the network model gives every sequence the same cost, and starting
// from the smallest table (TPC-H Q9: nation) can read all of lineitem where
// starting from the filtered table (part) reads a twentieth of it.
//
// The sequence explodes when a stream grows beyond C_EXPLOSION_FACTOR times
// the largest table of the query.
d8 Card_StreamPer::dEstRows(Card_TableList* p_tableList,
                            Card_FiltPredList* p_filtPredList,
                            Card_Deck* p_pipeline,
                            Card_JoinPredList* p_joinPredList,
                            bool& rbExplodes)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  static const d8 C_EXPLOSION_FACTOR = 4.0;
  static const d8 C_SCAN_WEIGHT_ONE  = 0.1;

  d8 dRows    = 0.0;
  d8 dMaxRows = 0.0;
  d8 dLargest = 1.0;
  d8 dSumRead = 0.0;

  char acJoined[64];   // table syntaxes already in the stream
  i8 nJoined = 0;

  // The cost on more than one node (bClusterCost; job tag
  // /optimiser_off_join_cost_move: the cost of one node, below). A step costs
  //    what is moved  +  the lookups made  +  the rows read
  // counted in rows, a moved row C_MOVE times a lookup or a read:
  //  - moved: the arriving rows, unless they are already where the joined
  //    table's rows are (a lookup by its partition column from the partition
  //    column of the table the rows were last read from: same key, same
  //    partition) or the table is replicated;
  //  - lookups: one for an arriving row, or one in every partition of the grid
  //    when the row is broadcast (a column the table is not partitioned by,
  //    and no directory of its keys: IndexTree.cpp, bExtern_BroadcastKeyed);
  //  - read: the rows the lookups find. EXISTS and NOT EXISTS stop at a row
  //    that matches: half of the fan-out on average, and they keep at most
  //    the rows that arrive (half of them, when nothing says more).
  // Before, a step cost lookups + rows read, with a lookup counted once, once
  // a node or once a partition: one number stood for both the work and the
  // sending. At TPC-H SF100 on two machines of 24 partitions that number could
  // be right for Q9 (start from part: the join with orders by key is cheap) or
  // for Q21 (NOT EXISTS before the join with orders: it is made where the
  // lineitem rows are and leaves 1.3 of 15 million rows to send), not for both.
  bool bCluster = bClusterCost();
  d8 dMoveWeight = bCluster ? dClusterMoveWeight() : 0.0;
  // a row read by the scan of the head table. On a cluster the weights are in
  // lookups (0.19 us), and the scan of lineitem in TPC-H Q19 at SF100 took
  // 20.1 s of handler time for 600 million rows, 0.18 of a lookup a row; with
  // a tenth, lineitem first looked 13% cheaper than part first and ran 52%
  // slower (2026-12-21, 2 x 24 partitions).
  d8 dScanWeight = bCluster ? C_SCAN_HEAD : C_SCAN_WEIGHT_ONE;
  d8 dMoveKeyWeight = bCluster ? dCostTag("<cost_move_key>"_Stz, C_MOVE_KEY) : 0.0;
  i8 nPtnsGrid = AM::PTNMAP::nPtnsInGrid();
  bool bScanCostOff = AM::JOB::bHasTag("<optimiser_off_scan_cost>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
  std::string* psSteps = bCluster && AM::JOB::bHasTag("<jo_costs>"_Stz) ? &gsCostSteps : nullptr;
  if (psSteps)
    psSteps->clear();
  auto bIsPtnColumn = [&](char cSyn, Symbol* p_Y_term) -> bool {
    Card_TablePtn* p_tablePtn = p_tableList->pGetTablePtn(cSyn);
    Card_Table* p_table = p_tableList->pFind(cSyn);
    if (! p_tablePtn || ! p_table || p_table->pSymbol()->bHasFacet(SF_TBL_SYN_rep) || ! p_Y_term->bHasFacet(SF_TBL_COL))
      return false;
    Symbol* p_Y_ptn = p_tablePtn->pSymbol();
    return Card_COLUMN::bMatchingTblSyn(p_Y_ptn, p_Y_term) && p_Y_ptn->bHasFacet(SF_TBL_COL) &&
           p_Y_ptn->iTo_ordinal(SF_TBL_COL) == p_Y_term->iTo_ordinal(SF_TBL_COL);
  };

  Kid xStreamPer(this);
  while (xStreamPer.bEach()) {

    char cTblSyn;
    d8 dRead;
    d8 dReduce = 1.0;
    d8 dProbes = 0.0;
    d8 dMoved = 0.0;
    d8 dAccess = 0.0;      // the cost of a step on more than one node, without what is moved
    bool bScanned = false;
    d8 dRowsArriving = dRows;
    i8 eHow = JH_UNKNOWN;
    bool bHere = false;
    bool bSemi = false;

    if (xStreamPer.pChild()->bIsCard(CK_STREAMHEAD)) {
      cTblSyn = xStreamPer.p_streamHead()->pSymbol()->cTblSyn();
      dRead = 0.0;
    }
    else
    if (xStreamPer.pChild()->bIsCard(CK_STREAMJOIN)) {
      cTblSyn = xStreamPer.p_streamJoin()->pSymbol()->cTblSyn();

      // the join predicates between this table and the stream
      i8 anFanOut[64];
      i8 anProbe[64];
      i8 aeHow[64];
      i8 anColumn[64];     // the column of this table in the predicate (0: not a plain column)
      bool abHere[64];
      i8 nPreds = 0;
      Kid xJoinPredList(p_joinPredList);
      while (xJoinPredList.bEach(CK_RLNCONJ)) {
        Card_RlnConj* p_rlnConj = xJoinPredList.p_rlnConj();
        if (! p_rlnConj->bUsesTable(cTblSyn))
          continue;
        char cTblSyn_other = p_rlnConj->cOtherTable(cTblSyn);
        bool bInStream = false;
        for (i8 i = 0; i < nJoined; i++)
          if (acJoined[i] == cTblSyn_other)
            bInStream = true;
        if (! bInStream || nPreds >= (i8)(sizeof(anFanOut) / sizeof(anFanOut[0])))
          continue;
        anFanOut[nPreds] = nJoinFanOut(p_pipeline, p_tableList, cTblSyn, p_rlnConj, &anProbe[nPreds], &aeHow[nPreds]);
        anColumn[nPreds] = 0;
        {
          Symbol* p_Y_ptn_this = p_tableList->pGetTablePtn(cTblSyn) ? p_tableList->pGetTablePtn(cTblSyn)->pSymbol() : nullptr;
          Symbol* apY[2] = { p_rlnConj->pGetTerm_0()->pSymbol(), p_rlnConj->pGetTerm_1()->pSymbol() };
          for (i8 i = 0; i < 2 && p_Y_ptn_this; i++)
            if (apY[i]->bHasFacet(SF_TBL_COL) && Card_COLUMN::bMatchingTblSyn(p_Y_ptn_this, apY[i]))
              anColumn[nPreds] = apY[i]->iTo_ordinal(SF_TBL_COL);
        }
        // from the partition column of the table the rows are in to the partition column of this one
        abHere[nPreds] = false;
        if (bCluster && JH_PTN_COLUMN == aeHow[nPreds] && nJoined > 0 && cTblSyn_other == acJoined[nJoined - 1]) {
          Symbol* p_Y_term_0 = p_rlnConj->pGetTerm_0()->pSymbol();
          Symbol* p_Y_term_1 = p_rlnConj->pGetTerm_1()->pSymbol();
          abHere[nPreds] = (bIsPtnColumn(cTblSyn, p_Y_term_0) && bIsPtnColumn(cTblSyn_other, p_Y_term_1)) ||
                           (bIsPtnColumn(cTblSyn, p_Y_term_1) && bIsPtnColumn(cTblSyn_other, p_Y_term_0));
        }
        nPreds++;
      }

      // read through the most selective one, check the others
      i8 iMin = -1;
      for (i8 i = 0; i < nPreds; i++)
        if (iMin < 0 || anFanOut[i] < anFanOut[iMin])
          iMin = i;
      i8 nFanOut = (iMin >= 0) ? anFanOut[iMin] : 1;
      if (nFanOut < 1)
        nFanOut = 1;
      for (i8 i = 0; i < nPreds; i++)
        if (i != iMin) {
          // Predicates on one column of this table say one thing: its value is
          // that of the stream's columns, which are equal to each other already.
          // Counted again they divided the rows by the fan-out each time: TPC-H
          // Q5's customer, joined on c_nationkey to supplier and to nation, was
          // counted as 216 rows out for 216 suppliers, where every supplier meets
          // every customer of its nation (130 thousand rows at SF0.1), and the
          // order that joins supplier to customer by the nation looked cheapest.
          bool bSameColumn = false;
          if (bCluster && anColumn[i])
            for (i8 k = 0; k < nPreds && ! bSameColumn; k++)
              bSameColumn = (k == iMin || k < i) && anColumn[k] == anColumn[i];
          if (bSameColumn)
            continue;
          dReduce *= (d8)(anFanOut[i] > 1 ? anFanOut[i] : 1);
        }
      if (dReduce > (d8)nFanOut)
        dReduce = (d8)nFanOut;

      dRead = dRows * (d8)nFanOut;
      dProbes = dRows * (d8)((iMin >= 0) ? anProbe[iMin] : 1);
      if (bCluster) {
        eHow = (iMin >= 0) ? aeHow[iMin] : JH_UNKNOWN;
        bHere = iMin >= 0 && abHere[iMin];
        Card_Table* p_table_this = p_tableList->pFind(cTblSyn);
        bSemi = p_table_this && (p_table_this->pSub_keyExists() || p_table_this->pSub_keyNotExists());
        // by key: the directory holds a key once, the lookup finds one row (the
        // fan-out is kept at 2 or more for the cost of one node)
        if (JH_BY_KEY == eHow) {
          nFanOut = 1;
          dRead = dRows;
        }
        dProbes = dRows * (d8)(JH_BROADCAST == eHow ? nPtnsGrid : 1);
        dMoved = (bHere || JH_REPLICATED == eHow) ? 0.0 : dRows * (JH_BY_KEY == eHow ? dMoveKeyWeight : dMoveWeight);
        if (bSemi)
          dRead = dRows * (1.0 + (d8)nFanOut) / 2.0;
        dAccess = dProbes + dRead;
        if (JH_BROADCAST == eHow) {
          // every partition gets every arriving row: it looks each up and reads
          // rows that lie anywhere, or scans its rows of the table against a
          // hash table of the arriving rows, whichever is less
          Card_RowCount* p_rowCount_join = p_tableList->pGetRowCount(cTblSyn);
          d8 dTableRows_join = p_rowCount_join ? (d8)p_rowCount_join->pSymbol()->iTo_integer(SF_INT_LIT) : 0.0;
          d8 dByLookups = dProbes + C_READ_RANDOM * dRead;
          if (bScanCostOff) {
            d8 dByScan = dProbes + C_SCAN * dTableRows_join;
            bScanned = dTableRows_join > 0.0 && dByScan < dByLookups;
            dAccess = bScanned ? dByScan : dByLookups;
          }
          else {
            d8 dKept = dRead / dReduce * p_filtPredList->dFilterSelFor(cTblSyn);
            d8 dByScan = C_BUILD * dProbes + C_SCAN_HEAD * dTableRows_join + dKept;
            bScanned = dTableRows_join > 0.0 && dProbes * C_SCAN_ENTRIES >= dTableRows_join;
            dAccess = bScanned ? dByScan : dByLookups;
          }
        }
      }
    }
    else
      continue;

    Card_RowCount* p_rowCount = p_tableList->pGetRowCount(cTblSyn);
    d8 dTableRows = p_rowCount ? (d8)p_rowCount->pSymbol()->iTo_integer(SF_INT_LIT) : 1.0;
    if (dTableRows > dLargest)
      dLargest = dTableRows;
    if (xStreamPer.pChild()->bIsCard(CK_STREAMHEAD))
      dRead = dTableRows;

    dRows = dRead / dReduce * p_filtPredList->dFilterSelFor(cTblSyn);
    if (bCluster && bSemi)
      dRows = dRowsArriving * C_SEMI_KEEP;
    if (dRows < 1.0)
      dRows = 1.0;

    if (dRead > dMaxRows)
      dMaxRows = dRead;

    // the head table is scanned once: its filters are applied as it is read
    // (on an index when they are bounds, as l_shipdate in TPC-H Q14), so it
    // counts as the rows it keeps plus a tenth of the rows it reads; a join
    // makes its index lookups (one per arriving row in every partition that the
    // stream is sent to) and reads every row they find
    if (xStreamPer.pChild()->bIsCard(CK_STREAMHEAD))
      dSumRead += dRows + dScanWeight * dRead;
    else
      dSumRead += bCluster ? dMoved + dAccess : dProbes + dRead;

    if (psSteps) {
      char ac[240];
      Stz* szTable = p_tableList->szToTableNm(cTblSyn);
      snprintf(ac, sizeof(ac), " | %s %s in %.3g move %.3g access %.3g (lookups %.3g read %.3g%s) out %.3g", szTable ? (char*) szTable : "?",
               xStreamPer.pChild()->bIsCard(CK_STREAMHEAD) ? "scan" :
               bHere ? (bSemi ? "here-exists" : "here") :
               JH_REPLICATED == eHow ? "replicated" : JH_PTN_COLUMN == eHow ? (bSemi ? "hash-exists" : "hash") :
               JH_BY_KEY == eHow ? "by-key" : JH_BROADCAST == eHow ? "broadcast" : "?",
               dRowsArriving, dMoved, xStreamPer.pChild()->bIsCard(CK_STREAMHEAD) ? dRows + dScanWeight * dRead : dAccess,
               dProbes, dRead, bScanned ? ", table scanned" : "", dRows);
      psSteps->append(ac);
    }

    if (nJoined < (i8)sizeof(acJoined))
      acJoined[nJoined++] = cTblSyn;
  }

  rbExplodes = dMaxRows > C_EXPLOSION_FACTOR * dLargest;
  return dSumRead;
}

/*----------------------------------------------------------------------------*/
/* rows of the joined table matched by one arriving row (1 if unknown)        */
/*----------------------------------------------------------------------------*/
// Uses the fan-out estimated for the index whose leading column is the join
// column on the joined side (Index::nEstKeyFanOut, recorded as P_FanOut),
// scaled to all partitions.
i8 Card_StreamPer::nJoinFanOut(Card_Deck* p_pipeline,
                               Card_TableList* p_tableList,
                               char cTblSyn_join,
                               Card_RlnConj* p_rlnConj,
                               i8* pnProbePtns,
                               i8* peHow)
{
  if (pnProbePtns)
    *pnProbePtns = 1;
  if (peHow)
    *peHow = JH_UNKNOWN;
  _static_

  if (! p_rlnConj)
    return 1;

  Symbol* p_Y_tablePtn_join = p_tableList->pGetTablePtn(cTblSyn_join)->pSymbol();
  Symbol* p_Y_term_0 = p_rlnConj->pGetTerm_0()->pSymbol();
  Symbol* p_Y_term_1 = p_rlnConj->pGetTerm_1()->pSymbol();

  Symbol* p_Y_col_join = nullptr;
  if (p_Y_term_0->bHasFacet(SF_TBL_COL) && Card_COLUMN::bMatchingTblSyn(p_Y_tablePtn_join, p_Y_term_0))
    p_Y_col_join = p_Y_term_0;
  else
  if (p_Y_term_1->bHasFacet(SF_TBL_COL) && Card_COLUMN::bMatchingTblSyn(p_Y_tablePtn_join, p_Y_term_1))
    p_Y_col_join = p_Y_term_1;

  if (! p_Y_col_join)
    return 1;

  i8 iOrdinal = p_Y_col_join->iTo_ordinal(SF_TBL_COL);

  Kid xDeck(p_pipeline);
  while (xDeck.bEach(CK_o_FROM, CK_p_TABLE)) {
    Card_Table* p_table = _pCard_Table(xDeck.pSub1());
    if (p_table->pSymbol()->cTblSyn() != cTblSyn_join)
      continue;

    Card_IndexList* p_indexList = p_table->pSub_indexList();
    if (! p_indexList)
      return 1;

    i8 nFanOut = 0;
    Card_Index* p_index_fan = nullptr;           // the index the fan-out is of
    Kid xIndexList(p_indexList);
    while (xIndexList.bEach(CK_INDEX)) {
      Card_Index* p_index = xIndexList.p_index();
      Card_IdxColList* p_idxColList = p_index->pSub_idxColList();
      if (! p_idxColList || ! p_idxColList->nChildCards())
        continue;
      Symbol* p_Y_idxCol = p_idxColList->pGetChild(0)->pSymbol();
      if (! p_Y_idxCol->bHasFacet(SF_TBL_COL) ||
          p_Y_idxCol->iTo_ordinal(SF_TBL_COL) != iOrdinal ||
          ! p_index->pSymbol()->Y_bHas(P_FanOut))
        continue;
      i8 n = p_index->pSymbol()->Y_iGet(P_FanOut);
      if (! nFanOut || n < nFanOut) {
        nFanOut = n;
        p_index_fan = p_index;
      }
    }
    if (! nFanOut)
      return 1;

    // The fan-out is sampled in one partition. A lookup on a column that the
    // table is not partitioned by finds rows in every partition (the stream is
    // broadcast to them), so it finds the fan-out times the partitions; on the
    // partition column, or in a replicated table, it finds them in one.
    Card_Table* p_table_join = p_tableList->pFind(cTblSyn_join);
    bool bReplicated = p_table_join && p_table_join->pSymbol()->bHasFacet(SF_TBL_SYN_rep);
    bool bPtnColumn = false;
    if (Card_TablePtn* p_tablePtn = p_tableList->pGetTablePtn(cTblSyn_join)) {
      Symbol* p_Y_ptn = p_tablePtn->pSymbol();
      bPtnColumn = p_Y_ptn->bHasFacet(SF_TBL_COL) && p_Y_ptn->iTo_ordinal(SF_TBL_COL) == iOrdinal;
    }
    if (peHow)
      *peHow = bReplicated ? JH_REPLICATED : (bPtnColumn ? JH_PTN_COLUMN : JH_BROADCAST);
    if (! bReplicated && ! bPtnColumn) {
      i8 nPtns = AM::PTNMAP::nPtnsInGrid();
      if (nPtns > 1) {
        // The sample saw the keys that have rows in its partition. When the F
        // rows of a key are spread over the n partitions at random, a
        // partition that has the key has F/n / (1 - (1 - 1/n)^F) of them:
        // F/n for a key of many rows (lineitem by l_suppkey), but 1 for a
        // unique key (orders by o_orderkey, partitioned by o_custkey), whose
        // row is in one partition only. F is found from the sampled value by
        // bisection. (Multiplying by n made every lookup of a unique key on a
        // table partitioned by another column return n rows; with four
        // partitions TPC-H Q21 then started from a scan of orders.)
        d8 dSeen = (d8) nFanOut;
        d8 dLow = dSeen, dHigh = dSeen * (d8) nPtns;
        for (i8 i = 0; i < 40; i++) {
          d8 dMid = (dLow + dHigh) / 2;
          d8 dExpect = (dMid / (d8) nPtns) / (1.0 - pow(1.0 - 1.0 / (d8) nPtns, dMid));
          if (dExpect < dSeen)
            dLow = dMid;
          else
            dHigh = dMid;
        }
        nFanOut = (i8) (dHigh + 0.5);
        // (Not below 2: the weights of the join order were set with two
        // partitions, where such a lookup counted as 2 rows, and with 1 the
        // order of TPC-H Q7 changes for the worse. What this keeps is that
        // the estimate no longer grows with the number of partitions.)
        if (nFanOut < 2)
          nFanOut = 2;
        if (pnProbePtns)
          *pnProbePtns = nPtns;

        // On more than one node a join by one integer key whose rows are each
        // in one partition is not looked up in every partition: every node
        // hands the row to the partition that holds the key (IndexTree.cpp,
        // bExtern_BroadcastKeyed). The directory of this node's partitions
        // stands for those of the others.
        if (peHow && AM::PTNMAP::nKnownNodes() > 1 && dSeen <= 1.0 && p_index_fan && p_table_join &&
            p_table_join->pSub_tableNm() &&
            ! AM::JOB::bHasTag("<optimiser_off_broadcast_keyed>"_Stz) &&
            ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
          Index* pIndex = p_index_fan->pGetIndex(p_table_join->pSub_tableNm());
          Table* pTable = Card_Table::pAccess_Table(p_table_join->pSub_tableNm()->szFacet(SF_TBL_NM));
          if (pIndex && pTable && pIndex->pIndexDef()->eKeyKind() == KE_INT && pIndex->pIndexDef()->nColumns() == 1 &&
              STORE::iPtnDirectoryLocal(pTable, pIndex->iIndexNo()) >= 0)
            *peHow = JH_BY_KEY;
        }
      }
    }
    return nFanOut;
  }

  return 1;
}

/*----------------------------------------------------------------------------*/
/* compute the cast from prev join to curr/given stream join                  */
/*----------------------------------------------------------------------------*/
eXK Card_StreamPer::eJoinCast(CardIter* pCI,
                              Card_StreamPtn*  p_streamPtn,
                              Card_TableList*  p_tableList,
                              Card_StreamJoin* p_streamJoin)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Card_RlnConj* p_rlnConj = p_streamJoin->pSub_rlnConj();
  Card_Term* p_term_0_cmp = p_rlnConj->pGetTerm_0();
  Card_Term* p_term_1_cmp = p_rlnConj->pGetTerm_1();

  char cTblSyn_join  = p_streamJoin->pSymbol()->cTblSyn();
  char cTblSyn_prior = p_rlnConj->cOtherTable(cTblSyn_join);

  Card_TablePtn* p_tablePtn_prior = p_tableList->pGetTablePtn(cTblSyn_prior);
  Card_TablePtn* p_tablePtn_join  = p_tableList->pGetTablePtn(cTblSyn_join);

  Symbol* p_Y_tablePtn_prior = p_tablePtn_prior->pSymbol();
  Symbol* p_Y_tablePtn_join  = p_tablePtn_join->pSymbol();

  Symbol* p_Y_term_0_cmp = p_term_0_cmp->pSymbol();
  Symbol* p_Y_term_1_cmp = p_term_1_cmp->pSymbol();

  Symbol* p_Y_tblCol_prior = nullptr;
  Symbol* p_Y_idxCol_join  = nullptr;

  if (Card_COLUMN::bMatchingTblSyn(p_Y_tablePtn_prior, p_Y_term_0_cmp)) {
    p_Y_tblCol_prior = p_Y_term_0_cmp;
    p_Y_idxCol_join  = p_Y_term_1_cmp;
  }
  else {
    p_Y_tblCol_prior = p_Y_term_1_cmp;
    p_Y_idxCol_join  = p_Y_term_0_cmp;
  }

  eXK eStageCast = Card_Cast::eStageCast(pCI,
                                         p_streamPtn,
                                         p_Y_tblCol_prior,
                                         p_Y_tablePtn_join,
                                         p_Y_idxCol_join);
  return eStageCast;
}

/*----------------------------------------------------------------------------*/
/* create the join sequence for given stream permutation                      */
/*----------------------------------------------------------------------------*/
i8 Card_StreamPer::iCreatePerSeq(Card_TableList*    p_tableList,
                                 Card_JoinPredList* p_joinPredList,
                                 PermGen*           pPermGen)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  i8 i_InvalidAtJoin = C_UNKNOWN;

  i8 nTables   = p_tableList->nChildCards();
  i8 nElements = pPermGen->nElements();
  RASSERT(nTables == pPermGen->nElements());

  char cTblSyn_ith;
  char cTblSyn_other;

  //vTrace("%lld :"_Stz,pPermGen->nPermutations());
  for (i8 i_Elm = 0; i_Elm < nElements; i_Elm++) {

    // get the ith table of this permutation
    i8 i_Table = pPermGen->iElement(i_Elm);
    Card_Table* p_table_ith = _pCard_Table(p_tableList->pGetChild(i_Table));
    cTblSyn_ith = p_table_ith->pSymbol()->cTblSyn();

    if ('F' == cTblSyn_ith)
      vDebugPoint();

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // stream head : table is the head of this stream permutation

    if (0 == nChildCards()) {
      //+ table is the head of this stream permutation

      Card_StreamHead *p_streamHead = new Card_StreamHead;
      p_streamHead->SYM(SF_TBL_SYN,cTblSyn_ith);
      vAppendChild(p_streamHead);

      p_streamHead->vAppendChild((new Card_TableNm) ->SYM(SF_TBL_NM, p_table_ith->pSub_tableNm()->szFacet(SF_TBL_NM)));

      if (p_table_ith->pSub_keyExists() || p_table_ith->pSub_keyNotExists() ||
          p_table_ith->pSymbol()->Y_bHas(P_NotFirst)) {
        p_streamHead->vAppendChild((new Card_Note) ->SYM(SF_NOTE,"**CAN'T BE FIRST**"_Stz));
        pSymbol()->Y_vSet(P_Invalid);
        i_InvalidAtJoin = i_Elm;
        break;
      }

      if (p_table_ith->pSymbol()->Y_bHas(P_FixedPos)) {
        if (p_table_ith->pSymbol()->Y_iGet(P_FixedPos) != i_Elm) {
          p_streamHead->vAppendChild((new Card_Note) ->SYM(SF_NOTE,"**BAD POS**"_Stz));
          pSymbol()->Y_vSet(P_Invalid);
          i_InvalidAtJoin = i_Elm;
          break;
        }
      }


      continue;
    }

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // stream join : table is a join in this stream permutation

    Card_StreamJoin *p_streamJoin = new Card_StreamJoin;
    p_streamJoin->SYM(SF_TBL_SYN,cTblSyn_ith);
    vAppendChild(p_streamJoin);

    p_streamJoin->vAppendChild((new Card_TableNm) ->SYM(SF_TBL_NM, p_table_ith->pSub_tableNm()->szFacet(SF_TBL_NM)));

    if (p_table_ith->pSymbol()->Y_bHas(P_FixedPos)) {
      if (p_table_ith->pSymbol()->Y_iGet(P_FixedPos) != i_Elm) {
        p_streamJoin->vAppendChild((new Card_Note) ->SYM(SF_NOTE,"**BAD POS**"_Stz));
        pSymbol()->Y_vSet(P_Invalid);
        i_InvalidAtJoin = i_Elm;
        break;
      }
    }


    bool bSupported = false;

    // test each join predicate which uses the ith table to see if a join
    // can be supported at this point in the sequence
    Kid xJoinPredList(p_joinPredList);
    while (xJoinPredList.bEach(CK_RLNCONJ)) {
      if (!xJoinPredList.p_rlnConj()->bUsesTable(cTblSyn_ith))
        continue;

      // have a join cmpPred which uses the ith table

      // get the other table in the cmpPred
      cTblSyn_other = xJoinPredList.p_rlnConj()->cOtherTable(cTblSyn_ith);

      if (bHasKnownJoin(cTblSyn_other)) {
        bSupported = true;
        p_streamJoin->vAppendChild(xJoinPredList.p_rlnConj()->pDupCardRecursive());
        break;
      }
    }

    if (bSupported)
      //+ join of ith table is possible at this point
      continue;

    // join of ith table is not possible at this point
    p_streamJoin->vAppendChild((new Card_Note) ->SYM(SF_NOTE,"**DOESN'T FOLLOW**"_Stz));
    pSymbol()->Y_vSet(P_Invalid);

    i_InvalidAtJoin = i_Elm;
    break;
  }

//  vTrace("\n"_Stz);

  return i_InvalidAtJoin;
}

/*----------------------------------------------------------------------------*/
/* compute one permuted join sequence                                         */
/*----------------------------------------------------------------------------*/
i8 Card_StreamPer::iOnePermutedJoin_v2(Card_TableList*    p_tableList,
                                       Card_JoinPredList* p_joinPredList,
                                       PermGen*           pPermGen)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_CARD,_FOOTER_);

  i8 i_NotValid = C_UNKNOWN;

  i8 nTables = p_tableList->nChildCards();

  i8 nCards = 0;
  for (i8 i_Item = 0; i_Item < nTables; i_Item++) {

    // get the ith table of this permutation
    i8 i_Table = pPermGen->iElement(i_Item);
    Card_Table* p_table = _pCard_Table(p_tableList->pGetChild(i_Table));
    char cTblSyn_ith = p_table->pSymbol()->cTblSyn();

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

    if (0 == nCards) {
      //+ table is head/first of join sequence
      nCards++;
      continue;
    }

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // table is next/subsequent of join sequence

    bool bSupported = false;

    // test each join predicate which uses the ith table to see if a join
    // can be supported at this point in the sequence
    Kid xJoinPredList(p_joinPredList);
    while (xJoinPredList.bEach(CK_RLNCONJ)) {
      if (!xJoinPredList.p_rlnConj()->bUsesTable(cTblSyn_ith))
        continue;

      // have a join cmpPred which uses the ith table

      // get the other table in the cmpPred
      char cTblSyn_other = xJoinPredList.p_rlnConj()->cOtherTable(cTblSyn_ith);

      if (bHasKnownJoin(cTblSyn_other)) {
        bSupported = true;
        nCards++;
        break;
      }
    }

    if (! bSupported) {
      i_NotValid = i_Item;
      break;
    }
  }

//  vTrace("\n"_Stz);

  for (i8 i_Item = 0; i_Item < nTables; i_Item++) {

    // get the ith table of this permutation
    i8 i_Table = pPermGen->iElement(i_Item);
    Card_Table *p_table = _pCard_Table(p_tableList->pGetChild(i_Table));
    char cTblSyn_ith = p_table->pSymbol()->cTblSyn();

    if (0 == i_Item) {
      Card_StreamHead *p_dataStart = new Card_StreamHead;
      p_dataStart->SYM(SF_TBL_SYN,cTblSyn_ith);
      vAppendChild(p_dataStart);
    }
    else {
      Card_StreamJoin *p_joinLocus = new Card_StreamJoin;
      p_joinLocus->SYM(SF_TBL_SYN,cTblSyn_ith);
      vAppendChild(p_joinLocus);

      if (i_NotValid == i_Item) {
        p_joinLocus->vAppendChild((new Card_Note) ->SYM(SF_NOTE,"**DOESN'T FOLLOW**"_Stz));
        pSymbol()->Y_vSet(P_Invalid);
        break;
      }

      Kid xJoinPredList(p_joinPredList);
      while (xJoinPredList.bEach(CK_RLNCONJ)) {
        if (!xJoinPredList.p_rlnConj()->bUsesTable(cTblSyn_ith))
          continue;

        // have a join cmpPred which uses the ith table

        // get the other table in the cmpPred
        char cTblSyn_other = xJoinPredList.p_rlnConj()->cOtherTable(cTblSyn_ith);

        if (bHasKnownJoin(cTblSyn_other)) {
          p_joinLocus->vAppendChild(xJoinPredList.p_rlnConj()->pDupCardRecursive());
          break;
        }
      }
    }
  }

  return i_NotValid;
}

/*----------------------------------------------------------------------------*/
/* does this join sequence already have a join with given table at this point?*/
/*----------------------------------------------------------------------------*/
bool Card_StreamPer::bHasKnownJoin(char cTblSyn)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Kid xStreamPer(this);
  while (xStreamPer.bEach()) {
    ASSERT(xStreamPer.pChild()->bIsCard(CK_STREAMHEAD) || xStreamPer.pChild()->bIsCard(CK_STREAMJOIN))
    if (xStreamPer.pChild()->pSymbol()->cTblSyn() == cTblSyn)
      return true;
  }

  return false;
}

/*----------------------------------------------------------------------------*/
/* is load of this permutation sequence greater than given arg?               */
/*----------------------------------------------------------------------------*/
bool Card_StreamPer::bIsHigherCost(Card_StreamPer* p_joinPermSeq_arg)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Card_CostStream* p_costQuery_this = pSub_costQuery();
  Card_CostStream* p_costQuery_arg  = p_joinPermSeq_arg->pSub_costQuery();

  if (p_costQuery_this->bIsHigherCost(p_costQuery_arg))
    return true;
  else
    return false;
}

/*----------------------------------------------------------------------------*/
/* is load of this permutation sequence less than given arg?                  */
/*----------------------------------------------------------------------------*/
bool Card_StreamPer::bIsLowerCost(Card_StreamPer* p_joinPermSeq_arg)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);

  Card_CostStream* p_costQuery_this = pSub_costQuery();
  Card_CostStream* p_costQuery_arg  = p_joinPermSeq_arg->pSub_costQuery();

  if (p_costQuery_this->bIsLowerCost(p_costQuery_arg))
    return true;
  else
    return false;
}

/*----------------------------------------------------------------------------*/
/* is a possible unicast permitted at table r ?                               */
/*----------------------------------------------------------------------------*/
bool Card_StreamPer::bUnicastPermitted(char cTblSyn_prior,
                                       char cTblSyn_prev,
                                       char cTblSyn_locus)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_CARD, _FOOTER_);
  UNUSED(cTblSyn_locus);

  Kid xStreamPer(this);

  while (xStreamPer.bEach()) {

    if (xStreamPer.pChild()->pSymbol()->cTblSyn() == cTblSyn_prior)
      break;

    if (! xStreamPer.pChild()->bIsCard(CK_STREAMJOIN))
      continue;

 }

  while (xStreamPer.bEach()) {

    if (! xStreamPer.pChild()->bIsCard(CK_STREAMJOIN))
      continue;

    Card_JoinCast* p_joinCast = xStreamPer.p_streamJoin()->pSub_joinCast();
    if (p_joinCast && ! p_joinCast->pSymbol()->bHasFacet("XK_UNICAST"_Stz))
      return false;

    if (xStreamPer.pChild()->pSymbol()->cTblSyn() == cTblSyn_prev)
      break;
  }

  return true;
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void Card_StreamPer::vValidate(CardIter* pCI, i8 iDepth, Card* pParent)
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
