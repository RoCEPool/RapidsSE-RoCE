/*============================================================================*/
/* socket.cpp - tcp/ip sockets                                                */
/*============================================================================*/

#include "BASE.h"

#include "Socket.hpp"
#include "WirePack.hpp"
#include "Resources.hpp"
#include "Marker.hpp"
#include "AM.hpp"
#include "ExtendedText.hpp"

#include <arpa/inet.h>
#include "Job.hpp"
#include "CmdLineArgs.hpp"
#include "WlpHeader.hpp"
#include "PayloadObj.hpp"

extern Stz* C_LOOPBACK_IP;

Atomic gixSocket;

extern SizeHeap  gxaSizeHeap[];
extern CmdLineArgs  gxCmdLineArgs;

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(BASE,Socket,CN_SOCKET)
__aNewFunction(Socket,CN_SOCKET)
__vDeleteFunction(Socket,CN_SOCKET)
__aFooterFunction(Socket)

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Socket::Socket(Object* pIsFor, int iSocketId, Port* pFromPort, bool bNoClose)
    : Port(pIsFor,iSocketId, pFromPort)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  m_pReceivedObject = nullptr;

  MemLib::vZero(m_caObjectHeader,sizeof(m_caObjectHeader),CN_SOCKET);
  m_aHeader = (Header*) & m_caObjectHeader[0];
  m_pObject = reinterpret_cast<Object*>(m_aHeader);
  m_pWlpHeader = (WLP::WlpHeader*) & m_caObjectHeader[0];

  m_aLowBuff   = MemLib::aMallocBlock(C_SIZE_POOL_BUFFER);
  m_pRejectJob = new RejectJob;

  m_bNoClose = bNoClose;

  _checkInitialised_(CN_SOCKET);

  ++ gixSocket;


  _postcondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Socket::Socket(Object* pIsFor, int iSocketId)
: Port(pIsFor,iSocketId)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  
  m_pReceivedObject = nullptr;
  
  MemLib::vZero(m_caObjectHeader,sizeof(m_caObjectHeader),CN_SOCKET);
  m_aHeader = (Header*) & m_caObjectHeader[0];
  m_pObject = reinterpret_cast<Object*>(m_aHeader);
  m_pWlpHeader = (WLP::WlpHeader*) & m_caObjectHeader[0];

  m_aLowBuff   = MemLib::aMallocBlock(C_SIZE_POOL_BUFFER);
  m_pRejectJob = new RejectJob;

  m_bNoClose = false;

  _checkInitialised_(CN_SOCKET);
  
  ++ gixSocket;

  
  _postcondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Socket::~Socket(void) noexcept(false)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  delete m_pRejectJob;
  m_pRejectJob = nullptr;
  
  MemLib::vFreeBlock(m_aLowBuff,C_SIZE_POOL_BUFFER);
  m_aLowBuff = nullptr;

  delete m_pReceivedObject;
  m_pReceivedObject = nullptr;

  if (m_bNoClose) {
    m_iSocketFd = C_UNKNOWN;
  }
  
  -- gixSocket;
  
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/


/*----------------------------------------------------------------------------*/
/* repair the socket                                                          */
/*----------------------------------------------------------------------------*/
void Socket::vRepair(Object* pObject)
{
  _static_

  SysCall oSysCall;

  Socket* pSocket = _pSocket(pObject);

  if (pSocket->bIsOpen() && !pSocket->m_bNoClose) {
    pSocket->bClose(oSysCall);
  }

  delete pSocket;
}

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/* ---------------------------------------------------------------------------*/
/* get received object                                                        */
/*----------------------------------------------------------------------------*/
Object* Socket::pReceivedObject(void)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  
  return m_pReceivedObject;
}

/*----------------------------------------------------------------------------*/
/* set received object                                                        */
/*----------------------------------------------------------------------------*/
void Socket::vReceivedObject(Object* pReceivedObject)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  
  m_pReceivedObject = pReceivedObject;
}

/*----------------------------------------------------------------------------*/
/* recv next object from this socket                                          */
/*----------------------------------------------------------------------------*/
Object* Socket::pRecvObject(void)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  
  RASSERT(! pReceivedObject());

