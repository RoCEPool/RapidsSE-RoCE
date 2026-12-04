/*============================================================================*/
/* Scheduler.cpp -- Job/Task/Thread Scheduler Mark II                         */
/*============================================================================*/

#include <atomic>
#include "../base/SchedStats.hpp"
#include "../store/DeferredOpTasks.hpp"
#include "BASE.h"

#include "MY.hpp"

#include "Node.hpp"
#include "Grid.hpp"
#include "CmdLineArgs.hpp"

extern CmdLineArgs gxCmdLineArgs;

// /////////////////////////////////////////////////////////////////////////////
//                             scheduler boot                                 //
// /////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* scheduler boot sequence                                                    */
/*----------------------------------------------------------------------------*/
void Scheduler::vScheduler_Boot(void)
{
  _static_
  
  // spawn general threads
  for (i8 iThreads = 0; iThreads < gxCmdLineArgs.m_xSysArgs.m_nThreads; iThreads++) {
    Thread* pThread = AM::THREAD::pNewThread();
    pThread->vSpawnPsxThd_general();
  }
  
  // spawn dummy threads
  for (i8 iThreads = 0; iThreads < gxCmdLineArgs.m_xSysArgs.m_nDummyThreads; iThreads++) {
    Thread* pThread = AM::THREAD::pNewThread();
    pThread->vSpawnPsxThd_dummy();
  }
  
  // pause till all general threads are operational
  Scheduler::vThread_NapTillGeneralThreads();
}


// /////////////////////////////////////////////////////////////////////////////
//                             task transition                                //
// /////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* task has returned from task loop, action depends on transition request     */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_LoopTransition(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  //
  // called from Thread::vLoop_general()
  //
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_NONE != pSelfTask->eTransition());
  RASSERT(pSelfTask == pThread->pTask());
  RASSERT(pThread == pSelfTask->pvThread_DONT_DEREF());

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 1) move task out of executing queue
  
  RASSERT(TS_EXECUTING == pSelfTask->eState());
  RASSERT(QK_EXECUTING_SET == pSelfTask->eQueue());

  // remove task from the executing set
  
  Schedule* pSchedule = AM::pSchedule();
  pSchedule->vRemoveExecutingSet(pSelfTask);
  RASSERT(QK_NONE == pSelfTask->eQueue());
  
  // set task to be desisted to indicate its under control of the scheduler
  
  pSelfTask->vState(TS_DESISTED);

  // unlink task from calling thread
  
  pSelfTask->vThread(nullptr);
  pThread->vTask(nullptr);
  
  // this thread no longer is assigned to a task
  
  pThread->vThreadState(HS_UNASSIGNED);
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // 2) transition task to different state+queue depending on transition request
  
  eTR eTransition = pSelfTask->eTransition();
  switch (eTransition) {
      
    // cases where task changes state -- -- -- -- -- -- -- -- -- -- -- -- -- --
      
    case TR_BIDE_FOR_OPERAND: // bide / wait for operand to arrive in pipein
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_BIDE_OPERAND);
      vTaskSelf_BideForOperand(pSelfTask,pThread);
      RASSERT(! pThread->pTask() ||
              (pSelfTask == pThread->pTask() &&
               pThread == pSelfTask->pvThread_DONT_DEREF()));
      break;

    case TR_BIDE_FOR_PAGEIN: // bide / wait for Operand to be pagedin
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_BIDE_PAGEIN);
      vTaskSelf_BideForPageIn(pSelfTask,pThread);
      RASSERT(! pThread->pTask() ||
              (pSelfTask == pThread->pTask() &&
               pThread == pSelfTask->pvThread_DONT_DEREF()));
      break;
      
    case TR_HIBERNATE_THIS_TASK: // task is hibernating itself
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_HIBERNATE);
      vTaskSelf_HibernateThisTask(pSelfTask,pThread);
      RASSERT(!pThread->pTask());
      break;
            
    case TR_RETIRE_THIS_TASK: // task is retiring
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_RETIRE);
      vTaskSelf_RetireThisTask(pSelfTask,pThread);
      RASSERT(!pThread->pTask());
      break;
            
    case TR_SLEEP_SOME_TIME: // task sleeps till wakup time arrives
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_SLEEP);
      vTaskSelf_SleepSomeTime(pSelfTask,pThread);
      RASSERT(! pThread->pTask() ||
              (pSelfTask == pThread->pTask() &&
               pThread == pSelfTask->pvThread_DONT_DEREF()));
      break;
      
    case TR_WAIT_FOR_RESUME: // wait till acked from an acking cross task
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_WAIT_RESUME);
      vTaskSelf_WaitForResume(pSelfTask,pThread);
      RASSERT(! pThread->pTask() ||
              (pSelfTask == pThread->pTask() &&
               pThread == pSelfTask->pvThread_DONT_DEREF()));
      break;
      
    case TR_YIELD_FOR_OTHERS: // be nice and let thread get assigned to other
      SCHEDSTATS::vInc(SCHEDSTATS::SS_TR_YIELD);
      vTaskSelf_YieldForOthers(pSelfTask,pThread);
      RASSERT(! pThread->pTask() ||
              (pSelfTask == pThread->pTask() &&
               pThread == pSelfTask->pvThread_DONT_DEREF()));
      break;
            
    default:
      NEVER_REACH;
  }
}

