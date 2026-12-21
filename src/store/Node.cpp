/*============================================================================*/
/* Node.cpp -- Node                                                           */
/*============================================================================*/

#include "BASE.h"

#include "Node.hpp"
#include "SP_Node.hpp"
#include "TagConstants.h"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE,Node,CN_NODE)
__aNewFunction(Node,CN_NODE)
__vDeleteFunction(Node,CN_NODE)
__aFooterFunction(Node)


/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Node::Node(i8 iNodeId, Stz* szNodeNm, i8 nPtnsInNode,
           Stz* szIpAddr, i8 iPortNo, i8 iPortNoWL, Stz* szRegionNm)
: Object(CN_NODE)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
    
  m_iNodeId     = iNodeId;
  m_sNodeNm     = szNodeNm;
  m_nPtnsInNode = nPtnsInNode;
  m_sIPAddr     = szIpAddr;
  m_iPortNo     = iPortNo;
  m_iPortNoWL   = iPortNoWL;
  m_nRetry      = C_MAX_CONN_RETRIES;
  
  m_eState      = NS_INACTIVE;
  
  m_pRecvSocket = nullptr;
  m_pSendSocket = nullptr;
  
  m_qRegionSize  = C_UNKNOWN;
  m_qFreeSpace   = C_UNKNOWN;
  m_qFreePercent = C_UNKNOWN;

  Heartbeat xHeartbeat;
  MemLib::vZero(&xHeartbeat,sizeof(xHeartbeat),CN_NODE);
  strcpy(xHeartbeat.m_acRegionName, szRegionNm->azChar());

  m_atmHeartbeat.store(xHeartbeat,std::memory_order_release);
  //MemLib::vZero(&m_xHeartbeat,sizeof(m_xHeartbeat),CN_NODE);

  m_iNodeStatus = 0;
  m_iPrevUserUsec = 0;
  //m_sStartCmd = " "_Stz;
  
  _checkInitialised_(CN_NODE);
  
  _postcondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Node::~Node(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* dump                                                                       */
/*----------------------------------------------------------------------------*/
void Node::vDump(eCN eClass, Object* pObject, Stz* aTab)
{
  UNUSED(eClass);
  UNUSED(aTab);

  Node* pNode = _pNode(pObject);

  vTrace("no %lld prev %p next %p\n"_Stz,
         pNode->m_iPortNo,
         pNode->pPrevItem(),
         pNode->pNextItem());
}

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* print distributed state vector                                             */
/*----------------------------------------------------------------------------*/
void Node::vDsv(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  vTrace("  [%lld] Node %s : ptnsInNode %d IPAddr %s portNo %lld %s\n"_Stz,
         m_iNodeId,
         m_sNodeNm.szStz(),
         m_nPtnsInNode,
         m_sIPAddr.szStz(),
         m_iPortNo,
         aNS[m_eState]);
}


/*----------------------------------------------------------------------------*/
/* get dump info                                                              */
/*----------------------------------------------------------------------------*/
s16KB Node::szDumpInfo(s16KB szBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  szBuffer.vCatSprint("    [%lld] Node %s : ptnsInNode %d IPAddr %s portNo %lld %s\n"_Stz,
         m_iNodeId,
         m_sNodeNm.szStz(),
                      m_nPtnsInNode,
         m_sIPAddr.szStz(),
         m_iPortNo,
         aNS[m_eState]);

  return szBuffer;
}

/*----------------------------------------------------------------------------*/
/* get known free percent                                                     */
/*----------------------------------------------------------------------------*/
i8 Node::qFreePercent(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_qFreePercent;
}

/*----------------------------------------------------------------------------*/
/* set known free percent                                                     */
/*----------------------------------------------------------------------------*/
void Node::vFreePercent(i8 qFreePercent)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_qFreePercent = qFreePercent;
}

/*----------------------------------------------------------------------------*/
/* get known free space                                                       */
/*----------------------------------------------------------------------------*/
i8 Node::qFreeSpace(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_qFreeSpace;
}

