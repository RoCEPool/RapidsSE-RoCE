/*============================================================================*/
/* Steps_Optimiser.cpp -- Optimiser step group                                */
/*============================================================================*/

#include <time.h>
#include "BASE.h"
#include "Step.hpp"
#include "EnterExit.h"
#include "StepAccum.hpp"
#include "Steps.hpp"

#include "Op.hpp"
#include "StatementCache.hpp"
#include "Card_Table.hpp"
#include "Table.hpp"
#include "StreamDef.hpp"
#include "Column.hpp"
#include "eCT.h"
#include "MY.hpp"
#include "AM.hpp"
#include "Dynamo.hpp"
#include "Job.hpp"
#include "CardIter.hpp"
#include "Grid.hpp"
#include "Node.hpp"

#include "LogicUnit.hpp"
#include "Error.hpp"
#include "Card.hpp"
#include "ExtendedText.hpp"
#include <mutex>
#include <unordered_map>

// Optimiser cache (see the statement cache in Steps_SqlCompiler.cpp): the
// optimiser turns the text of a pipeline statement into the text of the
// optimised statement and of its C code, reading the job tags, the catalogue
// and the statistics. The same text with the same tags, while no data or
// catalogue object has changed, gets the same two texts back: dissect notes
// the hit, transform does nothing, weave hands the texts to the job. Not
// used with the join order tags (they return rows), on a grid of more than
// one node, or with the job tag /optimiser_off_sql_cache.
namespace {
  struct OptPending { std::string sKey; i8 iEpoch = 0; bool bHit = false; STORE::OptCacheItem xItem; };
  std::mutex g_oOptPendingLock;
  std::unordered_map<void*, OptPending> g_oOptPending;     // by Optimiser

  void vTextBlocks(ExtendedText* pText, std::vector<std::string>& rvs)
  {
    for (i8 i = 0; i < pText->nTextBlocks(); i++)
      rvs.push_back(std::string((const char*) pText->szTextBlock(i)->azChar()));
  }

  ExtendedText* pTextOfBlocks(const std::vector<std::string>& rvs)
  {
    ExtendedText* pText = new ExtendedText();
    for (const std::string& s : rvs)
      pText->vConcat((Stz*) s.c_str());
    return pText;
  }

  // the note of dissect for this optimiser, taken out
  bool bTakePending(void* pOptimiser, OptPending& rxPending)
  {
    std::lock_guard<std::mutex> oGuard(g_oOptPendingLock);
    auto it = g_oOptPending.find(pOptimiser);
    if (it == g_oOptPending.end())
      return false;
    rxPending = it->second;
    g_oOptPending.erase(it);
    return true;
  }

  bool bPendingHit(void* pOptimiser)
  {
    std::lock_guard<std::mutex> oGuard(g_oOptPendingLock);
    auto it = g_oOptPending.find(pOptimiser);
    return it != g_oOptPending.end() && it->second.bHit;
  }
}

// The join filters of the statement (Stencil::vBloomPlans): for each, stages
// in front of the first stage of the optimised statement that fill it
// (sBloomStagesOf). They are written as a pipeline statement and go through
// the optimiser as written (as with /optimise_passthru); their stages and
// code are put into the texts of the statement, and the first scan of the
// statement waits for them (OP_scan.sen "after the rows of").
namespace {
  std::vector<std::string> vsChunks(const std::string& rsAll)
  {
    std::vector<std::string> vs;
    size_t a = 0;
    while (a < rsAll.size()) {
      size_t b = a + 900 < rsAll.size() ? rsAll.rfind('\n', a + 900) : rsAll.size() - 1;
      if (b == std::string::npos || b < a)
        b = a + 899;
      vs.push_back(rsAll.substr(a, b - a + 1));
      a = b + 1;
    }
    return vs;
  }

