/*============================================================================*/
/* SchedStats -- node-wide counters of the coordination work of the engine:   */
/* tasks created, tasks scheduled, task transitions, threads put to sleep and */
/* woken, write-lock collisions and spins. Printed with the <phaseTimes>      */
/* marks as a "[sched]" trace line, so the coordination cost of one query is  */
/* the difference between two marks (scripts/phase_times.py).                 */
/* Relaxed atomics: one uncontended add each, no ordering.                    */
/*============================================================================*/
#ifndef _BASE_SCHEDSTATS_HPP_
#define _BASE_SCHEDSTATS_HPP_

#include <atomic>
#include <cstdint>

namespace SCHEDSTATS {

enum eCounter {
  SS_TASKS_SPAWNED,       // operator tasks created for a pipeline (Op::vSpawnTask)
  SS_TASKS_SCHEDULED,     // Scheduler::vScheduleTask calls
  SS_HANDED_TO_IDLE,      // ... of which handed straight to an idle thread (a wake-up)
  SS_APPENDED_READY,      // ... of which appended to the ready queue
  SS_TR_BIDE_OPERAND,     // transitions: task waits for an operand
  SS_TR_BIDE_PAGEIN,
  SS_TR_HIBERNATE,
  SS_TR_RETIRE,           // task finished
  SS_TR_SLEEP,
  SS_TR_WAIT_RESUME,
  SS_TR_YIELD,            // task yields to others
  SS_THREAD_SLEEPS,       // a general thread found no work and slept on its mutex
  SS_LOCK_COLLISIONS,     // write-lock grabs that found the lock held
  SS_LOCK_SPINS,          // turns of the spin loop on a held write lock
  SS_YIELD_WAIT,          // [task].yield: a task polling for a state (op__pipelineJobWait, ...)
  SS_YIELD_OPLOOP,        // [task].yield_opLoop: operator loop gives the thread away every n operands
  SS_INLINE_RUNS,         // biding task run at once on the producer's thread (no scheduling)
  SS_INLINE_MARKER,       // ... of which for a marker
  SS_INLINE_MOVE,         // ... for data, consumer only moves it on (send, consume)
  SS_INLINE_WORK,         // ... for data, consumer is the stage's code, no thread was free
  SS_INLINE_HANDED,       // data for the stage's code scheduled instead: a thread was free
  SS_COUNT
};

inline std::atomic<uint64_t> g_aCount[SS_COUNT];

inline void vInc(eCounter eWhich, uint64_t n = 1)
{
  g_aCount[eWhich].fetch_add(n, std::memory_order_relaxed);
}

inline uint64_t nGet(eCounter eWhich)
{
  return g_aCount[eWhich].load(std::memory_order_relaxed);
}

} // namespace SCHEDSTATS

#endif