/*----------------------------------------------------------------------------*/
/* set known free space                                                       */
/*----------------------------------------------------------------------------*/
void Node::vFreeSpace(i8 qFreeSpace)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_qFreeSpace = qFreeSpace;
}

/*----------------------------------------------------------------------------*/
/* get heartbeat                                                              */
/*----------------------------------------------------------------------------*/
Heartbeat Node::xGetHeartbeat(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  Heartbeat tempHeartbeat = m_atmHeartbeat.load(std::memory_order_relaxed);
  return tempHeartbeat;
}

/*----------------------------------------------------------------------------*/
/* get node status                                                            */
/*----------------------------------------------------------------------------*/
i1 Node::iGetNodeStatus(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  return m_iNodeStatus;
}

/*----------------------------------------------------------------------------*/
/* get saved pid from heartbeat                                               */
/*----------------------------------------------------------------------------*/
i8   Node::iGetPid(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  Heartbeat tempHeartbeat = m_atmHeartbeat.load(std::memory_order_relaxed);
  return (tempHeartbeat.m_iPid);
}

/*----------------------------------------------------------------------------*/
/* get previous saved user usec                                               */
/*----------------------------------------------------------------------------*/
i8 Node::iGetPrevUserUsec(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  return m_iPrevUserUsec;
}

/*----------------------------------------------------------------------------*/
/* get node IP                                                                */
/*----------------------------------------------------------------------------*/
Stz* Node::szIPAddr(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_sIPAddr;
}

/*----------------------------------------------------------------------------*/
/* get node id                                                                */
/*----------------------------------------------------------------------------*/
i8 Node::iNodeId(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_iNodeId;
}

/*----------------------------------------------------------------------------*/
/* set node id                                                               */
/*----------------------------------------------------------------------------*/
void Node::vNodeId(i8 iNodeId)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_iNodeId = iNodeId;
}

/*----------------------------------------------------------------------------*/
/* get node name                                                              */
/*----------------------------------------------------------------------------*/
Stz* Node::szNodeNm(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_sNodeNm;
}

/*----------------------------------------------------------------------------*/
/* get node internal port number                                              */
/*----------------------------------------------------------------------------*/
i8 Node::iPortNo(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_iPortNo;
}

/*----------------------------------------------------------------------------*/
/* get node wireline port number                                              */
/*----------------------------------------------------------------------------*/
i8 Node::iPortNoWL(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  return m_iPortNoWL;
}

/*----------------------------------------------------------------------------*/
/* get degree of parallelism                                                  */
/*----------------------------------------------------------------------------*/
i8 Node::nPtnsInNode(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_nPtnsInNode;
}

/*----------------------------------------------------------------------------*/
/* set heartbeat                                                              */
/*----------------------------------------------------------------------------*/
void Node::vPutHeartbeat(const Heartbeat& xHeartbeat)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  Heartbeat tempHeartbeat = m_atmHeartbeat.load(std::memory_order_relaxed);
  MemLib::vCopy((byte*)&tempHeartbeat,(byte*)&xHeartbeat,sizeof(tempHeartbeat),CN_NODE);
  m_atmHeartbeat.store(tempHeartbeat, std::memory_order_release);
  //MemLib::vCopy((byte*)&m_xHeartbeat,(byte*)&xHeartbeat,sizeof(m_xHeartbeat),CN_NODE);
  //m_xHeartbeat.m_iSincePosixEpoch = xHeartbeat.m_iSincePosixEpoch;
}

/*----------------------------------------------------------------------------*/
/* get recv socket from node                                                  */
/*----------------------------------------------------------------------------*/
Socket* Node::pRecvSocket(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_pRecvSocket;
}

/*----------------------------------------------------------------------------*/
/* set recv socket for node                                                   */
/*----------------------------------------------------------------------------*/
void Node::vRecvSocket(Socket* pSocket)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_pRecvSocket = pSocket;
  
  if (AM::TRACE::bVerbose(C_VB_NODE)) {
    SP_Node spNode;
    vTrace("Node RecvSocket: %s\n"_Stz,spNode.sz(this));
  }

}

