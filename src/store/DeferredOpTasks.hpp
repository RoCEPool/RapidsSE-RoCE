/*============================================================================*/
/* DeferredOpTasks -- operator tasks of a pipeline that are created when the  */
/* pipeline begins on a node but scheduled only when it executes.             */
/*                                                                            */
/* Operator tasks used to be scheduled as soon as they were created (begin),  */
/* and each one then polled (op__pipelineJobWait: [task].yield in a loop)     */
/* until the pipeline job was listed, executing, and its task waiting. That   */
/* polling went through the scheduler's ready queue and its lock thousands    */
/* of times per TPC-H query, on the same threads the begin/execute protocol   */
/* needed. As DuckDB does, a task is now scheduled once it can run: the       */
/* tasks are parked here at begin and released by [job].releaseOpTasks in    */
/* pipeline:ptpExecute (and on the cancel, end and retire paths, so a parked  */
/* task is never left behind). Job tag /optimiser_off_deferred_op_start       */
/* schedules them at begin as before.                                         */
/*                                                                            */
/* The same rule removes the poll of a next-phase command (execute, end) that */
/* reaches a participant before its task has hibernated after the previous   */
/* phase: the phase is left pending and the task schedules it as it          */
/* hibernates.                                                                */
/*============================================================================*/
#ifndef _STORE_DEFERREDOPTASKS_HPP_
#define _STORE_DEFERREDOPTASKS_HPP_

namespace ENGINE { class Task; }

namespace STORE {
  class Job;

  namespace DEFERRED_OP_TASKS {
    // false: SE_DEFERRED_OP_START=0 in the node's environment (node-wide off switch,
    // next to the job tag /optimiser_off_deferred_op_start)
    bool bEnabled(void);

    // while true on this thread, Op::vSpawnTask parks the new task instead of scheduling it
    bool bDeferring(void);
    void vDeferring(bool bOn);
    // park a task of the given (pipeline) job
    void vPark(Job* pJob, ENGINE::Task* pTask);
    // schedule every parked task of the job; returns how many
    long nRelease(Job* pJob);

    // [job].releaseOpTasksOnWait: release the parked tasks of pJob at the moment
    // pTask (the pipeline task) enters its wait (Scheduler::vTaskSelf_WaitForResume),
    // so the ops find it waiting at once instead of polling for it
    void vReleaseOnWait(ENGINE::Task* pTask, Job* pJob);
    void vOnTaskWaiting(ENGINE::Task* pTask);    // called with pTask locked

    // ListedJob[].nextPhaseOrPend?: the next phase of a participant
    // task that has not yet hibernated after its previous phase is scheduled by
    // the task itself as it hibernates (Scheduler::vTaskSelf_HibernateThisTask)
    // instead of the next-phase command polling for it
    void vPendNextPhase(ENGINE::Task* pTask, Job* pJob);  // called with pTask locked
    // Scheduler::bTask_RunInline: what kind of hand-over is this?
    //   0  not two operators of the same stream (one partition of one stage): always
    //      scheduled, it is what runs the partitions in parallel
    //   1  same stream, the consumer only moves operands on (send, consume, ...): cheap
    //   2  same stream, the consumer is the stage's generated code (dynamic): the real
    //      work of the stage, worth another core when one is free
    int iHandOverClass(ENGINE::Task* pConsumer, ENGINE::Task* pProducer);

    // true: a next phase was pending; the job's task was reset for it (as
    // ListedJob[].scheduleNextPhase does) and the caller schedules the task
    bool bTakePendingNextPhase(ENGINE::Task* pTask);       // called with pTask locked
  }
}

#endif