/*----------------------------------------------------------------------------*/
/* operator task bides for operand                                            */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_BideForOperand(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_BIDE_FOR_OPERAND == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);
  
  Schedule* pSchedule = AM::pSchedule();
  
  pSelfTask->vTranstionClear();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // queued case: operator task bides for operand

  pSelfTask->vState(TS_BIDING_OPERAND);
  pSchedule->vAddBidingOperandSet(pSelfTask);
  
  pSelfTask->vDropTaskLock((Stz*)__func__);
  
  /** do not touch task **/
}

/*----------------------------------------------------------------------------*/
/* operator task bides for operand                                            */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_BideForPageIn(Task* pSelfTask, Thread* pThread)
{
  _static_

  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_BIDE_FOR_PAGEIN == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);

  Schedule* pSchedule = AM::pSchedule();

  pSelfTask->vTranstionClear();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // queued case: operator task bides for operand to be pagedin

  pSelfTask->vState(TS_BIDING_PAGEIN);
  pSchedule->vAddBidingPageInSet(pSelfTask);

  pSelfTask->vDropTaskLock((Stz*)__func__);

  /** do not touch task **/
}

/*----------------------------------------------------------------------------*/
/* task transitions to TS_COMPLETED state and is deleted                      */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_DeleteThisTask(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  //
  // example: op task has ack'd the pipeline job and now just self-delete
  //
  // who delete's the job in these cases?
  //
  
  if (!pSelfTask->bIsLocked())
    AM::SE::vWhereAmI();
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_HIBERNATE_THIS_TASK == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);

  // add assert on entry point

  pSelfTask->vTranstionClear();
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // delete case: task is to be deleted

  pSelfTask->vState(TS_DELETING);
  
  pSelfTask->vDropTaskLock((Stz*)__func__);
    
  delete pSelfTask;

  /** do not touch task **/
}

/*----------------------------------------------------------------------------*/
/* task transitions to TS_HIBERNATING state (is in plist with job)            */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_HibernateThisTask(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  //
  // example: op task has ack'd the pipeline job and now just self-delete
  //
  // who delete's the job in these cases?
  //
  
  if (!pSelfTask->bIsLocked())
    AM::SE::vWhereAmI();
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_HIBERNATE_THIS_TASK == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);

  // add assert on entry point

  pSelfTask->vTranstionClear();
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // delete case: task is to be deleted

  pSelfTask->vState(TS_HIBERNATING);

  // a next phase (execute, end) that arrived before this task hibernated was
  // left pending by ListedJob[].nextPhaseOrPend?: schedule it now
  // (as ListedJob[].scheduleNextPhase does), so nobody polls for the hibernation
  bool bNextPhase = STORE::DEFERRED_OP_TASKS::bTakePendingNextPhase(pSelfTask);
  
  pSelfTask->vDropTaskLock((Stz*)__func__);

  if (bNextPhase) {
    vTaskCross_ScheduleNextPhase(pSelfTask, nullptr);
    return;
  }
  
  //delete pSelfTask;
  
//  pSelfTask->vGuardedDelete(CN_TASK,&pSelfTask,
//                            CN_SCHEDULER,nullptr,(Stz*)__func__);

  /** do not touch task **/
  
}

/*----------------------------------------------------------------------------*/
/* task transitions to TS_RETIRED state                                       */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_RetireThisTask(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  //
  // example: op task has ack'd the pipeline job and now just self-delete
  //
  // who delete's the job in these cases?
  //
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_RETIRE_THIS_TASK == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);

  pSelfTask->vTranstionClear();
  
  pSelfTask->vRetire();
  
  RASSERT(TS_RETIRED == pSelfTask->eState());

  pSelfTask->vDropTaskLock((Stz*)__func__);
  /* do not touch task */
}

/*----------------------------------------------------------------------------*/
/* put task to sleep                                                          */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_SleepSomeTime(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_SLEEP_SOME_TIME == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  
  Schedule* pSchedule = AM::pSchedule();

  pSelfTask->vTranstionClear();
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // queued case: wakeup time has not arrived
  
  if (! pSelfTask->bWakeupNow()) {

    pSelfTask->vState(TS_SLEEPING);
    pSchedule->vAddSleepingQueue(pSelfTask);

    pSelfTask->vDropTaskLock((Stz*)__func__);
    /** do not touch task **/
    return;
  }
    
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // continue case: wakeup time has passed
    
  pSelfTask->vWakeupClear();
  
  pThread->vTask(pSelfTask);

  pSelfTask->vState(TS_EXECUTING);
  pSelfTask->vThread(pThread);

  pSchedule->vAddExecutingSet(pSelfTask);

  pSelfTask->vDropTaskLock((Stz*)__func__);
  
  // calling thread continues with self task
}