/*----------------------------------------------------------------------------*/
/* get region name                                                            */
/*----------------------------------------------------------------------------*/
Stz* Node::szRegionNm(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_sRegionNm;
}

/*----------------------------------------------------------------------------*/
/* get known region size                                                      */
/*----------------------------------------------------------------------------*/
i8 Node::qRegionSize(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_qRegionSize;
}

/*----------------------------------------------------------------------------*/
/* set known region size                                                      */
/*----------------------------------------------------------------------------*/
void Node::vRegionSize(i8 qRegionSize)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_qRegionSize = qRegionSize;
}

/*----------------------------------------------------------------------------*/
/* set known region size                                                      */
/*----------------------------------------------------------------------------*/
i8 Node::iRetry(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  return m_nRetry;
}

/*----------------------------------------------------------------------------*/
/* set known region size                                                      */
/*----------------------------------------------------------------------------*/
void Node::vRetryDecrement()
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);

  if(m_nRetry > 0)
    m_nRetry--;
}

/*----------------------------------------------------------------------------*/
/* get send socket from node                                                  */
/*----------------------------------------------------------------------------*/
Socket* Node::pSendSocket(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  //if (!m_pSendSocket) vThreadCallStackDump();
  return m_pSendSocket;
}

/*----------------------------------------------------------------------------*/
/* set send socket for node                                                   */
/*----------------------------------------------------------------------------*/
void Node::vSendSocket(Socket* pSocket)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_pSendSocket = pSocket;
  
  if (AM::TRACE::bVerbose(C_VB_NODE)) {
    SP_Node spNode;
    vTrace("Node: SendSocket Node: %s\n"_Stz,spNode.sz(this));
  }
}

/*----------------------------------------------------------------------------*/
/* set node status                                                            */
/*----------------------------------------------------------------------------*/
void Node::vSetNodeStatus(i1 iStatus)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  m_iNodeStatus = iStatus;
}

/*----------------------------------------------------------------------------*/
/* set to save user usec                                                      */
/*----------------------------------------------------------------------------*/
void   Node::vSetPrevUserUsec(i8 iUsec)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  m_iPrevUserUsec = iUsec;
}

/*----------------------------------------------------------------------------*/
/* set to save start node cmd                                                 */
/*----------------------------------------------------------------------------*/
void   Node::vSetStartCmd(Stz* pCmd)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  (void) pCmd;
  //m_sStartCmd.vCopy(pCmd);
}

/*----------------------------------------------------------------------------*/
/* get node state                                                             */
/*----------------------------------------------------------------------------*/
eNS Node::eState(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  return m_eState;
}

/*----------------------------------------------------------------------------*/
/* set node state                                                             */
/*----------------------------------------------------------------------------*/
void Node::vState(eNS eState)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_NODE,_FOOTER_);
  
  m_eState = eState;
  
  if (AM::TRACE::bVerbose(C_VB_NODE)) {
    SP_Node spNode;
    vTrace("Node State: %s\n"_Stz,spNode.sz(this));
  }

}

