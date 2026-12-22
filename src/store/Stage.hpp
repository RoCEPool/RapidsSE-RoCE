/*============================================================================*/
/* Stage.hpp -- Stage (of Deck of Vertex of Pipeline)                         */
/*============================================================================*/
#pragma once

#include "eYS.h"

namespace STORE { class Deck; class Vertex;
                  class Stream; class StageSpec; }

namespace STORE
{
  class Stage : public VectorNL_t<CN_STAGE,Stream,C_MAX_STREAMS>
  {
  private:
    Deck*      m_pDeck;
    StageSpec* m_pStageSpec; // specification of this stage
  
    i8   m_i_Stage;     // [stage] in pipeline

    // a broadcast to this stage that goes by key (IndexTree.cpp,
    // bExtern_BroadcastKeyed): what it needs, made at the first buffer and
    // freed with the stage
    void* m_aKeyedCast;
    // what this stage sends to other nodes goes through: 0 not decided yet, 1 the first
    // connection, 2 the data connections (Parcel::vSendParcelViaSocket; decided once, so that
    // what a partition sends keeps its order)
    i8 m_iDataConns;

  
    // -- -- -- -- -- --

    // must be last
    Footer m_xFooter;

  public:
    void* operator new(size_t);
    void  operator delete(void*);
    
    Stage(Deck*      pDeck,
          StageSpec* pStageSpec);
   ~Stage(void) noexcept(false);
      
    void vCancelPipeline(Task* pTriggeringTask);
    Deck* pDeck(void);
    bool bEnqueueInvoke(void);
    Stream* pGetStream_byNodeId(i8 i_Node);
    Stream* pGetStream_byPtnNo(i8 i_Ptn);
    Stream* pGetStream_byStreamNo(i8 i_Stream);
    Op*  pOp0(void);
    i8   nOpsExeOnNode(i8 iNodeId, i8 iOriginId);
    Pipeline* pPipeline(void);
    Vertex* pVertex(void);
    Op*  pPipeDstOp(LglPtn tDstLglPtn, i8 i_DstOp);
    i8   i_Stage(void);
    Stz* szStageNm(void);
    Stream* pStream0(void);
    StageSpec* pStageSpec(void);
    void** paKeyedCast(void) { return &m_aKeyedCast; }
    i8* paDataConns(void) { return &m_iDataConns; }


  private:
    void    vCreateStreams(void);

    Footer* aFooter(void);
  };
  
  Stage* _pStage(void* aAddr);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