//  static i8 nPipeline = 0;
//  bool bLowMem = false;

  m_pObject->vSetWasReceived(true);
  m_pObject->vSetPostRecvRun(false);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive the header of the next object
    
  if (! bHeaderRecv()) {
    return nullptr;
  }

  eCN eClass = m_pObject->eGetClassNo();

//  SP_Header spHeader;
//  vTrace("%lld: vSocketRecvObject: Header %s\n"_Stz,
//         AM::iThisNodeId(),
//         spHeader.sz(aHeader));
  

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // HACK : To simulate lowMemory
  //  if (eClass == CN_JOB) {
  //    nPipeline++;
  //    if (nPipeline == gxCmdLineArgs.m_xSysArgs.m_iSocketLowMem)
  //      bLowMem = true;
  //  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive object body

  try {

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // HACK : To simulate lowMemory
    //nPipeline++;
    //if (nPipeline == gxCmdLineArgs.m_xSysArgs.m_iSocketLowMem)
    //  THROW_LOWMEMORY();

    Object *pReceivedObject = pObjectRecv(eClass);
    if ( !pReceivedObject ) {
      return nullptr;
    }

    try {
      pReceivedObject->vRunPostRecv();
    }
    catch (LowMemory& xLowMemory) {

      // received the object but was unable to execute postRecv

      //
      // RunPostRecv can get lowMemory only for JOB
      //

      // no other objects received allocate memory in postRecv functions
      // to handle when this changes

      RASSERT(eClass == CN_JOB);
      Job *pJob = _pJob(pReceivedObject);
      vTrace("Recvd Job %s : Unable to execute postRecv (lowmem)\n"_Stz, Job::szJobNm(pJob));

      // execute the 2PC commands directly for job received/ send reject
      vJobRecv_lowmem(pJob);

      // delete the job
      delete pJob;

      vSuccess(true);
      return nullptr;
    }

    vSuccess(true);
    return pReceivedObject;
  }
  catch (LowMemory& xLowMemory) {
    // fall thru
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive and discard the body of the object (low memory condition)

  Object* pReceivedObject = pObjectRecv_lowmem(eClass);
  RASSERT(! pReceivedObject);

  vSuccess(true);
  
  return pReceivedObject;
}

/*----------------------------------------------------------------------------*/
/* recv next wireline message from this socket                                */
/*----------------------------------------------------------------------------*/
Object* Socket::pRecvWLMsg(eEC& eErrorCode, String* psErrStr)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  RASSERT(! pReceivedObject());
  ASSERT(psErrStr);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive the header of the next wireline message

  if (! bWLHeaderRecv()) {
    return nullptr;
  }

  i8 iMsgSize = m_pWlpHeader->iMsgSize();

  if (iMsgSize > WLP::PayloadObj::C_MAX_PAYLOAD_BYTES) {
    // Handle the case where the size of the message is larger than can be accepted.
    // We're not going to try to clear the remaining bytes on the socket and keep it
    // alive as the payload size in the header may be incorrect. Better to just send
    // the client an error message and then disconnect them.
    s256 sClientAddr;
    if (nullptr == inet_ntop(this->m_xClientAddr.sin_family,
                             &(this->m_xClientAddr.sin_addr),
                             sClientAddr.azChar(),
                             sClientAddr.nAreaBytes())) {
      sClientAddr.vSprint("[inet_ntop error]: %s"_Stz, strerror(errno));
    }

    vTrace("Invalid message received from client on %s:%lld. Message too big (size = %lld).\n"_Stz,
           sClientAddr.szStz(),
           ntohs(this->m_xClientAddr.sin_port),
           iMsgSize);

    vSuccess(false);
    eErrorCode = EC_WL_MSG_TOO_BIG;
    psErrStr->vSprint("Max message size of %lld bytes. Received message is %lld bytes."_Stz,
                      WLP::PayloadObj::C_MAX_PAYLOAD_BYTES,
                      iMsgSize);

    return nullptr;
  }


  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive object body

  try {
    Object* pReceivedObject = pWLMsgRecv();
    if ( !pReceivedObject ) {
      return nullptr;
    }

    vSuccess(true);
    return pReceivedObject;
  }
  catch (LowMemory xLowMemory) {
    // fall thru
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive and discard the body of the object (low memory condition)
  // TODO: This should result in a wireline error message being sent back
  //       to the user. We shouldn't just ignore their message.
  Object* pReceivedObject = pWLMsgRecv_lowmem();
  RASSERT(! pReceivedObject);

  vSuccess(true);

  return pReceivedObject;
}