/*----------------------------------------------------------------------------*/
/* task waitS for a resume /ack from a cross acking task                      */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_WaitForResume(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_WAIT_FOR_RESUME == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());
  UNUSED(pThread);
  
  Schedule* pSchedule = AM::pSchedule();
  
  pSelfTask->vTranstionClear();
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // queued case:
  
  pSelfTask->vState(TS_WAITING);
  pSchedule->vAddWaitingSet(pSelfTask);

  // the op tasks parked for this (pipeline) task are released now that it is
  // waiting, still under its lock (see store/DeferredOpTasks.hpp)
  STORE::DEFERRED_OP_TASKS::vOnTaskWaiting(pSelfTask);
  
  pSelfTask->vDropTaskLock((Stz*)__func__);
  /** do not touch task **/
}

/*----------------------------------------------------------------------------*/
/* desisted task has yielded and is scheduled                                 */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskSelf_YieldForOthers(Task* pSelfTask, Thread* pThread)
{
  _static_
  
  RASSERT(pSelfTask->bIsLocked());
  RASSERT(TR_YIELD_FOR_OTHERS == pSelfTask->eTransition());
  RASSERT(TS_DESISTED == pSelfTask->eState());
  RASSERT(QK_NONE == pSelfTask->eQueue());

  Schedule* pSchedule = AM::pSchedule();

  pSelfTask->vTranstionClear();
    
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // queued case: there are queued ready to run tasks
  
  i8 nReadyTasks = pSchedule->nTasksReady() + pSchedule->nTasksReadyLP();
  if (nReadyTasks) {

    vScheduleTask(pSelfTask);
    pSelfTask->vDropTaskLock((Stz*)__func__);
    /** do not touch task **/
    return;
  }
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // continue case: no other ready to run task

  pSelfTask->vState(TS_EXECUTING);
  pSelfTask->vThread(pThread);
  
  pThread->vTask(pSelfTask);
 
  pSchedule->vAddExecutingSet(pSelfTask);
  pSelfTask->vDropTaskLock((Stz*)__func__);
  
  // calling thread continues with self task
}


// /////////////////////////////////////////////////////////////////////////////
//                               cross task                                   //
// /////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* ack a waiting task (returns true if task was resumed)                      */
/*----------------------------------------------------------------------------*/
bool Scheduler::bTaskCross_AckWaiting(Task* pTaskWaiting,
                                      Task* pTaskAcking,
                                      i8& nAcksWereRemaining)
{
  _static_
  
  //
  // called from Step::vTaskAck()
  //
  RASSERT(pTaskWaiting->eGetClassNo() == CN_TASK);
  
  if (pTaskWaiting->iAcksRmg_assert_only_() <= 0) {
    vTrace("[%s] Acks Remaining: %lld\n"_Stz,
         AM::pGrid()->pThisNode()->szNodeNm(), pTaskWaiting->iAcksRmg_assert_only_());
    vTrace("[%s] Acks Original: %lld\n"_Stz,
           AM::pGrid()->pThisNode()->szNodeNm(), pTaskWaiting->iAcksOriginal());
  }
  
  RASSERT(pTaskWaiting->iAcksRmg_assert_only_() > 0);
  
  RASSERT(TS_EXECUTING == pTaskAcking->eState());
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

  // decrement the acks remaining
  bool bAmDecider = pTaskWaiting->bAcksRmgDec(nAcksWereRemaining);
    
  if (! bAmDecider)
    return false;
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

//  RASSERT(! pTaskWaiting->iAcksRmg_assert_only_());
//
//  // cycle the task lock to ensure task has fully entered wait state
//  pTaskWaiting->vGrabTaskLock((Stz*)__func__);
//  pTaskWaiting->vDropTaskLock((Stz*)__func__);
//
//  // having got the lock, the task should be TS_WAITING and QK_WAITING_SET
//  RASSERT(TS_WAITING == pTaskWaiting->eState());
//  RASSERT(QK_WAITING_SET == pTaskWaiting->eQueue());
//  RASSERT(TR_NONE == pTaskWaiting->eTransition());
//
//  Schedule* pSchedule = AM::pSchedule();
//
//  pSchedule->vRemoveWaitingSet(pTaskWaiting);
//
//  RASSERT(TS_DESISTED == pTaskWaiting->eState());
//  RASSERT(QK_NONE == pTaskWaiting->eQueue());
//  RASSERT(TR_NONE == pTaskWaiting->eTransition());
//
//  vScheduleTask(pTaskWaiting);
  
  vTaskCross_ResumeWaiting(pTaskWaiting,pTaskAcking);
  // **do not touch task**

  return true;
}

/*----------------------------------------------------------------------------*/
/* resume a waiting task (must have no acks remaining)                        */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskCross_ResumeWaiting(Task* pTaskWaiting,
                                         Task* pTaskResuming)
{
  _static_
    
  RASSERT(pTaskWaiting->eGetClassNo() == CN_TASK);
  RASSERT(TS_EXECUTING == pTaskResuming->eState());
    
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  // cycle the task lock to ensure task waiting has fully entered wait state
  pTaskWaiting->vGrabTaskLock((Stz*)__func__);
  pTaskWaiting->vDropTaskLock((Stz*)__func__);
    
  // having cycled the lock, the task should be TS_WAITING and QK_WAITING_SET
  RASSERT(TS_WAITING == pTaskWaiting->eState());
  RASSERT(QK_WAITING_SET == pTaskWaiting->eQueue());
  RASSERT(TR_NONE == pTaskWaiting->eTransition());

  Schedule* pSchedule = AM::pSchedule();
  
  pSchedule->vRemoveWaitingSet(pTaskWaiting);
    
  RASSERT(TS_DESISTED == pTaskWaiting->eState());
  RASSERT(QK_NONE == pTaskWaiting->eQueue());
  RASSERT(TR_NONE == pTaskWaiting->eTransition());
  
  vScheduleTask(pTaskWaiting);
  // **do not touch task**
}

