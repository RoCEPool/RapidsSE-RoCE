/*============================================================================*/
/* Dynamic.cpp -- Dynamic Code                                                */
/*============================================================================*/

#include "BASE.h"

#include "Dynamic.hpp"

namespace STORE {
  void vColCacheJoinReaderEnter(void);
  void vColCacheJoinReaderLeave(void);
}
extern "C" void vExtern_GbyHashFree(void* aIndexInfo);
extern "C" void vExtern_HashJoinFree(void* aIndexInfo);
extern "C" void vExtern_GbyHashFreeDeferred(void* aIndexInfo, i8 bDefer);
extern "C" void vExtern_HashJoinFreeDeferred(void* aIndexInfo, i8 bDefer);
#include "LogicUnit.hpp"
#include "StageHelp.hpp"
#include "AM.hpp"

//#include "IndexDef.hpp"
//#include "IndexTree.hpp"

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE,Dynamic,CN_DYNAMIC)
__aNewFunction(Dynamic,CN_DYNAMIC)
__vDeleteFunction(Dynamic,CN_DYNAMIC)
__aFooterFunction(Dynamic)

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
Dynamic::Dynamic(LogicUnit* pLogicUnit)
: Object(CN_DYNAMIC)
{
  // read the job tag here, in the job, not by every lookup on a worker thread
  const i8 bNoLeShortcut = AM::JOB::bHasTag("<optimiser_off_le_shortcut>"_Stz) ? 1 : 0;

  _precondition_(_ADDRESS_,_MAGIC_,CN_DYNAMIC,_FOOTER_);

  for (i8 i_Stack = 0; i_Stack < 256; i_Stack++)
    m_xDynamicT.m_aW[i_Stack] = 0;

  m_xDynamicT.m_bTrace      = false;
  m_xDynamicT.m_iErrorCode  = (i8)EC_NONE;
  m_xDynamicT.m_bProcessRow = true;
  m_xDynamicT.m_iRowsProcessed = 0;

	m_xDynamicT.m_bHasAggRow = false;
	m_xDynamicT.m_bHasRowToAgg = false;
  m_xDynamicT.m_bIndexScan = false;

  // limit
  m_xDynamicT.m_iLimitRows       = 0;

	// rowbuffer T
	m_xDynamicT.m_aPdsRowBuffer = nullptr;

	// inflate T (SR_IT)
  m_xDynamicT.m_nRows       = 0;
  m_xDynamicT.m_nCols       = 0;
  m_xDynamicT.m_iHeadSize   = 0;
  m_xDynamicT.m_eStrInflateRule = SI_NONE;
  m_xDynamicT.m_aHeadLine0      = nullptr;

  for (i8 iIndex = 0; iIndex < C_MAX_DUP_OPS; iIndex++) {

    m_xDynamicT.m_xRowInfoIT[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoIT[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoIT[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoIT[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoIT[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoIT[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoIT[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoIT[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoIT[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoIT[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoIT[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoIT[iIndex].m_cStringArea[0];

    // inflate J (SR_IJ)
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoIJ[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoIJ[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoIJ[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoIJ[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoIJ[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoIJ[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoIJ[iIndex].m_cStringArea[0];

    // project PL (SR_PL)
    m_xDynamicT.m_xRowInfoPL[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoPL[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoPL[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoPL[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoPL[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoPL[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoPL[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoPL[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoPL[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoPL[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoPL[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoPL[iIndex].m_cStringArea[0];

    // project T (SR_PT)
    m_xDynamicT.m_xRowInfoPT[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoPT[iIndex].m_iCell[i] = 0;

#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoPT[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoPT[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoPT[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoPT[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoPT[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoPT[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoPT[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoPT[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoPT[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoPT[iIndex].m_cStringArea[0];

    // join T & J (SR_TJ)

    m_xDynamicT.m_xRowInfoTJ[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoTJ[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoTJ[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoTJ[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoTJ[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoTJ[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoTJ[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoTJ[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoTJ[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoTJ[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoTJ[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoTJ[iIndex].m_cStringArea[0];

    // aggregate T (SR_AT)
    m_xDynamicT.m_xRowInfoAT[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoAT[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoAT[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoAT[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoAT[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoAT[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoAT[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoAT[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoAT[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoAT[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoAT[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoAT[iIndex].m_cStringArea[0];

    // tub output (SR_TO)
    m_xDynamicT.m_pTub = nullptr;
    m_xDynamicT.m_xRowInfoTO[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoTO[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoTO[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoTO[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoTO[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoTO[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoTO[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoTO[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoTO[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoTO[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoTO[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoTO[iIndex].m_cStringArea[0];

    // pot output (SR_PO)
    m_xDynamicT.m_bGeneratePot = false;
    m_xDynamicT.m_pPot = nullptr;
    m_xDynamicT.m_xRowInfoPO[iIndex].m_bInitialize = true;

    for (i8 i = 0; i < 256; i++)
      m_xDynamicT.m_xRowInfoPO[iIndex].m_iCell[i] = 0;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xRowInfoPO[iIndex].m_cStringArea,_C_16KB,CN_BYTES_T);
#else
    m_xDynamicT.m_xRowInfoPO[iIndex].m_cStringArea[0] = '\0';
#endif
    m_xDynamicT.m_xRowInfoPO[iIndex].m_nStringAreaSize = _C_16KB;

    m_xDynamicT.m_xRowInfoPO[iIndex].m_aPdsRowBuffer = nullptr;
    m_xDynamicT.m_xRowInfoPO[iIndex].m_aRowCellArray = (void *) &m_xDynamicT.m_xRowInfoPO[iIndex].m_iCell[0];
    m_xDynamicT.m_xRowInfoPO[iIndex].m_acStrArea = (char *) &m_xDynamicT.m_xRowInfoPO[iIndex].m_cStringArea[0];
    m_xDynamicT.m_xRowInfoPO[iIndex].m_acStrAreaSav = (char *) &m_xDynamicT.m_xRowInfoPO[iIndex].m_cStringArea[0];


    // index scan T
    m_xDynamicT.m_xIndexInfoT[iIndex].m_bInitialize = true;
#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xIndexInfoT[iIndex].m_cTableName,C_MAX_TABLE_NAME_LENGTH,CN_BYTES_T);
    MemLib::vZero(m_xDynamicT.m_xIndexInfoT[iIndex].m_cIndexName,C_MAX_INDEX_NAME_LENGTH,CN_BYTES_T);
#else
    m_xDynamicT.m_xIndexInfoT[iIndex].m_cTableName[0] = '\0';
    m_xDynamicT.m_xIndexInfoT[iIndex].m_cIndexName[0] = '\0';
#endif

    m_xDynamicT.m_xIndexInfoT[iIndex].m_aTable = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aIndex = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aIndexTree = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aJoinHash = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aJoinHashPin = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aKeysHerePin = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_auJoinRef = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_nJoinRef = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_iJoinPart = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_nPartSeen = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_nPartNear = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aKeyMemo = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aSortKeep = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_bKeyMemoOff = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_bJoinHashSmall = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_iRedist = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aIndexDef = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntWrk = (Ent_int * )(void * ) & pLogicUnit->m_oEntWrkT;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntKey = ((EntWrk *) m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntWrk)->aKey();
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntBottom = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntUpper = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntBuffer = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntLast = nullptr;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_bNoLeShortcut = bNoLeShortcut;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_iKeyLast = 0;
    m_xDynamicT.m_xIndexInfoT[iIndex].m_aEntInt = (Ent_int *) pLogicUnit->m_oEntWrkT.aEnt();

    // index join with J
    m_xDynamicT.m_iJoinedRows = 0;
    m_xDynamicT.m_bHashProbe = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_bInitialize = true;

#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xIndexInfoJ[iIndex].m_cTableName,C_MAX_TABLE_NAME_LENGTH,CN_BYTES_T);
    MemLib::vZero(m_xDynamicT.m_xIndexInfoJ[iIndex].m_cIndexName,C_MAX_INDEX_NAME_LENGTH,CN_BYTES_T);
#else
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_cTableName[0] = '\0';
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_cIndexName[0] = '\0';
#endif

    m_xDynamicT.m_xIndexInfoJ[iIndex].m_cIndexName[0] = '\0';
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aTable = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aIndex = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aIndexTree = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aIndexDef = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntWrk = (void *) &pLogicUnit->m_oEntWrkJ;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntKey = ((EntWrk *) m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntWrk)->aKey();
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntBottom = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntUpper = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntBuffer = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntLast = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_bNoLeShortcut = bNoLeShortcut;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iKeyLast = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aHashJoin = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aJoinHash = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aJoinHashPin = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aKeysHerePin = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_auJoinRef = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_nJoinRef = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iJoinPart = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_nPartSeen = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_nPartNear = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aKeyMemo = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aSortKeep = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_bKeyMemoOff = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_bJoinHashSmall = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iRedist = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_auHjBloom = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_uHjBloomMask = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iHjEntries = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iHjSeen = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aHjNode = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_bHjNodeDone = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_iKeysHere = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_auKeysHere = nullptr;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_uKeysHereMask = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_nKhSeen = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_nKhPass = 0;
    m_xDynamicT.m_xIndexInfoJ[iIndex].m_aEntInt = (Ent_int *) pLogicUnit->m_oEntWrkJ.aEnt();

    // payload (gby/srt/top)
    m_xDynamicT.m_aiPayload = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_bInitialize = true;

#ifdef WITH_CHECK_INITIALISED
    MemLib::vZero(m_xDynamicT.m_xIndexInfoPL[iIndex].m_cTableName,C_MAX_TABLE_NAME_LENGTH,CN_BYTES_T);
    MemLib::vZero(m_xDynamicT.m_xIndexInfoPL[iIndex].m_cIndexName,C_MAX_INDEX_NAME_LENGTH,CN_BYTES_T);
#else
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_cTableName[0] = '\0';
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_cIndexName[0] = '\0';
#endif

    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aTable = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aIndex = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aIndexTree = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aIndexDef = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntLast = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_bNoLeShortcut = bNoLeShortcut;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aGbyHash = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aJoinHash = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aJoinHashPin = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aKeysHerePin = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_auJoinRef = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_nJoinRef = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_iJoinPart = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_nPartSeen = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_nPartNear = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aKeyMemo = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aSortKeep = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_bKeyMemoOff = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_bJoinHashSmall = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_iRedist = 0;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntWrk = (void *) &pLogicUnit->m_oEntWrkPL;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntKey = ((EntWrk *) m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntWrk)->aKey();
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntBottom = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntUpper = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntBuffer = nullptr;
    m_xDynamicT.m_xIndexInfoPL[iIndex].m_aEntInt = (Ent_int *) pLogicUnit->m_oEntWrkPL.aEnt();
  }

  m_xDynamicT.m_aStreamDefOut = nullptr;

  m_xDynamicT.m_iaPow10[0] = 1;
  for (i8 iIndex = 1; iIndex < 16; iIndex++) {
    m_xDynamicT.m_iaPow10[iIndex] = 10*m_xDynamicT.m_iaPow10[iIndex-1];
  }

	//
	// extern function pointers
	//
	m_xDynamicT.m_fp_vExtern_EntWrkAppendElementStz = nullptr;

	m_xDynamicT.m_fp_aExtern_EntBufferNextEntry = nullptr;
	m_xDynamicT.m_fp_iExtern_ColCache = nullptr;
	m_xDynamicT.m_fp_aExtern_ColCacheJoin = nullptr;
	vColCacheJoinReaderEnter();   // join snapshots stay alive while it lives
	m_bStageTimes = AM::JOB::bHasTag("<stageTimes>"_Stz);
  // the hash tables of the stage are freed behind the query (vExtern_GbyHashFreeDeferred)
  m_bDeferFree = ! AM::JOB::bHasTag("<optimiser_off_defer_free>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
	m_xDynamicT.m_pCrwBuffer = nullptr;
	m_xDynamicT.m_bColCache = false;
  m_xDynamicT.m_iStageHelp = 0;
  m_xDynamicT.m_iAggHelp = 0;
  m_xDynamicT.m_afGbyMerge = nullptr;
  m_xDynamicT.m_afSumRest = nullptr;
  m_xDynamicT.m_iHelpKey = 0;
  m_xDynamicT.m_iGbyKeyCol = 0;
  m_xDynamicT.m_iGbyDistinct = 0;
	m_xDynamicT.m_fp_vExtern_EntPayloadCreate = nullptr;
	m_xDynamicT.m_fp_vExtern_EntWrkReset = nullptr;

	m_xDynamicT.m_fp_aExtern_IndexTreeAllotPayStr = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexFind = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexNew = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeBegin = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeFindEntryAsc = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeFindEntryAscDsc = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeFindInsertGenAsc = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeInsertEnt    = nullptr;
	m_xDynamicT.m_fp_aExtern_IndexTreeInsertEntTop = nullptr;
  m_xDynamicT.m_fp_vExtern_IndexTreeTop = nullptr;

	m_xDynamicT.m_fp_vExtern_IndexTreePositionGE_gen = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionGT_gen = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionLE_gen = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionLT_gen = nullptr;

	m_xDynamicT.m_fp_vExtern_IndexTreePositionGE_int = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionGT_int = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionLE_int = nullptr;
	m_xDynamicT.m_fp_vExtern_IndexTreePositionLT_int = nullptr;

	m_xDynamicT.m_fp_aExtern_PdsFirstRowCellArray  = nullptr;
	m_xDynamicT.m_fp_aExtern_PdsNextRowCellArray   = nullptr;
	m_xDynamicT.m_fp_vExtern_PotAllotRowPds   = nullptr;
	m_xDynamicT.m_fp_vExtern_PotRowStrSize    = nullptr;

	m_xDynamicT.m_fp_aExtern_StreamDefNew = nullptr;

	m_xDynamicT.m_fp_vExtern_TubAllotRowPds = nullptr;
	m_xDynamicT.m_fp_vExtern_TubRowStrSize  = nullptr;

  _checkInitialised_(CN_DYNAMIC);
  
  _postcondition_(_ADDRESS_,_MAGIC_,CN_DYNAMIC,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
Dynamic::~Dynamic(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_DYNAMIC,_FOOTER_);

  // (helpers still at work use the layout of the rows, which goes next)
  delete (StageArrivals*) m_pArrivals;
  m_pArrivals = nullptr;
  free(m_aSumRest);
  m_aSumRest = nullptr;

  StreamDef* pStreamDef = _pStreamDef(m_xDynamicT.m_aStreamDefOut);
  delete pStreamDef;

  // with /stageTimes: what freeing the stage's structures takes (the join
  // tables it shares with the node, its tree of groups, its hash tables)
  auto nNowUs = [](void) -> i8 {
    struct timespec x;
    clock_gettime(CLOCK_MONOTONIC, &x);
    return (i8) x.tv_sec * 1000000 + x.tv_nsec / 1000;
  };
  i8 nUs0 = m_bStageTimes ? nNowUs() : 0;

  vColCacheJoinReaderLeave();

  i8 nUs1 = m_bStageTimes ? nNowUs() : 0;

  if (m_bStageTimes && m_nStageCalls > 0)
    vTrace("stageTime %s %lld us calls %lld rows %lld first %lld last %lld rowslast %lld marks %lld helpers %lld helped %lld us\n"_Stz, m_sStageName.szStz(),
           (long long) (m_nStageNs / 1000), (long long) m_nStageCalls, (long long) m_nStageRows,
           (long long) (m_nStageFirstNs / 1000), (long long) (m_nStageLastNs / 1000),
           (long long) (m_nStageRowsLastNs / 1000), (long long) (m_nStageMarkNs / 1000),
           (long long) m_nStageHelpers, (long long) (m_nStageHelpNs / 1000));

  i8 nUs2 = m_bStageTimes ? nNowUs() : 0;

  if (m_xDynamicT.m_xIndexInfoPL[0].m_aIndexTree) {
    IndexTree* pIndexTree = _pIndexTree(m_xDynamicT.m_xIndexInfoPL[0].m_aIndexTree);
    delete pIndexTree;
  }

  i8 nUs3 = m_bStageTimes ? nNowUs() : 0;

  for (i8 iIndex = 0; iIndex < C_MAX_DUP_OPS; iIndex++) {
    vExtern_GbyHashFreeDeferred(&m_xDynamicT.m_xIndexInfoPL[iIndex], m_bDeferFree ? 1 : 0);
    vExtern_HashJoinFreeDeferred(&m_xDynamicT.m_xIndexInfoJ[iIndex], m_bDeferFree ? 1 : 0);
  }

  if (m_bStageTimes && m_nStageCalls > 0)
    vTrace("stageFree %s us: join tables of the node %lld, tree of groups %lld, hash tables %lld\n"_Stz, m_sStageName.szStz(),
           (long long) (nUs1 - nUs0), (long long) (nUs3 - nUs2), (long long) (nNowUs() - nUs3));

  if (m_xDynamicT.m_xIndexInfoPL[0].m_aIndexDef) {
    IndexDef* pIndexDef = _pIndexDef(m_xDynamicT.m_xIndexInfoPL[0].m_aIndexDef);
    delete pIndexDef;
  }
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* repair tubby                                                               */
/*----------------------------------------------------------------------------*/
void Dynamic::vRepair(Object* pObject)
{
  _static_
  
  UNUSED(pObject);
}

/*----------------------------------------------------------------------------*/
/*-- Member Functions --------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* the rests of the DECIMAL sums of this state, kept over the calls of its    */
/* handlers: an operator may go on in another thread of the engine, whose     */
/* table (MathMacros.h) has not got them, or has old ones                     */
/*----------------------------------------------------------------------------*/
void Dynamic::vSumRest(bool bSave)
{
  if (! m_xDynamicT.m_afSumRest)
    return;
  if (! m_aSumRest) {
    if (! bSave)
      return;
    m_aSumRest = (char*) calloc(1, C_SUMREST_BYTES);
    RASSERT(m_aSumRest);
  }
  ((void (*)(void*, i8, i8)) m_xDynamicT.m_afSumRest)(m_aSumRest, C_SUMREST_BYTES, bSave ? 1 : 0);
}

/*----------------------------------------------------------------------------*/
/* get m_xDynamicT                                                             */
/*----------------------------------------------------------------------------*/
Dynamic_T* Dynamic::aDynamicT(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_DYNAMIC,_FOOTER_);

  return &m_xDynamicT;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