/*----------------------------------------------------------------------------*/
/* send an object                                                             */
/*----------------------------------------------------------------------------*/
bool Socket::bSendObject(Object* pObject, SysCall& roSysCall, eSY eSendWhy)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  roSysCall.vClear();

  eCN eClass = pObject->eGetClassNo();
  i8 nBytes = gxaSizeHeap[eClass].m_nClassSize;

  // All objects being serialised should have a post receive function, even if empty.
  // This is to force us to understand if there are any member objects that need to
  // be handled.
  fpPOSTFN* fpPostRecvFn = gxaSizeHeap[eClass].m_fpPostRecvFn;
  RASSERT(fpPostRecvFn);

  // The custom serialise and send function for a given class
  fpSENDFN* fpObjSendFn = gxaSizeHeap[eClass].m_fpObjSendFn;

  bool bResult;
  i8 nPdsFront = 0, iPdsBack = 0;

  // Most objects sent do not require any special serialisation, so we
  // can simply send their raw bytes. Other objects are more complicated
  // than that. So if an object defines an ObjSend function then we will call
  // this and the object is responsible for its own serialisation and sending
  // across the socket.
  if (fpObjSendFn) {
    // Custom serialise and send
    bResult = fpObjSendFn(this, pObject, roSysCall);

  } else if (CN_PDS == eClass && Pds::bLiveParts(pObject, &nPdsFront, &iPdsBack)) {
    // a row buffer: only the parts that hold something, packed (bPdsRecv)
    bResult = bPdsSend(pObject,nPdsFront,iPdsBack,roSysCall);
  } else if (gxLiveParts.eClass == (int) eClass) {
    // a stream definition: its header, then which parts follow (3 pairs of
    // offset and length, the count first; 0: all of it), then the parts
    // (bLivePartsRecv)
    i8 anHow[7] = { 0, 0, 0, 0, 0, 0, 0 };
    anHow[0] = gxLiveParts.fpParts(pObject,&anHow[1],&anHow[4]);
    i8 nHeader = (i8) sizeof(Object);
    bResult = bBytesSend(pObject,nHeader,roSysCall) && bBytesSend(anHow,sizeof(anHow),roSysCall);
    if (bResult && anHow[0] <= 0)
      bResult = bBytesSend(aAdd<void*>(pObject,nHeader),nBytes - nHeader,roSysCall);
    for (i8 i_Part = 0; bResult && i_Part < anHow[0]; i_Part++) {
      i8 iFrom = anHow[1 + i_Part], nLen = anHow[4 + i_Part];
      if (0 == i_Part) { iFrom += nHeader; nLen -= nHeader; }
      bResult = bBytesSend(aAdd<void*>(pObject,iFrom),nLen,roSysCall);
    }
  } else {
    // By default, just send the bytes of the object
    bResult = bBytesSend(pObject,nBytes,roSysCall);
  }

  if (bResult) {
    m_pTotup->vAdd(eClass,nBytes);
    m_pWhyTot->vAdd(eSendWhy,nBytes);
  }

  return bResult;
}

/*----------------------------------------------------------------------------*/
/* send an ascii string                                                       */
/*----------------------------------------------------------------------------*/
bool Socket::bSendStr(String* pStr, SysCall& roSysCall, bool bIncNullTerminator)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  ASSERT(pStr);
  ASSERT(pStr->nLength() > 0);

  roSysCall.vClear();

  i8 nBytes = pStr->nLength() + (bIncNullTerminator ? 1 : 0);

  bool bResult = bBytesSend(pStr->azStr(), nBytes,roSysCall);

  if (bResult) {
    m_pTotup->vAdd(CN_PAYLOADOBJ,nBytes);
    m_pWhyTot->vAdd(SY_NONE,nBytes);
  }

  return bResult;
}