/*----------------------------------------------------------------------------*/
/* add new general task into system (start scheduling it as per normal)       */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskCross_ScheduleNextPhase(Task* pTaskParticipant,
                                             Task* pActiviating2PcTask)
{
  _static_
  
  UNUSED(pActiviating2PcTask);

  //
  // called from Api::bSpawnJob()
  //
  RASSERT(TS_NONE == pTaskParticipant->eState() ||
          TS_HIBERNATING == pTaskParticipant->eState());
  RASSERT(QK_NONE == pTaskParticipant->eQueue());
  RASSERT(TR_NONE == pTaskParticipant->eTransition());
  
  pTaskParticipant->vState(TS_DESISTED);

  vScheduleTask(pTaskParticipant);
}

/*----------------------------------------------------------------------------*/
/* trigger op-task that operand has arrived while it is biding                */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskCross_TriggerBidingOperand(Task* pTaskBidingOperand, Task* pTriggeringTask)
{
  _static_
  
  UNUSED(pTriggeringTask);
  
  //
  // called from Op::vAppendOperand()
  //
  
  RASSERT(pTaskBidingOperand->bIsLocked());
  RASSERT(TS_BIDING_OPERAND == pTaskBidingOperand->eState());
  RASSERT(QK_BIDING_OPERAND_SET == pTaskBidingOperand->eQueue());
  RASSERT(TR_NONE == pTaskBidingOperand->eTransition());

  Schedule* pSchedule = AM::pSchedule();

  pSchedule->vRemoveBidingOperandSet(pTaskBidingOperand);

  pTaskBidingOperand->vDropTaskLock((Stz*)__func__);
  
  RASSERT(TS_DESISTED == pTaskBidingOperand->eState());
  RASSERT(QK_NONE == pTaskBidingOperand->eQueue());
  RASSERT(TR_NONE == pTaskBidingOperand->eTransition());
  
  // morsel-style: the thread that produced the operand runs its consumer
  if (bTask_RunInline(pTaskBidingOperand, pTriggeringTask))
    return;

  vScheduleTask(pTaskBidingOperand);
  // **do not touch task**
}

/*----------------------------------------------------------------------------*/
/* Run-to-completion hand-off (as DuckDB's morsel-driven pipelines push a     */
/* chunk through all operators on one thread): a task that was biding for an  */
/* operand is run at once on the thread of the task that produced the operand */
/* until it bides again (or retires, waits, ...), then the producer goes on.  */
/* Before, every hop of a buffer or marker (operator -> send -> consume ->    */
/* operator, per stage) went through the ready queue and its lock and, with   */
/* an idle thread, through a sleep and a futex wake-up.                       */
/*                                                                            */
/* Only from a task running on a general thread, for a non-dedicated task,    */
/* to a bounded depth, and only between two operators of the same stream (one */
/* partition of one stage): the hand-over between stages and partitions stays */
/* scheduled, since that is what runs the partitions in parallel (run inline  */
/* too, TPC-H SF1 was 30-40% slower), and data for a stage's generated code   */
/* goes to a free thread when there is one (see the decision below).          */
/* SE_INLINE_RUN: 5 (default) decided per hand-over; 0 off, schedule as       */
/* before; 1, 2, 3, 4 other policies, kept for measurements.                  */
/*----------------------------------------------------------------------------*/
static int iInlineRunMode(void)
{
  static int s_iMode = -1;
  if (s_iMode < 0) {
    const char* sz = getenv("SE_INLINE_RUN");
    s_iMode = sz ? atoi(sz) : 5;
  }
  return s_iMode;
}

static thread_local int t_nInlineDepth = 0;
static thread_local bool t_bOperandIsMarker = false;
extern std::atomic<int> g_nSchedSpinningThreads;

void Scheduler::vHint_OperandIsMarker(bool bIsMarker)
{
  _static_
  t_bOperandIsMarker = bIsMarker;
}