  // the stages of one join filter (STORE::BloomPlan): the rows of T that pass
  // the filter send their key to every partition, which puts it into the filter
  // of its node (bloomAdd, a filter that keeps no row); then one row each to the
  // origin, and one row from there that starts the next stage
  std::string sBloomStagesOf(i8 iNo, const STORE::BloomPlan& rPlan)
  {
    std::string sL(1, (char) ('A' + iNo));
    std::string sCode = std::to_string((long long) rPlan.iCode);
    std::string s;
    s += "  stage RA" + sL + " on all partitions :\n      scan " + rPlan.sTable + "\n";
    if (! rPlan.sTableR.empty()) {
      // the filter is on R: the key of T and its column that R is joined to,
      // then the join of R, which every partition has all rows of
      s += "    | project \"type INTEGER ( 19 ) as BL_KEY_" + sL + " " + rPlan.sKeyCol +
           " , type INTEGER ( 19 ) as BL_FK_" + sL + " " + rPlan.sFkCol + "\"\n";
      s += "    | combined 0\n    | next\n\n";
      s += "  stage RJ" + sL + " on all partitions :\n      indexJoin " + rPlan.sTableR + " " + rPlan.sIndexR +
           " \" BOUND $I1 $2 == \"\n";
    }
    s += "    | filter \"" + rPlan.sFilter + "\"\n";
    s += "    | project \"type INTEGER ( 19 ) as BL_KEY_" + sL + " " + (rPlan.sTableR.empty() ? rPlan.sKeyCol : "$1") + "\"\n";
    s += "    | combined 0\n    | next broadcast\n\n";
    s += "  stage RS" + sL + " on all partitions :\n      filter \" type BOOLEAN $1 " + sCode + " bloomAdd \"\n";
    s += "    | combined 0\n    | next\n\n";
    s += "  stage RB" + sL + " on all partitions :\n      aggreg \" type INTEGER ( 19 ) )  $1 count  \"\n    | combined 0\n    | next\n\n";
    s += "  stage RC" + sL + " on all nodes :\n      aggreg \" type INTEGER ( 19 ) )  $1 sum  \"\n    | combined 0\n    | next\n\n";
    s += "  stage RD" + sL + " on origin :\n      aggreg \" type INTEGER ( 19 ) )  $1 sum  \"\n    | combined 0\n    | next broadcast\n\n";
    return s;
  }

  // a pipeline statement through the optimiser as written: its text and its code
  template <class Fail> void vWeaveNested(const std::string& rsStmt, std::string& rsText, std::string& rsCode, Fail vFail)
  {
    if (AM::JOB::bHasTag(C_OPTIMISER_TRACE))
      for (const std::string& x : vsChunks("Stages put into the statement:\n" + rsStmt))
        vTrace("%s"_Stz, (Stz*) x.c_str());
    TagSet* pJobTags = MY::pJob()->pJobTags();
    std::vector<std::string> vsText, vsCode;
    struct Nested { Nested() { STORE::rbPreStagesNested() = true; } ~Nested() { STORE::rbPreStagesNested() = false; } } oNested;
    VertexSpec* pSpec = Dynamo::pToVertexSpec((Stz*) rsStmt.c_str(), pJobTags);
    if (! pSpec)
      vFail("not a pipeline");
    Optimiser* pNested = new Optimiser(pJobTags);
    pNested->vDissect(pSpec);
    Error xError;
    if (! pNested->bTransform(xError, nullptr)) {
      delete pNested;
      vFail((const char*) xError.aErrorMsg()->azChar());
    }
    pNested->szWeave();
    vTextBlocks(pNested->pOptStmt(), vsText);
    if (pNested->pCodeBlock())
      vTextBlocks(pNested->pCodeBlock(), vsCode);
    delete pNested;
    for (const std::string& x : vsText) rsText += x;
    for (const std::string& x : vsCode) rsCode += x;
  }

  // stages S01, S02 ... become R01, R02 ... (cName), in the text and in the
  // names of their code
  void vStagesNamed(char cName, std::string& rsStages, std::string& rsCode)
  {
    for (size_t p = rsStages.find("  stage S"); p != std::string::npos; p = rsStages.find("  stage S", p + 1))
      rsStages[p + 8] = cName;
    for (size_t p = rsCode.find("_S"); p != std::string::npos; p = rsCode.find("_S", p + 1))
      if (p + 4 < rsCode.size() && isdigit((unsigned char) rsCode[p + 2]) && isdigit((unsigned char) rsCode[p + 3]) &&
          (rsCode[p + 4] == '(' || rsCode[p + 4] == '_' ||
           // (a function that is named, not called: the code of CombinedSrc::bStageHelp)
           (p >= 9 && (rsCode.compare(p - 9, 9, "vGbyMerge") == 0 || rsCode.compare(p - 8, 8, "vSumRest") == 0 ||
                       rsCode.compare(p - 7, 7, "Handler") == 0))))
        rsCode[p + 1] = cName;
  }

  // new texts of the statement and of its code
  void vPutTexts(Optimiser* pOptimiser, const std::string& rsMain, const std::string& rsCodeMore)
  {
    std::vector<std::string> vsMainCode;
    vTextBlocks(pOptimiser->pCodeBlock(), vsMainCode);
    std::string sMainCode;
    for (const std::string& x : vsMainCode) sMainCode += x;
    sMainCode += "\n" + rsCodeMore;
    ExtendedText* pOld = pOptimiser->pOptStmt();
    pOptimiser->vOptStmt(pTextOfBlocks(vsChunks(rsMain)));
    delete pOld;
    pOld = pOptimiser->pCodeBlock();
    pOptimiser->vCodeBlock(pTextOfBlocks(vsChunks(sMainCode)));
    delete pOld;
  }