/*----------------------------------------------------------------------------*/
/* send an object                                                             */
/*----------------------------------------------------------------------------*/
bool Socket::bSendWLMsg(WLP::PayloadObj* pPayloadObj, SysCall& roSysCall, eSY eSendWhy)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  ASSERT(pPayloadObj->eGetClassNo() == CN_PAYLOADOBJ);

  roSysCall.vClear();

  i8 nBytes = pPayloadObj->iPayloadSize();

  bool bResult = bBytesSend(pPayloadObj->pcBuf(), nBytes,roSysCall);

  if (bResult) {
    m_pTotup->vAdd(CN_PAYLOADOBJ,nBytes);
    m_pWhyTot->vAdd(eSendWhy,nBytes);
  }

  return bResult;
}

/*----------------------------------------------------------------------------*/
/* Writes the address and port of the connecting client to the buffer         */
/*----------------------------------------------------------------------------*/
void Socket::vClientAddr(s256& sBuf)
{
  s256 sClientAddr;
  if (nullptr == inet_ntop(this->m_xClientAddr.sin_family,
                           &(this->m_xClientAddr.sin_addr),
                           sClientAddr.azChar(),
                           sClientAddr.nAreaBytes())) {
    sClientAddr.vSprint("[inet_ntop error]: %s"_Stz, strerror(errno));
  }

  sBuf.vSprint("%s:%d"_Stz,
               sClientAddr.szStz(),
               ntohs(this->m_xClientAddr.sin_port));
}

/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* recv next header from this socket                                          */
/*----------------------------------------------------------------------------*/
bool Socket::bHeaderRecv(void)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);
  
  SysCall oSysCall;
  
  bool bResult = bBytesRecv(m_aHeader,sizeof(Object),oSysCall);
  if (! bResult) {
    vTrace("Socket::pRecvObject (header) : bRecvBytes returned false\n"_Stz);
    vSuccess(false);
    return false;
  }

  // Check that the magic is valid. This can happen if a wireline client
  // connects to the internal cluster port rather than the wireline port.
  if (!m_aHeader->bIsMagicValid()) {
    vTrace("Socket::pRecvObject (header) : Header magic bytes are invalid. "
           "Is this a wireline client connecting to the wrong port?\n"_Stz);
    vSuccess(false);
    return false;
  }

  return true;
}

/*----------------------------------------------------------------------------*/
/* recv next wireline header from this socket                                 */
/*----------------------------------------------------------------------------*/
bool Socket::bWLHeaderRecv(void)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  SysCall oSysCall;

  bool bResult = bBytesRecv(m_pWlpHeader,WLP::C_WLPHEADER_SIZE,oSysCall);
  if (! bResult) {
    s256 sClientAddr;
    if (nullptr == inet_ntop(this->m_xClientAddr.sin_family,
                             &(this->m_xClientAddr.sin_addr),
                             sClientAddr.azChar(),
                             sClientAddr.nAreaBytes())) {
      sClientAddr.vSprint("[inet_ntop error]: %s"_Stz, strerror(errno));
    }

    vTraceComponent(TC_CONNECTIONS,
                    "Client %s:%lld has disconnected\n"_Stz,
                    sClientAddr.szStz(),
                    ntohs(this->m_xClientAddr.sin_port));
    vSuccess(false);
    return false;
  }

  return true;
}

/* ---------------------------------------------------------------------------*/
/* handle received job under low memory                                       */
/*----------------------------------------------------------------------------*/
void Socket::vJobRecv_lowmem(Job* pJob) {
  _precondition_(_MAGIC_, CN_SOCKET, _FOOTER_);

  if (Job::szJobNm(pJob)->bSame("begun"_Stz) ||
      Job::szJobNm(pJob)->bSame("executed"_Stz) ||
      Job::szJobNm(pJob)->bSame("ended"_Stz) ||
      Job::szJobNm(pJob)->bSame("cancelled"_Stz)) {

    // job has begun/executed/ended/cancelled on the participant
    // ack originating job
    AM::JOB::vAckOriginatingJob(Job::tOriginId(pJob));

  } else if (Job::szJobNm(pJob)->bSame("cancel"_Stz) ||
             Job::szJobNm(pJob)->bSame("end"_Stz) ||
             Job::szJobNm(pJob)->bSame("execute"_Stz)) {

    // trigger an execute/end of the participant pipeline job
    AM::JOB::vTriggerExecute(Job::tDistId(pJob));

  } else {

    // received a pipeline job, just reject it
    m_pRejectJob->vOriginId(Job::tOriginId(pJob));
    m_pRejectJob->vDistId(Job::tDistId(pJob));
    m_pRejectJob->vError(EC_LOW_MEMORY);

    // send a rejectJob to originating node
    AM::JOB::vSendReject(m_pRejectJob);
  }
}

