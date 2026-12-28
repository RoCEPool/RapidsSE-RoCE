/*============================================================================*/
/* StatementCache.hpp -- results of the SQL compiler and of the run-time      */
/* optimiser kept for a statement that comes again (Steps_SqlCompiler.cpp,    */
/* Steps_Optimiser.cpp)                                                       */
/*============================================================================*/
#pragma once
#include <string>
#include <vector>

namespace STORE
{
  // what the optimiser hands to the job: the optimised statement and the C
  // code, block by block; valid while the data and catalogue count is iEpoch
  struct OptCacheItem
  {
    std::vector<std::string> vsStmt;
    std::vector<std::string> vsCode;
    bool bHasCode = false;
    i8 iEpoch = 0;
  };

  i8   iColCacheDataEpoch(void);

  // Join filters (Bloom filters) of the statement a job runs (IndexTree.cpp,
  // Stencil::vBloomPlans). A join of a table T with a filter on T's own
  // columns, after a join that read the joined column from another table L:
  // the keys of the rows of T that pass the filter go into a Bloom filter in
  // stages in front of the query (Steps_Optimiser.cpp), and the join of L
  // drops the rows whose key is not in it.
  struct BloomPlan
  {
    std::string sTable;          // T
    std::string sKeyCol;         // the column of T joined on
    std::string sFilter;         // the filter on T, columns as $<position in T>
    // or the filter is on R, joined by its index sIndexR to T's column sFkCol:
    // columns as $<2 + position in R> (empty: no R)
    std::string sFkCol, sTableR, sIndexR;
    i8 nStages(void) const { return sTableR.empty() ? 5 : 6; }   // that fill it (sBloomStagesOf)
    i8 nRows = 0;                // rows of T (planned)
    i8 nBits = 0;                // bits of the filter
    i8 iCode = 0;                // what the generated code passes (IndexTree.cpp pBloomOf)
  };
  std::vector<BloomPlan>* pBloomPlans(bool bMake);
  // The best N groups before the wide columns (Stencil::vTopLatePlan): stages,
  // as a pipeline statement whose first stage only gives the types, that go
  // in front of the stage sBefore of the optimised statement.
  struct TopLatePlan
  {
    std::string sStmt;           // empty: none
    std::string sBefore;         // "S04"
    i8 nStages = 0;              // in sStmt, without its first and its output stage
  };
  TopLatePlan& rTopLatePlan(void);   // of the statement that this thread optimises
  void vBloomFreeJob(i8 iJob);
  bool& rbPreStagesNested(void);  // the stages in front of the query are optimised: as written
  // the stored rows of the redistributed joins of a job (IndexTree.cpp)
  void vRedistFreeJob(i8 iJob);
  // A redistributed join of the statement the job optimises: what the
  // optimiser knows (Card_Deck.cpp), what the generated code of the join reads
  // (CombinedSrc::vRedistInflate) and the constraint it leaves to the stages
  // that redistribute (CombinedSrc::vRedistConstraint). Steps_Optimiser.cpp
  // writes those stages from it.
  struct RedistPlan
  {
    std::string sTable, sIndex, sKeyCol, sTblSyn;
    std::vector<i8> viCols;      // columns of the table the join reads, by number
    bool bCols = false;
    std::string sFilter;         // expression of the constraint tested before the rows are sent
  };
  std::vector<RedistPlan>* pRedistPlans(bool bMake);
  bool& rbRedistNested(void);    // the optimiser runs for the stages that redistribute: as written
  bool bOptCacheGet(const std::string& rsKey, i8 iEpoch, OptCacheItem& rxItem);
  void vOptCachePut(const std::string& rsKey, const OptCacheItem& rxItem);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
