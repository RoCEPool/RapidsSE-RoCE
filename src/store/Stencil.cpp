/*============================================================================*/
/* Stencil.cpp -- Op Stencil                                            */
/*============================================================================*/

#include "BASE.h"
#include <vector>
#include <string>

#include "Stencil.hpp"
#include "Column.hpp"
#include "IndexDef.hpp"
#include "StatementCache.hpp"
#include <map>
#include <regex>
#include <atomic>
#include <ctime>
#include "Card_Deck.hpp"
#include "Stream.hpp"
#include "StreamDef.hpp"
#include "Op.hpp"

#include "LogicUnit.hpp"

#include "Grid.hpp"
#include "Node.hpp"
#include "Index.hpp"
#include "Table.hpp"
#include "IndexTree.hpp"
#include "IndexStream.hpp"

#include "CodeSynthUtils.hpp"
#include "PipelineDef.hpp"

//#define _PROJECT_INTO_TUB

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE,Stencil,CN_STENCIL)
__aNewFunction(Stencil,CN_STENCIL)
__vDeleteFunction(Stencil,CN_STENCIL)
__aFooterFunction(Stencil)

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Stencil::Stencil(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);

  m_szStageNm    = ""_Stz;
  m_pOpSource    = nullptr;
  m_eHandlerKind = HK_NONE;
  m_ePreviousStencil  = SR_NONE;
  m_iPrevOpNo    = 0;
  m_iPrevDupOpNo = 0;
  m_sLabelLoop   = ""_Stz;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // initialize the OpSketch count
  for (i8 iIndex = 0; iIndex < SK_ENUMS; iIndex++)
    m_iOpSketchCount[iIndex]= 0;

  try {
    m_pOpSource    = new CombinedSrc;
  }
  catch (LowMemory xLowMemory) {
    throw xLowMemory;
  }
  catch (InternalError xInternalError) {

    throw xInternalError;
  }

  _checkInitialised_(CN_STENCIL);
  
  _postcondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Stencil::~Stencil(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);

  delete m_pOpSource;
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* synthesise given pipeline                                                  */
/*----------------------------------------------------------------------------*/
eEC Stencil::eSynthesise(PipelineDef *pPipelineDef) {
  _static_

  eEC eErrorCode;

  i8 nStages = pPipelineDef->nItems();

  // the last stage with a group by: the one at the origin, whose groups a
  // HAVING over the groups filters (job tag <havingGroups>, CombinedSrc)
  // (and the one of the stage before it, when its groups are final)
  i8 iLastGbyStage = -1, iBeforeGbyStage = -1;
  for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++) {
    StageDef *pStageDef = pPipelineDef->pGet(i_Stage);
    for (i8 i_Op = 0; i_Op < pStageDef->nItems(); i_Op++)
      if (pStageDef->pGet(i_Op)->szOpNm()->bSame("gbyAgg"_Stz)) {
        iBeforeGbyStage = iLastGbyStage;
        iLastGbyStage = i_Stage;
      }
  }
  // Its groups are final when its rows were hash cast on its key: a stage of
  // nothing but that GROUP BY, behind one that ends in a hash without a GROUP
  // BY of its own (Card_Deck::bRepartition_gbyAgg; the hash of a join is
  // followed by the join). Job tag /optimiser_off_having_groups_ptn: only the
  // origin filters.
  if (iBeforeGbyStage > 0 && iBeforeGbyStage == iLastGbyStage - 1 && AM::JOB::bHasTag("<havingGroups>"_Stz) &&
      ! AM::JOB::bHasTag("<optimiser_off_having_groups_ptn>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
    auto bHas = [&](i8 i_Stage, const char* az) {
      StageDef* pStageDef = pPipelineDef->pGet(i_Stage);
      for (i8 i_Op = 0; i_Op < pStageDef->nItems(); i_Op++)
        if (0 == strcmp((const char*) pStageDef->pGet(i_Op)->szOpNm()->azChar(), az))
          return true;
      return false;
    };
    bool bFinal = bHas(iBeforeGbyStage - 1, "hash") && ! bHas(iBeforeGbyStage - 1, "gbyAgg");
    for (const char* az : {"indexJoin", "crossJoin", "keyExists", "keyNotExists", "scan", "indexScan"})
      bFinal = bFinal && ! bHas(iBeforeGbyStage, az);
    if (! bFinal)
      iBeforeGbyStage = -1;
  }
  else
    iBeforeGbyStage = -1;

  // join filters: before the code of any stage is made (Stencil::vBloomPlans)
  vBloomPlans(pPipelineDef);
  // the best N groups before the wide columns (Stencil::vTopLatePlan)
  vTopLatePlan(pPipelineDef);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // synthesise the code for each stage
  std::vector<std::string> vsCode;
  for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++) {
    Stencil* pStencil = new Stencil;
    StageDef *pStageDef = pPipelineDef->pGet(i_Stage);
    eErrorCode = pStencil->eSynthesise(pStageDef);
    if (eErrorCode != EC_NONE) {
      return eErrorCode;
    }
    pStencil->m_pOpSource->vHavingGroupsHere(i_Stage == iLastGbyStage ? 1 : i_Stage == iBeforeGbyStage && i_Stage >= 0 ? 2 : 0);

    // synthesise the code for the stage
    pStencil->vSynthesise(i_Stage == 0           ? true : false /* firstStage */,
                          i_Stage == nStages - 1 ? true : false /* lastStage */ );

    // keep the synthesised code of the stage
    vsCode.push_back(std::string((const char*) pStencil->szOpSource()->azChar()));

    delete pStencil;
  }

  // Between two consecutive stages: the columns that a stage writes to its
  // tub and the next one never reads (CombinedSrc::bPruneTub). Then the code
  // of each stage goes to its stageDef.
  // (last pair first: a column that a stage no longer hands on may be one it
  // no longer reads)
  for (i8 i_Stage = nStages - 2; i_Stage >= 0; i_Stage--)
    CombinedSrc::bPruneTub(vsCode[i_Stage], vsCode[i_Stage + 1]);
  // the filter of a stage on the groups of the stage before it, in that
  // stage's traversal of the groups (CombinedSrc::bFilterInEos)
  for (i8 i_Stage = 0; i_Stage + 1 < nStages; i_Stage++)
    CombinedSrc::bFilterInEos(vsCode[i_Stage], vsCode[i_Stage + 1]);
  // The groups of a group by leave in key order (aExtern_PLBegin sorts the
  // groups of a hash table), as they did from the payload tree. Where the
  // stages that follow only filter, project or hash the rows until a stage
  // groups them again, or joins or looks them up after a filter on the groups
  // (and the order is lost there), they leave in the order they were made
  // (aExtern_PLBeginAnyOrder): TPC-H Q18 sorted
  // 1.5M groups of l_orderkey that a filter then drops but for 57, Q16 its
  // distinct groups before grouping them again. Job tag
  // /optimiser_off_gby_any_order.
  if (! AM::JOB::bHasTag("<optimiser_off_gby_any_order>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++) {
      StageDef* pStageDef = pPipelineDef->pGet(i_Stage);
      i8 iGby = -1, nGby = 0;
      for (i8 i_Op = 0; i_Op < pStageDef->nItems(); i_Op++)
        if (pStageDef->pGet(i_Op)->szOpNm()->bSame("gbyAgg"_Stz)) {
          iGby = i_Op;
          nGby++;
        }
      if (nGby != 1)
        continue;
      static const char* const aszPass[] = {"pdsRow", "filter", "project", "hash", "inflate", "dynamic", nullptr};
      static const char* const aszLose[] = {"gbyAgg", "indexJoin", "keyExists", "keyNotExists", nullptr};
      int iVerdict = 0;      // 1: order lost, -1: order may be seen
      for (i8 j_Stage = i_Stage; j_Stage < nStages && iVerdict == 0; j_Stage++) {
        StageDef* pNext = pPipelineDef->pGet(j_Stage);
        for (i8 j_Op = (j_Stage == i_Stage ? iGby + 1 : 0); j_Op < pNext->nItems() && iVerdict == 0; j_Op++) {
          Stz* szNm = pNext->pGet(j_Op)->szOpNm();
          bool bPass = false;
          for (int k = 0; aszPass[k] && ! bPass; k++)
            bPass = szNm->bSame((Stz*) aszPass[k]);
          if (bPass)
            continue;
          iVerdict = -1;
          for (int k = 0; aszLose[k]; k++)
            if (szNm->bSame((Stz*) aszLose[k]))
              iVerdict = 1;
          // a join reads its index in the order of the arriving keys: groups in
          // key order make its lookups walk the index (TPC-H Q10 joins its
          // groups by o_custkey to customer). Only when a filter on the groups
          // runs in this stage's traversal (bFilterInEos, Q18's HAVING) are
          // few expected to reach the join.
          if (iVerdict == 1 && ! szNm->bSame("gbyAgg"_Stz) &&
              vsCode[i_Stage].find("before the group gets a row (bFilterInEos)") == std::string::npos)
            iVerdict = -1;
        }
      }
      if (iVerdict != 1)
        continue;
      auto bNoAggregates = [](OpDef* pOpDef) {
        ArgDef* pExpr = pOpDef->pArgDef("expr"_Stz);
        const std::string sExpr = pExpr && pExpr->szArgVal() ? (const char*) pExpr->szArgVal()->azChar() : "";
        const size_t p = sExpr.find("aggregates");
        // (only the keys come out: $K1, $K2, ...)
        static const std::regex reKeys("\\s*(type\\s+[A-Za-z]+\\s*(\\([0-9\\s]+\\)\\s*)?(as\\s+[A-Za-z0-9_]+\\s*)?\\$K[0-9]+\\s*,?\\s*)+");
        return p != std::string::npos && std::regex_match(sExpr.substr(p + 10), reKeys);
      };
      static const std::string sFrom = "aExtern_PLBegin(&";
      static const std::string sTo = "aExtern_PLBeginAnyOrder(&";
      for (size_t p = vsCode[i_Stage].find(sFrom); p != std::string::npos; p = vsCode[i_Stage].find(sFrom, p + sTo.size()))
        vsCode[i_Stage].replace(p, sFrom.size(), sTo);
      // no aggregates and nothing but a traversal at the end of the rows: a
      // group may leave as soon as it is made (IndexTree.cpp, bGbyNew).
      // Job tag /optimiser_off_gby_distinct: not.
      const std::string sNm = (const char*) pStageDef->szStageNm()->azChar();
      static const std::string sLocals = "vFLAT_Parameters.h\"\n";
      const size_t pFn = vsCode[i_Stage].find("\nint iPdsRowHandler_" + sNm + "(");
      const size_t pIn = pFn == std::string::npos ? pFn : vsCode[i_Stage].find(sLocals, pFn);
      if (pIn != std::string::npos && ! AM::JOB::bHasTag("<optimiser_off_gby_distinct>"_Stz) &&
          iGby == 1 && bNoAggregates(pStageDef->pGet(iGby)) &&
          vsCode[i_Stage].find("having over the groups") == std::string::npos)
        vsCode[i_Stage].insert(pIn + sLocals.size(), "  aDynamicT->m_iGbyDistinct = 1;    // (bGbyNew)\n");
    }
  // Stages whose rows idle threads may help with (CombinedSrc::bStageHelp,
  // StageHelp.cpp): the operators of the stage keep nothing from row to row but
  // for a GROUP BY or an aggregate of all rows at its end, and the order of its
  // rows, which several threads do not keep, is lost before anything sees it:
  // there, or in a later stage that groups, sorts or aggregates. (A join keeps the order of
  // its rows, and an ordered aggregate or a LIMIT further on may count on it.)
  // Job tag /optimiser_off_stage_helpers.
  if (! AM::JOB::bHasTag("<optimiser_off_stage_helpers>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++) {
      static const char* const aszRow[] = {"scan", "inflate", "pdsRow", "filter", "project", "hash", "dynamic",
                                           "indexJoin", "keyExists", "keyNotExists", nullptr};
      static const char* const aszEnd[] = {"gbyAgg", "sort", "aggreg", nullptr};
      auto bIn = [](Stz* szNm, const char* const* aaz) {
        for (; *aaz; aaz++)
          if (szNm->bSame((Stz*) *aaz))
            return true;
        return false;
      };
      StageDef* pStageDef = pPipelineDef->pGet(i_Stage);
      bool bGby = false, bAggreg = false, bOk = pStageDef->nItems() > 0;
      for (i8 i_Op = 0; i_Op < pStageDef->nItems() && bOk; i_Op++) {
        Stz* szNm = pStageDef->pGet(i_Op)->szOpNm();
        if (szNm->bSame("gbyAgg"_Stz)) {
          bOk = ! bGby && ! bAggreg;
          bGby = true;
        }
        else if (szNm->bSame("aggreg"_Stz)) {
          bOk = ! bGby && ! bAggreg;
          bAggreg = true;
        }
        else if (bGby || bAggreg)
          bOk = szNm->bSame("hash"_Stz) || szNm->bSame("dynamic"_Stz);
        else
          bOk = bIn(szNm, aszRow);
      }
      bool bLost = bGby || bAggreg;
      for (i8 j_Stage = i_Stage + 1; j_Stage < nStages && bOk && ! bLost; j_Stage++) {
        StageDef* pNext = pPipelineDef->pGet(j_Stage);
        for (i8 j_Op = 0; j_Op < pNext->nItems() && bOk && ! bLost; j_Op++) {
          Stz* szNm = pNext->pGet(j_Op)->szOpNm();
          bLost = bIn(szNm, aszEnd);
          bOk = bLost || bIn(szNm, aszRow);
        }
      }
      if (bOk && bLost)
        (void) CombinedSrc::bStageHelp(vsCode[i_Stage], (const char*) pStageDef->szStageNm()->azChar(), bGby, bAggreg);
    }
  for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++)
    pPipelineDef->pGet(i_Stage)->vCode((Stz*) vsCode[i_Stage].c_str());

  return EC_NONE;
}

