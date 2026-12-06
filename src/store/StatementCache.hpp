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