  // the stages of the best N groups (Stencil::vTopLatePlan)
  void vTopLateStages(Optimiser* pOptimiser)
  {
    STORE::TopLatePlan xPlan;
    std::swap(xPlan, STORE::rTopLatePlan());
    if (xPlan.sStmt.empty() || ! pOptimiser->pOptStmt())
      return;
    auto vFail = [](const char* szWhy) {
      vTrace("the stages of the best N groups: %s\n"_Stz, (Stz*) szWhy);
      RASSERT(! "the stages of the best N groups");
    };
    std::string sText, sCode;
    vWeaveNested(xPlan.sStmt, sText, sCode, vFail);
    s256 sLastStage;
    sLastStage.vSprint("  stage S%02lld"_Stz, (long long) xPlan.nStages + 2);
    static const std::string sHeader = "vFLAT_Header.h\"\n";
    size_t a = sText.find("  stage S02");
    size_t b = sText.find((const char*) sLastStage.azChar());
    size_t c = sCode.find(sHeader);
    if (a == std::string::npos || b == std::string::npos || b < a || c == std::string::npos)
      vFail("their statement was not woven");
    std::string sStages = sText.substr(a, b - a);
    sCode = sCode.substr(c + sHeader.size());
    vStagesNamed('T', sStages, sCode);
    std::vector<std::string> vsMain;
    vTextBlocks(pOptimiser->pOptStmt(), vsMain);
    std::string sMain;
    for (const std::string& x : vsMain) sMain += x;
    size_t h = sMain.find("  stage " + xPlan.sBefore);
    if (h == std::string::npos || ! pOptimiser->pCodeBlock())
      vFail("their place is missing");
    sMain.insert(h, sStages);
    vPutTexts(pOptimiser, sMain, sCode);
  }

  void vBloomStages(Optimiser* pOptimiser)
  {
    std::vector<STORE::BloomPlan>* pvPlan = STORE::pBloomPlans(false);
    if (! pvPlan || pvPlan->empty() || ! pOptimiser->pOptStmt())
      return;
    // (this step has no error to hand back: the job fails as on any internal error)
    auto vFail = [](const char* szWhy) {
      vTrace("the stages that fill the join filters: %s\n"_Stz, (Stz*) szWhy);
      RASSERT(! "the stages that fill the join filters");
    };
    std::string sStmt = "pipeline joinfilters\nbegin\n\n  stage S00 on origin :\n      start\n    | pulse     once\n    | next\n\n";
    for (size_t i = 0; i < pvPlan->size(); i++)
      sStmt += sBloomStagesOf((i8) i, (*pvPlan)[i]);
    sStmt += "  stage S99 on origin :\n      output\n    | sink\n    | first\n\nend ;\n";

    std::string sText, sCode;
    vWeaveNested(sStmt, sText, sCode, vFail);
    // (the weave numbers the stages: S01 to the one before the output stage.
    // Here they become R01 and so on, in the text and in the names of their code.)
    i8 nFillStages = 0;
    for (const STORE::BloomPlan& x : *pvPlan)
      nFillStages += x.nStages();
    s256 sLastStage;
    sLastStage.vSprint("  stage S%02lld"_Stz, (long long) nFillStages + 1);
    size_t a = sText.find("  stage S01");
    size_t b = sText.find((const char*) sLastStage.azChar());
    static const std::string sHeader = "vFLAT_Header.h\"\n";
    size_t c = sCode.find(sHeader);
    if (a == std::string::npos || b == std::string::npos || b < a || c == std::string::npos)
      vFail("their statement was not woven");
    std::string sStages = sText.substr(a, b - a);
    sCode = sCode.substr(c + sHeader.size());
    vStagesNamed('R', sStages, sCode);

    std::vector<std::string> vsMain;
    vTextBlocks(pOptimiser->pOptStmt(), vsMain);
    std::string sMain;
    for (const std::string& x : vsMain) sMain += x;
    size_t h = sMain.find("  stage S01");
    if (h == std::string::npos || ! pOptimiser->pCodeBlock())
      vFail("no first stage");
    // A scan starts with the pulse of the pipeline, whatever stands in front
    // of it. The scans behind these stages must wait for the row that says
    // every partition has put its keys in: "after the rows of" (OP_scan.sen).
    auto vScanAfter = [&vFail](std::string& rsText, size_t pStage, i8 iStageBefore) {
      size_t a = rsText.find('\n', pStage);
      size_t b = a == std::string::npos ? a : rsText.find('\n', a + 1);
      if (b == std::string::npos)
        vFail("a stage without operators");
      size_t f = rsText.find_first_not_of(" \t", a + 1);
      if (f == std::string::npos || f + 5 > b || strncasecmp(rsText.c_str() + f, "scan ", 5) != 0)
        vFail("the stage behind them does not start with a scan");
      size_t e = rsText.find_last_not_of(" \t", b - 1);
      s256 sAfter;
      sAfter.vSprint(" after the rows of R%02lld"_Stz, (long long) iStageBefore);
      rsText.insert(e + 1, (const char*) sAfter.azChar());
    };
    vScanAfter(sMain, h, nFillStages);
    for (size_t i = pvPlan->size(); i-- > 1; ) {
      i8 nBefore = 0;
      for (size_t j = 0; j < i; j++)
        nBefore += (*pvPlan)[j].nStages();
      s256 sStage;
      sStage.vSprint("  stage R%02lld"_Stz, (long long) nBefore + 1);
      size_t pStage = sStages.find((const char*) sStage.azChar());
      if (pStage == std::string::npos)
        vFail("a stage is missing");
      vScanAfter(sStages, pStage, nBefore);
    }
    sMain.insert(h, sStages);
    if (AM::JOB::bHasTag(C_OPTIMISER_TRACE))
      for (const std::string& x : vsChunks(sMain))
        vTrace("%s"_Stz, (Stz*) x.c_str());
    vPutTexts(pOptimiser, sMain, sCode);
    pvPlan->clear();
  }

