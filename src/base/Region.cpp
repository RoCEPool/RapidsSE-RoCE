/*============================================================================*/
/* Region.cpp -- Region                                                       */
/*============================================================================*/

#include "BASE.h"

extern Header*    gaSeShmRegion;

#include "TagConstants.h"

#include "CmdLineArgs.hpp"

extern CmdLineArgs gxCmdLineArgs;

#include <dlfcn.h>
#include <stdlib.h>

/*----------------------------------------------------------------------------*/
/* the region in RoCEPool's global memory instead of a shm segment            */
/*----------------------------------------------------------------------------*/
// ROCEPOOL_GA_MAP_OSTS=host:port,... (the OSTs, as rocepool_ga.h's rpga_open
// takes them) makes the region a mapped region of RoCEPool's global address
// library (rpga_map, loaded from ROCEPOOL_KV_LIB or librocepool_kv.so): the
// same addresses and size, its pages kept in the OSTs' memory with at most
// ROCEPOOL_GA_MAP_CACHE_MIB (default: all) of them on this host, pages of
// ROCEPOOL_GA_MAP_PAGE_KIB (default 64). Unset: the shm segment, unchanged.
// The region is then private to this process: other processes (prompt,
// stop, status) cannot attach to it.
static void* aGaMap(s32& sRegionName, void* aRegionAddr, i8 iRegionSize, bool bVerbose)
{
  const char* osts = getenv("ROCEPOOL_GA_MAP_OSTS");
  if (!osts || !*osts)
    return nullptr;
  const char* lib = getenv("ROCEPOOL_KV_LIB");
  void* h = dlopen(lib && *lib ? lib : "librocepool_kv.so", RTLD_NOW | RTLD_GLOBAL);
  if (!h)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
           "Region: ROCEPOOL_GA_MAP_OSTS is set but RoCEPool's library does not load: %s\n"_Stz, dlerror());
  typedef void* (*open_fn)(const char*);
  typedef void* (*map_fn)(void*, const char*, uint64_t, size_t, size_t, void**);
  open_fn fOpen = (open_fn)dlsym(h, "rpga_open");
  map_fn fMap = (map_fn)dlsym(h, "rpga_map");
  if (!fOpen || !fMap)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__, "Region: rpga_open / rpga_map missing in RoCEPool's library\n"_Stz);
  void* ga = fOpen(osts);
  if (!ga)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__, "Region: rpga_open(%s) failed\n"_Stz, osts);
  const char* c = getenv("ROCEPOOL_GA_MAP_CACHE_MIB");
  const char* p = getenv("ROCEPOOL_GA_MAP_PAGE_KIB");
  size_t cache = c && *c ? (size_t)strtoull(c, nullptr, 10) << 20 : 0;
  size_t page = p && *p ? (size_t)strtoull(p, nullptr, 10) << 10 : 0;
  void* base = aRegionAddr;
  if (!fMap(ga, sRegionName.azChar(), (uint64_t)iRegionSize, page, cache, &base))
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
           "Region: rpga_map of %lldB at %p failed: %s\n"_Stz, iRegionSize, aRegionAddr, strerror(errno));
  if (bVerbose)
    vTrace("Region %s in RoCEPool global memory (OSTs %s), %lldB at %p, cache %lldB\n"_Stz,
           sRegionName.azChar(), osts, iRegionSize, base, (i8)cache);
  return base;
}