/*----------------------------------------------------------------------------*/
/* join filters                                                               */
/*----------------------------------------------------------------------------*/
// The join of a table T that a filter on T's own columns follows in its stage
// (TPC-H Q09 at SF100: partsupp, then lineitem by o_orderkey, then part with
// p_name like '%green%'), where the joined column came from a join of another
// table L in an earlier stage: every row of L goes on to the join of T and
// most die at its filter (Q09: 600 M rows of lineitem, 5% pass). DuckDB pushes
// such a filter down as a join filter. Here the keys of the rows of T that
// pass the filter go into a Bloom filter in stages in front of the query
// (Steps_Optimiser.cpp), and the join of L tests the joined column against it
// in its constraint (bloomHas), so a row that cannot match is dropped where
// it is made. Only when L has at least ten times the rows of T and a million;
// a filter that lets more than half the rows of T pass is switched off when
// it is filled (IndexTree.cpp). One integer key; at most eight a statement.
// Job tag /optimiser_off_join_bloom: none.
//
// The filter may also be one table further on: T has none, but a later join of
// a small replicated table R by a column of T has one on R's columns (TPC-H
// Q07: supplier, then nation with n_name in ('FRANCE', 'GERMANY'): 14.6 M rows
// of lineitem went to the join of supplier at SF100 and 1.2 M of them passed
// that of nation). The stages in front then join R to the rows of T. Looked
// for when no filter on T itself was found. Job tag
// /optimiser_off_join_bloom_chain: not.
thread_local std::map<OpDef*, std::string> Stencil::st_mBloomTest;
static thread_local i8 st_iStatementMark = 1;      // (vBloomPlans: the mark of the statement's filters)

namespace {
  std::string sColBase(Stz* szNm)
  {
    std::string s((const char*) szNm->azChar());
    if (s.size() > 2 && (s[0] == 'C' || s[0] == 'c')) {
      size_t u = 1;
      while (u < s.size() && isdigit((unsigned char) s[u]))
        u++;
      if (u > 1 && u < s.size() && s[u] == '_')
        s = s.substr(u + 1);
    }
    for (char& c : s)
      c = toupper((unsigned char) c);
    return s;
  }

  bool bHasCol(StreamDef* pDef, const std::string& sNm)
  {
    if (! pDef)
      return false;
    for (i8 i = 0; i < pDef->nColumns(); i++)
      if (sColBase(pDef->pGetColumn(i)->szColNm()) == sNm)
        return true;
    return false;
  }

  i8 iColOf(StreamDef* pDef, const std::string& sNm)
  {
    for (i8 i = 0; pDef && i < pDef->nColumns(); i++)
      if (sColBase(pDef->pGetColumn(i)->szColNm()) == sNm)
        return i;
    return -1;
  }

  i8 nTableRows(Table* pTable)
  {
    i8 jTableSize = 0, jRowSize = 0, nRowCount = 0;
    pTable->vGetGridEstimates(jTableSize, jRowSize, nRowCount);
    return nRowCount;
  }
}