/*----------------------------------------------------------------------------*/
/* What this thread sends goes unpacked                                       */
/*----------------------------------------------------------------------------*/
bool& Socket::rbNoPack(void)
{
  static thread_local bool st_bNoPack = false;
  return st_bNoPack;
}

namespace
{
  // the strings and the blocks of a row buffer as WirePack wants them; false: it
  // does not pack this one
  bool bShapeOfPds(Pds* pPds, i8 nFront, i8 iBack, WIREPACK::Shape& rShape)
  {
    i8 iArea = (i8) ((const char*) pPds->m_xWsp.m_yaByteArea - (const char*) pPds);
    if (BT_DATA != pPds->eBufferType() || pPds->m_xWsp.m_nTailItems < 2 || pPds->m_xWsp.m_nTailSize <= 0 || nFront < iArea)
      return false;
    rShape.nFront  = (size_t) (nFront - iArea);
    rShape.nBack   = (size_t) (gxaSizeHeap[CN_PDS].m_nClassSize - iBack);
    rShape.iBack   = (size_t) iBack;
    rShape.nStride = (size_t) pPds->m_xWsp.m_nTailSize;
    rShape.nBlocks = (size_t) pPds->m_xWsp.m_nTailItems;
    return WIREPACK::bUsable(rShape);
  }

  // room for a packed buffer, one a thread
  struct WireRoom
  {
    unsigned char* p = nullptr;
    size_t n = 0;
    ~WireRoom() { free(p); }
    unsigned char* pOf(size_t nWanted)
    {
      if (nWanted > n) {
        free(p);
        p = (unsigned char*) malloc(nWanted);
        n = p ? nWanted : 0;
      }
      return p;
    }
  };
  thread_local WireRoom st_xWireRoom;
}

/*----------------------------------------------------------------------------*/
/* Send a row buffer: its members up to the area, then a word, then the       */
/* strings and the blocks. The word is 0 (they follow as they are) or the     */
/* bytes that follow, packed (WirePack.hpp, doc/design/wire-pack.md): between */
/* two nodes a row took 120 bytes for 15 bytes of values. The environment     */
/* SE_WIRE_PACK=0 sends them as they are; a receiver takes both.              */
/*----------------------------------------------------------------------------*/
bool Socket::bPdsSend(Object* pObject, i8 nFront, i8 iBack, SysCall& roSysCall)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  static const char* const st_azPack = getenv("SE_WIRE_PACK");
  static const bool st_bPack = ! st_azPack || strcmp(st_azPack,"0") != 0;
  const i8 C_WORTH = 2048;                  // fewer bytes go as they are

  Pds* pPds = (Pds*) pObject;
  i8 nBytes = gxaSizeHeap[CN_PDS].m_nClassSize;
  i8 iArea = (i8) ((const char*) pPds->m_xWsp.m_yaByteArea - (const char*) pPds);
  i8 nPlain = nFront - iArea + nBytes - iBack;
  WIREPACK::Shape xShape;
  if (st_bPack && ! rbNoPack() && nPlain >= C_WORTH && bShapeOfPds(pPds,nFront,iBack,xShape)) {
    unsigned char* pOut = st_xWireRoom.pOf((size_t) iArea + sizeof(i8) + WIREPACK::nBound(xShape));
    if (pOut) {
      unsigned char* pWord = pOut + iArea;
      i8 nPacked = (i8) WIREPACK::nPack(xShape, pPds->m_xWsp.m_yaByteArea, (const unsigned char*) pObject + iBack, pWord + sizeof(i8));
      if (nPacked < nPlain) {
        memcpy(pOut, (const void*) pObject, (size_t) iArea);
        memcpy(pWord, &nPacked, sizeof(i8));
        return bBytesSend(pOut, iArea + (i8) sizeof(i8) + nPacked, roSysCall);
      }
    }
  }
  i8 nNone = 0;
  return bBytesSend(pObject, iArea, roSysCall) && bBytesSend(&nNone, sizeof(nNone), roSysCall) &&
         (nFront == iArea || bBytesSend(aAdd<void*>(pObject,iArea), nFront - iArea, roSysCall)) &&
         bBytesSend(aAdd<void*>(pObject,iBack), nBytes - iBack, roSysCall);
}