bool Scheduler::bTask_RunInline(Task* pTask, Task* pTriggeringTask)
{
  _static_

  int iMode = iInlineRunMode();
  if (iMode <= 0 || ! pTriggeringTask || t_nInlineDepth >= 8)
    return false;
  if (Task::pThisTLSTask() != pTriggeringTask || pTask->bDedicatedThread() ||
      pTriggeringTask->bDedicatedThread() || TS_EXECUTING != pTriggeringTask->eState())
    return false;

  // operator to operator only: a job task hands an operand over with its own
  // lock held, about to wait for the ack that the consumer would send it
  if (! pTask->pOp() || ! pTriggeringTask->pOp() || pTriggeringTask->bIsLocked())
    return false;

  // Decided per hand-over (mode 5, the default):
  //   another stream (stage or partition)          -> scheduled: that is the parallelism
  //   a marker, or a consumer that only moves the
  //   operand on (send, consume)                   -> run here: the work is tiny
  //   data for the stage's generated code          -> scheduled: the real work of the
  //                                                   stage stays where a free core can
  //                                                   take it
  // Measured on TPC-H SF1, 2 threads, 3 alternating rounds against mode 0: mode 5 wall
  // -0.5/-1.7/-0.9%, CPU -2.3/-3.9/-6.2%; mode 2 (as 5, but data for the stage's code is
  // run here when no thread is idle or watching the ready queue) wall -0.1/-0.2/-0.9%,
  // CPU -1.2/-1.1/-3.8%; mode 3 (also across streams) 30-40% slower.
  // Mode 4: always run here within a stream; 1: as 4, only when no thread is idle.
  int iClass = STORE::DEFERRED_OP_TASKS::iHandOverClass(pTask, pTriggeringTask);
  bool bMarker = t_bOperandIsMarker;
  if (iMode != 3) {
    if (0 == iClass)
      return false;
    if (2 == iClass && ! bMarker &&
        (5 == iMode ||
         (2 == iMode && (AM::pSchedule()->nIdleThreads() > 0 ||
                         g_nSchedSpinningThreads.load(std::memory_order_relaxed) > 0)))) {
      SCHEDSTATS::vInc(SCHEDSTATS::SS_INLINE_HANDED);
      return false;
    }
  }
  SCHEDSTATS::vInc(bMarker ? SCHEDSTATS::SS_INLINE_MARKER :
                   1 == iClass ? SCHEDSTATS::SS_INLINE_MOVE : SCHEDSTATS::SS_INLINE_WORK);

  Thread* pThread = (Thread*) pTriggeringTask->pvThread_DONT_DEREF();   // this thread
  if (! pThread || pThread->pTask() != pTriggeringTask)
    return false;

  Schedule* pSchedule = AM::pSchedule();
  if (1 == iMode && pSchedule->nIdleThreads() > 0)
    return false;

  SCHEDSTATS::vInc(SCHEDSTATS::SS_INLINE_RUNS);
  t_nInlineDepth++;

  // as Scheduler::vThread_WaitForTaskAssignment does for a popped task
  pThread->vTask(pTask);
  pTask->vThread(pThread);
  pTask->vState(TS_EXECUTING);
  pSchedule->vAddExecutingSet(pTask);

  // as Thread::vLoop_general: run until the task gives the thread up
  for (;;) {
    pTask->vTaskLoop();
    vTaskSelf_LoopTransition(pTask, pThread);
    /** do not touch task unless the thread still has it (yield, nothing else ready) **/
    if (! pThread->pTask())
      break;
  }

  // back to the producer, which was executing all along
  pThread->vTask(pTriggeringTask);
  Task::vSetThisTLSTask(pTriggeringTask);
  t_nInlineDepth--;
  return true;
}

/*----------------------------------------------------------------------------*/
/* trigger op-task that operand has been paged in while it is biding          */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskCross_TriggerBidingPageIn(Task* pTaskBidingPageIn, Task* pTriggeringTask)
{
  _static_

  UNUSED(pTriggeringTask);

  //
  // called from Op::vAppendOperand()
  //

  RASSERT(pTaskBidingPageIn->bIsLocked());
  RASSERT(TS_BIDING_PAGEIN == pTaskBidingPageIn->eState());
  RASSERT(QK_BIDING_PAGEIN_SET == pTaskBidingPageIn->eQueue());
  RASSERT(TR_NONE == pTaskBidingPageIn->eTransition());

  Schedule* pSchedule = AM::pSchedule();

  pSchedule->vRemoveBidingPageInSet(pTaskBidingPageIn);

  pTaskBidingPageIn->vDropTaskLock((Stz*)__func__);

  RASSERT(TS_DESISTED == pTaskBidingPageIn->eState());
  RASSERT(QK_NONE == pTaskBidingPageIn->eQueue());
  RASSERT(TR_NONE == pTaskBidingPageIn->eTransition());

  vScheduleTask(pTaskBidingPageIn);
  // **do not touch task**
}

/*----------------------------------------------------------------------------*/
/* check to see if any tasks in the sleeping queue can be woken               */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskCross_WakeSleepers(Task* pWakerTask)
{
  _static_
  
  UNUSED(pWakerTask);
  
  //
  // called from Step::vQueuesCheckSleeping()
  //
  
  Schedule* pSchedule = AM::pSchedule();
  
  while (Task* pWakingTask = pSchedule->pPopSleepingQueue()) {
        
    RASSERT(TS_DESISTED == pWakingTask->eState());
    RASSERT(QK_NONE == pWakingTask->eQueue());
    RASSERT(TR_NONE == pWakingTask->eTransition());
    
    vScheduleTask(pWakingTask);
    // **do not touch task**
  }
}