void Stencil::vBloomPlans(PipelineDef* pPipelineDef)
{
  _static_

  st_mBloomTest.clear();
  if (STORE::rbPreStagesNested() || AM::JOB::bHasTag("<optimiser_off_join_bloom>"_Stz) ||
      AM::JOB::bHasTag("<optimiser_off_all>"_Stz) || AM::PTNMAP::nPtnsInGrid() < 1)
    return;
  std::vector<STORE::BloomPlan>* pvPlan = STORE::pBloomPlans(true);
  pvPlan->clear();
  // (the stages that fill the filters go in front of the first stage, whose
  // scan waits for them: OP_scan.sen "after the rows of")
  // (the stage definitions here start with S01; a scan is its "Inflate")
  auto bOpIs = [](OpDef* pOp, const char* sz) { return strcasecmp((const char*) pOp->szOpNm()->azChar(), sz) == 0; };
  if (pPipelineDef->nItems() < 2 || pPipelineDef->pGet(0)->nItems() < 1 ||
      ! (bOpIs(pPipelineDef->pGet(0)->pGet(0), "inflate") || bOpIs(pPipelineDef->pGet(0)->pGet(0), "scan")))
    return;
  bool bTrace = AM::JOB::bHasTag(C_OPTIMISER_TRACE);
  bool bAnySize = AM::JOB::bHasTag("<join_bloom_any>"_Stz);
  i8 nStages = pPipelineDef->nItems();
  // One filter a statement: with two, the stages of the second (scan ... after
  // the rows of the first's) never started and the query waited for ever
  // (TPC-H Q21 with /join_bloom_any: lineitem, then orders; Q08: orders, then
  // region). TPC-H Q08 and Q09 at SF100 have one each.
  const size_t nMaxFilters = 1;
  for (i8 iPass = 0; iPass < (AM::JOB::bHasTag("<optimiser_off_join_bloom_chain>"_Stz) ? 1 : 2); iPass++)
  for (i8 i_Stage = 1; i_Stage < nStages && pvPlan->size() < nMaxFilters; i_Stage++) {   // (L is in an earlier stage)
    StageDef* pStageDef = pPipelineDef->pGet(i_Stage);
    for (i8 i_Op = 0; i_Op < pStageDef->nItems() && pvPlan->size() < nMaxFilters; i_Op++) {
      OpDef* pJoin = pStageDef->pGet(i_Op);
      OpDef* pFilter = i_Op + 1 < pStageDef->nItems() ? pStageDef->pGet(i_Op + 1) : nullptr;
      if (! bOpIs(pJoin, "indexJoin") || ! pJoin->m_pIndex_indexJoin || ! pJoin->pArgDef_expr())
        continue;
      if (iPass == 0 && (! pFilter || ! bOpIs(pFilter, "filter") || ! pFilter->pArgDef_expr()))
        continue;
      // the join: one key, a column of the arriving rows
      std::string sJoin((const char*) pJoin->pArgDef_expr()->szArgVal()->azChar());
      std::smatch m;
      static const std::regex reJoin("^\\s*BOUND\\s+\\$I1\\s+\\$(\\d+)\\s+==\\s*$");
      if (! std::regex_match(sJoin, m, reJoin))
        continue;
      i8 iKey = atoll(m[1].str().c_str()) - 1;
      StreamDef* pArr = pJoin->m_pStreamDef_arriving;
      if (! pArr || iKey < 0 || iKey >= pArr->nColumns() || pArr->pGetColumn(iKey)->eColumnType() != CT_INTEGER)
        continue;
      std::string sKeyL = sColBase(pArr->pGetColumn(iKey)->szColNm());
      Table* pT = pJoin->m_pIndex_indexJoin->pTable();
      StreamDef* pTDef = pT->pStreamDef();
      IndexDef* pIxT = pJoin->m_pIndex_indexJoin->pIndexDef();
      if (pIxT->nColumns() != 1)
        continue;
      std::string sKeyT = sColBase(pIxT->pGetColumn(0)->szColNm());
      // pass 1: the join of R by a column of T, with a filter behind it
      OpDef* pJoinR = nullptr;
      std::string sFk;
      if (iPass == 1) {
        bool bGo = true;
        for (i8 j_Stage = i_Stage; j_Stage < nStages && bGo && ! pJoinR; j_Stage++) {
          StageDef* pS = pPipelineDef->pGet(j_Stage);
          for (i8 j_Op = j_Stage == i_Stage ? i_Op + 1 : 0; j_Op < pS->nItems() && bGo && ! pJoinR; j_Op++) {
            OpDef* pO = pS->pGet(j_Op);
            if (! bOpIs(pO, "indexJoin")) {
              // (what keeps a row or drops it by itself; no row counts here)
              bGo = bOpIs(pO, "filter") || bOpIs(pO, "project") || bOpIs(pO, "hash") || bOpIs(pO, "pdsRow") ||
                    bOpIs(pO, "inflate") || bOpIs(pO, "dynamic");
              continue;
            }
            if (! pO->m_pIndex_indexJoin || ! pO->pArgDef_expr()) {
              bGo = false;
              break;
            }
            std::string sR((const char*) pO->pArgDef_expr()->szArgVal()->azChar());
            std::smatch mR;
            StreamDef* pRArr = pO->m_pStreamDef_arriving;
            Table* pR = pO->m_pIndex_indexJoin->pTable();
            i8 iFk = std::regex_match(sR, mR, reJoin) ? atoll(mR[1].str().c_str()) - 1 : -1;
            if (pRArr && iFk >= 0 && iFk < pRArr->nColumns() && pRArr->pGetColumn(iFk)->eColumnType() == CT_INTEGER &&
                pR != pT && pR->bIsReplicated() && pO->m_pIndex_indexJoin->pIndexDef()->nColumns() == 1 &&
                j_Op + 1 < pS->nItems() && bOpIs(pS->pGet(j_Op + 1), "filter") && pS->pGet(j_Op + 1)->pArgDef_expr()) {
              sFk = sColBase(pRArr->pGetColumn(iFk)->szColNm());
              // (T brought the column in, no other table)
              if (iColOf(pTDef, sFk) >= 0 && ! bHasCol(pArr, sFk)) {
                pJoinR = pO;
                pFilter = pS->pGet(j_Op + 1);
                break;
              }
            }
            // (another join of T, or of a table with columns of the same names)
            bGo = pR != pT;
          }
        }
        if (! pJoinR)
          continue;
      }
      // the filter: columns of T only, as $<position in T>; of R in pass 1
      std::string sFilter((const char*) pFilter->pArgDef_expr()->szArgVal()->azChar());
      StreamDef* pFArr = pFilter->m_pStreamDef_arriving;
      std::string sOut;
      bool bOk = pFArr != nullptr, bQuote = false, bAny = false;
      for (size_t p = 0; p < sFilter.size() && bOk; ) {
        char c = sFilter[p];
        if (c == '\'') {
          bQuote = ! bQuote;
          sOut += c;
          p++;
          continue;
        }
        if (! bQuote && c == '$') {
          size_t q = p + 1;
          while (q < sFilter.size() && isdigit((unsigned char) sFilter[q]))
            q++;
          if (q == p + 1) {
            bOk = false;
            break;
          }
          i8 iCol = atoll(sFilter.c_str() + p + 1) - 1;
          if (iCol < 0 || iCol >= pFArr->nColumns()) {
            bOk = false;
            break;
          }
          i8 iT = -1;
          if (pJoinR) {
            // (by position: the rows of the join are those that arrive with
            // R's columns behind them. The names do not tell the two nations
            // of Q07 apart.) In the stages in front two columns arrive.
            i8 nArr = pJoinR->m_pStreamDef_arriving->nColumns();
            StreamDef* pRDef = pJoinR->m_pIndex_indexJoin->pTable()->pStreamDef();
            if (pFArr->nColumns() == nArr + pRDef->nColumns() && iCol >= nArr)
              iT = iCol - nArr + 2;
          }
          else {
            std::string sNm = sColBase(pFArr->pGetColumn(iCol)->szColNm());
            iT = bHasCol(pArr, sNm) ? -1 : iColOf(pTDef, sNm);
          }
          if (iT < 0) {
            bOk = false;
            break;
          }
          sOut += "$" + std::to_string((long long) iT + 1);
          bAny = true;
          p = q;
          continue;
        }
        sOut += c;
        p++;
      }
      if (! bOk || ! bAny)
        continue;
      // L: the latest join of an earlier stage that brought the joined column in
      OpDef* pJoinL = nullptr;
      for (i8 j_Stage = i_Stage - 1; j_Stage >= 0 && ! pJoinL; j_Stage--) {
        StageDef* pS = pPipelineDef->pGet(j_Stage);
        for (i8 j_Op = pS->nItems() - 1; j_Op >= 0 && ! pJoinL; j_Op--) {
          OpDef* pO = pS->pGet(j_Op);
          if (bOpIs(pO, "indexJoin") && pO->m_pIndex_indexJoin &&
              bHasCol(pO->m_pIndex_indexJoin->pTable()->pStreamDef(), sKeyL) &&
              ! bHasCol(pO->m_pStreamDef_arriving, sKeyL))
            pJoinL = pO;
        }
      }
      if (! pJoinL || st_mBloomTest.count(pJoinL))
        continue;
      // Only when the rows that reach L come straight from the scans and joins
      // of the first stages: behind a GROUP BY or a semi or anti join (or a
      // stage of the nodes or the origin) they are few, and the filter saves
      // less than its five stages cost (TPC-H Q20 at SF100: L joined 448
      // thousand rows behind two GROUP BYs and an EXISTS, the filter kept 18
      // thousand of them and the query took 14% longer). Job tag
      // /join_bloom_any: any.
      if (! bAnySize) {
        bool bStraight = true;
        for (i8 j_Stage = 0; j_Stage < nStages && bStraight; j_Stage++) {
          StageDef* pS = pPipelineDef->pGet(j_Stage);
          bool bHasL = false;
          for (i8 j_Op = 0; j_Op < pS->nItems() && bStraight; j_Op++) {
            OpDef* pO = pS->pGet(j_Op);
            if (pO == pJoinL) {
              bHasL = true;
              break;
            }
            if (bOpIs(pO, "gbyAgg") || bOpIs(pO, "ordAgg") || bOpIs(pO, "aggreg") ||
                bOpIs(pO, "keyExists") || bOpIs(pO, "keyNotExists") || bOpIs(pO, "sort") ||
                bOpIs(pO, "top") || bOpIs(pO, "limit"))
              bStraight = false;
          }
          if (bHasL)
            break;
        }
        if (! bStraight) {
          if (bTrace)
            vTrace("join filter: not for the join of %s, rows reach it behind a GROUP BY or a semi join\n"_Stz,
                   pJoinL->m_pIndex_indexJoin->pTable()->szTableNm());
          continue;
        }
      }
      Table* pL = pJoinL->m_pIndex_indexJoin->pTable();
      i8 nRowsT = nTableRows(pT), nRowsL = nTableRows(pL);
      // (job tag /join_bloom_any: any sizes, for tests on small tables)
      // Not on a replicated table: its scan in the stages that fill the filter
      // runs in one partition (scan once), and behind the stages of another
      // filter (scan ... after the rows of) it never started and the query
      // waited for ever (TPC-H Q08 with /join_bloom_any: region after orders).
      // A replicated table is small: the join of it costs little anyway.
      if (pT->bIsReplicated()) {
        if (bTrace)
          vTrace("join filter: not on %s, a replicated table\n"_Stz, pT->szTableNm());
        continue;
      }
      if (pL == pT || nRowsT <= 0 ||
          (! bAnySize && (nRowsL < 1000000 || nRowsL < 10 * nRowsT)))
        continue;
      STORE::BloomPlan xPlan;
      xPlan.sTable = (const char*) pT->szTableNm()->azChar();
      xPlan.sKeyCol = sKeyT;
      xPlan.sFilter = sOut;
      if (pJoinR) {
        xPlan.sFkCol = sFk;
        xPlan.sTableR = (const char*) pJoinR->m_pIndex_indexJoin->pTable()->szTableNm()->azChar();
        xPlan.sIndexR = (const char*) pJoinR->m_pIndex_indexJoin->pIndexDef()->szIndexNm()->azChar();
      }
      xPlan.nRows = nRowsT;
      i8 iLog = 16;
      while (iLog < 33 && ((i8) 1 << iLog) < nRowsT * 8)
        iLog++;
      xPlan.nBits = (i8) 1 << iLog;
      // the filters of a statement carry a mark of their own (bits 40-54): its
      // tests find only a filter its own stages filled. Q08 and Q09 of TPC-H
      // both filter part, so their codes were the same: a test of Q09 at
      // SF100 on two nodes that took the job of the statement before it
      // (IndexTree.cpp, iBloomJob) found the filter of Q08 and kept 1/150 of
      // the rows instead of 5.4%, in every run but the first.
      static std::atomic<i8> st_iMark{0};
      if (pvPlan->empty())
        st_iStatementMark = 1 + ((++st_iMark * 2654435761LL + (i8) time(nullptr)) % 0x7FFF);
      i8 nKeysMax = nRowsT / 2 < ((i8) 1 << 30) ? nRowsT / 2 : ((i8) 1 << 30) - 1;   // (the code stays below 2^55)
      xPlan.iCode = (i8) pvPlan->size() | (iLog << 4) | (nKeysMax << 10) | (st_iStatementMark << 40);
      // (the constraint of an index join names the columns it emits)
      i8 iOutL = iColOf(pJoinL->m_pStreamDef_emitted, sKeyL);
      if (iOutL < 0)
        continue;
      std::string sColL((const char*) pJoinL->m_pStreamDef_emitted->pGetColumn(iOutL)->szColNm()->azChar());
      st_mBloomTest[pJoinL] = " " + sColL + " " + std::to_string((long long) xPlan.iCode) + " bloomHas";
      if (bTrace)
        vTrace("join filter %lld: %s.%s%s%s where%s, tested by the join of %s on %s (%lld and %lld rows)\n"_Stz,
               (i8) pvPlan->size(), (Stz*) xPlan.sTable.c_str(), (Stz*) sKeyT.c_str(),
               (Stz*) (pJoinR ? " joined to " : ""), (Stz*) xPlan.sTableR.c_str(), (Stz*) sOut.c_str(),
               pL->szTableNm(), (Stz*) sKeyL.c_str(), nRowsT, nRowsL);
      pvPlan->push_back(xPlan);
    }
  }
}