/*----------------------------------------------------------------------------*/
/* The rest of a row buffer whose header is in pPds (see bPdsSend): its       */
/* members up to the area, with the counters that say how much of the area    */
/* was sent, the word, the strings at the front, the blocks at the back and   */
/* the footer. A sender with SE_ENV_PDS_WHOLE sends all of it: set it on every    */
/* node or on none.                                                           */
/*----------------------------------------------------------------------------*/
bool Socket::bPdsRecv(Object* pPds, SysCall& roSysCall)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  i8 nSize = gxaSizeHeap[CN_PDS].m_nClassSize;
  i8 nFront = 0, iBack = 0;
  i8 iArea = (i8) ((const char*) ((Pds*) pPds)->m_xWsp.m_yaByteArea - (const char*) pPds);
  if (! bBytesRecv(aAdd<void*>(pPds,sizeof(Object)), iArea - (i8) sizeof(Object), roSysCall))
    return false;
  if (! Pds::bLiveParts(pPds, &nFront, &iBack))
    return bBytesRecv(aAdd<void*>(pPds,iArea), nSize - iArea, roSysCall);
  i8 nPacked = 0;
  if (! bBytesRecv(&nPacked, sizeof(nPacked), roSysCall))
    return false;
  if (nPacked) {
    WIREPACK::Shape xShape;
    if (! bShapeOfPds((Pds*) pPds, nFront, iBack, xShape) || nPacked < 0 || nPacked > (i8) WIREPACK::nBound(xShape)) {
      vTrace("Socket::bPdsRecv : a packed row buffer that cannot be one\n"_Stz);
      return false;
    }
    unsigned char* pIn = st_xWireRoom.pOf((size_t) nPacked);
    if (! pIn || ! bBytesRecv(pIn, nPacked, roSysCall))
      return false;
    bool bResult = WIREPACK::bUnpack(xShape, pIn, (size_t) nPacked, (unsigned char*) ((Pds*) pPds)->m_xWsp.m_yaByteArea,
                                     (unsigned char*) pPds + iBack);
    if (! bResult)
      vTrace("Socket::bPdsRecv : a packed row buffer that does not unpack\n"_Stz);
    return bResult;
  }
  if (nFront > iArea && ! bBytesRecv(aAdd<void*>(pPds,iArea), nFront - iArea, roSysCall))
    return false;
  return bBytesRecv(aAdd<void*>(pPds,iBack), nSize - iBack, roSysCall);
}

/*----------------------------------------------------------------------------*/
/* The rest of an object of the class of gxLiveParts whose header is in       */
/* pObject (see bSendObject): which parts were sent, then the parts. What was */
/* not sent is made valid (fpRest).                                           */
/*----------------------------------------------------------------------------*/
bool Socket::bLivePartsRecv(Object* pObject, eCN eClass, SysCall& roSysCall)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  i8 nSize = gxaSizeHeap[eClass].m_nClassSize;
  i8 nHeader = (i8) sizeof(Object);
  i8 anHow[7];
  if (! bBytesRecv(anHow, sizeof(anHow), roSysCall))
    return false;
  if (anHow[0] <= 0)
    return bBytesRecv(aAdd<void*>(pObject,nHeader), nSize - nHeader, roSysCall);
  if (anHow[0] > 3)
    return false;
  i8 iEnd = nHeader;
  for (i8 i_Part = 0; i_Part < anHow[0]; i_Part++) {
    i8 iFrom = anHow[1 + i_Part], nLen = anHow[4 + i_Part];
    if (0 == i_Part) { iFrom += nHeader; nLen -= nHeader; }
    if (iFrom < iEnd || nLen < 0 || iFrom + nLen > nSize)
      return false;
    if (nLen && ! bBytesRecv(aAdd<void*>(pObject,iFrom), nLen, roSysCall))
      return false;
    iEnd = iFrom + nLen;
  }
  gxLiveParts.fpRest(pObject);
  return true;
}

