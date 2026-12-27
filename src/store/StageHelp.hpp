/*============================================================================*/
/* StageHelp.hpp -- idle threads help with the work of a stage                */
/*============================================================================*/
#pragma once

#include <atomic>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <vector>

#include "ClangDynamic.h"
#include "EntWrk.hpp"
#include "Tub.hpp"
#include "Pot.hpp"
#include "Dynamic.hpp"
#include "Task.hpp"

// A stage of a partition is run by one thread. While it goes through a list of
// pieces that do not depend on each other (the buffers of a table that a hash
// join scans), hardware threads that have nothing to run take pieces of the
// same list. See doc/design/stage-helpers.md.
namespace STORE
{
  struct StageHelp
  {
    // the pieces: taken one after the other by whoever is free
    std::atomic<i8> iNext{0};
    std::atomic<i8> nPieces{0};
    i8 nMinEach = 2;      // a helper comes when so many pieces are left for each thread
    i8 nMaxIn = 64;       // and no more than so many at a time

    // what a helper runs, on its own thread, until the pieces are gone or
    // bMustLeave says so. It must not throw.
    void (*fRun)(StageHelp* pHelp) = nullptr;
    void* aContext = nullptr;

    // what the helpers did (oLock)
    std::mutex oLock;
    std::condition_variable oDone;
    std::atomic<i8> nIn{0};  // helpers at work
    i8 nCame = 0;         // helpers that have come
    i8 nNs = 0;           // their time
    bool bClosed = false; // nobody comes any more

    i8 iTake(void) { return iNext.fetch_add(1, std::memory_order_relaxed); }

    // the owner: ask for help, do its own share, then wait for those who came
    void vOpen(void);
    void vCloseAndWait(void);
  };

  // What a helper needs to run the generated code of a stage: a Dynamic_T like
  // the owner's with work areas, groups, tub and pot of its own. The layout of
  // the rows it makes is the owner's.
  struct HelperState
  {
    EntWrk oEntWrkT, oEntWrkJ, oEntWrkPL;
    Dynamic* pDynamic = nullptr;
    Dynamic_T* aT = nullptr;
    Tub* pTub = nullptr;
    Pot* pPot = nullptr;
    // the rests of its DECIMAL sums (MathMacros.h keeps them by thread; the
    // state may go on in another one)
    char aRest[4096] = {0};
    // what it has run so far (StageArrivals::vHelp)
    i8 nRows = 0;
    i8 nNs = 0;

    HelperState(Dynamic_T* aOwner, LogicUnit* pLogicUnit);
   ~HelperState();
    void vRest(bool bSave);
    // the full buffers (bAll: every buffer) it has made go to the given lists
    void vTakeOutput(bool bAll, std::vector<DataBuffer*>& rvTub, std::vector<std::pair<i8, DataBuffer*>>& rvPot);
  };

  // The buffers that arrive at a stage, handed on to helpers (doc/design/
  // stage-helpers.md): the owner keeps taking buffers from its input; it puts
  // them in the queue here while helpers come for them and runs the others
  // itself. At the end of its rows it empties the queue, waits, and takes over
  // the rows and the groups the helpers made.
  struct StageArrivals : public StageHelp
  {
    Dynamic_T* aOwner;
    LogicUnit* pLogicUnit;
    Task* pTask;
    std::condition_variable oWork;
    // under oLock:
    std::deque<DataBuffer*> xQueue;
    std::vector<HelperState*> vpIdle;       // states no helper uses now
    std::vector<HelperState*> vpAll;
    std::vector<DataBuffer*> vpTub;         // full buffers for the owner's tub
    std::vector<std::pair<i8, DataBuffer*>> vPot;
    i8 iErrorCode;

    StageArrivals(Dynamic_T* aOwner, LogicUnit* pLogicUnit);
   ~StageArrivals();
    bool bTake(DataBuffer* pDataBuffer);    // taken: a helper runs it and frees it
    void vCollect(void);                    // the owner takes the full buffers over
    void vFinish(void);                     // the rest of the queue, and everything the helpers made
    static void vHelp(StageHelp* pHelp);
  };

  // the groups that are complete after the rows of one table buffer leave
  // (IndexTree.cpp)
  bool bGbyEarly(void* aDynamicT, void* pBuffer, bool (*afEos)(void*));
  bool bGbyNew(void* aDynamicT, bool (*afEos)(void*));

  namespace STAGEHELP
  {
    i8   nThreads(void);         // the hardware threads the node may keep busy
    bool bOn(void);              // SE_STAGE_HELPERS=0: nobody helps
    void vBusy(i8 iBy);          // a thread begins (1) or ends (-1) the code of a stage
    bool bMustLeave(void);       // more threads are at work than the machine has: a helper goes
    bool bRoom(void);            // fewer threads are at work than the machine has
    // the label of a stage that takes no help: a helper found that merging its
    // groups costs what helpers save. It holds for every partition of the node
    // and for later runs of the same code on the same data.
    bool bLabelled(Dynamic_T* aDynamicT);
    bool bLabel(Dynamic_T* aDynamicT);      // true: it had none
    void vSetBuffer(Dynamic_T* aDynamicT, DataBuffer* pDataBuffer);   // the input of a handler
  }
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