  // The joins of the statement that read redistributed rows (Card_Deck.cpp,
  // STORE::RedistPlan): for each, stages in front of the first stage of the
  // optimised statement. They scan the inner table, test the constraint the
  // join left to them, send the columns the join reads and the join key by the
  // hash of the key (a column named RD_KEY_<letter>), and store the rows where
  // they arrive (CombinedSrc::iRedistStore); three more stages bring one row to the origin when every
  // partition has stored its rows, and that row starts the next stage. They
  // are written as a pipeline statement and go through the optimiser as
  // written (as with /optimise_passthru); their stages and code are put into
  // the texts of the statement.
  std::string sRedistType(Column* pColumn)
  {
    switch (pColumn->eColumnType()) {
      case CT_INTEGER: return "INTEGER ( 19 )";
      case CT_CHAR:
      case CT_VARCHAR: return "VARCHAR ( " + std::to_string((long long) pColumn->iColumnLength()) + " )";
      case CT_DECIMAL: return "DECIMAL ( " + std::to_string((long long) pColumn->iColumnLength()) + " " +
                              std::to_string((long long) pColumn->iColumnScale()) + " )";
      default:         return std::string((const char*) aCT[pColumn->eColumnType()]->azChar());
    }
  }

  // the stages of one join; empty: its table or a column was not found
  std::string sRedistStagesOf(i8 iNo, const STORE::RedistPlan& rPlan)
  {
    Table* pTable = Card_Table::pAccess_Table((Stz*) rPlan.sTable.c_str());
    if (! pTable || ! pTable->pStreamDef())
      return "";
    StreamDef* pDef = pTable->pStreamDef();
    Column* pKey = pDef->pFindColumn((Stz*) rPlan.sKeyCol.c_str());
    if (! pKey)
      return "";
    std::string sL(1, (char) ('A' + iNo));
    std::string sProject;
    for (i8 iCol : rPlan.viCols) {
      if (iCol < 0 || iCol >= pDef->nColumns())
        return "";
      Column* pColumn = pDef->pGetColumn(iCol);
      std::string sNm((const char*) pColumn->szColNm()->azChar());
      sProject += "type " + sRedistType(pColumn) + " as " + sNm + " " + sNm + " , ";
    }
    sProject += "type INTEGER ( 19 ) as RD_KEY_" + sL + " " + rPlan.sKeyCol;
    std::string sKeyPos = "$" + std::to_string((long long) rPlan.viCols.size() + 1);
    // the constraint: its columns by position in the table
    std::string sFilter;
    if (! rPlan.sFilter.empty()) {
      std::string sTkn;
      bool bQuote = false;
      auto vFlush = [&]() {
        if (sTkn.empty())
          return;
        std::string sNm = sTkn;
        if (sNm.size() > 2 && (sNm[0] == 'C' || sNm[0] == 'c')) {
          size_t u = 1;
          while (u < sNm.size() && isdigit((unsigned char) sNm[u]))
            u++;
          if (u > 1 && u < sNm.size() && sNm[u] == '_')
            sNm = sNm.substr(u + 1);
        }
        Column* pColumn = (isalpha((unsigned char) sNm[0]) || sNm[0] == '_') ? pDef->pFindColumn((Stz*) sNm.c_str()) : nullptr;
        sFilter += pColumn ? "$" + std::to_string((long long) pColumn->iColumnNo() + 1) : sTkn;
        sTkn.clear();
      };
      for (char c : rPlan.sFilter) {
        if (c == '\'')
          bQuote = ! bQuote;
        if (! bQuote && isspace((unsigned char) c)) {
          vFlush();
          sFilter += c;
        }
        else if (bQuote || c == '\'') {
          vFlush();
          sFilter += c;
        }
        else
          sTkn += c;
      }
      vFlush();
    }
    std::string s;
    s += "  stage DA" + sL + " on all partitions :\n      scan " + rPlan.sTable + "\n";
    if (! sFilter.empty())
      s += "    | filter \"" + sFilter + "\"\n";
    s += "    | project \"" + sProject + "\"\n";
    s += "    | hash \"type INTEGER ( 19 ) " + sKeyPos + "\"\n    | combined 0\n    | next hashcast\n\n";
    s += "  stage DS" + sL + " on all partitions :\n      indexJoin " + rPlan.sTable + " " + rPlan.sIndex +
         " \" BOUND $I1 " + sKeyPos + " == \"\n    | combined 0\n    | next\n\n";
    s += "  stage DB" + sL + " on all partitions :\n      aggreg \" type INTEGER ( 19 ) )  " + sKeyPos +
         " count  \"\n    | combined 0\n    | next\n\n";
    s += "  stage DC" + sL + " on all nodes :\n      aggreg \" type INTEGER ( 19 ) )  $1 sum  \"\n    | combined 0\n    | next\n\n";
    s += "  stage DD" + sL + " on origin :\n      aggreg \" type INTEGER ( 19 ) )  $1 sum  \"\n    | combined 0\n    | next broadcast\n\n";
    return s;
  }