// The best N groups before the wide columns (TPC-H Q10: the revenue of each
// customer, then customer and nation joined for seven columns, those rows
// grouped again, sorted by the revenue, 20 of them wanted; at SF100 3.9 M rows
// of 200 bytes went through three stages). The shape:
//
//   A   GROUP BY one key k, its rows hash cast on k (so its groups are whole)
//   J   one or more joins, of a partitioned table by k first, each by one key
//   B   GROUP BY columns with k (or the column joined to it) among them
//   S   sort by one column of B, a sum, min or max of a column y of A; limit N
//
// Stages between A and J then join only the keys, count the rows of each k and
// take the best N by y. J, B and S do the rest for those. Right whatever the
// tables hold: a row of A that finds no partner is dropped by the joins of the
// keys too; a k with one row is one group of B, and its value is y; a k with
// more (the joined column is not unique) may be several groups or a multiple
// of y, so every such k goes on and does not count for the limit (limitMore).
// Job tags: /optimiser_off_topn_late: not. /topn_late_any: tables of any size.
void Stencil::vTopLatePlan(PipelineDef* pPipelineDef)
{
  _static_

  if (STORE::rbPreStagesNested())
    return;
  STORE::TopLatePlan& rPlan = STORE::rTopLatePlan();
  rPlan = STORE::TopLatePlan();
  if (AM::JOB::bHasTag("<optimiser_off_topn_late>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  auto sNm = [](OpDef* pOp) {
    std::string s((const char*) pOp->szOpNm()->azChar());
    for (char& c : s) c = (char) tolower(c);
    return s; };
  auto sArg = [](OpDef* pOp) {
    return std::string(pOp->pArgDef_expr() ? (const char*) pOp->pArgDef_expr()->szArgVal()->azChar() : ""); };
  // the operators in order, without those that only move rows
  struct OneOp { OpDef* p; std::string sNm; i8 iStage; };
  std::vector<OneOp> vOps;
  for (i8 i = 0; i < pPipelineDef->nItems(); i++)
    for (i8 j = 0; j < pPipelineDef->pGet(i)->nItems(); j++) {
      OpDef* p = pPipelineDef->pGet(i)->pGet(j);
      std::string s = sNm(p);
      if (s != "pdsrow" && s != "dynamic" && s != "inflate" && s != "combined" && s != "next")
        vOps.push_back({p, s, i});
    }

  // the items of a list "type T as N expr , type ..." : the type and the expression
  struct Item { std::string sType, sExpr; };
  auto vItems = [](const std::string& s) {
    std::vector<Item> v;
    static const std::regex re("^\\s*,?\\s*type\\s+([A-Za-z]+(?:\\s*\\(\\s*\\d+(?:\\s+\\d+)?\\s*\\))?)\\s*(?:as\\s+\\S+\\s+)?([\\s\\S]*?)\\s*,?\\s*$");
    size_t a = s.find("type ");
    while (a != std::string::npos) {
      size_t b = s.find("type ", a + 5);
      std::string sOne = s.substr(a, b == std::string::npos ? b : b - a);
      std::smatch m;
      if (! std::regex_match(sOne, m, re))
        return std::vector<Item>();
      v.push_back({m[1].str(), m[2].str()});
      a = b;
    }
    return v; };
  auto bSplit = [](const std::string& s, std::string& rsKeys, std::string& rsAggs) {
    size_t g = s.find("groupBy"), a = s.find("aggregates");
    if (g == std::string::npos || a == std::string::npos || a < g)
      return false;
    rsKeys = s.substr(g + 7, a - g - 7);
    rsAggs = s.substr(a + 10);
    return true; };
  // "$n" -> n, else 0
  auto iCol = [](const std::string& s) -> i8 {
    return s.size() > 1 && s[0] == '$' && s.find_first_not_of("0123456789", 1) == std::string::npos ? atoll(s.c_str() + 1) : 0; };
  auto sPos = [](i8 n) { return "$" + std::to_string((long long) n); };

  static const std::regex reJoin("^\\s*BOUND\\s+\\$I1\\s+\\$(\\d+)\\s+==\\s*$");
  static const std::regex reAgg("^\\)\\s*\\$(\\d+)\\s+(sum|min|max)$");
  static const std::regex reSort("^\\s*type\\s+([A-Za-z]+(?:\\s*\\(\\s*\\d+(?:\\s+\\d+)?\\s*\\))?)\\s+\\$(\\d+)\\s*(ASC|DESC)?\\s*$");

  for (size_t a = 1; a + 4 < vOps.size(); a++) {
    // A, behind a hash of its key
    if (vOps[a].sNm != "gbyagg" || vOps[a - 1].sNm != "hash" || vOps[a - 1].iStage >= vOps[a].iStage)
      continue;
    std::string sKeys, sAggs;
    if (! bSplit(sArg(vOps[a].p), sKeys, sAggs))
      continue;
    std::vector<Item> vKeyA = vItems(sKeys), vA = vItems(sAggs), vHash = vItems(sArg(vOps[a - 1].p));
    if (vKeyA.size() != 1 || vHash.size() != 1 || iCol(vKeyA[0].sExpr) == 0 || vHash[0].sExpr != vKeyA[0].sExpr || vA.size() < 2)
      continue;
    const i8 nA = (i8) vA.size();
    i8 iKeyPos = 0;
    bool bOk = true;
    for (i8 i = 0; i < nA; i++) {
      if (vA[i].sExpr == "$K1" && iKeyPos == 0) iKeyPos = i + 1;
      bOk = bOk && (vA[i].sType.compare(0, 7, "INTEGER") == 0 || vA[i].sType.compare(0, 7, "DECIMAL") == 0);
    }
    if (! bOk || iKeyPos == 0 || vA[iKeyPos - 1].sType.compare(0, 7, "INTEGER") != 0)
      continue;
    // J
    struct Join { std::string sTable, sIndex; i8 iKey; };
    std::vector<Join> vJoin;
    i8 nCols = nA, iPartner = 0, nRowsFirst = 0;      // iPartner: the column of the first table joined to k
    size_t j = a + 1;
    i8 iPrevStage = vOps[a].iStage;
    for (; j < vOps.size() && bOk && vOps[j].sNm == "indexjoin"; j++) {
      OpDef* p = vOps[j].p;
      std::string sBound = sArg(p);
      std::smatch m;
      bOk = vOps[j].iStage > iPrevStage && p->m_pIndex_indexJoin && p->m_pStreamDef_arriving &&
            p->m_pStreamDef_arriving->nColumns() == nCols && std::regex_match(sBound, m, reJoin);
      if (! bOk)
        break;
      iPrevStage = vOps[j].iStage;
      Index* pIx = p->m_pIndex_indexJoin;
      Table* pT = pIx->pTable();
      i8 iKey = atoll(m[1].str().c_str());
      bOk = iKey >= 1 && iKey <= nCols && pIx->pIndexDef()->nColumns() == 1 &&
            p->m_pStreamDef_arriving->pGetColumn(iKey - 1)->eColumnType() == CT_INTEGER;
      if (vJoin.empty()) {
        // (the N keys are broadcast to it: each row of it is in one partition)
        bOk = bOk && iKey == iKeyPos && ! pT->bIsReplicated();
        nRowsFirst = nTableRows(pT);
        std::string sIx = sColBase(pIx->pIndexDef()->pGetColumn(0)->szColNm());
        iPartner = nCols + iColOf(pT->pStreamDef(), sIx) + 1;
        bOk = bOk && iPartner > nCols;
      }
      vJoin.push_back({(const char*) pT->szTableNm()->azChar(), (const char*) pIx->pIndexDef()->szIndexNm()->azChar(), iKey});
      nCols += pT->pStreamDef()->nColumns();
    }
    if (! bOk || vJoin.empty() || j + 2 >= vOps.size())
      continue;
    // B
    std::string sKeysB, sAggsB;
    if (vOps[j].sNm != "gbyagg" || vOps[j].iStage <= iPrevStage || ! bSplit(sArg(vOps[j].p), sKeysB, sAggsB) ||
        ! vOps[j].p->m_pStreamDef_arriving || vOps[j].p->m_pStreamDef_arriving->nColumns() != nCols)
      continue;
    bool bHasKey = false;
    for (const Item& x : vItems(sKeysB))
      bHasKey = bHasKey || iCol(x.sExpr) == iKeyPos || iCol(x.sExpr) == iPartner;
    std::vector<Item> vB = vItems(sAggsB);
    // S
    std::string sSort = sArg(vOps[j + 1].p), sLimit = sArg(vOps[j + 2].p);
    std::smatch mS, mY;
    if (! bHasKey || vOps[j + 1].sNm != "sort" || vOps[j + 2].sNm != "limit" || ! std::regex_match(sSort, mS, reSort))
      continue;
    i8 iSorted = atoll(mS[2].str().c_str()), nLimit = atoll(sLimit.c_str());
    if (iSorted < 1 || iSorted > (i8) vB.size() || nLimit < 1 || nLimit > 1000 ||
        ! std::regex_match(vB[iSorted - 1].sExpr, mY, reAgg))
      continue;
    const i8 iY = atoll(mY[1].str().c_str());
    if (iY < 1 || iY > nA || iY == iKeyPos)
      continue;
    const std::string sDir = mS[3].str() == "DESC" ? "DESC" : "ASC";
    if (nRowsFirst < 100000 && ! AM::JOB::bHasTag("<topn_late_any>"_Stz))
      continue;

    // the stages; the first gives the types of A only and is not used
    const std::string sInt = "INTEGER ( 19 )", sEnd = "    | combined 0\n    | next\n\n";
    std::string s = "pipeline toplate\nbegin\n\n  stage S00 on origin :\n      start\n    | pulse     once\n    | next\n\n";
    s += "  stage S01 on all partitions :\n      scan " + vJoin[0].sTable + "\n    | project \"";
    for (i8 i = 0; i < nA; i++)
      s += (i ? " , type " : "type ") + vA[i].sType + " as TL_A" + std::to_string((long long) i + 1) +
           (vA[i].sType[0] == 'I' ? " 1" : " 1.00");
    s += "\"\n" + sEnd;
    // the columns kept, by their position with all columns of the joined tables
    std::vector<i8> vKept;
    for (i8 i = 1; i <= nA; i++) vKept.push_back(i);
    auto iAt = [&vKept](i8 iFull) -> i8 {
      for (size_t i = 0; i < vKept.size(); i++) if (vKept[i] == iFull) return (i8) i + 1;
      return 0; };
    i8 nFull = nA, iStage = 2;
    char azStage[80];
    for (size_t t = 0; t < vJoin.size() && bOk; t++) {
      Table* pT = vOps[a + 1 + t].p->m_pIndex_indexJoin->pTable();
      bOk = iAt(vJoin[t].iKey) > 0;
      snprintf(azStage, sizeof(azStage), "  stage S%02lld on all partitions :\n", (long long) iStage++);
      s += azStage;
      s += "      indexJoin " + vJoin[t].sTable + " " + vJoin[t].sIndex + " \" BOUND $I1 " + sPos(iAt(vJoin[t].iKey)) + " == \"\n    | project \"";
      const i8 nArr = (i8) vKept.size();
      std::vector<i8> vNext;
      for (i8 i = 1; i <= nA; i++) vNext.push_back(i);
      for (size_t u = t + 1; u < vJoin.size(); u++)
        if (vJoin[u].iKey <= nFull + pT->pStreamDef()->nColumns() && std::find(vNext.begin(), vNext.end(), vJoin[u].iKey) == vNext.end())
          vNext.push_back(vJoin[u].iKey);
      for (size_t i = 0; i < vNext.size(); i++) {
        i8 iFrom = vNext[i] > nFull ? nArr + vNext[i] - nFull : iAt(vNext[i]);
        bOk = bOk && iFrom > 0;
        s += (i ? " , type " : "type ") + ((i8) i < nA ? vA[i].sType : sInt) + " as TL_" + ((i8) i < nA ? "A" : "F") +
             std::to_string((long long) i + 1) + " " + sPos(iFrom);
      }
      s += "\"\n" + sEnd;
      vKept = vNext;
      nFull += pT->pStreamDef()->nColumns();
    }
    if (! bOk)
      continue;
    // one row a key, and how many it was
    snprintf(azStage, sizeof(azStage), "  stage S%02lld on all partitions :\n", (long long) iStage++);
    s += azStage;
    s += "      gbyAgg \" groupBy type " + vA[iKeyPos - 1].sType + " as TL_K " + sPos(iKeyPos) + " aggregates ";
    std::string sPrj;
    for (i8 i = 0; i < nA; i++) {
      s += (i ? " , type " : "type ") + vA[i].sType + " as TL_A" + std::to_string((long long) i + 1) +
           (i + 1 == iKeyPos ? std::string(" $K1") : " ) " + sPos(i + 1) + " max");
      sPrj += (i ? " , type " : "type ") + vA[i].sType + " as TL_A" + std::to_string((long long) i + 1) + " " + sPos(i + 1);
    }
    s += " , type " + sInt + " as TL_N ) " + sPos(iKeyPos) + " count \"\n" + sEnd;
    // the best N of each partition, then of all
    const std::string sBest = "      filter \" type BOOLEAN " + sPos(nA + 1) + " 1 limitMore \"\n    | sort \" type " + sInt + " " + sPos(nA + 1) +
        " DESC , type " + vA[iY - 1].sType + " " + sPos(iY) + " " + sDir + " \"\n    | limit " + std::to_string((long long) nLimit) + "\n";
    snprintf(azStage, sizeof(azStage), "  stage S%02lld on all partitions :\n", (long long) iStage++);
    s += azStage + sBest + sEnd;
    snprintf(azStage, sizeof(azStage), "  stage S%02lld on origin :\n", (long long) iStage++);
    s += azStage + sBest + sEnd;
    snprintf(azStage, sizeof(azStage), "  stage S%02lld on origin :\n", (long long) iStage++);
    s += azStage;
    s += "      project \"" + sPrj + "\"\n    | combined 0\n    | next broadcast\n\n";
    s += "  stage S99 on origin :\n      output\n    | sink\n    | first\n\nend ;\n";
    rPlan.sStmt = s;
    rPlan.nStages = iStage - 2;
    rPlan.sBefore = (const char*) pPipelineDef->pGet(vOps[a + 1].iStage)->szStageNm()->azChar();
    if (AM::JOB::bHasTag(C_OPTIMISER_TRACE))
      vTrace("top late: the best %lld by column %lld of the groups, before stage %s joins %s\n"_Stz,
             nLimit, iY, (Stz*) rPlan.sBefore.c_str(), (Stz*) vJoin[0].sTable.c_str());
    return;
  }
}


/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* return op source code                                                      */
/*----------------------------------------------------------------------------*/
Stz* Stencil::szOpSource(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);
  
  char* azCode = m_pOpSource->azCode();

//  if (! StrLib::bIsTypical(azCode)) {
//    vTrace("~~~~\n"_Stz);
//    vTrace("%s\n"_Stz, azCode);
//    vTrace("~~~~\n"_Stz);
//    vDebugPoint();
//  }

  return (Stz*)azCode;
}