// /////////////////////////////////////////////////////////////////////////////
//                                task api                                    //
// /////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* add new general task into system (start scheduling it as per normal)       */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskApi_Add(Task* pNewTask)
{
  _static_
  
  //
  // called from Api::bSpawnJob()
  //
  RASSERT(TS_NONE == pNewTask->eState());
  RASSERT(QK_NONE == pNewTask->eQueue());
  RASSERT(TR_NONE == pNewTask->eTransition());
  
  pNewTask->vState(TS_DESISTED);
  
  if (pNewTask->bDedicatedThread()) {
    Thread* pThread = AM::THREAD::pNewThread();
    
    pThread->vTask(pNewTask);
    pThread->vDedicated(CN_JOB);
    
    pThread->vSpawnPsxThd_dedicated();
  }
  else {
    vScheduleTask(pNewTask);
  }
}

/*----------------------------------------------------------------------------*/
/* set dedicated task to be executing by dedicated thread                     */
/*----------------------------------------------------------------------------*/
void Scheduler::vTaskApi_BeginExecutingDedicated(Thread* pThread)
{
  _static_
  
  //
  // called from Thread::vLoop_dedicated()
  //
  
  ASSERT(HS_UNASSIGNED == pThread->eThreadState());
  ASSERT(pThread->pMutex()->bIsLocked());
  
  RASSERT(pThread->pTask());
  RASSERT(TS_DESISTED == pThread->pTask()->eState());
  
  Schedule* pSchedule = AM::pSchedule();
  
  pThread->pTask()->vThread(pThread);
  
  pThread->pTask()->vState(TS_EXECUTING);
  pSchedule->vAddExecutingSet(pThread->pTask());
}



// /////////////////////////////////////////////////////////////////////////////
//                              job interface                                 //
// /////////////////////////////////////////////////////////////////////////////



////////////////////////////////////////////////////////////////////////////////
//                             thread interface                               //
////////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* add new dedicated thread into dedicated thread vector                      */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_AddDedicatedThread(Thread* pThread)
{
  _static_
  
  RASSERT(CN_NONE != pThread->eDedicated());
    
  Schedule* pSchedule = AM::pSchedule();
  
  pThread->vSetIdle();
  pSchedule->vAddDedicatedThread(pThread);
}

/*----------------------------------------------------------------------------*/
/* add new dedicated thread into general thread vector                        */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_AddGeneralThread(Thread* pThread)
{
  _static_
  
  RASSERT(CN_NONE == pThread->eDedicated());
    
  Schedule* pSchedule = AM::pSchedule();
  
  pThread->vSetIdle();
  pSchedule->vAddGeneralThread(pThread);
}

/*----------------------------------------------------------------------------*/
/* beginning of thread loop                                                   */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_BeginThreadLoop(Thread* pThread)
{
  _static_
  
  RASSERT(HS_IDLE == pThread->eThreadState());
    
  pThread->vThisTLSThread();
  
  // thread has mutex while it is running
  pThread->vThreadState(HS_UNASSIGNED);
  pThread->pMutex()->vLock(pThread);
  
  // increment m_ixThreads to indicate thread is running
  AM::vThreadBegins();
}

/*----------------------------------------------------------------------------*/
/* end of thread loop                                                         */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_EndThreadLoop(Thread* pThread)
{
  _static_
    
  pThread->pMutex()->vUnlock(pThread);
}

/*----------------------------------------------------------------------------*/
/* nap loop till all general threads are idle (main thread at system startup) */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_NapTillGeneralThreads(void)
{
  _static_
    
  Schedule* pSchedule = AM::pSchedule();
  
  // pause till all general threads have all begun
  while (AM::nThreadsBegun() != AM::nThreads())
    AM::vNapMsec(10,CN_NONE);
  
  RASSERT(pSchedule->m_pGeneralThreadVec->nItems() == AM::nThreads());
  
  // pause till all general threads are in idle state
  i8 nGeneralThreads = pSchedule->m_pGeneralThreadVec->nItems();
  for (i8 i_Thread = 0; i_Thread < nGeneralThreads; i_Thread++) {
    
    Thread* pThread = pSchedule->m_pGeneralThreadVec->pGet(i_Thread);
    
    while (HS_IDLE != pThread->eThreadState())
      AM::vNapMsec(10,CN_SCHEDULE);
  }
}

/*----------------------------------------------------------------------------*/
/* remove dedicated thread from dedicated thread vector                       */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_RemoveDedicatedThread(Thread* pThread)
{
  _static_
      
  Schedule* pSchedule = AM::pSchedule();
  
  pSchedule->vRemoveDedicatedThread(pThread);
}

/*----------------------------------------------------------------------------*/
/* remove general thread from general thread vector                           */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_RemoveGeneralThread(Thread* pThread)
{
  _static_
  
  Schedule* pSchedule = AM::pSchedule();
  
  pSchedule->vRemoveGeneralThread(pThread);
}