/*----------------------------------------------------------------------------*/
/* complete the recv of next object from this socket                          */
/*----------------------------------------------------------------------------*/
Object* Socket::pObjectRecv(eCN eClass)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  Object *pReceivedObject = nullptr;
  SysCall oSysCall;
  i8 nSize = gxaSizeHeap[eClass].m_nClassSize;

  // The custom receive and deserialise function for a given class
  fpRECVFN* fpObjRecvFn = gxaSizeHeap[eClass].m_fpObjRecvFn;

  // Most objects received do not require any special deserialisation (other than
  // executing the PostRecv function to null any unneeded pointers). So we
  // can simply receive their raw bytes. Other objects are more complicated
  // than that. So if an object defines an ObjRecv function then we will call
  // this and the object is responsible for its own receiving from the socket
  // and deserialisation.

  // Custom receive functions defined for Job, RejectJob
  // Refer to Engine::vObjRecvFns()

  if (fpObjRecvFn) {
    // Custom receive and deserialise
    void* pvAuxBuf = m_aLowBuff;
    i8 iAuxSize = C_SIZE_POOL_BUFFER;

    if (eClass == CN_REJECTJOB) {
      pvAuxBuf = m_pRejectJob;
      iAuxSize = sizeof(RejectJob);
    }

    if (!fpObjRecvFn(this, m_pObject, oSysCall, &pReceivedObject, pvAuxBuf, iAuxSize)) {
      vTrace("Socket::fpObjRecvFn() for class %s returned false\n"_Stz, aCN[eClass]);
      vSuccess(false);
      return nullptr;
    }

  } else {
    // By default, just receive the bytes of the object
    pReceivedObject = Heaps::pAllocate(eClass, m_pObject->bGetPersistent());
    MemLib::vCopy(pReceivedObject, m_pObject, sizeof(Object), eClass);

    void *aBody = aAdd<void *>(pReceivedObject, sizeof(Object));
    i8 nRemainingBytes = nSize - sizeof(Object);

    bool bResult = CN_PDS == eClass ? bPdsRecv(pReceivedObject, oSysCall)
                 : gxLiveParts.eClass == (int) eClass ? bLivePartsRecv(pReceivedObject, eClass, oSysCall)
                                    : bBytesRecv(aBody, nRemainingBytes, oSysCall);
    if (!bResult) {
      vTrace("Socket::pRecvObject (body) : bRecvBytes returned false\n"_Stz);
      vSuccess(false);
      return nullptr;
    }
  }

  m_pTotup->vAdd(eClass, nSize);


    if (DataBuffer::bIsDataBuffer(eClass)) {
      DataBuffer* pDataBuffer = _pDataBuffer(pReceivedObject);
      i8 iPoolBufferNo = pDataBuffer->iBufferNo();
      pDataBuffer->vSetBufferNo(iPoolBufferNo);
#ifdef WITHOUT_BUFFERIDHASHMAP
      // TODO: Hack for performance test
      pDataBuffer->vSetBufferId((void*) pDataBuffer);
#else
      pDataBuffer->vSetBufferId(
          AM::pFileMap()->oGetNewBufferId().m_pvAsAddress);
#endif
      if(eClass == BASE::CN_CRWBUFFER) {
        AM::pHashMap()->vInsertKeyValue(
            (void *) pDataBuffer->oGetBufferId().m_pvAsAddress,
            (Object *) pReceivedObject,
            BI_CRW);
      } else if(eClass == BASE::CN_CSVBUFFER){
        AM::pHashMap()->vInsertKeyValue(
            (void *) pDataBuffer->oGetBufferId().m_pvAsAddress,
            (Object *) pReceivedObject,
            BI_CSV);
      } else if(eClass == BASE::CN_ENTBUFFER){
        AM::pHashMap()->vInsertKeyValue(
            (void *) pDataBuffer->oGetBufferId().m_pvAsAddress,
            (Object *) pReceivedObject,
            BI_ENT);
      } else if(eClass == BASE::CN_PDS){
        ASSERT(eClass == BASE::CN_PDS);
        Pds* pPds = _pPds(pDataBuffer);
        pPds->m_fpCompare = PdsUtils::iIntCompare;
        AM::pHashMap()->vInsertKeyValue(
            (void *) pDataBuffer->oGetBufferId().m_pvAsAddress,
            (Object *) pReceivedObject,
            BI_ROW);
      } else {
        ASSERT(0);
      }
    }

  return pReceivedObject;
}

