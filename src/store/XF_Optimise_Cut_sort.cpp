/*============================================================================*/
/* XF_Optimise_Cut_sort.cpp -- Cut Sort                                                */
/*============================================================================*/

#include "XF_Optimise_Cut_sort.hpp"
#include "eOT.h"


/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE, XF_Optimise_Cut_sort, CN_XF_OPTIMISE_CUT_SORT)
__aNewFunction(XF_Optimise_Cut_sort, CN_XF_OPTIMISE_CUT_SORT)
__vDeleteFunction(XF_Optimise_Cut_sort, CN_XF_OPTIMISE_CUT_SORT)
__aFooterFunction(XF_Optimise_Cut_sort)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
XF_Optimise_Cut_sort::XF_Optimise_Cut_sort(CardIter* pCI)
: XF_OPTIMISE(CN_XF_OPTIMISE_CUT_SORT, OT_CUT_SORT, pCI)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_OPTIMISE_CUT_SORT, _FOOTER_);

  _checkInitialised_(CN_XF_OPTIMISE_CUT_SORT);
  
  _postcondition_(_ADDRESS_, _MAGIC_, CN_XF_OPTIMISE_CUT_SORT, _FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
XF_Optimise_Cut_sort::~XF_Optimise_Cut_sort(void) noexcept(false)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_OPTIMISE_CUT_SORT, _FOOTER_);
}

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
void XF_Optimise_Cut_sort::vOptimise(CardIter* pCI)
{
  _static_

  XF_Optimise_Cut_sort* pXF_Cut_sort = new XF_Optimise_Cut_sort(pCI);

  bool b1 = pXF_Cut_sort->bOptimise();

  pXF_Cut_sort->vOptimised(b1);

  delete pXF_Cut_sort;
}


/*----------------------------------------------------------------------------*/
/*-- public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*                                                                            */
/*----------------------------------------------------------------------------*/
bool XF_Optimise_Cut_sort::bOptimise(void)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_XF_OPTIMISE_CUT_SORT, _FOOTER_);

  bool bOptRun = false;

  m_pCI->vTransform(__FILE__, __func__, XF_OPTIMISE_CUT_SORT);

  m_pCI->vClearRegisters();
  m_pCI->vBeginEach();

  RASSERT(nullptr == m_pCI->StreamOrder.m_pEmit);
  RASSERT(nullptr == m_pCI->StreamOrder.m_pStreamKey);

  Card_OP* p_order = nullptr;   // the operator whose emitted order the stream has
  Card_OP* p_gbyAgg = nullptr;  // the last GROUP BY before it (its order passes a project or a filter)
  while (m_pCI->bEachOp()) {

    switch (m_pCI->E.e_Op) {

      case CK_o_SORT:
        if (! m_pCI->StreamOrder.m_pStreamKey)
         break;

        m_pCI->E.p_key = m_pCI->E.p_sort->pSub_key();
        if (!m_pCI->StreamOrder.m_pStreamKey->bEqualTo(m_pCI, m_pCI->E.p_key))
          break;

        // The order now comes from that operator (a GROUP BY merged at the
        // origin emits its groups in key order): the run-time optimiser must
        // not take it away later (Card_Deck::bLocalise_gbyAgg and
        // bRepartition_gbyAgg drop the merges of a GROUP BY; the groups of the
        // partitions then arrive in no order).
        if (p_order && p_order->pSub_level())
          p_order->pSub_level()->pSymbol()->Y_vSet(P_OrderKept, 1);
        if (p_gbyAgg && p_gbyAgg != p_order && p_gbyAgg->pSub_level())
          p_gbyAgg->pSub_level()->pSymbol()->Y_vSet(P_OrderKept, 1);

        m_pCI->vRemoveDeleteMain(CK_o_SORT);
//        if (m_pCI->pPeekNextIf(CK_o_SORT)) {
//          m_pCI->bEachOp();
//          m_pCI->vRemoveDeleteMain(CK_o_SORT);
//          if (m_pCI->pPeekNextIf(CK_o_SORT)) {
//            m_pCI->bEachOp();
//            m_pCI->vRemoveDeleteMain(CK_o_SORT);
//          }
//        }

        bOptRun = true;
        break;

      default:
        if (CK_o_GBYAGG == m_pCI->E.e_Op)
          p_gbyAgg = m_pCI->E.p_Op;
        if (m_pCI->E.p_Op->pSub_emit()) {
          p_order = m_pCI->E.p_Op;
          m_pCI->StreamOrder.m_pEmit = m_pCI->E.p_Op->pSub_emit();
          m_pCI->StreamOrder.m_pStreamKey = m_pCI->E.p_Op->pSub_streamKey();
        }
        break;
    }
  }

  m_pCI->vEndTransform(__LINE__);

  return bOptRun;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
