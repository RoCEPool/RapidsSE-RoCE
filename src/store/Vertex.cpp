/*============================================================================*/
/* Vertex.cpp -- Vertex of Pipeline                                           */
/*============================================================================*/

#include "BASE.h"

#include "eYX.h"

#include "Grid.hpp"
#include "Op.hpp"
#include "OpSpec.hpp"
#include "Stream.hpp"
#include "Stage.hpp"
#include "Deck.hpp"
#include "Vertex.hpp"
#include "VertexSpec.hpp"
#include "StageSpec.hpp"
#include "Pipeline.hpp"
#include "Marker.hpp"

#include "SP_PipeWork.hpp"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE,Vertex,CN_VERTEX)
__aNewFunction(Vertex,CN_VERTEX)
__vDeleteFunction(Vertex,CN_VERTEX)
__aFooterFunction(Vertex)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Vertex::Vertex(Pipeline*   pPipeline,
               Vertex*     pParentVertex,
               VertexSpec* pVertexSpec)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  m_pPipeline     = pPipeline;
  m_pParentVertex = pParentVertex;
  m_pVertexSpec   = pVertexSpec;

  m_pDeck         = nullptr;

  _checkInitialised_(CN_VERTEX);
  
  vCreateDeck();

  _postcondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Vertex::~Vertex(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
//  while (Vertex *pChildVertex = pPop())
//    delete pChildVertex;
  
//  i8 nChildVertex = this->nItems();
//  for (i8 i_ChildVertex = 0; i_ChildVertex < nChildVertex; i_ChildVertex++) {
//    Vertex *pChildVertex = pGet(i_ChildVertex);
//
//    delete pChildVertex;
//  }
//
//  vClear();

  while (Vertex *pChildVertex = pPop())
    delete pChildVertex;
  vCheckEmpty();

  delete m_pDeck;
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* repair the vertex                                                          */
/*----------------------------------------------------------------------------*/
void Vertex::vRepair(Object *pObject)
{
  _static_

  Vertex *pVertex = _pVertex(pObject);

  delete pVertex;
}


/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/


/*----------------------------------------------------------------------------*/
/* cancel the pipeline                                                        */
/*----------------------------------------------------------------------------*/
bool Vertex::bCancel(Task* pTriggeringTask)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  // get the first stage of the pipeline
  Stage* pStage = m_pDeck->pGet(0);
  
  // send cancelMarker to the start Op of the first stage of the pipeline
  pStage->vCancelPipeline(pTriggeringTask);
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* get deck                                                                   */
/*----------------------------------------------------------------------------*/
Deck* Vertex::pDeck(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  return m_pDeck;
}

/*----------------------------------------------------------------------------*/
/* abort the ops because of node loss                                         */
/*----------------------------------------------------------------------------*/
void Vertex::vNodeLossAbort(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  for (i8 i_Stage = 0; i_Stage < nStages(); i_Stage++) {

    Stage* pStage = m_pDeck->pGet(i_Stage);

    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);

      pStream->vNodeLossAbort();
    }
  }
}

/*----------------------------------------------------------------------------*/
/* can the ending marker be handed to every operator of a node directly?      */
/*                                                                            */
/* Single end cascade, second step (Pipeline::bDirectEnd). The marker has to  */
/* reach every node by itself: it does when stage 1, to which stage 0 sends   */
/* it, is on all partitions. Operators that run as several tasks of one       */
/* partition (ptnSendSE, ptnConsume) are not handled.                         */
/*----------------------------------------------------------------------------*/
bool Vertex::bDirectEnd(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  if (nStages() < 3)
    return false;

  Stage* pStage1 = m_pDeck->pGet(1);
  if (pStage1->nItems() < 1)
    return false;
  StageSpec* pSpec1 = pStage1->pStageSpec();
  if (pSpec1->bNodeTopo() || YG_ALL_PARTITIONS != pSpec1->eStageTopology())
    return false;

  for (i8 i_Stage = 0; i_Stage < nStages(); i_Stage++) {
    Stage* pStage = m_pDeck->pGet(i_Stage);
    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);
      for (i8 i_Op = 0; i_Op < pStream->nItems(); i_Op++) {
        Stz* szOpNm = pStream->pGet(i_Op)->szOpNm();
        if (0 == strncmp((const char*) szOpNm->azChar(), "ptn", 3))
          return false;
      }
    }
  }

  return true;
}

/*----------------------------------------------------------------------------*/
/* hand the ending marker to every operator of this node                      */
/*                                                                            */
/* Not to stage 0, which has passed it on, nor to the first operator of the   */
/* streams of stage 1, which get it from stage 0 (one of them calls this).    */
/*----------------------------------------------------------------------------*/
void Vertex::vEndAllOps(Task* pByTask)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  for (i8 i_Stage = 1; i_Stage < nStages(); i_Stage++) {
    Stage* pStage = m_pDeck->pGet(i_Stage);
    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);
      if (! pStream->bOnThisNode())
        continue;
      for (i8 i_Op = (1 == i_Stage) ? 1 : 0; i_Op < pStream->nItems(); i_Op++) {
        Op* pOp = pStream->pGet(i_Op);
        if (! pOp->pTask())
          continue;
        Operand* pOperand = AM::MARKER::pNewMarker(OM_ENDINGMARKER, pOp->pOuterJobOfOp());
        pOp->vAppendLeft(pOperand, pByTask);
      }
    }
  }
}

