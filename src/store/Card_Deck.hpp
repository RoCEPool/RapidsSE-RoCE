/*============================================================================*/
/* Card_Deck.hpp -- Deck of Cards                                             */
/*============================================================================*/
#pragma once
#include <set>
#include <string>

#include "Card_symbol.hpp"

namespace STORE
{
  class Card_Deck : public Card_symbol<Card_Deck>
  {  
  public:
    void* operator new(size_t);
    void  operator delete(void*);
  
    Card_Deck(void);
   ~Card_Deck(void) noexcept(false);

    Card_Expr* p_expr_fold(void);
    i8 i_Fold(void);
    Card_Fold* p_fold(void);

    void vAddStageCasts(CardIter* pCI);

    bool bLocalise_gbyAgg(CardIter* pCI);
    bool bDropNodeMerge_gbyAgg(void);
    bool bRepartition_gbyAgg(CardIter* pCI);
    bool bTopN_toPartitions(void);
    bool bSplitOrigin_gbyAgg(CardIter* pCI);
    static i8 iRepartKey(Card* p_OP);
    bool bRepartMerge_gbyAgg(CardIter* pCI);
    static void vAddEmittedKey(CardIter* pCI, Card_StreamPtn* p_streamPtn, Card_OP* p_OP, i8 i_Key);
    void vMarkReplicatedScanOnce(void);
    static bool bScanOnce(const char* azCoord);
    static thread_local std::set<std::string> st_sScanOnce;

    eXK eAddStageCast_toPrev_cast(CardIter*        pCI,
                                  Card_StreamPtn*  p_streamPtn,
                                  Card_Project*    p_project_prev,
                                  Card_Cast*       p_cast_prev,
                                  Card_Emit* p_emitted_prev,
                                  Card_OP*         p_OP_curr);


    Card_Emit* p_emit_fold(void);

    void vValidate(CardIter* pCI);
  };

  Card_Deck* _pCard_Deck(void* aAddr);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