/*----------------------------------------------------------------------------*/
/* general thread waits in idle state for task to be assigned,                */
/*   then executes task that was assigned                                     */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_WaitForTaskAssignment(Thread* pThread)
{
  _static_
  
  Schedule* pSchedule = AM::pSchedule();
  
  vThread_WaitAssignment(pThread);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  Task* pKnownTask = pThread->pTask();
  RASSERT(TS_DESISTED == pKnownTask->eState());

  RASSERT(HS_ASSIGNED == pThread->eThreadState());
  RASSERT(pKnownTask == pThread->pTask());

  pKnownTask->vThread(pThread);
  
  // ok to touch task
  
  pThread->pTask()->vState(TS_EXECUTING);
  pSchedule->vAddExecutingSet(pThread->pTask());
  
  RASSERT(pThread == pKnownTask->pvThread_DONT_DEREF());
}



////////////////////////////////////////////////////////////////////////////////
//                          implementation for threads                        //
////////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* attempt to pop an idle general thread and assign given task to it          */
/*----------------------------------------------------------------------------*/
bool Scheduler::bThread_AssignIdle(Task* pKnownTask)
{
  _static_
    
  RASSERT(TS_DESISTED == pKnownTask->eState());
  
  Schedule* pSchedule = AM::pSchedule();
  
  Thread* pThread = pSchedule->pThreadPopIdleNL();
  
  if (! pThread)
    return false;
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  RASSERT(HS_IDLE == pThread->eThreadState());

  pThread->pMutex()->vLock(pKnownTask);
  pThread->vTask(pKnownTask);
  pThread->pMutex()->vSignalAndUnlock(pKnownTask);
  
  // mutex can now be acquired by the m_pPsxThd of pThread
  
  // DO NOT TOUCH TASK
  return true;
}

/*----------------------------------------------------------------------------*/
/* spin up to SE_IDLE_SPIN_USEC microseconds (default 50) for a ready task    */
/*----------------------------------------------------------------------------*/
static i8 nIdleSpinNs(void)
{
  static i8 s_nNs = -1;
  if (s_nNs < 0) {
    const char* sz = getenv("SE_IDLE_SPIN_USEC");
    s_nNs = (sz ? atoll(sz) : 50) * 1000;
  }
  return s_nNs;
}

std::atomic<int> g_nSchedSpinningThreads{0};   // general threads watching the ready queue

struct SpinningScope {
  SpinningScope()  { g_nSchedSpinningThreads.fetch_add(1, std::memory_order_relaxed); }
  ~SpinningScope() { g_nSchedSpinningThreads.fetch_sub(1, std::memory_order_relaxed); }
};

static bool bSpinForReadyTask(Schedule* pSchedule)
{
  i8 nNs = nIdleSpinNs();
  if (nNs <= 0)
    return false;
  SpinningScope oSpinning;
  struct timespec xT;
  clock_gettime(CLOCK_MONOTONIC, &xT);
  i8 iEnd = (i8) xT.tv_sec * 1000000000LL + xT.tv_nsec + nNs;
  for (u8 n = 1; ; n++) {
    if (pSchedule->nTasksReady() + pSchedule->nTasksReadyLP())
      return true;
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#else
    __asm__ __volatile__("" ::: "memory");
#endif
    if ((n & 31) == 0) {
      clock_gettime(CLOCK_MONOTONIC, &xT);
      if ((i8) xT.tv_sec * 1000000000LL + xT.tv_nsec >= iEnd)
        return false;
    }
  }
}

