/*============================================================================*/
/* Dynamic.hpp -- Dynamic Code                                                */
/*============================================================================*/
#pragma once

#include "ClangDynamic.h"
#include "CrwBuffer.hpp"

namespace STORE
{

  class Dynamic : public Object
  {
  private:
    Dynamic_T m_xDynamicT;

  public:
    // job tag /stageTimes: the time in the generated handlers of this stage
    // and partition, the calls and the rows passed in; logged when it goes
    // (a line "stageTime <stage> ..." per stage and partition)
    bool m_bStageTimes = false;
    bool m_bDeferFree = false;
    i8   m_nStageNs = 0;
    i8   m_nStageCalls = 0;
    i8   m_nStageRows = 0;
    i8   m_nStageFirstNs = 0;   // wall clock (CLOCK_REALTIME) of the first call, ns
    i8   m_nStageLastNs = 0;    // and of the end of the last
    i8   m_nStageRowsLastNs = 0;  // wall clock of the end of the last call with rows
    i8   m_nStageMarkNs = 0;      // the time in the calls without rows (markers: the end of the stream)
    i8   m_nStageHelpers = 0;     // helper threads that came (StageHelp.cpp), and their time
    i8   m_nStageHelpNs = 0;
    char* m_aSumRest = nullptr;    // this state's rests of DECIMAL sums between calls (MathMacros.h keeps them by thread)
    static const i8 C_SUMREST_BYTES = 4096;
    void vSumRest(bool bSave);
    void* m_pArrivals = nullptr;   // StageArrivals (StageHelp.hpp): buffers handed on to helpers
    i8   m_nArrivals = 0;         // buffers that have arrived
    i8   m_nBeforeHelpNs = 0;     // the time in the buffers before helpers may come
    s256 m_sStageName;

  private:
    // must be last
    Footer m_xFooter;
    
  public:
    void* operator new(size_t);
    void  operator delete(void*);

    Dynamic(LogicUnit* pLogicUnit);
   ~Dynamic(void) noexcept(false);
    
    static void vRepair(Object* pObject);


  public:
    Dynamic_T* aDynamicT(void);
  
    Footer* aFooter(void);
  };
  
  Dynamic* _pDynamic(void* aAddr);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
