/*============================================================================*/
/* Card_StreamPer.hpp -- Stream Permutation Sequence                          */
/*============================================================================*/
#pragma once

#include "Card_symbol.hpp"

#include "PermGen.hpp"

namespace STORE
{
   class Card_StreamPer : public Card_symbol<Card_StreamPer>
  {
  public:
    void* operator new(size_t);
    void  operator delete(void*);
  
    Card_StreamPer(void);
   ~Card_StreamPer(void) noexcept(false);

     void vEstStreamCost(CardIter* pCI,
                         Card_TableList* p_tableList,
                         Card_FiltPredList* p_filtPredList,
                         Card_Deck* p_pipeline,
                         Card_JoinPredList* p_joinPredList);

     d8 dEstRows(Card_TableList* p_tableList, Card_FiltPredList* p_filtPredList,
                 Card_Deck* p_pipeline, Card_JoinPredList* p_joinPredList, bool& rbExplodes);
     bool bExplodes(Card_TableList* p_tableList, Card_FiltPredList* p_filtPredList,
                    Card_Deck* p_pipeline, Card_JoinPredList* p_joinPredList);

     // how the rows of the stream get to the rows of a joined table (nJoinFanOut)
     enum { JH_UNKNOWN = 0, JH_PTN_COLUMN, JH_REPLICATED, JH_BY_KEY, JH_BROADCAST };
     static i8 nJoinFanOut(Card_Deck* p_pipeline, Card_TableList* p_tableList,
                           char cTblSyn_join, Card_RlnConj* p_rlnConj,
                    i8* pnProbePtns = nullptr, i8* peHow = nullptr);
     // the cost of a join order on more than one node (Card_StreamPer.cpp)
     static bool bClusterCost(void);
     static d8 dClusterMoveWeight(void);

     eXK eJoinCast(CardIter* pCI,
                   Card_StreamPtn*  p_streamPtn,
                   Card_TableList*  p_tableList,
                   Card_StreamJoin* p_streamJoin);

     i8 iCreatePerSeq(Card_TableList*    p_tableList,
                      Card_JoinPredList* p_joinPredList,
                      PermGen*           pPermGen);

     i8 iOnePermutedJoin_v2(Card_TableList*    p_tableList,
                         Card_JoinPredList* p_joinPredList,
                         PermGen*           pPermGen);

     bool bHasKnownJoin(char cTblSyn);

     bool bIsHigherCost(Card_StreamPer* p_joinPermSeq_arg);

     bool bIsLowerCost(Card_StreamPer* p_joinPermSeq_arg);

     bool bUnicastPermitted(char cTblSyn_prior,
                            char cTblSyn_prev,
                            char cTblSyn_locus);

     void vValidate(CardIter* pCI, i8 iDepth, Card* pParent);
   };

  Card_StreamPer* _pCard_StreamPer(void* aAddr);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