  // the stages that redistribute, in front of every other stage (also of those
  // that fill join filters); they are named D01 and so on
  void vRedistStages(Optimiser* pOptimiser)
  {
    std::vector<STORE::RedistPlan>* pvPlan = STORE::pRedistPlans(false);
    if (! pvPlan || pvPlan->empty() || ! pOptimiser->pOptStmt())
      return;
    auto vFail = [](const char* szWhy) {
      vTrace("the stages that redistribute the inner table of a join: %s\n"_Stz, (Stz*) szWhy);
      RASSERT(! "the stages that redistribute the inner table of a join");
    };
    std::string sStmt = "pipeline redist\nbegin\n\n  stage S00 on origin :\n      start\n    | pulse     once\n    | next\n\n";
    bool bAny = false;
    for (size_t i = 0; i < pvPlan->size(); i++)
      bAny = bAny || ! (*pvPlan)[i].sTable.empty();
    if (! bAny) {                    // (a pipeline written by hand has its own stages)
      pvPlan->clear();
      return;
    }
    for (size_t i = 0; i < pvPlan->size(); i++) {
      if (! (*pvPlan)[i].bCols)
        vFail("the join has no code");
      std::string sStages = sRedistStagesOf((i8) i, (*pvPlan)[i]);
      if (sStages.empty())
        vFail("table or column not found");
      sStmt += sStages;
    }
    sStmt += "  stage S99 on origin :\n      output\n    | sink\n    | first\n\nend ;\n";

    std::string sText, sCode;
    {
      struct Nested { Nested() { STORE::rbRedistNested() = true; } ~Nested() { STORE::rbRedistNested() = false; } } oNested;
      vWeaveNested(sStmt, sText, sCode, vFail);
    }
    const i8 nPer = 5;               // stages of a join (sRedistStagesOf)
    s256 sLastStage;
    sLastStage.vSprint("  stage S%02lld"_Stz, (long long) (nPer * (i8) pvPlan->size() + 1));
    size_t a = sText.find("  stage S01");
    size_t b = sText.find((const char*) sLastStage.azChar());
    static const std::string sHeader = "vFLAT_Header.h\"\n";
    size_t c = sCode.find(sHeader);
    if (a == std::string::npos || b == std::string::npos || b < a || c == std::string::npos)
      vFail("their statement was not woven");
    std::string sStages = sText.substr(a, b - a);
    sCode = sCode.substr(c + sHeader.size());
    vStagesNamed('D', sStages, sCode);

    std::vector<std::string> vsMain;
    vTextBlocks(pOptimiser->pOptStmt(), vsMain);
    std::string sMain;
    for (const std::string& x : vsMain) sMain += x;
    // (the first stage: of the join filters, when there are any)
    size_t h = sMain.find("  stage R01");
    if (h == std::string::npos)
      h = sMain.find("  stage S01");
    if (h == std::string::npos || ! pOptimiser->pCodeBlock())
      vFail("no first stage");
    // (a scan waits for one stage only: the first stage for the last of these,
    // and each of these for the one before, as the join filters do)
    auto vScanAfter = [&vFail](std::string& rsText, size_t pStage, i8 iStageBefore) {
      size_t a = rsText.find('\n', pStage);
      size_t b = a == std::string::npos ? a : rsText.find('\n', a + 1);
      if (b == std::string::npos)
        vFail("a stage without operators");
      size_t f = rsText.find_first_not_of(" \t", a + 1);
      if (f == std::string::npos || f + 5 > b || strncasecmp(rsText.c_str() + f, "scan ", 5) != 0)
        vFail("the stage behind them does not start with a scan");
      size_t e = rsText.find_last_not_of(" \t", b - 1);
      s256 sAfter;
      sAfter.vSprint(" after the rows of D%02lld"_Stz, (long long) iStageBefore);
      rsText.insert(e + 1, (const char*) sAfter.azChar());
    };
    vScanAfter(sMain, h, nPer * (i8) pvPlan->size());
    for (size_t i = pvPlan->size(); i-- > 1; ) {
      s256 sStage;
      sStage.vSprint("  stage D%02lld"_Stz, (long long) (nPer * (i8) i + 1));
      size_t pStage = sStages.find((const char*) sStage.azChar());
      if (pStage == std::string::npos)
        vFail("a stage is missing");
      vScanAfter(sStages, pStage, nPer * (i8) i);
    }
    sMain.insert(h, sStages);
    if (AM::JOB::bHasTag(C_OPTIMISER_TRACE))
      for (const std::string& x : vsChunks(sMain))
        vTrace("%s"_Stz, (Stz*) x.c_str());
    vPutTexts(pOptimiser, sMain, sCode);
    pvPlan->clear();
  }
}