/*----------------------------------------------------------------------------*/
/* return op stage name                                                       */
/*----------------------------------------------------------------------------*/
Stz* Stencil::szStageNm(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);

  return (Stz*)m_szStageNm;
}

/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* synthesizecode for all operators for given stage                           */
/*----------------------------------------------------------------------------*/
void Stencil::vSynthesise(bool bFirstStage, bool bLastStage)
{
	_precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// synthesize the code for the combined operators
	m_pOpSource->vSynthesizeCode(this, bFirstStage, bLastStage);

}

/*----------------------------------------------------------------------------*/
/* synthesise operators for given stage                                       */
/*----------------------------------------------------------------------------*/
eEC Stencil::eSynthesise(StageDef *pStageDef)
{
	_precondition_(_ADDRESS_,_MAGIC_,CN_STENCIL,_FOOTER_);

	bool bInflateGenerated = false;
	bool bGeneratePotTub = true;
	bool bGeneratePot = false;
	bool bPayload = false;

	s256 sLimitExpr = ""_Stz;

	OpSketch *pOpSketch = nullptr;
	OpDef* pHashOpDef = nullptr;

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// get the stage name of stage being synthesised
	m_szStageNm = pStageDef->szStageNm();

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// look for hashOP and limitOp
	for (i8 i_Op = 0; i_Op < pStageDef->nItems(); i_Op++) {

		// get the opDef
		OpDef *pOpDef = pStageDef->pGet(i_Op);

		if (pOpDef->szOpNm()->bSame("hash"_Stz)) {

			// generate pot
			bGeneratePot = true;

			// get hash opDef
			pHashOpDef = pOpDef;
		}

		if (pOpDef->szOpNm()->bSame("limit"_Stz)) {

			// get limit expr from OpDef
			sLimitExpr = pOpDef->pArgDef_expr()->szArgVal();
		}
	}


	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// for each operator in the stageDef

  OpSketch* pLastOpSketch;
  
	for (i8 i_Op = 0; i_Op < pStageDef->nItems(); i_Op++) {

		// get the opDef
		OpDef *pOpDef = pStageDef->pGet(i_Op);

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for inflate CRW

    if (pOpDef->szOpNm()->bSame("inflate"_Stz)) {

      if (pOpDef->m_sAlt.bSame(""_Stz)) {

        m_eHandlerKind = HK_CRWBUFFER;
        m_sLabelLoop = "L_AdvanceNextCrwT"_Stz;

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        pOpSketch = pSketchInflateCrw(pStageDef, pOpDef);
        vAppend(pOpSketch);

        bInflateGenerated = true;
        m_ePreviousStencil = SR_IT;
        m_iPrevOpNo = pOpSketch->m_iOperatorNo;
        m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
        continue;
      }
      else {

        bInflateGenerated = true;

#ifdef TOP_FULLBUFFER
        m_eHandlerKind = HK_PDSROWBUFFER_FULL;
        OpDef *pOpDefNext = pStageDef->pGet(i_Op+1);
        if (pOpDefNext->szOpNm()->bSame("top"_Stz))
          continue;
#endif
        m_eHandlerKind = HK_PDSROWBUFFER;
        m_sLabelLoop = "L_AdvanceNextRowT"_Stz;

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        pOpSketch = pSketchPdsRow(pStageDef, pOpDef);
        vAppend(pOpSketch);

        m_ePreviousStencil = SR_IT;
        m_iPrevOpNo = pOpSketch->m_iOperatorNo;
        m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
      }

		}

		// generate code for indexScan OP
		if (pOpDef->szOpNm()->bSame("indexScan"_Stz)) {

			m_eHandlerKind = HK_INDEXBUFFER;
			m_sLabelLoop = "L_AdvanceNextIndexT"_Stz;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchIndexScan(pStageDef, pOpDef);
			vAppend(pOpSketch);

			bInflateGenerated = true;
			m_ePreviousStencil = SR_IT;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for pdsRow
		if (pOpDef->szOpNm()->bSame("pdsRow"_Stz)) {

      bInflateGenerated = true;

#ifdef TOP_FULLBUFFER
      m_eHandlerKind = HK_PDSROWBUFFER_FULL;

      OpDef *pOpDefNext = pStageDef->pGet(i_Op+1);
      if (pOpDefNext->szOpNm()->bSame("top"_Stz))
        continue;
#endif

      m_eHandlerKind = HK_PDSROWBUFFER;
			m_sLabelLoop = "L_AdvanceNextRowT"_Stz;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchPdsRow(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_IT;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
		}

    RASSERT(bInflateGenerated);

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the aggregOP
		if (pOpDef->szOpNm()->bSame("aggreg"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchAggreg(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_AT;
			m_eHandlerKind = HK_EOS;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			OpSketch *pAggOpSketch = pOpSketch;

			pOpSketch = pSketchEos(pStageDef, pAggOpSketch);
			vAppend(pOpSketch);

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchPotTub(pAggOpSketch, bGeneratePot, pHashOpDef, sLimitExpr);
			vAppend(pOpSketch);

			bGeneratePotTub = false;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the filterOP
		if (pOpDef->szOpNm()->bSame("filter"_Stz)) {

      pLastOpSketch = pOpSketch;
      
			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchFilter(pStageDef, pOpDef, pOpSketch);
			vAppend(pOpSketch);

			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the aggregOp
		if (pOpDef->szOpNm()->bSame("gbyAgg"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchGbyAgg(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_PL;
			m_eHandlerKind = HK_EOS;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			OpSketch *pGbyAggOpSketch = pOpSketch;

			pOpSketch = pSketchEos(pStageDef, pGbyAggOpSketch);
			vAppend(pOpSketch);

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchPotTub(pGbyAggOpSketch, bGeneratePot, pHashOpDef, sLimitExpr);
			vAppend(pOpSketch);

			bGeneratePotTub = false;
			bPayload = true;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the hashOp
		if (pOpDef->szOpNm()->bSame("hash"_Stz)) {

			// handled in pot
			continue;
		}

		// generate code for indexJoin OP
		if (pOpDef->szOpNm()->bSame("indexJoin"_Stz) ||
				pOpDef->szOpNm()->bSame("crossJoin"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchIndexJoin(pStageDef, pOpDef);
			vAppend(pOpSketch);

			//m_sLabelLoop = "L_AdvanceNextRowJ"_Stz;
      StrLib::vSprint(m_sLabelLoop, sizeof(m_sLabelLoop), nullptr, "L_AdvanceNextRowJ_%lld"_Stz, pOpSketch->m_iOperatorNo);

      m_ePreviousStencil = SR_TJ;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the limitOP
		if (pOpDef->szOpNm()->bSame("limit"_Stz)) {

			// limit after a payload will move to EOSHandler
			if (bPayload) {
				continue;
			}

      pLastOpSketch = pOpSketch;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchLimit(pStageDef, pOpDef, pLastOpSketch);
			vAppend(pOpSketch);

      //m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      //m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the ordAgg
		if (pOpDef->szOpNm()->bSame("ordAgg"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchOrdAgg(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_AT;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the projectOP
		if (pOpDef->szOpNm()->bSame("project"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

#ifdef _PROJECT_INTO_TUB
			// last op in the stage ?
			if ( (i_Op == pStageDef->nItems() - 1) ||
			     (bGeneratePot && i_Op == pStageDef->nItems() - 2)
				 ) {
				pOpSketch = pSketchPrjPotTub(pStageDef, pOpDef, bGeneratePot, pHashOpDef, sLimitExpr);
				vAppend(pOpSketch);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// sketch EOS handler function
				m_eHandlerKind = HK_EOS;
				OpSketch* pEosOpSketch = pSketchEos(pStageDef, pOpSketch);
				vAppend(pEosOpSketch);

				bGeneratePotTub = false;
				continue;
			}
#endif
			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchProject(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_PT;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the semiJoinOP
		if (pOpDef->szOpNm()->bSame("keyExists"_Stz)) {

      pLastOpSketch = pOpSketch;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchSemiJoin(pStageDef, pOpDef, pLastOpSketch);

			vAppend(pOpSketch);
      //m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      //m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the antiJoinOP
		if (pOpDef->szOpNm()->bSame("keyNotExists"_Stz)) {

      pLastOpSketch = pOpSketch;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchAntiJoin(pStageDef, pOpDef, pLastOpSketch);
			vAppend(pOpSketch);
      //m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      //m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the sort OP
		if (pOpDef->szOpNm()->bSame("sort"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchSort(pStageDef, pOpDef);
			// a limit right behind the sort: rows that come after that many others
			// need not be sorted (CombinedSrc, IndexTree.cpp SortKeep)
			if (i_Op + 1 < pStageDef->nItems() && pStageDef->pGet(i_Op + 1)->szOpNm()->bSame("limit"_Stz) &&
			    ! AM::JOB::bHasTag("<optimiser_off_sort_keep>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
				std::string sN((const char*) pStageDef->pGet(i_Op + 1)->pArgDef_expr()->szArgVal()->azChar());
				size_t a = sN.find_first_not_of(" \t\n"), b = sN.find_last_not_of(" \t\n");
				if (a != std::string::npos && b - a < 6 && sN.find_first_not_of("0123456789", a) > b)
					pOpSketch->m_nSortKeep = atoll(sN.c_str() + a);
			}
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_PL;
			m_eHandlerKind = HK_EOS;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			OpSketch *pSortOpSketch = pOpSketch;

			pOpSketch = pSketchEos(pStageDef, pSortOpSketch);
			vAppend(pOpSketch);

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchPotTub(pSortOpSketch, bGeneratePot, pHashOpDef, sLimitExpr);
			vAppend(pOpSketch);
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			bGeneratePotTub = false;
			bPayload = true;
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// generate the code for the top OP
		if (pOpDef->szOpNm()->bSame("top"_Stz)) {

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchTop(pStageDef, pOpDef);
			vAppend(pOpSketch);

			m_ePreviousStencil = SR_PL;
			m_eHandlerKind = HK_EOS;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			OpSketch *pTopOpSketch = pOpSketch;

			pOpSketch = pSketchEos(pStageDef, pTopOpSketch);
			vAppend(pOpSketch);
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;

			// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
			pOpSketch = pSketchPotTub(pTopOpSketch, bGeneratePot, pHashOpDef, sLimitExpr);
			vAppend(pOpSketch);

			bGeneratePotTub = false;
			bPayload = true;
      m_iPrevOpNo = pOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pOpSketch->m_iDupOpNo;
			continue;
		}
	}

  // save the last opSketch
	pLastOpSketch = pOpSketch;

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// generate the code for the POT/TUB if not already generated
	if ( bGeneratePotTub ) {

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// sketch pot/tub
		pOpSketch = pSketchPotTub(pLastOpSketch, bGeneratePot, pHashOpDef, sLimitExpr);
		vAppend(pOpSketch);

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// sketch EOS handler function
		m_eHandlerKind = HK_EOS;
		pOpSketch = pSketchEos(pStageDef, pOpSketch);
		vAppend(pOpSketch);
	}

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	// sketch StreamDef function
	m_eHandlerKind = HK_STREAMDEF;
	pOpSketch = pSketchStreamDef(pLastOpSketch);
	vAppend(pOpSketch);


	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	//vTrace("OpSketch's generated for stage %s to be synthesised: \n"_Stz, pStageDef->szStageNm());

	// for (i8 i_OpSketch = 0; i_OpSketch < nItems(); i_OpSketch++) {
	//   OpSketch* pOpSketch = pGet(i_OpSketch);
	//   vTrace("  %s\n"_Stz, aSK[pOpSketch->m_eSketchKind]);
	// }

	return EC_NONE;
}

/*----------------------------------------------------------------------------*/
/* get the next label for Op                                                  */
/*----------------------------------------------------------------------------*/
void Stencil::vGetNextLabel(String* psLabelNext, StageDef* pStageDef, i8 i_Op, Stz* sDefault) {
  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  i8 iNextOp = i_Op + 1;

  if (iNextOp >= pStageDef->nItems()) {
    psLabelNext->vCopy(sDefault);
  }
  else {

    OpDef *pOpNext = pStageDef->pGet(iNextOp);

    if (pOpNext->szOpNm()->bSame("hash"_Stz))
      psLabelNext->vCopy(sDefault);
    else {
      // form next label using next op
      psLabelNext->vSprint("L_%s_%d"_Stz, pOpNext->szOpNm(), iNextOp);
    }

  }
}

/*----------------------------------------------------------------------------*/
/* sketch code for indexJoin                                                  */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchIndexJoin(StageDef* pStageDef, OpDef* pOpDef)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch *pOpSketch;

  s256 sLabel;
  s256 sLabelNext;
  s256 sLabelOuterLoop;

  i8 i_Op = pOpDef->i_Op();

  // get join expr from OpDef
  Stz* sJoinExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

	// get the colInj
	ColInj* pColInj = pOpDef->m_pColInj;

	// get the colPpg
	ColPpg* pColPpg = pOpDef->m_pColPpg;

	// get the index
  Index* pIndex = pOpDef->m_pIndex_indexJoin;

	RASSERT(pStreamDefOut->nColumns() ==
	  (pColInj ? pColInj->m_nCols : 0)
	  +
	  (pColPpg ? pColPpg->m_nPropagated : 0)
	);

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_INDEXJOIN]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // generate the code for the join
  pOpSketch = new OpSketch(pStageDef, sJoinExpr, m_eHandlerKind, SK_INDEXJOIN, m_ePreviousStencil, SR_TJ, II_JJ);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the streamDefRht
  Table* pTable = pIndex->pTable();
  StreamDef* pStreamDefRht = pTable->pStreamDef();

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, pStreamDefRht, pStreamDefOut);

  // set the labels in the opSketch
  sLabelOuterLoop = m_sLabelLoop;

  s32 sLabelTemp;
  StrLib::vSprint(sLabelTemp, sizeof(sLabelTemp), nullptr, "L_AdvanceNextRowJ_%lld"_Stz, pOpSketch->m_iOperatorNo);

  pOpSketch->vSetLabels(sLabel, sLabelNext, sLabelTemp, sLabelOuterLoop);

	// copy the colPpg
	if (pColPpg)
	  pOpSketch->vCopyColPpg(pColPpg);

	// copy the colInj
	if (pColInj)
	  pOpSketch->vCopyColInj(pColInj);

  // set the indexDef
  pOpSketch->vTable(pTable);
  pOpSketch->vIndex(pIndex);
  pOpSketch->vIndexDef(pIndex->pIndexDef());
  pOpSketch->vIndexPositionLower(IP_GE);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sJoinExpr);

  // get join constraint from OP, with the test of a join filter (vBloomPlans)
  {
    std::string sConstraint = pOpDef->pArgDef_constraint() ? (const char*) pOpDef->pArgDef_constraint()->szArgVal()->azChar() : "";
    auto itBloom = st_mBloomTest.find(pOpDef);
    if (itBloom != st_mBloomTest.end()) {
      if (sConstraint.find_first_not_of(" ") == std::string::npos)
        sConstraint = " type BOOLEAN" + itBloom->second + " ";
      else
        sConstraint += itBloom->second + " and ";
    }
    if (! sConstraint.empty())
      pOpSketch->vGenerateExprStacks((Stz*) sConstraint.c_str(), true /* constraint */);
  }

  // is it a cross join ?
  if ( ! pOpSketch->m_pExprStack->nValues() ) {
    pOpSketch->m_bCrossJoin = true;
  }

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* get the next label for Op                                                  */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchIndexScan(StageDef* pStageDef, OpDef* pOpDef)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch* pOpSketch;

  s256 sLabel;
  s256 sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get indexScan expr from OpDef
  Stz* sIndexScanExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefs

	StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;
	StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;

	// get the colInj
	ColInj* pColInj = pOpDef->m_pColInj;

	// get the colPpg
	ColPpg* pColPpg = pOpDef->m_pColPpg;

	RASSERT(pStreamDefOut->nColumns() ==
		(pColInj ? pColInj->m_nCols : 0)
		+
		(pColPpg ? pColPpg->m_nPropagated : 0)
	);

  // get the index
  Index* pIndex = pOpDef->m_pIndex_indexScan;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_INDEXSCAN]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  pOpSketch = new OpSketch(pStageDef, sIndexScanExpr, m_eHandlerKind, SK_INDEXSCAN, SR_NONE, SR_IT, II_ST);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);
  for (i8 i = 0; i < pStageDef->nItems() && ! pOpSketch->m_bScanOnce; i++)
    pOpSketch->m_bScanOnce = Card_Deck::bScanOnce(pStageDef->pGet(i)->md_Coord);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(),i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

	// copy the colsInj
	pOpSketch->vCopyColInj(pColInj);

	RASSERT(pStreamDefOut->nColumns() == pColInj->m_nCols);

  // set the table
  pOpSketch->vTable(pIndex->pTable());

  // set the index
  pOpSketch->vIndex(pIndex);

  // set the indexDef
  pOpSketch->vIndexDef(pIndex->pIndexDef());

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sIndexScanExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch inflate compact rows of crwBuffer)                                  */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchInflateCrw(StageDef* pStageDef, OpDef* pOpDef) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch* pOpSketch;

  s256 sLabel;
  s256 sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get the streamDefs
	StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;
	StreamDef *pStreamDefLft = nullptr; //pOpDef->m_pStreamDef_arriving;

	// get the colInj
	ColInj* pColInj = pOpDef->m_pColInj;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_INFLATE_CRW]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  pOpSketch = new OpSketch(pStageDef, ""_Stz, m_eHandlerKind, SK_INFLATE_CRW, SR_NONE, SR_IT, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);
  // (the mark is on the scan of the stage, not on this inflate)
  for (i8 i = 0; i < pStageDef->nItems() && ! pOpSketch->m_bScanOnce; i++)
    pOpSketch->m_bScanOnce = Card_Deck::bScanOnce(pStageDef->pGet(i)->md_Coord);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // make the labels
  sLabel.vSprint("L_InflateCrwT"_Stz);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

	// copy colInj
	if (pColInj)
		pOpSketch->vCopyColInj(pColInj);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch pdsRowBuffer handler                                                */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchPdsRow(StageDef* pStageDef, OpDef* pOpDef) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch *pOpSketch;

  s256 sLabel;
  s256 sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get the streamDefs
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_INFLATE_ROW]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  pOpSketch = new OpSketch(pStageDef, ""_Stz, m_eHandlerKind, SK_INFLATE_ROW, SR_NONE, SR_IT, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // make the labels
  sLabel.vSprint("L_InflateRowT"_Stz);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch eos                                                                 */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchEos(StageDef* pStageDef, OpSketch* pLastOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_EOS]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  i8 i_Op = pLastOpSketch->m_iOperatorNo + 1;

  // create a new opSketch
  OpSketch* pOpSketch = new OpSketch(pStageDef, ""_Stz, m_eHandlerKind, SK_EOS, m_ePreviousStencil, SR_NONE, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  sLabel = ""_Stz;
  sLabelNext = ""_Stz;

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch filter                                                              */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchFilter(StageDef* pStageDef, OpDef* pOpDef, OpSketch* pLastOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get filter expr from OpDef
  Stz* sFilterExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefOut
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_arriving;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_FILTER]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  if (pLastOpSketch) {
    if (pLastOpSketch->m_eSketchKind == SK_FILTER) {
      m_iPrevOpNo = pLastOpSketch->m_iPrevOpNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
    else {
      m_iPrevOpNo = pLastOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iDupOpNo;
    }
  }
  else
    m_iPrevOpNo = C_UNKNOWN;

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sFilterExpr, m_eHandlerKind, SK_FILTER, m_ePreviousStencil, m_ePreviousStencil, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sFilterExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch semiJoin                                                            */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchSemiJoin(StageDef* pStageDef, OpDef* pOpDef, OpSketch* pLastOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch *pOpSketch;

  s4K sLabel;
  s4K sLabelNext;
  s4K sLabelOuterLoop;

  i8 i_Op = pOpDef->i_Op();

  // get join expr from OP
  Stz* sJoinExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get join constraint from OP
  Stz* sConstraintExpr = pOpDef->pArgDef_constraint()->szArgVal();

  // get the streamDefLft and streamDefOut
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_arriving;

  // get the index
  Index *pIndex = pOpDef->m_pIndex_indexSemi;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_SEMIJOIN]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  if (pLastOpSketch) {
    if (pLastOpSketch->m_eSketchKind == SK_FILTER) {
      m_iPrevOpNo = pLastOpSketch->m_iPrevOpNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
    else {
      m_iPrevOpNo = pLastOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
  }
  else
    m_iPrevOpNo = C_UNKNOWN;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // generate the code for the semi-join
  pOpSketch = new OpSketch(pStageDef, sJoinExpr, m_eHandlerKind, SK_SEMIJOIN, m_ePreviousStencil, SR_IJ, II_JJ);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDefRht
  // pOpSketch->vStreamDefRht(pStreamDefRht);
  Table* pTable = pIndex->pTable();
  StreamDef* pStreamDefRht = pTable->pStreamDef();

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, pStreamDefRht, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  //sLabelOuterLoop.vSprint("L_%s_END_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  // set the indexDef
  pOpSketch->vTable(pTable);
  pOpSketch->vIndex(pIndex);
  pOpSketch->vIndexDef(pIndex->pIndexDef());
  pOpSketch->vIndexPositionLower(IP_GE);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sJoinExpr);
  pOpSketch->vGenerateExprStacks(sConstraintExpr, true /* constraint */);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch limit                                                               */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchLimit(StageDef* pStageDef, OpDef* pOpDef, OpSketch* pLastOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get limit from limitOp
  Stz* sLimitExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  RASSERT(pStreamDefLft);

  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_arriving;
  RASSERT(pStreamDefOut);

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_LIMIT]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  if (pLastOpSketch) {
    if (pLastOpSketch->m_eSketchKind == SK_FILTER) {
      m_iPrevOpNo = pLastOpSketch->m_iPrevOpNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
    else {
      m_iPrevOpNo = pLastOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
  }
  else
    m_iPrevOpNo = C_UNKNOWN;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sLimitExpr, m_eHandlerKind, SK_LIMIT, m_ePreviousStencil, m_ePreviousStencil, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch ordered aggregatewith group by                                      */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchOrdAgg(StageDef* pStageDef, OpDef* pOpDef) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;
  s4K sLabelPrev;

  i8 i_Op = pOpDef->i_Op();

  // get the ordered groupBy aggregate expr from OpDef
  Stz* sOrdAggExpr = pOpDef->pArgDef_expr()->szArgVal();

	// get the key map
	KeyMap* pKeyMap = pOpDef->m_pKeyMap;

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_ORDAGG]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sOrdAggExpr, m_eHandlerKind, SK_ORDAGG, m_ePreviousStencil, SR_AT, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // set the labels in the opSketch
  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

	// set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

	// set the colMap (key information)

	// set the keyMap (key information)
	pOpSketch->vCopyKeyMap(pKeyMap);

	// generate the expression stack
	pOpSketch->vGenerateExprStacks(sOrdAggExpr);

	// generate the having cluase constraint expression stack
	if ( pOpDef->pArgDef_constraint() ) {

		// get having constraint from OP
		Stz* sConstraintExpr = pOpDef->pArgDef_constraint()->szArgVal();

		pOpSketch->vGenerateExprStacks(sConstraintExpr, true /* constraint */);
	}

	// for testing
	//pOpSketch->vGenerateExprStacks(" type BOOLEAN C1_TOTAL 100.00  >  "_Stz, true /* constraint */);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch project expressions                                                 */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchAggreg(StageDef* pStageDef, OpDef* pOpDef)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;
  s256 szStageNm;

  i8 i_Op = pOpDef->i_Op();

  // get aggregate expr from OpDef
  Stz* sAggregExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_AGGREG]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sAggregExpr, m_eHandlerKind, SK_AGGREG, m_ePreviousStencil, SR_AT, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sAggregExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch antiJoin                                                            */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchAntiJoin(StageDef* pStageDef, OpDef* pOpDef, OpSketch* pLastOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  OpSketch *pOpSketch;

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get join expr from OP
  Stz* sJoinExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get join constraint from OP
  Stz* sConstraintExpr = pOpDef->pArgDef_constraint()->szArgVal();

  // get the streamDefLft
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_arriving;

  // get the index
  Index *pIndex = pOpDef->m_pIndex_indexSemi;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_ANTIJOIN]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  if (pLastOpSketch) {
    if (pLastOpSketch->m_eSketchKind == SK_FILTER) {
      m_iPrevOpNo = pLastOpSketch->m_iPrevOpNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
    else {
      m_iPrevOpNo = pLastOpSketch->m_iOperatorNo;
      m_iPrevDupOpNo = pLastOpSketch->m_iPrevDupOpNo;
    }
  }
  else
    m_iPrevOpNo = C_UNKNOWN;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // generate the code for the semi-join
  pOpSketch = new OpSketch(pStageDef, sJoinExpr, m_eHandlerKind, SK_ANTIJOIN, m_ePreviousStencil, SR_IJ, II_JJ);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDefRht
  Table* pTable = pIndex->pTable();
	StreamDef* pStreamDefRht = pTable->pStreamDef();

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, pStreamDefRht, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  s32 sLabelTemp;
  StrLib::vSprint(sLabelTemp, sizeof(sLabelTemp), nullptr, "L_AdvanceNextRowJ_%lld"_Stz, pOpSketch->m_iOperatorNo);

  pOpSketch->vSetLabels(sLabel, sLabelNext, sLabelTemp, m_sLabelLoop);

  // set the indexDef
  pOpSketch->vTable(pTable);
  pOpSketch->vIndex(pIndex);
  pOpSketch->vIndexDef(pIndex->pIndexDef());
  pOpSketch->vIndexPositionLower(IP_GE);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sJoinExpr);
  pOpSketch->vGenerateExprStacks(sConstraintExpr, true /* constraint */);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch project expressions                                                 */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchProject(StageDef* pStageDef, OpDef* pOpDef)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get project expr from OpDef
  Stz* sProjectExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_PROJECT]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sProjectExpr, m_eHandlerKind, SK_PROJECT, m_ePreviousStencil, SR_PT, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);

  // set the labels in the opSketch
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  // generate the expressißon stacks
  pOpSketch->vGenerateExprStacks(sProjectExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch project expressions directly into TUB                               */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchPrjPotTub(StageDef* pStageDef, OpDef* pOpDef, bool bGeneratePot, OpDef* pHashOpDef, Stz* sLimitExpr)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

	s4K sLabel;
	s4K sLabelNext;
	OpSketch* pOpSketch;

	i8 i_Op = pOpDef->i_Op();

	// get project expr from OpDef
	Stz* sProjectExpr = pOpDef->pArgDef_expr()->szArgVal();

	// get the streamDefs
	StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
	StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  i8 iOpSketchCount;

  // create a new opSketch
	if (bGeneratePot) {

    // get the sketchCount of same Op
    iOpSketchCount = m_iOpSketchCount[SK_PRJPOT]++;
    RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

		pOpSketch = new OpSketch(pStageDef, sProjectExpr, m_eHandlerKind, SK_PRJPOT, m_ePreviousStencil, SR_PO,  II_NONE);
    pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);
		pOpSketch->vLimitExpr(sLimitExpr);
	}
	else {

    // get the sketchCount of same Op
    iOpSketchCount = m_iOpSketchCount[SK_PRJTUB]++;
    RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

		pOpSketch = new OpSketch(pStageDef, sProjectExpr, m_eHandlerKind, SK_PRJTUB, m_ePreviousStencil, SR_TO,  II_NONE);
		pOpSketch->vLimitExpr(sLimitExpr);
	}

  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

	// set the streamDef's
	pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

	// generate the expressißon stacks
	pOpSketch->vGenerateExprStacks(sProjectExpr);

	if (bGeneratePot) {

		// copy the colHsh
		RASSERT(pHashOpDef);
		pOpSketch->vCopyColHsh(pHashOpDef->m_pColHsh);
	}

	sLabel.vSprint("L_AddRowToTubPot"_Stz, pOpDef->szOpNm(), i_Op);
	sLabelNext = ""_Stz;

	// set the labels in the opSketch
	pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

	// generate the expressißon stacks
	//pOpSketch->vGenerateExprStacks(sProjectExpr);

	return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch project group by expressions                                        */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchGbyAgg(StageDef* pStageDef, OpDef* pOpDef)
{

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;
  s256 szStageNm;

  i8 i_Op = pOpDef->i_Op();

  // get the grouby aggregate expr from OpDef
  Stz* sGbyAggExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the columns required
  ColMap* pColMap = pOpDef->m_pColMap_gbyAgg;

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_GBYAGG]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sGbyAggExpr, m_eHandlerKind, SK_GBYAGG, m_ePreviousStencil, SR_NONE, II_PL);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // set the labels in the opSketch
  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  // set the indexDef
  IndexDef *pIndexDef = pOpDef->m_pIndexDef_gbyAgg;
  pOpSketch->vIndexDef(pIndexDef);

  // set the payLoad bytes
  i8 nPayloadBytes = (pStreamDefOut->nColumns() - pIndexDef->nColumns()) * 8;
  pOpSketch->vPayloadBytes(nPayloadBytes);

  // set the colsMap (payload information)
  pOpSketch->vCopyColMap(pColMap);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sGbyAggExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch sort                                                                */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchSort(StageDef* pStageDef, OpDef* pOpDef)
{

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get sort expr from OpDef
  Stz* sSortExpr = pOpDef->pArgDef_expr()->szArgVal();

  // get the columns required
  ColMap* pColMap = pOpDef->m_pColMap_sort;

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_SORT]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sSortExpr, m_eHandlerKind, SK_SORT, m_ePreviousStencil, SR_NONE,  II_PL);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // set the labels in the opSketch
  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);
  pOpSketch->vSetLabels(sLabel, ""_Stz, m_sLabelLoop);

  // set the indexDef
  IndexDef *pIndexDef = _pIndexDef(pOpDef->m_pIndexDef_sort);
  pOpSketch->vIndexDef(pIndexDef);

  // set the payLoad bytes
  i8 nPayloadBytes = (pStreamDefOut->nColumns() - pIndexDef->nColumns()) * 8;
  pOpSketch->vPayloadBytes(nPayloadBytes);

  // set the colsMap (payload information)
  pOpSketch->vCopyColMap(pColMap);

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sSortExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch streamDef                                                           */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchStreamDef(OpSketch* pLastOp) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  // get the streamDefOut
  StreamDef *pStreamDefOut = pLastOp->m_pStreamDefOut;
  RASSERT(pStreamDefOut);

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_STREAMDEF]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  i8 i_Op = pLastOp->m_iOperatorNo + 1;

  // create a new opSketch
  OpSketch* pOpSketch = new OpSketch(nullptr, ""_Stz, m_eHandlerKind, SK_STREAMDEF, SR_NONE,  SR_NONE, II_NONE);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefOut, nullptr, pStreamDefOut);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch top                                                                 */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchTop(StageDef* pStageDef, OpDef* pOpDef)
{

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;

  i8 i_Op = pOpDef->i_Op();

  // get top expr from OpDef
  Stz* sTopExpr = pOpDef->pArgDef_expr()->szArgVal();

  Stz* szTopCount = pOpDef->pArgDef_count()->szArgVal();

  // get the streamDefs
  StreamDef *pStreamDefLft = pOpDef->m_pStreamDef_arriving;
  StreamDef *pStreamDefOut = pOpDef->m_pStreamDef_emitted;

  // get the columns required
  ColMap* pColsMap = pOpDef->m_pColMap_top;

  // get the sketchCount of same Op
  i8 iOpSketchCount = m_iOpSketchCount[SK_TOP]++;
  RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

  // create a new opSketch for this OP
  OpSketch *pOpSketch = new OpSketch(pStageDef, sTopExpr, m_eHandlerKind, SK_TOP, m_ePreviousStencil, SR_NONE,  II_PL);
  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefLft, nullptr, pStreamDefOut);

  // set the labels in the opSketch
  sLabel.vSprint("L_%s_%d"_Stz, pOpDef->szOpNm(), i_Op);
  vGetNextLabel(sLabelNext, pStageDef, i_Op, "L_AddRowToTubPot"_Stz);
  pOpSketch->vSetLabels(sLabel, ""_Stz, m_sLabelLoop);

  // get the IndexDef from the TopOp
  IndexDef* pIndexDef = _pIndexDef(pOpDef->m_pIndexDef_top);
  pOpSketch->vIndexDef(pIndexDef);

  // set the payLoad bytes
  i8 nPayloadBytes = (pStreamDefOut->nColumns() - pIndexDef->nColumns()) * 8;
  pOpSketch->vPayloadBytes(nPayloadBytes);

  // set the colsMap (payload information)
  pOpSketch->vCopyColMap(pColsMap);

  // set the top count
  pOpSketch->vLimitExpr(szTopCount);

  // set the top column
  for (i8 iCol = 0; iCol < pColsMap->m_nCols; iCol++) {

    if ( ! pColsMap->m_axCol[iCol].m_bPayload ) {
      pOpSketch->vTopColumn(pColsMap->m_axCol[iCol].m_i_EmittedCol);
    }

  }

  // generate the expression stacks
  pOpSketch->vGenerateExprStacks(sTopExpr);

  return pOpSketch;
}

/*----------------------------------------------------------------------------*/
/* sketch tub                                                                 */
/*----------------------------------------------------------------------------*/
OpSketch* Stencil::pSketchPotTub(OpSketch* pLastOp, bool bGeneratePot, OpDef* pHashOpDef, Stz* sLimitExpr) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_STENCIL, _FOOTER_);

  s4K sLabel;
  s4K sLabelNext;
  OpSketch* pOpSketch;

  // get the streamDefOut
  StreamDef *pStreamDefOut = pLastOp->m_pStreamDefOut;
  RASSERT(pStreamDefOut);

  i8 iOpSketchCount;
  i8 i_Op = pLastOp->m_iOperatorNo + 1;

  // create a new opSketch
  if (bGeneratePot) {

    // get the sketchCount of same Op
    iOpSketchCount = m_iOpSketchCount[SK_POT]++;
    RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

    pOpSketch = new OpSketch(nullptr, ""_Stz, m_eHandlerKind, SK_POT, m_ePreviousStencil, SR_PO,  II_PL);
    pOpSketch->vLimitExpr(sLimitExpr);
  }
  else {

    // get the sketchCount of same Op
    iOpSketchCount = m_iOpSketchCount[SK_TUB]++;
    RASSERT(iOpSketchCount < C_MAX_DUP_OPS);

    pOpSketch = new OpSketch(nullptr, ""_Stz, m_eHandlerKind, SK_TUB, m_ePreviousStencil, SR_TO,  II_PL);
    pOpSketch->vLimitExpr(sLimitExpr);
  }

  pOpSketch->vSetOpNos(i_Op, iOpSketchCount, m_iPrevOpNo, m_iPrevDupOpNo);

  // set the streamDef's
  pOpSketch->vStreamDefs(pStreamDefOut, nullptr, pStreamDefOut);

  if (bGeneratePot) {
    // generate the expression stack
    //pOpSketch->vGenerateExprStacks("type INTEGER $2"_Stz);

		// copy the colHsh
		RASSERT(pHashOpDef);
		pOpSketch->vCopyColHsh(pHashOpDef->m_pColHsh);
  }

  if (pLastOp->eSketchKind() == SK_GBYAGG ||
      pLastOp->eSketchKind() == SK_TOP    ||
      pLastOp->eSketchKind() == SK_SORT) {

    // set the indexDef
    pOpSketch->vIndexDef(pLastOp->m_pIndexDef);

    // copy the colMap
    pOpSketch->vCopyColMap(pLastOp->m_pColMap);
  }

	if (pLastOp->eSketchKind() == SK_ORDAGG) {

		// copy the constraint expression stack
		if (pLastOp->m_pConstraintStack->nValues())
		pOpSketch->vCopyConstraintStack(pLastOp->m_pConstraintStack);
	}

  // set the labels in the opSketch
  sLabel = "L_AddRowToTubPot"_Stz;
  sLabelNext = ""_Stz;
  pOpSketch->vSetLabels(sLabel, sLabelNext, m_sLabelLoop);

  if (pLastOp->m_pInitStack)
    pOpSketch->vCopyInitStack(pLastOp->m_pInitStack);

  return pOpSketch;
}

//*============================================================================*/
/* end                                                                         */
//*============================================================================*/