/*----------------------------------------------------------------------------*/
/* complete the recv of next marker from this socket                          */
/*----------------------------------------------------------------------------*/
Object* Socket::pObjectRecv_lowmem(eCN eClass)
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  SysCall oSysCall;

  if (AM::SHOW::bLowMem_Recv())
    vTrace("Socket::pObjectRecv_lowmem : LOW MEMORY\n"_Stz);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive and discard the body of the object (low memory condition)

  void* aLowBuff = m_aLowBuff;

  // copy the object header into the LowBuffer
  MemLib::vCopy(aLowBuff,m_pObject,sizeof(Object),eClass);

  // recv rest of the buffer into LowBuffer
  void* aLowBody = aAdd<void*>(aLowBuff,sizeof(Object));
  i8 nRemainingBytes = gxaSizeHeap[eClass].m_nClassSize - sizeof(Object);

  bool bResult = CN_PDS == eClass ? bPdsRecv((Object*) aLowBuff, oSysCall)
               : gxLiveParts.eClass == (int) eClass ? bLivePartsRecv((Object*) aLowBuff, eClass, oSysCall)
                                  : bBytesRecv(aLowBody,nRemainingBytes,oSysCall);
  UNUSED(bResult);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // JOB received under low memory

  if (eClass == CN_JOB) {

    Job* pJob = _pJob(aLowBuff);
    vTrace("Recvd Job under lowMem: %s\n"_Stz, Job::szJobNm(pJob));

    // execute the 2PC commands directly for job received
    vJobRecv_lowmem(pJob);

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // Nothing to do for other objects received under low memory
    return nullptr;

  }

  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* complete the recv of next wireline message from this socket                */
/*----------------------------------------------------------------------------*/
Object* Socket::pWLMsgRecv()
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  const eCN eClass = CN_PAYLOADOBJ;
  WLP::PayloadObj *pPayloadObj = new WLP::PayloadObj();
  SysCall oSysCall;

  // Copy the wireline header into the payload object.
  // It will be needed downstream.
  memcpy(pPayloadObj->pcBuf(), m_pWlpHeader, WLP::C_WLPHEADER_SIZE);

  ASSERT(m_pWlpHeader->iMsgSize() < WLP::PayloadObj::C_MAX_PAYLOAD_BYTES);
  i8 nRemainingBytes = m_pWlpHeader->iMsgSize() - WLP::C_WLPHEADER_SIZE;
  ASSERT(nRemainingBytes > 0);

  char* pBody = pPayloadObj->pcBuf() + WLP::C_WLPHEADER_SIZE;

  bool bResult = bBytesRecv(pBody, nRemainingBytes, oSysCall);
  if (!bResult) {
    vTrace("Socket::pWLMsgRecv (body) : bRecvBytes returned false\n"_Stz);
    vSuccess(false);
    return nullptr;
  }

  // Set the size of the payload object
  pPayloadObj->vSetPayloadSize(m_pWlpHeader->iMsgSize());

  m_pTotup->vAdd(eClass, m_pWlpHeader->iMsgSize());

  return pPayloadObj;
}

/*----------------------------------------------------------------------------*/
/* complete the recv of next wireline message from this socket                */
/*----------------------------------------------------------------------------*/
Object* Socket::pWLMsgRecv_lowmem()
{
  _precondition_(_MAGIC_,CN_SOCKET,_FOOTER_);

  SysCall oSysCall;

  if (AM::SHOW::bLowMem_Recv())
    vTrace("Socket::pWLMsgRecv_lowmem : LOW MEMORY\n"_Stz);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // receive and discard the body of the object (low memory condition)
  i8 nRemainingBytes = m_pWlpHeader->iMsgSize() - WLP::C_WLPHEADER_SIZE;

  bool bResult = bBytesRecv(m_aLowBuff,nRemainingBytes,oSysCall);
  UNUSED(bResult);

  return nullptr;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
