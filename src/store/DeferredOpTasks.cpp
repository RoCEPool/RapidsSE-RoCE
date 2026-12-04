/*============================================================================*/
/* DeferredOpTasks.cpp -- see DeferredOpTasks.hpp                             */
/*============================================================================*/
#include "BASE.h"
#include "Job.hpp"
#include "Op.hpp"
#include "DeferredOpTasks.hpp"
#include <mutex>
#include <unordered_map>
#include <vector>

using namespace ENGINE;

namespace STORE {
  namespace DEFERRED_OP_TASKS {

    static thread_local bool s_bDeferring = false;
    static std::mutex s_oLock;
    static std::unordered_map<Job*, std::vector<Task*>> s_aParked;
    static std::unordered_map<Task*, Job*> s_aReleaseOnWait;
    static std::unordered_map<Task*, Job*> s_aPendingNextPhase;

    bool bEnabled(void)
    {
      static int s_iOn = -1;
      if (s_iOn < 0) {
        const char* sz = getenv("SE_DEFERRED_OP_START");
        s_iOn = (sz && '0' == sz[0]) ? 0 : 1;
      }
      return 1 == s_iOn;
    }

    bool bDeferring(void)        { return s_bDeferring; }
    void vDeferring(bool bOn)    { s_bDeferring = bOn; }

    void vPark(Job* pJob, Task* pTask)
    {
      std::lock_guard<std::mutex> oGuard(s_oLock);
      s_aParked[pJob].push_back(pTask);
    }

    long nRelease(Job* pJob)
    {
      std::vector<Task*> aTasks;
      {
        std::lock_guard<std::mutex> oGuard(s_oLock);
        auto it = s_aParked.find(pJob);
        if (it == s_aParked.end())
          return 0;
        aTasks.swap(it->second);
        s_aParked.erase(it);
      }
      // scheduled outside the lock, in the order they were created
      for (Task* pTask : aTasks)
        Scheduler::vTaskApi_Add(pTask);
      return (long) aTasks.size();
    }

    void vReleaseOnWait(Task* pTask, Job* pJob)
    {
      std::lock_guard<std::mutex> oGuard(s_oLock);
      s_aReleaseOnWait[pTask] = pJob;
    }

    void vOnTaskWaiting(Task* pTask)
    {
      Job* pJob = nullptr;
      {
        std::lock_guard<std::mutex> oGuard(s_oLock);
        if (s_aReleaseOnWait.empty()) return;
        auto it = s_aReleaseOnWait.find(pTask);
        if (it == s_aReleaseOnWait.end()) return;
        pJob = it->second;
        s_aReleaseOnWait.erase(it);
      }
      nRelease(pJob);
    }

    void vPendNextPhase(Task* pTask, Job* pJob)
    {
      std::lock_guard<std::mutex> oGuard(s_oLock);
      s_aPendingNextPhase[pTask] = pJob;
    }

    bool bTakePendingNextPhase(Task* pTask)
    {
      Job* pJob = nullptr;
      {
        std::lock_guard<std::mutex> oGuard(s_oLock);
        if (s_aPendingNextPhase.empty()) return false;
        auto it = s_aPendingNextPhase.find(pTask);
        if (it == s_aPendingNextPhase.end()) return false;
        pJob = it->second;
        s_aPendingNextPhase.erase(it);
      }
      pJob->vResetTaskForJob();
      return true;
    }

    int iHandOverClass(Task* pConsumer, Task* pProducer)
    {
      Op* pOpC = pConsumer->pOp();
      Op* pOpP = pProducer->pOp();
      if (! pOpC || ! pOpP || ! pOpC->pStream() || pOpC->pStream() != pOpP->pStream())
        return 0;
      return pOpC->szOpNm()->bSame("dynamic"_Stz) ? 2 : 1;
    }
  }
}