/*----------------------------------------------------------------------------*/
/* append unassigned general thread onto idle queue, wait for task assignment */
/*----------------------------------------------------------------------------*/
void Scheduler::vThread_WaitAssignment(Thread* pThread)
{
  _static_
    
  RASSERT(pThread->pMutex()->bIsLocked());
  RASSERT(pThread->pMutex()->bIsLockedByCaller(pThread));
  RASSERT(HS_UNASSIGNED == pThread->eThreadState());
  RASSERT(! pThread->pTask());

  Schedule* pSchedule = AM::pSchedule();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // mutex-based loop waiting for
//for (;;) {
  while (! pThread->pTask()) {
    
    // attempt to po a task from one of the ready queues
    
    pSchedule->vGrabThreadIdleQueue();
 
    Task* pPoppedTask = pSchedule->pPopReadyQueue();
    if (! pPoppedTask)
      pPoppedTask = pSchedule->pPopReadyQueueLP();
    
    // was a task popped?
    if (pPoppedTask) {
      RASSERT(TS_READY == pPoppedTask->eState());
      pPoppedTask->vState(TS_DESISTED);

      pThread->vTask(pPoppedTask);
      pSchedule->vDropThreadIdleQueue();
      break;
    }
    
    // -- -- -- -- -- -- -- -- -- -- -- -- -- --
    // no ready task: before sleeping, watch the ready queues for a short time
    // (as DuckDB's workers do): a task scheduled a few microseconds later is
    // taken without the sleep and the futex wake-up of a hand-over, which the
    // TPC-H stack samples showed on every task hand-off between two threads.
    // SE_IDLE_SPIN_USEC (default 50) bounds it; 0 sleeps at once as before.

    if (nIdleSpinNs() > 0) {
      pSchedule->vDropThreadIdleQueue();
      bSpinForReadyTask(pSchedule);
      pSchedule->vGrabThreadIdleQueue();
      // whatever the spin saw: a task queued before the lock was taken again
      // must not wait for another thread (the idle queue has not got this one)
      if (pSchedule->nTasksReady() + pSchedule->nTasksReadyLP()) {
        pSchedule->vDropThreadIdleQueue();
        continue;               // pop it at the top of the loop
      }
    }

    RASSERT(! pThread->pTask());
    pThread->vSetIdle();
    
    pSchedule->vThreadAppendIdle(pThread);
    
    pSchedule->vDropThreadIdleQueue();

    ASSERT(pThread->pMutex()->bIsLockedByCaller(pThread));
    SCHEDSTATS::vInc(SCHEDSTATS::SS_THREAD_SLEEPS);
    pThread->pMutex()->vWait(pThread);
    ASSERT(pThread->pMutex()->bIsLockedByCaller(pThread));

    if (pThread->pTask())
      break;
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  RASSERT(pThread->pMutex()->bIsLocked());
  RASSERT(HS_ASSIGNED == pThread->eThreadState());
  RASSERT(pThread->pTask());
  RASSERT(TS_DESISTED == pThread->pTask()->eState());
}

// /////////////////////////////////////////////////////////////////////////////
//                            core task scheduler                             //
// /////////////////////////////////////////////////////////////////////////////


/*----------------------------------------------------------------------------*/
/* attempt to assign a thread to able-to-run task, else add to ready queue    */
/*----------------------------------------------------------------------------*/
void Scheduler::vScheduleTask(Task* pKnownTask)
{
  _static_
  
  eTS eTaskState = pKnownTask->eState();
  eQK eQueue = pKnownTask->eQueue();
  eTR eTransition = pKnownTask->eTransition();
  
  if (TS_DESISTED != pKnownTask->eState()) {
    vTrace("State: %s; Queue: %s; SchedulerAct: %s"_Stz,
            (char*)aTS[eTaskState],
            (char*)aQK[eQueue],
            (char*)aTR[eTransition]);
  }
  
  if (QK_NONE != pKnownTask->eQueue()) {
    vTrace("State: %s; Queue: %s; SchedulerAct: %s"_Stz,
            (char*)aTS[eTaskState],
            (char*)aQK[eQueue],
            (char*)aTR[eTransition]);  }
  
  if (TR_NONE != pKnownTask->eTransition()) {
    vTrace("State: %s; Queue: %s; SchedulerAct: %s"_Stz,
            (char*)aTS[eTaskState],
            (char*)aQK[eQueue],
            (char*)aTR[eTransition]);
  }
  
  RASSERT(TS_DESISTED == pKnownTask->eState());
  RASSERT(QK_NONE == pKnownTask->eQueue());
  RASSERT(TR_NONE == pKnownTask->eTransition());

  Schedule* pSchedule = AM::pSchedule();
  SCHEDSTATS::vInc(SCHEDSTATS::SS_TASKS_SCHEDULED);
  
  pSchedule->vGrabThreadIdleQueue();
  
  // an idle thread is taken off the idle queue under its lock and handed the
  // task after the lock is dropped: the hand-over (the thread's mutex, a
  // signal that wakes it) took the lock of the idle queue with it, and every
  // other thread that scheduled a task spun on that lock meanwhile (TPC-H
  // stack samples: 40% of the busy stacks). The thread taken off cannot be
  // taken by another; it waits on its own mutex until it has the task.
  // (bThread_AssignIdle does the same under the lock.)
  Thread* pIdle = pSchedule->pThreadPopIdleNL();
  if (pIdle) {
    pSchedule->vDropThreadIdleQueue();
    RASSERT(HS_IDLE == pIdle->eThreadState());
    pIdle->pMutex()->vLock(pKnownTask);
    pIdle->vTask(pKnownTask);
    pIdle->pMutex()->vSignalAndUnlock(pKnownTask);
    SCHEDSTATS::vInc(SCHEDSTATS::SS_HANDED_TO_IDLE);
    // DO NOT TOUCH TASK
    return;
  }
  
//  Thread* pMyThread = MY::pThread();
//  if (pMyThread &&
//      (! pMyThread->eDedicated()) &&
//      1 == gxCmdLineArgs.m_xSysArgs.m_nThreads) {
//    vTrace("@UNI-THREAD @UNI-THREAD @UNI-THREAD @UNI-THREAD @UNI-THREAD "_Stz);
//    vDebugPoint();
//  }
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  RASSERT(TS_DESISTED == pKnownTask->eState());
  RASSERT(QK_NONE == pKnownTask->eQueue());
  RASSERT(TR_NONE == pKnownTask->eTransition());
  
  pKnownTask->vState(TS_READY);

  //! ALKA: while cleaning up JobClass all jobs had m_ePriority
  //! as PY_NORMAL hence Appending to readyQueue always
  
  //if (pKnownTask->pJob()->aJobClass()->m_ePriority == PY_NORMAL)
  //  pSchedule->vAppendReadyQueue(pKnownTask);
  //else
  //  pSchedule->vAppendReadyQueueLP(pKnownTask);
 
  pSchedule->vAppendReadyQueue(pKnownTask);
  SCHEDSTATS::vInc(SCHEDSTATS::SS_APPENDED_READY);
  
  pSchedule->vDropThreadIdleQueue();
  
  // **do not touch task*
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