/*----------------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* compare two nodes by their nodeNm                                          */
/*----------------------------------------------------------------------------*/
bool STORE::bNodeCompare(void* aNodeInsert, void* aNodeCursor, bool& bMatch)
{
  Node* pNodeInsert = _pNode(aNodeInsert);
  Node* pNodeCursor = _pNode(aNodeCursor);
    
  if (! pNodeCursor)
    return false;
  
  // do the node names match?
  if (pNodeInsert->szNodeNm()->bEqual(pNodeCursor->szNodeNm()))
    bMatch = true;
  else
    bMatch = false;
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // is this node being inserted lexicography after the cursor?
  
  if (pNodeInsert->szNodeNm()->bGreater(pNodeCursor->szNodeNm()))
    return true;
  else
    return false;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/

/*----------------------------------------------------------------------------*/
/*-- Data connections ---------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
// Everything a node sent to another went through one socket, under one lock,
// and was received and handed on by one receiver thread on the other side.
// At TPC-H SF100 on two machines of 24 partitions the 24 partition threads of
// a machine took turns at that socket: 3.4 GB of Q9 crossed in 3.1 s (about
// 0.55 GB/s each way on an 18.75 Gbit link) while every partition thread was
// busy outside the query's handlers.
//
// A node now also opens C_n data connections to every other node, after the
// first one. They are answered like the first (the answer demon reads the
// node's name and starts a receiver for each). A buffer or marker sent by a
// stage of partition streams goes through the data connection of its
// partition (Parcel::vSendParcelViaSocket), so what one partition sends
// still arrives in the order it was sent. Everything else stays on the first
// connection. Environment SE_DATA_SOCKETS: how many (default one a partition of
// a node, at most 32; 0: none).
#include "Socket.hpp"
#include <mutex>
#include <deque>
#include <vector>
#include <stdlib.h>

namespace {
  const i8 C_MAX_NODES = 256;
  const i8 C_MAX_CONNS = 32;

  struct NodeConns {
    Socket* apSend[C_MAX_CONNS] = {};
    std::atomic<i8> nSend{0};
    std::atomic<i8> nAttempts{0};
    std::vector<Socket*> apRecv;           // the extra receive sockets (closed with the node)
    std::deque<Socket*>  apUnclaimed;      // answered, their receiver has not started yet
  };
  NodeConns gaxConns[C_MAX_NODES];
  std::atomic<bool> gbWantedSinceAsked{false};

  std::mutex goConnsLock;
  // (node ids are not small numbers: a slot is given to a node id when it is first asked for)
  std::atomic<i8> gaiSlotNode[C_MAX_NODES];
  std::atomic<i8> gnSlots{0};

  NodeConns* pConns(i8 iNodeId)
  {
    i8 n = gnSlots;
    for (i8 i = 0; i < n; i++)
      if (gaiSlotNode[i] == iNodeId)
        return &gaxConns[i];
    std::lock_guard<std::mutex> oGuard(goConnsLock);
    n = gnSlots;
    for (i8 i = 0; i < n; i++)
      if (gaiSlotNode[i] == iNodeId)
        return &gaxConns[i];
    if (n >= C_MAX_NODES)
      return nullptr;
    gaiSlotNode[n] = iNodeId;
    gnSlots = n + 1;
    return &gaxConns[n];
  }
}

i8 STORE::DATACONN::nWanted(void)
{
  // SE_DATA_SOCKETS when it is set (0: none). Else one a partition of a node:
  // every partition thread then has a connection of its own to each node and
  // waits for no other at the socket. (TPC-H Q9 at SF100 on two machines of
  // 24 partitions, 2026-12-21: 5.63 s with none, 3.79 s with 8, 3.22 s with
  // 16; with 8 the stacks showed 13 to 18 threads of a machine waiting for
  // the lock of a socket and 4 sending.) The number is fixed once it is known:
  // the connection of a partition must not change while a query runs.
  static std::atomic<i8> gn{-1};
  i8 n = gn;
  if (n >= 0)
    return n;
  const char* az = getenv("SE_DATA_SOCKETS");
  i8 v = az && *az ? atoll(az) : AM::PTNMAP::nPtnsPerNode();
  if (! (az && *az) && v <= 0)
    return 0;                       // the partitions are not known yet: asked again later
  n = v < 0 ? 0 : (v > C_MAX_CONNS ? C_MAX_CONNS : v);
  i8 iNone = -1;
  gn.compare_exchange_strong(iNone, n);
  return gn;
}

bool STORE::DATACONN::bWanted(Node* pNode)
{
  NodeConns* pC = pNode ? pConns(pNode->iNodeId()) : nullptr;
  if (! pC || ! nWanted() || ! pNode->pSendSocket() || pNode->iNodeId() == AM::NODE::iThisNodeId())
    return false;
  if (pC->nSend >= nWanted())
    return false;
  // (a node that refuses is not asked for ever: the first connection is what the grid needs)
  if (pC->nAttempts++ >= 4 * nWanted()) {
    if (pC->nAttempts == 4 * nWanted() + 1)
      vTrace("data connections to node %lld: %lld of %lld after %lld attempts, no more are tried\n"_Stz, (long long) pNode->iNodeId(),
             (long long) pC->nSend, (long long) nWanted(), (long long) (4 * nWanted()));
    return false;
  }
  gbWantedSinceAsked = true;
  return true;
}

bool STORE::DATACONN::bAnyWanted(void)
{
  // (was one asked for since the last call? the connector then comes back sooner)
  return gbWantedSinceAsked.exchange(false);
}

void STORE::DATACONN::vSendSocketAdd(Node* pNode, Socket* pSocket)
{
  NodeConns* pC = pNode ? pConns(pNode->iNodeId()) : nullptr;
  if (! pC || ! pSocket)
    return;
  std::lock_guard<std::mutex> oGuard(goConnsLock);
  i8 n = pC->nSend;
  if (n >= C_MAX_CONNS)
    return;
  pC->apSend[n] = pSocket;
  pC->nSend = n + 1;            // (the slot is written before the count: readers take no lock)
  vTrace("data connection %lld of %lld to node %lld\n"_Stz, (long long) (n + 1), (long long) nWanted(), (long long) pNode->iNodeId());
}

bool STORE::DATACONN::bReady(i8 iNodeId)
{
  NodeConns* pC = pConns(iNodeId);
  return pC && nWanted() > 0 && pC->nSend >= nWanted();
}

Socket* STORE::DATACONN::pSendSocket(i8 iNodeId, i8 iChannel)
{
  NodeConns* pC = pConns(iNodeId);
  i8 n = pC ? (i8) pC->nSend : 0;
  if (n < 1 || n < nWanted())
    return nullptr;
  return pC->apSend[(iChannel < 0 ? -iChannel : iChannel) % n];
}

void STORE::DATACONN::vRecvSocketArrived(Node* pNode, Socket* pSocket, bool bExtra)
{
  NodeConns* pC = pNode ? pConns(pNode->iNodeId()) : nullptr;
  if (! pC || ! pSocket)
    return;
  std::lock_guard<std::mutex> oGuard(goConnsLock);
  if (bExtra)
    pC->apRecv.push_back(pSocket);
  if (bExtra)
    vTrace("data connection %lld from node %lld answered\n"_Stz, (long long) pC->apRecv.size(), (long long) pNode->iNodeId());
  pC->apUnclaimed.push_back(pSocket);
}

Socket* STORE::DATACONN::pRecvSocketClaim(Node* pNode)
{
  NodeConns* pC = pNode ? pConns(pNode->iNodeId()) : nullptr;
  if (pC) {
    std::lock_guard<std::mutex> oGuard(goConnsLock);
    if (! pC->apUnclaimed.empty()) {
      Socket* pSocket = pC->apUnclaimed.front();
      pC->apUnclaimed.pop_front();
      return pSocket;
    }
  }
  return pNode ? pNode->pRecvSocket() : nullptr;
}

void STORE::DATACONN::vClose(Node* pNode)
{
  NodeConns* pC = pNode ? pConns(pNode->iNodeId()) : nullptr;
  if (! pC)
    return;
  std::vector<Socket*> apClose;
  {
    std::lock_guard<std::mutex> oGuard(goConnsLock);
    i8 n = pC->nSend;
    pC->nSend = 0;
    pC->nAttempts = 0;
    for (i8 i = 0; i < n; i++) {
      apClose.push_back(pC->apSend[i]);
      pC->apSend[i] = nullptr;
    }
    apClose.insert(apClose.end(), pC->apRecv.begin(), pC->apRecv.end());
    pC->apRecv.clear();
    pC->apUnclaimed.clear();
  }
  // closed, not deleted: a sender or the receiver of the connection may still
  // hold it (it then sees the socket closed)
  for (Socket* pSocket : apClose) {
    SysCall oSysCall;
    if (pSocket && pSocket->bIsOpen())
      pSocket->bClose(oSysCall);
  }
}