/*----------------------------------------------------------------------------*/
/* add primitives                                                             */
/*----------------------------------------------------------------------------*/
void Step::vAddSteps_Optimiser(void)
{
  vAddStep("Optimiser[]"_Stz,              &Step::vOptimiserGet);
  vAddStep("Optimiser[].delete"_Stz ,      &Step::vOptimiserDelete);
  vAddStep("Optimiser[].dissect"_Stz,      &Step::vOptimiserDissect);
  vAddStep("Optimiser[].get"_Stz,          &Step::vOptimiserGet);
  vAddStep("Optimiser[].new"_Stz,          &Step::vOptimiserNew);
  vAddStep("Optimiser[].transform"_Stz,    &Step::vOptimiserTransform);
  vAddStep("Optimiser[].weave"_Stz,        &Step::vOptimiserWeave);
}


/*----------------------------------------------------------------------------*/
/* Optimiser[].delete -- delete optimiser                                     */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserDelete(void)
{
  ENTRY();
    
  m_pLogicUnit->m_xpOptimiser.vDeleteComponent();

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Optimiser[].dissect -- dissed unoptimised pipeline spec                    */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserDissect(void)
{
  ENTRY();
    
  VertexSpec* pUnOptPlineSpec =
  _pVertexSpec(m_oDataStack.pPopPtr(__func__));

  // optimiser cache: the key is the statement of the job and its tags
  {
    Job* pJob = MY::pJob();
    TagSet* pJobTags = pJob ? pJob->pJobTags() : nullptr;
    ExtendedText* pCmdText = m_pJob.bIsNotNull() ? m_pJob->pCmdText() : nullptr;
    if (pJobTags && pCmdText &&
        ! pJobTags->bHasName("<optimiser_off_sql_cache>"_Stz) &&
        ! pJobTags->bHasName("<joinOrder>"_Stz) && ! pJobTags->bHasName("<joinPermutations>"_Stz) &&
        ! pJobTags->bHasName("<optimiser_trace>"_Stz)) {
      OptPending xPending;
      xPending.iEpoch = STORE::iColCacheDataEpoch();
      pJobTags->vAppendKey(xPending.sKey, "<sqlStatement>"_Stz);
      std::vector<std::string> vsCmd;
      vTextBlocks(pCmdText, vsCmd);
      for (const std::string& sBlock : vsCmd) {
        xPending.sKey += '\n';
        xPending.sKey += sBlock;
      }
      xPending.bHit = STORE::bOptCacheGet(xPending.sKey, xPending.iEpoch, xPending.xItem);
      bool bHit = xPending.bHit;
      {
        std::lock_guard<std::mutex> oGuard(g_oOptPendingLock);
        g_oOptPending[(void*) *m_pLogicUnit->m_xpOptimiser] = xPending;
      }
      if (bHit) {
        EXIT();
        return;
      }
    }
  }

  m_pLogicUnit->m_xpOptimiser->vDissect(pUnOptPlineSpec);

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Optimiser[].get -- get optimiser                                           */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserGet(void)
{
  ENTRY();

  if (m_pLogicUnit->m_xpOptimiser.bIsNotNull())
    m_oDataStack.vPushPtr(* m_pLogicUnit->m_xpOptimiser);
  else
    m_oDataStack.vPushPtr(nullptr);
  
  EXIT();
}

/*----------------------------------------------------------------------------*/
/* phase mark -- with the job tag <phaseTimes>, one trace line per point:      */
/*   [phase] <node> J<origin>.<job> <point> <monotonic ms>                    */
/* tests/tpch_sf1_correctness/scripts/phase_times.py turns these into the time */
/* of each phase of a query (SQL compile, optimise, C compile, execute).      */
/*----------------------------------------------------------------------------*/
void Step::vPhaseMark(const char* szPoint)
{
  Job* pJob = nullptr;
  if (m_pJob.bIsNotNull())
    pJob = *m_pJob;
  else if (m_pOp.bIsNotNull())
    pJob = m_pOp->pOuterJobOfOp();
  if (! pJob || ! pJob->bHasTag("<phaseTimes>"_Stz))
    return;

  struct timespec xNow;
  clock_gettime(CLOCK_MONOTONIC, &xNow);
  double dMs = (double) xNow.tv_sec * 1000.0 + (double) xNow.tv_nsec / 1.0e6;

  // the same moment on the clock of the stage times (/stageTimes), us, so that
  // a stage's first and last call can be placed between "executing" and "executed"
  struct timespec xReal;
  clock_gettime(CLOCK_REALTIME, &xReal);
  i8 iRealUs = (i8) xReal.tv_sec * 1000000 + xReal.tv_nsec / 1000;

  JobId tId = pJob->tJobId();
  // and the scheduler's lock statistics of this node so far (grabs, collisions):
  // the difference between "executing" and "executed" is the query's
  i8 iGrabs = 0, iCollisions = 0;
  AM::pSchedule()->vLockStats(&iGrabs, &iCollisions);
  // and the counts of the task transitions (bide, yield, ...) and of the
  // scripts' yields (waits, operator loop) so far (Schedule.hpp)
  i8* a = ENGINE::Schedule::gaiTrans;
  i8* y = ENGINE::Schedule::gaiYields;
  vTrace("[phase] %s J%04lld.%04lld %s %.3f sched %lld %lld bide %lld yield %lld wait %lld retire %lld"
         " yieldWait %lld yieldOpLoop %lld realtime %lld\n"_Stz,
         AM::pGrid()->pThisNode()->szNodeNm(), tId.uNodeId(), tId.uJobNo(), (Stz*) szPoint, dMs,
         (long long) iGrabs, (long long) iCollisions, (long long) a[TR_BIDE_FOR_OPERAND],
         (long long) a[TR_YIELD_FOR_OTHERS], (long long) a[TR_WAIT_FOR_RESUME], (long long) a[TR_RETIRE_THIS_TASK],
         (long long) y[0], (long long) y[1], (long long) iRealUs);
}

/*----------------------------------------------------------------------------*/
/* Optimiser[].new -- new optimiser                                           */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserNew(void)
{
  ENTRY();
    
  Job* pJob = nullptr;

  if (m_pJob.bIsNotNull()) {
    //RASSERT(! *m_pOp);
    pJob = *m_pJob;
  }
  else
  if (m_pOp.bIsNotNull()) {
    RASSERT(m_pJob.bIsNull());
    pJob = m_pOp->pOuterJobOfOp();
  }
  else {
    NEVER_REACH;
  }

  vPhaseMark("optimise_start");
  m_pLogicUnit->m_xpOptimiser = new Optimiser(pJob->pJobTags());

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Optimiser[].transform -- transform a pipeline                              */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserTransform(void)
{
  ENTRY();

  b8 bResult;
  Pds *pPdsRowBuffer = nullptr;

  Job* pJob = MY::pJob();
  TagSet* pJobTags = pJob->pJobTags();
  bool bJoinOrder = pJobTags->bHasName("<joinOrder>"_Stz);
  bool bJoinPermutations = pJobTags->bHasName("<joinPermutations>"_Stz);

  if (bJoinOrder || bJoinPermutations) {
    // get the PdsRowBuffer for joinOrder
		pPdsRowBuffer = _pPds(*(m_pLogicUnit)->m_xpPds);
  }

  // optimiser cache: the result is known
  if (bPendingHit((void*) *m_pLogicUnit->m_xpOptimiser)) {
    m_oDataStack.vPushBol(true);
    vPhaseMark("optimise_end");
    EXIT();
    return;
  }

  Error xError;
  CardIter::vXformTimesReset();
  bResult = m_pLogicUnit->m_xpOptimiser->bTransform(xError, pPdsRowBuffer);
  if (! bResult) {                        // nothing to keep
    OptPending xDropped;
    bTakePending((void*) *m_pLogicUnit->m_xpOptimiser, xDropped);
  }
  if (pJobTags->bHasName("<phaseTimes>"_Stz)) {
    s256 sJob;
    sJob.vSprint("J%04lld.%04lld"_Stz, pJob->tJobId().uNodeId(), pJob->tJobId().uJobNo());
    CardIter::vXformTimesTrace(sJob.szStz());
  }

  // push error code
  if (! bResult) {
    m_oDataStack.vPushStz(xError.aErrorMsg());
    m_oDataStack.vPushInt((i8) xError.eErrorCode());
  }

  m_oDataStack.vPushBol(bResult);

  vPhaseMark("optimise_end");

  EXIT();
}

/*----------------------------------------------------------------------------*/
/* Optimiser[].weave -- weave optimised pipeline statement                    */
/*----------------------------------------------------------------------------*/
void Step::vOptimiserWeave(void)
{
  ENTRY();
    
  // optimiser cache: hand the kept texts to the job, or keep the new ones
  OptPending xPending;
  bool bPending = bTakePending((void*) *m_pLogicUnit->m_xpOptimiser, xPending);
  if (bPending && xPending.bHit) {
    ExtendedText* pOldCmd = m_pJob->pCmdText();
    m_pJob->vCmdText((ExtendedText*)nullptr);
    delete pOldCmd;
    m_pJob->vCmdText(pTextOfBlocks(xPending.xItem.vsStmt));
    m_pJob->vCodeBlock(xPending.xItem.bHasCode ? pTextOfBlocks(xPending.xItem.vsCode) : (ExtendedText*)nullptr);
    vPhaseMark("weave_end");
    EXIT();
    return;
  }

  Stz* szOptStmt = m_pLogicUnit->m_xpOptimiser->szWeave();
  UNUSED(szOptStmt);

  // With <optimiser_trace>, show the pipeline that the optimiser produced.
  if (szOptStmt && AM::JOB::bHasTag(C_OPTIMISER_TRACE)) {
    const char* azStmt = (const char*) szOptStmt->azChar();
    i8 nLen = (i8) strlen(azStmt);
    vTrace("Optimised pipeline:\n"_Stz);
    for (i8 i_Pos = 0; i_Pos < nLen; i_Pos += 1000) {
      s2K sChunk;
      sChunk.vCopy((Stz*) (azStmt + i_Pos), (nLen - i_Pos < 1000) ? nLen - i_Pos : 1000);
      vTrace("%s"_Stz, sChunk.szStz());
    }
    vTrace("\nEnd of optimised pipeline\n"_Stz);
  }

  //m_pJob->vCmdText(szOptStmt);

  // CAREFUL RAY
  ExtendedText* pCmdText = m_pJob->pCmdText();
  m_pJob->vCmdText((ExtendedText*)nullptr);
  delete pCmdText;

  // the stages of the best N groups, between two stages
  vTopLateStages(*m_pLogicUnit->m_xpOptimiser);
  // the stages that fill the join filters, in front of the first stage
  vBloomStages(*m_pLogicUnit->m_xpOptimiser);
  // the stages that redistribute the inner side of joins, in front of those
  vRedistStages(*m_pLogicUnit->m_xpOptimiser);

  m_pJob->vCmdText(m_pLogicUnit->m_xpOptimiser->pOptStmt());
  m_pLogicUnit->m_xpOptimiser->vOptStmt((ExtendedText*)nullptr);

  ExtendedText* pCodeBlock = m_pLogicUnit->m_xpOptimiser->pCodeBlock();
  if (bPending) {
    xPending.xItem.iEpoch = xPending.iEpoch;
    vTextBlocks(m_pJob->pCmdText(), xPending.xItem.vsStmt);
    xPending.xItem.bHasCode = pCodeBlock != nullptr;
    if (pCodeBlock)
      vTextBlocks(pCodeBlock, xPending.xItem.vsCode);
    STORE::vOptCachePut(xPending.sKey, xPending.xItem);
  }
  if (pCodeBlock) {
    m_pLogicUnit->m_xpOptimiser->vCodeBlock(nullptr);
  }

  m_pJob->vCodeBlock(pCodeBlock);

  vPhaseMark("weave_end");

  EXIT();
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