/*----------------------------------------------------------------------------*/
/* attach to an existing shm region                                           */
/*----------------------------------------------------------------------------*/
bool Region::bAttach(s32& sRegionName, bool bVerbose, void* aRegionAddr)
{
  int iFD;
  SysCall oSysCall;
  bool bResult;
  
  // open existing shm region
  bResult = ShmLib::bOpenExisting(iFD,sRegionName,oSysCall);
  if ( ! bResult ) {
    vTrace("Engine::vAttach: failed to open region: %s\n"_Stz,
           sRegionName.azChar());
    return false;
  }
  
  // allocate a temporary extent of memory
  gaSeShmRegion = (Header*)ShmLib::aMap(iFD,
                                     aRegionAddr,
                                     10_MB,
                                     C_NO_HUGE_PAGES,
                                     oSysCall);
  if (! gaSeShmRegion)  {
    vTrace("Engine::vAttach failed to map\n"_Stz);
    ShmLib::bClose(iFD,oSysCall);
    return false;
  }
  
  // overlay attach map onto 2nd buffer (buffer #1)
  Header* aAttachMap =
      pAdd<Header*>((Object*)gaSeShmRegion,C_SIZE_POOL_BUFFER);
  
  // temp set
  AM::vAttachMap(aAttachMap);
  
  // get the actual size
  i8 iRegionSize = AM::iRegionSize();
  AM::vAttachMap(nullptr);

  // close the temporary mapping
  bResult = ShmLib::bClose(iFD,oSysCall);
  bResult = ShmLib::bUnmap(gaSeShmRegion,10_MB,oSysCall);
  
  //--------------------------------------------------------------------------
  
  // reopen the existing shm region
  bResult = ShmLib::bOpenExisting(iFD,sRegionName,oSysCall);
  if ( ! bResult ) {
    vTrace("Engine::vAttach: failed to open region: %s\n"_Stz,
           sRegionName.azChar());
    return false;
  }
  
  // map the full extent of memory required
  gaSeShmRegion = (Header*)ShmLib::aMap(iFD,
                                     aRegionAddr,
                                     iRegionSize,
                                     C_NO_HUGE_PAGES,
                                     oSysCall);
  if (! gaSeShmRegion)  {
    vTrace("Engine::vAttach failed to map\n"_Stz);
    ShmLib::bClose(iFD,oSysCall);
    return false;
  }
  
  // overlay buffer pool onto 1st buffer (buffer #0)
  gpBufferPool = reinterpret_cast<BufferPool*>(gaSeShmRegion);
  
  if (bVerbose)
    vTrace("ShmLib mapped at %p\n"_Stz,gaSeShmRegion);
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* create new shm region                                                      */
/*----------------------------------------------------------------------------*/
void Region::vCreate(s32& sRegionName,  bool bVerbose,
                     void* aRegionAddr, i8 iRegionSize,
                     bool bTouch,       bool bProgress,
                     bool bLock,        bool bRestart,
                     bool bDontFree,    bool bFreeSpecific)
{
  UNUSED(bRestart);
  
  int iRegionFd;
  SysCall oSysCall;
  s32 sSizeMag;
  bool bResult;
  
  Region::vUnlink(sRegionName);

  if (void* aGa = aGaMap(sRegionName, aRegionAddr, iRegionSize, bVerbose)) {
    gaSeShmRegion = (Header*)aGa;
    gpBufferPool = new(gaSeShmRegion) BufferPool(sRegionName, iRegionSize,
                                                 bTouch, bProgress,
                                                 bDontFree, bFreeSpecific);
    if (bLock && bVerbose)
      vTrace("Region in RoCEPool global memory: not locked (pages come and go)\n"_Stz);
    return;
  }
  
  // verbose
  MagLib::vByteMag(iRegionSize, sSizeMag);
  if (bVerbose)
    vTrace("Creating Engine instance %s; size %s (%lldB)...\n"_Stz,
           sRegionName.azChar(),
           sSizeMag.azChar(),
           iRegionSize);
  
  // open a new shm region which will contain the activity map
  bResult = ShmLib::bOpenCreate(iRegionFd,sRegionName,oSysCall);
  if (! bResult)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
           "Engine::vCreate: failed to create region %s; errno %lld %s\n"_Stz,
           sRegionName.azChar(),
           oSysCall.iError(),
           strerror((int)oSysCall.iError()));

  // extend the shm region
  bResult = ShmLib::bExtend(iRegionFd,iRegionSize,oSysCall);
  if (! bResult)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
           "Engine::vCreate: failed to extend region %s\n"_Stz,
           sRegionName.azChar());
  
  // map the shm region into a vm segment within this process address space
  gaSeShmRegion = (Header*)ShmLib::aMap(iRegionFd,
                                     aRegionAddr,
                                     iRegionSize,
                                     C_NO_HUGE_PAGES,
                                     oSysCall);
  if (! gaSeShmRegion)
    vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
           "Engine::vCreate failed to map region!\n"_Stz);
  
  gpBufferPool = new(gaSeShmRegion) BufferPool(sRegionName, iRegionSize,
                                               bTouch, bProgress,
                                               bDontFree, bFreeSpecific);

  
  if (bVerbose)
    vTrace("ShmLib mapped at %p\n"_Stz,gaSeShmRegion);
  
  // lock the shared memory in
  if (bLock) {
    bResult = ShmLib::bLock(gaSeShmRegion,iRegionSize,oSysCall);
    if (! bResult)
      vThrow(FK_FATAL,__func__,__FILE__,__LINE__,
             "Engine::vAttach failed to lock\n"_Stz);
    
    if (bVerbose)
      vTrace("ShmLib pages locked in memory\n"_Stz);
  }
  
}