/*----------------------------------------------------------------------------*/
/* get op 0                                                                   */
/*----------------------------------------------------------------------------*/
Op* Vertex::pOp0(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  Stage*  pStage0 = m_pDeck->pGet(0);
  Op*     pOp0    = pStage0->pOp0();

  return pOp0;
}

/*----------------------------------------------------------------------------*/
/* get number of ops to be excuted on given node                              */
/*----------------------------------------------------------------------------*/
i8 Vertex::nOpsOnNode(i8 iNode)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  i8 nOps = 0;
  
  i8 iOriginNodeId = m_pPipeline->iOriginNodeId();
  
  i8 nStages = this->nStages();
  for (i8 i_Stage = 0; i_Stage < nStages; i_Stage++) {
    Stage* pStage = m_pDeck->pGet(i_Stage);
    nOps += pStage->nOpsExeOnNode(iNode,iOriginNodeId);
  }
  
  return nOps;
}

/*----------------------------------------------------------------------------*/
/* get pipeline                                                               */
/*----------------------------------------------------------------------------*/
Pipeline* Vertex::pPipeline(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  return m_pPipeline;
}

/*----------------------------------------------------------------------------*/
/* set job task for the vertex                                                */
/*----------------------------------------------------------------------------*/
void Vertex::vSetJobTask(Task* pJobTask)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  for (i8 i_Stage = 0; i_Stage < nStages(); i_Stage++) {
    
    Stage* pStage = m_pDeck->pGet(i_Stage);
    
    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);

      pStream->vSetJobTask(pJobTask);
    }
  }
  
}

/*----------------------------------------------------------------------------*/
/* set up the pipeline job                                                    */
/*----------------------------------------------------------------------------*/
void Vertex::vSetupJob(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  Stage* pStage = m_pDeck->pGet(0);
  
  i8 nDivs = pStage->nItems();
  for (i8 i_Stream = 0; i_Stream < nDivs; i_Stream++) {
    Stream* pStream = pStage->pGet(i_Stream);

    i8 nOps = pStream->nItems();
    for (i8 i_Op = 0; i_Op < nOps; i_Op++) {
      Op* pOp = pStream->pGet(i_Op);
      
      if (pOp->szOpNm()->bSame("limitOp"_Stz)) {
        m_pPipeline->vPulsedLimit(true);
        break;
      }
    }
  }
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  for (i8 i_Stream = 0; i_Stream < nDivs; i_Stream++) {
    Stream* pStream = pStage->pGet(i_Stream);

    i8 nOps = pStream->nItems();
    for (i8 i_Op = 0; i_Op < nOps; i_Op++) {
      Op* pOp = pStream->pGet(i_Op);

      if (pOp->szOpNm()->bSame("scan"_Stz)) {
        m_pPipeline->vOpToPulse(pOp);
        pOp->vPulsedLimit(true);
        break;
      }
    }
  }
  
}

/*----------------------------------------------------------------------------*/
/* spawn operaator jobs for the pipeline                                      */
/*----------------------------------------------------------------------------*/
void Vertex::vSpawnOpTasks(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  for (i8 i_Stage = 0; i_Stage < nStages(); i_Stage++) {

    Stage* pStage = m_pDeck->pGet(i_Stage);

    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);

      pStream->vSpawnOpTasks();
    }
  }
}

/*----------------------------------------------------------------------------*/
/* get stage 0                                                                */
/*----------------------------------------------------------------------------*/
Stage* Vertex::pStage0(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  Stage*  pStage0 = m_pDeck->pGet(0);

  return pStage0;
}

/*----------------------------------------------------------------------------*/
/* get number of stages                                                       */
/*----------------------------------------------------------------------------*/
i8 Vertex::nStages(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  i8 nStages = m_pDeck->nItems();
  
  return nStages;
}

/*----------------------------------------------------------------------------*/
/* get vertex spec                                                            */
/*----------------------------------------------------------------------------*/
VertexSpec* Vertex::pVertexSpec(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  return m_pVertexSpec;
}

/*----------------------------------------------------------------------------*/
/* get stream 0                                                               */
/*----------------------------------------------------------------------------*/
Stream* Vertex::pStream0(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);
  
  Stage*  pStage0  = this->pStage0();
  Stream* pStream0 = pStage0->pStream0();

  return pStream0;
}

/*----------------------------------------------------------------------------*/
/* unspawn operaator jobs for the pipeline                                    */
/*----------------------------------------------------------------------------*/
void Vertex::vUnspawnOpTasks(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  for (i8 i_Stage = 0; i_Stage < nStages(); i_Stage++) {

    Stage* pStage = m_pDeck->pGet(i_Stage);

    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);

      pStream->vUnspawnOpTasks();
    }
  }
}

/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* create the deck for this vertex                                            */
/*----------------------------------------------------------------------------*/

void Vertex::vCreateDeck(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_VERTEX,_FOOTER_);

  m_pDeck = new Deck(this,m_pVertexSpec->pDeckSpec());
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