/*----------------------------------------------------------------------------*/
/* test for region                                                            */
/*----------------------------------------------------------------------------*/
bool Region::bTest(s32& sRegionName)
{
  int iFD;
  SysCall oSysCall;
  
  // open existing shm region
  bool bResult = ShmLib::bOpenExisting(iFD,sRegionName,oSysCall);
  if ( ! bResult )
    return false;
  
  bResult = ShmLib::bClose(iFD,oSysCall);
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* unlink region                                                              */
/*----------------------------------------------------------------------------*/
void Region::vUnlink(s32& sRegionName)
{
  SysCall oSysCall;
  
  if (! ShmLib::bUnlink(sRegionName,oSysCall)) {
    if (gxCmdLineArgs.m_xSysArgs.m_oArgTags.bHasName(C_SEE_SHM))
      vTrace("Region %s not unlinked\n"_Stz,sRegionName.azChar());
  }
}

////////////////////////////////////////////////////////////////////////////////

/*----------------------------------------------------------------------------*/
/* attempt to open a pool                                                     */
/*----------------------------------------------------------------------------*/
void* Region::aOpen(s32& sRegionName, void* aRegionAddr, int& iFD)
{
  SysCall oSysCall;
  bool bResult;
  
  //if (gxCmdLineArgs.m_xSysArgs.m_bVerbose)
  //  vTrace("Region::pOpen %s\n"_Stz,sRegionName.azChar());
  
  // open shm region
  bResult = ShmLib::bOpenExisting(iFD,sRegionName,oSysCall);
  if ( ! bResult ) {
    vTrace("Region::pOpen: failed to open region: %s\n"_Stz,
           sRegionName.azChar());
    return nullptr;
  }
  
  // allocate a temporary extent of memory
  void* aRegion = ShmLib::aMap(iFD,
                            aRegionAddr,
                            10_MB,
                            C_NO_HUGE_PAGES,
                            oSysCall);
  if ( ! aRegion )  {
    vTrace("Region::pOpen failed to map\n"_Stz);
    ShmLib::bClose(iFD,oSysCall);
    return nullptr;
  }
  
  return aRegion;
}

/*----------------------------------------------------------------------------*/
/* close region                                                               */
/*----------------------------------------------------------------------------*/
void Region::vClose(void* aRegionAddr, int iFD)
{
  bool bResult;
  SysCall oSysCall;
  
  // close the temporary mapping
  bResult = ShmLib::bClose(iFD,oSysCall);
  UNUSED(bResult);
  bResult = ShmLib::bUnmap(aRegionAddr,10_MB,oSysCall);
  UNUSED(bResult);
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
