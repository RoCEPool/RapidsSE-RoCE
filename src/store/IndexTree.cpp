/*============================================================================*/
/* IndexTree.cpp -- Index Partition                                            */
/*============================================================================*/

#include <algorithm>
#include <vector>
#include <cstdlib>
#include "BASE.h"

#include "IndexDef.hpp"

#include "Pay.hpp"
#include "Key.hpp"
#include "Ent.hpp"
#include "AM.hpp"
#include <string.h>

#include "RowCoder.hpp"
#include "HeadLine.hpp"
#include "TailLine.hpp"

#include "Crw.hpp"
#include "CrwPacker.hpp"
#include "CrwBuffer.hpp"
#include "RowInflator.hpp"

#include "EntBufSorter.hpp"

#include "SkipRoots.hpp"
#include "EntBuffer.hpp"
#include "IndexTree.hpp"
#include "CrvBuffer.hpp"
#include "TablePtn.hpp"
#include "Index.hpp"
#include "Table.hpp"

#include "ClangDynamic.h"
#include "StageHelp.hpp"
#include "Dynamic.hpp"
#include "LogicUnit.hpp"
#include "Pot.hpp"
#include "Tub.hpp"
#include "LglPtnMap.hpp"
#include "MY.hpp"
#include "Job.hpp"
#include "StatementCache.hpp"
#include <algorithm>
#include <vector>
#include <map>
#include <memory>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <string_view>
#include <cstddef>
#include "StatementCache.hpp"
#include "MY.hpp"
#include "Job.hpp"
#include <stdlib.h>
extern "C" void* aExtern_EntBufferNextEntry(void** ppEntBuffer, void* aPrevEntry);
extern "C" void vExtern_GbyHashFree(void* aIndexInfo);
namespace STORE {
  const i8* aColCacheColumn(void* pCrwBuffer, i8 iCol, void** ppPin);
  void vColCacheUnpin(void* pPin);
}
static void* aGbyHashFindGen(void* aIndexInfo, void* pEntWrk, void* aKey, i8 nPayloadBytes, bool* pbNew);
#include "Op.hpp"
#include "Stage.hpp"
#include "Stream.hpp"
#include "TablePtn.hpp"
#include "Index.hpp"
#include "CrwTablePtn.hpp"
#include "StreamDef.hpp"
#include "Column.hpp"
#include "CrwBuffer.hpp"
#include "LglPtnMap.hpp"
#include "StageSpec.hpp"
#include "OpSpec.hpp"

bool mbCheckPriorVec = false;

extern EnvFlags gxEnvFlags;;

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* safe cast                                                                  */
/*----------------------------------------------------------------------------*/
IndexTree* STORE::_pIndexTree(void* pAddr)
{
  IndexTree* pIndexTree = reinterpret_cast<IndexTree*>(pAddr);
  
  RASSERT_TYPE(pIndexTree,CN_INDEXTREE);
  
  return pIndexTree;
}

void* aNewIndexTree(void* pIndexDef, i8* piKind) {
  return IndexTree::aNewIndexTree((IndexDef*)pIndexDef, (eKE*) piKind);
}

/*----------------------------------------------------------------------------*/
/* operator new                                                               */
/*----------------------------------------------------------------------------*/
void* IndexTree::operator new(size_t)
{
  void* pObject = Heaps::pAllocate(CN_INDEXTREE);
  
  return pObject;
}

/*----------------------------------------------------------------------------*/
/* operator delete                                                            */
/*----------------------------------------------------------------------------*/
void IndexTree::operator delete(void* pDataAddress)
{
  IndexTree* pIndexTree = reinterpret_cast<IndexTree*>(pDataAddress);
  
  Heaps::vFree(pIndexTree);
}

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
IndexTree::IndexTree(Index* pIndex, IndexDef* pIndexDef, i8 i_TablePtn)
: Object(CN_INDEXTREE)
, m_okLock(this)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_pIndex = pIndex;
  m_pIndexDef = pIndexDef ? new IndexDef(pIndexDef) : nullptr;
  m_i_TablePtn = i_TablePtn;
  m_pRootEntBuffer  = nullptr;
  m_pPayStrBuffer = nullptr;
  
  m_nEntryBuffers  = 0;
  
  m_nTreeDeleteCnt = 0;
  m_nTreeInsertCnt = 0;

  m_bTreeDebug = false;
  m_nDeferred = -1;

  _checkInitialised_(CN_INDEXTREE);
  
  _postcondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
}

/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
IndexTree::~IndexTree(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  vTruncate();
  delete m_pIndexDef;
  delete m_pPayStrBuffer;
}

/*----------------------------------------------------------------------------*/
/*-- Externs -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
extern "C" void* aExtern_IndexTreeFindInsertGenAsc(void* aDynamic, i8 nPayloadBytes, bool *pbInsertedEntry) {

	// get Dynamic
	Dynamic_T* pDynamicT = (Dynamic_T*)aDynamic;

	// get the IndexTree
	IndexTree* pIndexTree = (IndexTree*)pDynamicT->m_xIndexInfoPL[0].m_aIndexTree;

	// get the key
	Key* aKey = (Key*)pDynamicT->m_xIndexInfoPL[0].m_aEntKey;

	// get the ent
	Ent* pEntInt = (Ent*)pDynamicT->m_xIndexInfoPL[0].m_aEntInt;

	// find and insert entry: in a hash table (vExtern_GbyHashFindGen), or in
	// the tree with the job tag /optimiser_off_hash_gbyagg
	Ent* pEntInserted = (Ent*) aGbyHashFindGen(&pDynamicT->m_xIndexInfoPL[0], pEntInt, aKey, nPayloadBytes, pbInsertedEntry);
	if (! pEntInserted)
		pEntInserted = pIndexTree->aFindInsertEntryAscGen(aKey, pEntInt, nPayloadBytes, pbInsertedEntry, &pDynamicT->m_iErrorCode);

	//pDynamicT->m_aiPayload = pEntInserted->aiPayload();

	pDynamicT->m_aiPayload = (i8 *) ((char *) pEntInserted
																	 + sizeof(struct Ent_int)
																	 + ((struct Ent_int *) pEntInserted)->m_iIntElm0
																	 + 8);

//	if (*pbInsertedEntry) {
//		// zero the payload
//
//		for (i8 i = 0; i < nPayloadBytes; i++)
//			pDynamicT->m_aiPayload[i] = 0;
//	}



	return pEntInserted;
}


extern "C" void* aExtern_IndexTreeAllotPayStr(void* pIndexTree, char* sStr) {
  return (void*)IndexTree::aAllotPayStr((IndexTree*)pIndexTree, (Stz*)sStr);
}
extern "C" void* aExtern_IndexTreeBegin(void* pIndexTree, void** ppEntBuffer) {
  return (void*)IndexTree::aIndexBegin((IndexTree*)pIndexTree, (EntBuffer**) ppEntBuffer);
}
extern "C" void* aExtern_IndexTreeFindEntry(void* aIndexTree, void* aKey) {
  return (void*)IndexTree::aFindEntry((IndexTree*) aIndexTree, (Key*) aKey);
}
extern "C" void* aExtern_IndexTreeFindEntryAsc(void* aIndexTree, void* aKey) {
  return (void*)IndexTree::aFindEntryAsc((IndexTree*) aIndexTree, (Key*) aKey);
}
extern "C" void* aExtern_IndexTreeFindEntryAscDsc(void* aIndexTree, void* aKey) {
  return (void*)IndexTree::aFindEntryAscDsc((IndexTree*) aIndexTree, (Key*) aKey);
}
extern "C" void* aExtern_IndexTreeFindEntry_hint(void* aIndexTree, void* aKey, void* aEnt_recent) {
  return (void*)IndexTree::aFindEntry_hint((IndexTree*) aIndexTree, (Key*) aKey, (Ent*) aEnt_recent);
}
extern "C" void* aExtern_IndexTreeInsertEnt(void* aIndexTree, void* aEnt, i8* piErrorCode) {
  return IndexTree::aInsertEnt((IndexTree*)aIndexTree, (Ent*)aEnt, piErrorCode);
}
extern "C" void* aExtern_IndexTreeInsertEntTop(void* aIndexTree, void* aEnt, void** aaEntBottom, i8 iTopCount, i8* piErrorCode) {
  return IndexTree::aInsertEntTop((IndexTree*)aIndexTree, (Ent*)aEnt, (Ent**)aaEntBottom,
                                  iTopCount, piErrorCode);
}
extern "C" void vExtern_IndexTreeTop(void* aDynamic, i8 iTopCol, i8 iTopCount) {

  Dynamic_T *pDynamicT = (Dynamic_T *) aDynamic;
  StreamDef* pStreamDef = _pStreamDef(pDynamicT->m_aStreamDefOut);

  IndexTree *pIndexTree = _pIndexTree(pDynamicT->m_xIndexInfoPL[0].m_aIndexTree);
  Pds *pPdsRowBuffer = _pPds(pDynamicT->m_xRowInfoIT[0].m_aPdsRowBuffer);

  try {
    Row *pRow = pPdsRowBuffer->pFirstRow();
    while (pRow) {

      *(i8 *) pDynamicT->m_xIndexInfoPL[0].m_aEntKey = pRow->iColVal_int(iTopCol);
      Ent::vPayloadCreate((Ent *) pDynamicT->m_xIndexInfoPL[0].m_aEntInt, pStreamDef->nColumns() - 1);

      Ent* pEnt = pIndexTree->pInsertEntTop_((Ent *) pDynamicT->m_xIndexInfoPL[0].m_aEntInt,
                                 (Ent **) &(pDynamicT->m_xIndexInfoPL[0].m_aEntBottom), iTopCount);

      if (pEnt) {
        pDynamicT->m_iRowsProcessed++;
        pDynamicT->m_aiPayload = (i8 *) ((char *) pEnt
                                         + sizeof(struct Ent_int)
                                         + 8);

        i8 iPayloadCol = 0;
        for (i8 iCol = 0; iCol < pStreamDef->nColumns(); iCol++) {
          if (iCol == iTopCol)
            continue;
          Column* pColumn = pStreamDef->pGetColumn(iCol);
          switch(pColumn->eColumnType()) {
            case CT_VARCHAR:
            case CT_CHAR: {
              //RASSERT(iPrevOp == 0);
              Stz* szSrcStz = pRow->szColVal_ofs(iCol);
              if ((i8)szSrcStz == C_DATUM_NULL) {
                pDynamicT->m_aiPayload[iPayloadCol++] = C_DATUM_NULL;
              }
              else {
                i8 nSrcSize = StrLib::nLength((char*)szSrcStz) + 1;
                pDynamicT->m_aiPayload[iPayloadCol] = (i8)pIndexTree->pAllotPayStr(szSrcStz)->szStz();
                // get the destination string
                char* szDstStz = (char*)pDynamicT->m_aiPayload[iPayloadCol++];

                char *d = szDstStz;
                const char *s = (char*)szSrcStz;

                memmove(d, s, (size_t)nSrcSize);   // the string and its NUL, in one copy
              }
            }
              break;
            default:
              pDynamicT->m_aiPayload[iPayloadCol++] = pRow->iColVal_int(iCol);
              break;
          }

        }

      }

      pRow = pPdsRowBuffer->pNextRow(pRow);

    }
  }
  catch (LowMemory xLowMemory) {
    pDynamicT->m_iErrorCode = EC_LOW_MEMORY;
  }
}

extern "C" void* aExtern_IndexTreeNew(void* aIndexDef, i8* aiKeyKind) {
	IndexTree *pIndexTree = new IndexTree(nullptr, (IndexDef *) aIndexDef, C_UNKNOWN);
	*aiKeyKind = (i8) ((IndexDef *) aIndexDef)->eKeyKind();
	return pIndexTree;
}

extern "C" void vExtern_IndexNew(void* aDynamic, i8 nNumCols, ColumnInfo* pColumnInfo, bool bPayload) {

	Dynamic_T* pDynamicT = (Dynamic_T*)aDynamic;
	EntWrk* pEntWrk = (EntWrk*)pDynamicT->m_xIndexInfoPL[0].m_aEntWrk;

	IndexDef* pIndexDef = new IndexDef;

	for (i8 i_Col = 0; i_Col < nNumCols; i_Col++) {
		pIndexDef->vAddColumn((Stz*)&pColumnInfo[i_Col].m_cColumnNm[0],
													(TypeId)pColumnInfo[i_Col].m_iColumnTypeId,
													pColumnInfo[i_Col].m_bIsAscending);

		if (pColumnInfo[i_Col].m_bIsAscending == 0)
			pIndexDef->vHasDescending(true);
	}

	pDynamicT->m_xIndexInfoPL[0].m_aIndexDef = pIndexDef;

  IndexTree* pIndexTree = new IndexTree(nullptr, pIndexDef, C_UNKNOWN);

	EntWrk::vEntKind(pEntWrk, bPayload, pIndexDef->eKeyKind());

	pDynamicT->m_xIndexInfoPL[0].m_aIndexTree = pIndexTree;
	pDynamicT->m_xIndexInfoPL[0].m_aEntLast = nullptr;   // no previous row yet
	vExtern_GbyHashFree(&pDynamicT->m_xIndexInfoPL[0]);
}

extern "C" void vExtern_IndexFind(void* aIndexInfo, char* aTableName, char* aIndexName) {

	LglPtn tLglPtn;
	IndexInfo* pIndexInfo = (IndexInfo*)aIndexInfo;

	Table* pTable = AM::pTableFind((Stz*)aTableName);
	Index* pIndex = pTable->pFindIndex((Stz*)aIndexName);

	pIndexInfo->m_aIndexDef = pIndex->pIndexDef();

	StreamDef* pStreamDef = pTable->pStreamDef();
	Op* pOp = MY::pOp();

	if (pStreamDef->bReplicated()) {

		Stage*  pStage   = pOp->pStage();
		Stream* pStream0 = pStage->pGet(0);
		Op*     pOp0_0   = pStream0->pGet(0);

		tLglPtn = pOp0_0->tLglPtn();
	}
	else {
		tLglPtn = pOp->tLglPtn();
	}

	i8 i_TablePtn = pTable->iPtnNoToTablePtn(tLglPtn);
	TablePtn* pTablePtn = pTable->pTablePtn(i_TablePtn);

	i8 iIndexNo = pIndex->iIndexNo();
	pIndexInfo->m_aIndexTree = pTablePtn->pIndexTree(iIndexNo);
	pIndexInfo->m_aTable = pTablePtn;   // a hash join scans its buffers
}

/*----------------------------------------------------------------------------*/
/* position at entry greater than equal to given gen key                      */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionGE_gen(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer *pEntBuffer = nullptr;
	Ent *aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_gen(aKey);
	if (!pEntBuffer) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_gen(aKey);
	if (!aEnt) {
		pIndexInfo->m_aEntInt = nullptr;
	  return;
  }

	aEnt = EntBuffer::pMoveToGreaterEqualEntry_gen(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntBuffer = pEntBuffer;
	pIndexInfo->m_aEntInt = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
/* position at entry greater than equal to given int key                      */
/*----------------------------------------------------------------------------*/
// the range of the key from the join hash of the index (JoinHash, below)
static void vJoinHashRange(IndexInfo* pIndexInfo);
static bool bJoinHashNow(IndexInfo* pIndexInfo);

extern "C" void vExtern_IndexTreePositionGE_int(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	if (pIndexInfo->m_aJoinHash) {
		vJoinHashRange(pIndexInfo);
		return;
	}
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	// a tree that is not filled: a join hash in its place
	if (pIndexTree->bDeferred() && bJoinHashNow(pIndexInfo)) {
		vJoinHashRange(pIndexInfo);
		return;
	}
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer *pEntBuffer = nullptr;
	Ent *aEnt = nullptr;

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
	//	pEntBuffer = pIndexTree->pPositionH0Buffer_int(aKey);
	//	if (!pEntBuffer) {
	//		pIndexInfo->m_aEntInt = nullptr;
	//		return;
	//	}

	pIndexTree->vReady("position");
	EntBuffer* pRootBuffer = pIndexTree->pRootBuffer();
	if ( !  pRootBuffer) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	if (pRootBuffer->iBufferHeight() == 0)
		pEntBuffer = pRootBuffer;
	else
		pEntBuffer = pRootBuffer->pFindLeafBuffer_intO(aKey);
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

	aEnt = pEntBuffer->aFindEntryBefore_MoveGE_int(aKey, &pEntBuffer);
	if (!aEnt) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	//aEnt = EntBuffer::pMoveToGreaterEqualEntry_int(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntBuffer = pEntBuffer;
	pIndexInfo->m_aEntInt = (Ent_int*)aEnt;
	// for vExtern_IndexTreePositionLE_int with the same key
	pIndexInfo->m_aEntLast = aEnt;
	pIndexInfo->m_iKeyLast = ELM0_OF_KEY(aKey);
}

/*----------------------------------------------------------------------------*/
/* position at entry greater than given general key                           */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionGT_gen(void* aIndexInfo) {

  IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_gen(aKey);
	if ( !pEntBuffer ) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_gen(aKey);
	if ( !aEnt ) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToGreaterThanEntry_gen(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntBuffer = pEntBuffer;
	pIndexInfo->m_aEntInt = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
/* position at entry greater than given integer key                           */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionGT_int(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_int(aKey);
	if ( !pEntBuffer ) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_int(aKey);
	if ( !aEnt ) {
		pIndexInfo->m_aEntInt = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToGreaterThanEntry_int(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntBuffer = pEntBuffer;
	pIndexInfo->m_aEntInt = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
//* position at entry less than equal to given general key                    */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionLE_gen(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_gen(aKey);
	if ( !pEntBuffer ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_gen(aKey);
	if ( !aEnt ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToNextEntry(aEnt, &pEntBuffer);
	if ( !aEnt ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToGreaterThanEntry_gen(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntUpper = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
//* position at entry less than equal to given integer key                    */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionLE_int(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	// (the range from a join hash has its upper end already)
	if (pIndexInfo->m_aJoinHash)
		return;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pIndexInfo->m_aEntUpper = nullptr;

	// An index join positions at the first entry >= key (PositionGE) and then
	// here at the first entry > the same key: when PositionGE has just found
	// the first entry for this key, move on from it instead of descending the
	// tree a second time.
	if (pIndexInfo->m_aEntLast && pIndexInfo->m_aEntLast == (void*) pIndexInfo->m_aEntInt &&
	    pIndexInfo->m_iKeyLast == ELM0_OF_KEY(aKey) && pIndexInfo->m_aEntBuffer &&
	    ! pIndexInfo->m_bNoLeShortcut) {
		pEntBuffer = (EntBuffer*) pIndexInfo->m_aEntBuffer;
		aEnt = EntBuffer::pMoveToGreaterThanEntry_int((Ent*) pIndexInfo->m_aEntInt, aKey, &pEntBuffer);
		pIndexInfo->m_aEntUpper = (Ent_int*)aEnt;
		return;
	}

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

	//	pEntBuffer = pIndexTree->pPositionH0Buffer_int(aKey);
	//	if ( !pEntBuffer ) {
	//		pIndexInfo->m_aEntUpper = nullptr;
	//		return;
	//	}

	pIndexTree->vReady("position");
	EntBuffer* pRootBuffer = pIndexTree->pRootBuffer();
	if ( !  pRootBuffer) {
		return;
	}

	if (pRootBuffer->iBufferHeight() == 0)
		pEntBuffer = pRootBuffer;
	else
	  pEntBuffer = pRootBuffer->pFindLeafBuffer_intO(aKey);

	// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -

	aEnt = pEntBuffer->aFindEntryBefore_int(aKey);
	if ( !aEnt ) {
		return;
	}

	aEnt = EntBuffer::pMoveToNextEntry(aEnt, &pEntBuffer);
	if ( !aEnt ) {
		return;
	}

	aEnt = EntBuffer::pMoveToGreaterThanEntry_int(aEnt, aKey, &pEntBuffer);

	pIndexInfo->m_aEntUpper = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
/* position at entry less than given general key                              */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionLT_gen(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_gen(aKey);
	if ( !pEntBuffer ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_gen(aKey);
	if ( !aEnt ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToNextEntry(aEnt, &pEntBuffer);

	pIndexInfo->m_aEntUpper = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
/* position at entry less than given general key                              */
/*----------------------------------------------------------------------------*/
extern "C" void vExtern_IndexTreePositionLT_int(void* aIndexInfo) {

	IndexInfo *pIndexInfo = (IndexInfo *) aIndexInfo;
	IndexTree *pIndexTree = (IndexTree *) pIndexInfo->m_aIndexTree;
	Key *aKey = (Key *) pIndexInfo->m_aEntKey;

	EntBuffer* pEntBuffer = nullptr;
	Ent* aEnt = nullptr;

	pEntBuffer = pIndexTree->pPositionH0Buffer_int(aKey);
	if ( !pEntBuffer ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = pEntBuffer->aFindEntryBefore_int(aKey);
	if ( !aEnt ) {
		pIndexInfo->m_aEntUpper = nullptr;
		return;
	}

	aEnt = EntBuffer::pMoveToNextEntry(aEnt, &pEntBuffer);

	pIndexInfo->m_aEntUpper = (Ent_int*)aEnt;
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* dump data                                                                  */
/*----------------------------------------------------------------------------*/
void IndexTree::vDump(eCN eClass, Object* pObject, Stz* aTab)
{
  UNUSED(eClass);
  UNUSED(pObject);
  UNUSED(aTab);
}

/*----------------------------------------------------------------------------*/
/* allocate a pay load string                                                  */
/*----------------------------------------------------------------------------*/
char* IndexTree::aAllotPayStr(IndexTree* pIndexTree, Stz* szStz) {

  _static_

  return (char*)pIndexTree->pAllotPayStr(szStz)->szStz();
}

/*----------------------------------------------------------------------------*/
/* begin linear traverse                                                      */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aIndexBegin(IndexTree* pIndexTree, EntBuffer** ppEntBuffer)
{
  _static_

  // indextree ?
  if ( ! pIndexTree )
    return nullptr;

  if (! *ppEntBuffer)
    pIndexTree->vReady("walk");

  //pIndexTree->vDump(false);

  EntBuffer* pEntBuffer = *ppEntBuffer;
  Ent* aEnt = nullptr;

  pEntBuffer = pIndexTree->pFirstH0Buffer();

  if (pEntBuffer)
    aEnt = pEntBuffer->aLeadEntry();

  *ppEntBuffer = pEntBuffer;

  return aEnt;
}

/*----------------------------------------------------------------------------*/
/* insert an entry for given row into this index at level 0                   */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aInsertEnt(IndexTree* pIndexTree, Ent* pEnt, i8* piErrorCode)
{
  _static_

  try {
    Ent *aInsertedEntry = pIndexTree->aInsertEntry(pEnt);

    //RASSERT(pIndexTree->pRootBuffer()->bVerify());
    //pIndexTree->vDump(false);

    return aInsertedEntry;
  }
  catch (LowMemory xLowMemory) {
    *piErrorCode = EC_LOW_MEMORY;
    return nullptr;
  }
}

/*----------------------------------------------------------------------------*/
/* insert an entry for given row into this index at level 0                   */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aInsertEntTop(IndexTree* pIndexTree, Ent* pEnt, Ent** ppEntBottom,
                              i8 iTopCount, i8* piErrorCode)
{
  _static_

  try {
    return pIndexTree->pInsertEntTop_(pEnt, ppEntBottom, iTopCount);
  }
  catch (LowMemory xLowMemory) {
    *piErrorCode = EC_LOW_MEMORY;
    return nullptr;
}
}

/*----------------------------------------------------------------------------*/
/* new an indextree                                                           */
/*----------------------------------------------------------------------------*/
IndexTree* IndexTree::aNewIndexTree(IndexDef* pIndexDef, eKE* peKind)
{
  IndexTree* pIndexTree = new IndexTree(nullptr, pIndexDef, C_UNKNOWN);
  *peKind = pIndexDef->eKeyKind();

  return pIndexTree;
}

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* allot a pay load string                                                    */
/*----------------------------------------------------------------------------*/
PayStr* IndexTree::pAllotPayStr(Stz* szStz)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  if (! m_pPayStrBuffer) {
    m_pPayStrBuffer = new PayStrBuffer;
  }

  PayStr* pPayStr = new (m_pPayStrBuffer,szStz) PayStr;

  return pPayStr;
}

/*----------------------------------------------------------------------------*/
/* get the index buffers used                                                 */
/*----------------------------------------------------------------------------*/
i8 IndexTree::nBufferCount(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  i8 nBufferCount = 0;
  if (m_pRootEntBuffer)
    m_pRootEntBuffer->vBufferCount(nBufferCount);
  
  return nBufferCount;
}

/*----------------------------------------------------------------------------*/
/* compact the index                                                          */
/*----------------------------------------------------------------------------*/
void IndexTree::vCompact(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  TRACE_COMPACT( vTrace("IndexTree::vCompact\n"_Stz); )
  
  mbCheckPriorVec = true;
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // get the number of H1 buffers
  
#ifdef WITH_TRACE_INDEX_COMPACTION
  EntBuffer* pH1First = pFirstH1Buffer();
  i8 nP1Buffers = pH1First ? pH1First->iLengthList() : 0;
#endif
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // step thru each H1 buffer in the index
  
  i8 iH1BufferNo = -1;
  UNUSED(iH1BufferNo);

  for (EntBuffer* pH1 = pFirstH1Buffer(); pH1; pH1 = pH1->pNextEntBuffer()) {
    
    iH1BufferNo++;

#ifdef WITH_TRACE_INDEX_COMPACTION
     if (0 == iH1BufferNo % 10)
      vTrace("Compaction Progress: Partition %lld: H1 Buffer %lld of %lld\n"_Stz,
             m_i_TablePtn,iH1BufferNo,nP1Buffers);
#endif
    
    TRACE_COMPACT( vTrace("  Compacting H1 %lld\n"_Stz,pH1->iBufferNo()); )
    //vTrace("  Compacting H1 %lld\n"_Stz,pH1->iBufferNo());
    
    //ASSERT(pH1->bVerifySkipListEntry());
    
    //continue;
    
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // get the first H0 and the sublist which follows
    
    // get the first H0 of current H1
    EntBuffer* pFirstH0 = pH1->pFirstChildBuffer();
    
    TRACE_COMPACT( pFirstLeftH0->vShowSubList(); )
    
    // get the sublist after the first H0 of current H1
    EntBuffer* pH0SubList = pFirstH0->pUnlinkSubList();
    if (! pH0SubList)
      continue;
    
    i8 iSubListLength = pH0SubList->iLengthSubList();
    UNUSED(iSubListLength);
    
    TRACE_COMPACT( pH0SubList->vShowSubList(); )
    
    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // copy each key in each H0 of sublist leftwards into (new) H0 buffers
    
    // first reinit the H1 buffer
    EntBuffer::vCopyReInitH1(pH1,pFirstH0);
    
    // foreach right H0 in sublist
    EntBuffer* pLeftH0 = pFirstH0;
    while (EntBuffer* pRightH0 = pPopSubList(&pH0SubList)) {
      
      TRACE_COMPACT( if (pSubList) pSubList->vShowSubList(); )
      
      //vTrace("Sublist: %lld\n"_Stz,--iSubListLength);
      
      // copy contents of right H0 leftwards
      EntBuffer::vCopyLeftH0(&pLeftH0,pRightH0);
      
      // delete the right H0
      delete pRightH0;
      
    }
    // build the skip list for dangling left H0
    pLeftH0->vBuildSkipListSorted();
    
    //pH1->bVerifyKeyBufferOrder();
  }
  
  if (KE_INT != m_pIndexDef->eKeyKind())
    return;
  
  EntBuffer* pEntBuffer = pRootBuffer();
  if ( !pEntBuffer )
    return;
  
  EntBufSorter* pEntBufSorter = new EntBufSorter;

  if (pEntBuffer->iBufferHeight())
     pEntBuffer = pEntBuffer->pFirstChildBuffer();

  for (;
       pEntBuffer;
       pEntBuffer = pEntBuffer->pNextEntBuffer()) {
    
    pEntBufSorter->vSort_int(pEntBuffer);

  }
  
  delete pEntBufSorter;

}

/*----------------------------------------------------------------------------*/
/* count the index entries at H0 level                                        */
/*----------------------------------------------------------------------------*/
i8 IndexTree::iCountH0Entries(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  i8 iCount = 0;
  EntBuffer* pEntBuffer = pFirstH0Buffer();

  while (pEntBuffer) {
    iCount += pEntBuffer->nItems();
    pEntBuffer = pEntBuffer->pNextEntBuffer();
  }
  
  return iCount;
}

/*----------------------------------------------------------------------------*/
/* delete an entry from an entryBuffer                                        */
/*----------------------------------------------------------------------------*/
void IndexTree::vDelete(EntBuffer* pEntryBuffer, Ent* pEnt)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // purge the entry
  
//  vTrace("x x x x x x x x x x x x x x x x x x x x x x x x x x x x \n"_Stz,pEnt);
//  vTrace("Delete Ent %p\n"_Stz,pEnt);
//  vTrace("nItems %lld\n"_Stz,
//         m_pRootEntBuffer->nItems());
//  m_pRootEntBuffer->vDumpItems();
  
  pEntryBuffer->vPurgeUpwards(pEnt, &m_pRootEntBuffer);
  
//  vTrace("z z z z z z z z z z z z z z z z z z z z z z z z z z z z  \n"_Stz,pEnt);
//  m_pRootEntBuffer->vDumpItems();
//  vTrace("nItems %lld\n"_Stz,
//         m_pRootEntBuffer->nItems());
}

/*----------------------------------------------------------------------------*/
/* dump the index                                                             */
/*----------------------------------------------------------------------------*/
void IndexTree::vDump(bool bSameHeight)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  if (bSameHeight) {
    EntBuffer* pEntBuffer = m_pRootEntBuffer;
    
    while (pEntBuffer) {
      pEntBuffer->vShow();
      pEntBuffer = pEntBuffer->pNextEntBuffer();
    }
  }
  else {
    // start with the root
    if (m_pRootEntBuffer)
      m_pRootEntBuffer->vDump(true);
  }
}

/*----------------------------------------------------------------------------*/
/* get number of ent buffers                                                  */
/*----------------------------------------------------------------------------*/
i8 IndexTree::nEntBuffers(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
    
  return m_nEntryBuffers;
}

/*----------------------------------------------------------------------------*/
/* dec number of ent buffers                                                  */
/*----------------------------------------------------------------------------*/
void IndexTree::vEntBuffersDec(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
    
  m_nEntryBuffers --;
}

/*----------------------------------------------------------------------------*/
/* inc number of ent buffers                                                  */
/*----------------------------------------------------------------------------*/
void IndexTree::vEntBuffersInc(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
    
  m_nEntryBuffers ++;
}

/*----------------------------------------------------------------------------*/
/* get the first H1 buffer                                                    */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pFirstH1Buffer(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  EntBuffer* pEntBuffer = m_pRootEntBuffer;
  
  if ( ! pEntBuffer )
    return nullptr;
  
  if (pEntBuffer->iBufferHeight() == 0)
    return nullptr;
  
  if (pEntBuffer->iBufferHeight() == 1)
    return pEntBuffer;
  
  while (pEntBuffer) {
    
    Ent* aFirstEntry = pEntBuffer->aLeadEntry();
    pEntBuffer = EntBuffer::pRefdEntBuffer(aFirstEntry);
    
    if (pEntBuffer->iBufferHeight() == 1) {
      return pEntBuffer;
    }
  }
  
  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* get the first H0 buffer                                                    */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pFirstH0Buffer(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  EntBuffer* pEntBuffer = m_pRootEntBuffer;
  
  if ( ! pEntBuffer )
    return nullptr;
  
  if (pEntBuffer->iBufferHeight() == 0)
    return pEntBuffer;
  
  while (pEntBuffer) {
    
    Ent* aFirstEntry = pEntBuffer->aLeadEntry();
    
    pEntBuffer = EntBuffer::pRefdEntBuffer(aFirstEntry);
    
    if (pEntBuffer->iBufferHeight() == 0) {
      return pEntBuffer;
    }
  }
  
  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* get reference given key                                                    */
/*----------------------------------------------------------------------------*/
Rrf IndexTree::xwGetRef(Key* aFindKey)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  Rrf xwNilRef;

  EntBuffer* pEntBuffer = pPositionH0Buffer(aFindKey);
  if (! pEntBuffer)
    return xwNilRef;

  Ent* aEntPos = pEntBuffer->aFindEntryBefore(aFindKey);
  if (! aEntPos)
    return xwNilRef;

  aEntPos = EntBuffer::pMoveToNextEntry(aEntPos,&pEntBuffer);
  
  //! ALKA added:
  // could be the last entry ...
  if ( ! aEntPos ) {
    return xwNilRef;;
  }
  
  eKC eCompare = Key::eCompare(pIndexDef(),aEntPos->aKey(),aFindKey);
  if (KC_SAME != eCompare)
    return xwNilRef;

  return aEntPos->rxRef();
}

/*----------------------------------------------------------------------------*/
/* get the index                                                              */
/*----------------------------------------------------------------------------*/
Index* IndexTree::pIndex(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_pIndex;
}

/*----------------------------------------------------------------------------*/
/* get the indexDef                                                           */
/*----------------------------------------------------------------------------*/
IndexDef* IndexTree::pIndexDef(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_pIndex ? m_pIndex->pIndexDef() : m_pIndexDef;
}

/*----------------------------------------------------------------------------*/
/* insert entries for pCrwBuffer into this index at level 0                   */
/*----------------------------------------------------------------------------*/
void IndexTree::vInsertEntries(CrwBuffer* pCrwBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  WriteGuard oWrite(this);          // against the walks of other threads (IndexTree.hpp)

  //pEntBuffer->vShow();

  StreamDef* pStreamDef = pCrwBuffer->pStreamDef_dbuff();
  i8* aiaColSet = m_pIndexDef->aiaColSet();

  EntWrk xEntWrk;

  i8* aiDstk;
  HeadLine* aHeadLine;
  
  Rrf xRowRef;
  xRowRef.vBuffer(pCrwBuffer->iBufferNo());

  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // iterate thru each crw in buffer
  
  i8 nRows = pCrwBuffer->nRows();

  // Integer keys go in in key order, not in row order: the rows of a buffer that follow each
  // other in key order end in the same leaf or the next one, so a leaf and the path to it are
  // read once for a run of rows and not once per row from cold memory. (The load of lineitem
  // spent four tenths of its time looking for the place of an entry, with five indexes of keys
  // in no order; that share grows with the tree.) Rows with the same key keep their order.
  // Environment variable SE_INDEX_INSERT_SORT=0 inserts in row order as before.
  static const bool bSortInsert = ! (getenv("SE_INDEX_INSERT_SORT") && atoi(getenv("SE_INDEX_INSERT_SORT")) == 0);
  std::vector<std::pair<i8, i8>> vOrder;
  if (bSortInsert && KE_INT == m_pIndexDef->eKeyKind() && nRows > 1) {
    vOrder.resize(nRows);
    for (i8 i_Row = 0; i_Row < nRows; i_Row++) {
      xEntWrk.vReset();
      aiDstk = ((i8*)xEntWrk.aKey()) - 1;
      aHeadLine = pCrwBuffer->aGetHead(i_Row);
      RowInflator::vInflate_Key_into_ElementArray(&aiDstk,aHeadLine,aiaColSet,
                               pStreamDef,m_pIndexDef,SI_KEY);
      xEntWrk.aEnt()->vKind(KE_INT);
      vOrder[i_Row] = { xEntWrk.aEnt()->iIntElm0(), i_Row };
    }
    std::sort(vOrder.begin(), vOrder.end());
  }

  for (i8 i_Next = 0; i_Next < nRows; i_Next++) {
    i8 i_Row = vOrder.empty() ? i_Next : vOrder[i_Next].second;

    xEntWrk.vReset();
    
    xRowRef.vItem(i_Row);
    xEntWrk.vRef(xRowRef);
    
    if (KE_INT == m_pIndexDef->eKeyKind()) {

      aiDstk = ((i8*)xEntWrk.aKey()) - 1;
      aHeadLine = pCrwBuffer->aGetHead(i_Row);

      RowInflator::vInflate_Key_into_ElementArray(&aiDstk,aHeadLine,aiaColSet,
                               pStreamDef,m_pIndexDef,SI_KEY);
      xEntWrk.aEnt()->vKind(KE_INT);
    }
    else {
      vExtractKey(&xEntWrk,pCrwBuffer,i_Row);
    }
    
    Ent* aInsertedEntry = EntBuffer::aInsertEntTree(xEntWrk.aEnt(),&m_pRootEntBuffer);
    ASSERT(aInsertedEntry);
    UNUSED(aInsertedEntry);
  }
}

/*----------------------------------------------------------------------------*/
/* insert entry into this index at level 0 for iTop entries                   */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::pInsertEntTop_(Ent* aEnt, Ent** ppEntBottom, i8 iTopCount)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  Ent* pEntBottom = *ppEntBottom;
  EntBuffer* pEntBuffer;

  //vTrace("*** ENTRY : %lld\n"_Stz, aEnt->iIntElm0());

  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }

  if (!*ppEntBottom) {
    Ent* aInsertedEntry = EntBuffer::aInsertEntTree(aEnt,&m_pRootEntBuffer);
    *ppEntBottom = aInsertedEntry;
    return aInsertedEntry;
  }

  if (m_nTreeInsertCnt < iTopCount) {
    Ent *aInsertedEntry = EntBuffer::aInsertEntTree(aEnt, &m_pRootEntBuffer);
    if (pEntBottom->iIntElm0() > aEnt->iIntElm0())
      *ppEntBottom = aInsertedEntry;
    return aInsertedEntry;
  }

  //vDump(false);
  if (pEntBottom->iIntElm0() < aEnt->iIntElm0()) {

    Ent *aInsertedEntry = EntBuffer::aInsertEntTree(aEnt, &m_pRootEntBuffer);

    // delete the first key
    Ent* aFirstEnt = IndexTree::aIndexBegin(this, &pEntBuffer);

    // update the bottom entry
    *ppEntBottom = pEntBuffer->pMoveToNextEntry(aFirstEnt, &pEntBuffer);

    pEntBuffer->vDeleteEntry(&aFirstEnt);

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    //vTreeDeleteInc();
    //vDump(false);
    return aInsertedEntry;
  }

  return nullptr;
}

/*----------------------------------------------------------------------------*/
/* insert a given entry into this index tree starting at leaf / height 0      */
/*----------------------------------------------------------------------------*/
bool IndexTree::bInsertEntry(Ent* aEnt)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  m_okLock.vGrabWrite();                                           //! GRAB LOCK
  
  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }
  
  Ent* aInsertedEntry = EntBuffer::aInsertEntTree(aEnt,&m_pRootEntBuffer);
  ASSERT(aInsertedEntry);
  UNUSED(aInsertedEntry);
  
  //m_pRootEntBuffer->bVerify();
  
  m_okLock.vDropWrite();                                           //! DROP LOCK
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* insert an entry for given row into this index at level 0                   */
/*----------------------------------------------------------------------------*/
bool IndexTree::bInsertEntry(CrwBuffer* pCrwBuffer, i8 i_Row, Rrf& xRowRef)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_okLock.vGrabWrite();
  
  EntWrk xEntWrk;
  vExtractKey(&xEntWrk,pCrwBuffer,i_Row);
  xEntWrk.vRef(xRowRef);
  
  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }
  
  Ent* aInsertedEntry = EntBuffer::aInsertEntTree(xEntWrk.aEnt(),&m_pRootEntBuffer);
  ASSERT(aInsertedEntry);
  UNUSED(aInsertedEntry);

  //m_pRootEntBuffer->bVerify();
  
  m_okLock.vDropWrite();
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* insert an entry for given row into this index at level 0                   */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aInsertPayloadEntry(EntWrk& xEntWrk, i8 nPayloadBytes)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_okLock.vGrabWrite();
  
  xEntWrk.vPayload(true);
  xEntWrk.vPayloadBytes(nPayloadBytes);
  
  byte* ayPayLoad = xEntWrk.ayPayload();
  RndLib::vBytes(ayPayLoad,nPayloadBytes);

  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }
  
  Ent* aInsertedEntry = EntBuffer::aInsertEntTree(xEntWrk.aEnt(),&m_pRootEntBuffer);
  ASSERT(aInsertedEntry);
  UNUSED(aInsertedEntry);

  //m_pRootEntBuffer->bVerify();
  
  m_okLock.vDropWrite();
  
  return aInsertedEntry;
}

/*----------------------------------------------------------------------------*/
/* insert an entry for given row into this index at level 0                   */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aInsertEntry(Ent* pEnt)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_okLock.vGrabWrite();
  
  if (! m_pRootEntBuffer) {
    EntBuffer* pRootBuffer = pNewRootBuffer();
    UNUSED(pRootBuffer);
  }
  
  Ent* aInsertedEntry = EntBuffer::aInsertEntTree(pEnt,&m_pRootEntBuffer);
  ASSERT(aInsertedEntry);
  
  //m_pRootEntBuffer->bVerify();
  
  m_okLock.vDropWrite();

  //vDump(false);

  return aInsertedEntry;
}

/*----------------------------------------------------------------------------*/
/* get the key kind                                                           */
/*----------------------------------------------------------------------------*/
eKE IndexTree::eKeyKind(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_pIndexDef->eKeyKind();
}
                            
/*----------------------------------------------------------------------------*/
/* build skip lists for the index                                             */
/*----------------------------------------------------------------------------*/
void IndexTree::vLazyBuild(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_pRootEntBuffer->vLazyBuild();
}

/*----------------------------------------------------------------------------*/
/* pop entry buffer from sub list                                             */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pPopSubList(EntBuffer** ppSubList)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  EntBuffer* pTopBuffer = *ppSubList;
  
  if (! pTopBuffer)
    return nullptr;
  
  *ppSubList = (*ppSubList)->pNextEntBuffer();
  
  pTopBuffer->vNextEntBuffer(nullptr);
  pTopBuffer->vPrevEntBuffer(nullptr);
  
  if (*ppSubList)
    (*ppSubList)->vPrevEntBuffer(nullptr);
  
  return pTopBuffer;
}

/*----------------------------------------------------------------------------*/
/* position to the first H0 buffer which has given key                        */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pPositionH0Buffer(Key* aFindKey)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  if (m_pRootEntBuffer)
    return m_pRootEntBuffer->pFindLeafBuffer(aFindKey);
  else
    return nullptr;
}

/*----------------------------------------------------------------------------*/
/* position to the first H0 buffer which has given key                        */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pPositionH0Buffer_gen(Key* aFindKey)
{
	_precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

	vReady("position");

	if (m_pRootEntBuffer) {
		return m_pRootEntBuffer->pFindLeafBuffer_gen(aFindKey);
	}
	else
		return nullptr;
}

/*----------------------------------------------------------------------------*/
/* position to the first H0 buffer which has given key                        */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pPositionH0Buffer_int(Key* aFindKey)
{
	_precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

	vReady("position");

	if (m_pRootEntBuffer) {
		return m_pRootEntBuffer->pFindLeafBuffer_int(aFindKey);
	}
	else
		return nullptr;
}

/*----------------------------------------------------------------------------*/
/* position to the first H0 buffer which has given key                        */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aPositionPriorEntry(Key* aFindKey, EntBuffer** ppEntBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  EntBuffer* pEntBuffer;
  
  // root buffer ?
  if ( ! m_pRootEntBuffer )
    return nullptr;
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -  - - - - - - -
  // position at H0 buffer
  pEntBuffer = m_pRootEntBuffer->pFindLeafBuffer(aFindKey);
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -  - - - - - -
  // position at prior entry
  Ent* aEnt_prior = pEntBuffer->aFindEntryBefore(aFindKey);
  
  // entry ?
  if ( ! aEnt_prior )
    return nullptr;
  
  // return the prior entry and the buffer
  *ppEntBuffer = pEntBuffer;
  return aEnt_prior;

}

/*----------------------------------------------------------------------------*/
/* position to the first H0 buffer which has given key                        */
/*----------------------------------------------------------------------------*/
Ent* IndexTree::aPositionPriorEntryAsc(Key* aFindKey, EntBuffer** ppEntBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);

  EntBuffer* pEntBuffer;

  // root buffer ?
  if ( ! m_pRootEntBuffer )
    return nullptr;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -  - - - - - - -
  // position at H0 buffer
  pEntBuffer = m_pRootEntBuffer->pFindLeafBuffer(aFindKey);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -  - - - - - -
  // position at prior entry
  Ent* aEnt_prior = pEntBuffer->aFindEntryBefore(aFindKey);

  // entry ?
  if ( ! aEnt_prior )
    return nullptr;

  // return the prior entry and the buffer
  *ppEntBuffer = pEntBuffer;
  return aEnt_prior;

}

/*----------------------------------------------------------------------------*/
/* create a new root buffer                                                   */
/*----------------------------------------------------------------------------*/
EntBuffer* IndexTree::pNewRootBuffer(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  ASSERT(! m_pRootEntBuffer);
  
  m_pRootEntBuffer = new EntBuffer(this);

  LglPtn tLglPtn;
  tLglPtn = m_i_TablePtn;
  m_pRootEntBuffer->vLglPtn(tLglPtn);

  return m_pRootEntBuffer;
}

/*----------------------------------------------------------------------------*/
/* set root buffer                                                            */
/*----------------------------------------------------------------------------*/
void IndexTree::vRootBuffer(EntBuffer* pRootBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_pRootEntBuffer = pRootBuffer;
}

/*----------------------------------------------------------------------------*/
/* truncate the index                                                         */
/*----------------------------------------------------------------------------*/
void IndexTree::vTruncate(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_okLock.vGrabWrite();
  
  if (m_pRootEntBuffer)
    m_pRootEntBuffer->vTruncate();
  
  m_pRootEntBuffer    = nullptr;
  
  m_okLock.vDropWrite();
}

/*----------------------------------------------------------------------------*/
/* verify                                                                     */
/*----------------------------------------------------------------------------*/
bool IndexTree::bVerify(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  if (m_pRootEntBuffer)
    return m_pRootEntBuffer->bVerify();

  return true;
}

/*----------------------------------------------------------------------------*/
/* verify index from root                                                     */
/*----------------------------------------------------------------------------*/
bool IndexTree::bVerifyIndex(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  if (m_pRootEntBuffer)
    return m_pRootEntBuffer->bVerify();
  
  return true;
}

/*----------------------------------------------------------------------------*/
/* extract a key from row into EntWrk                                         */
/*----------------------------------------------------------------------------*/
void IndexTree::vExtractKey(EntWrk* pEntWrk, CrwBuffer* pCrwBuffer, i8 i_Row)
{
  // create a row
  HV_RowSingle hvRowSingle(pCrwBuffer->pStreamDef_dbuff());
  
  IndexDef* pIndexDef = m_pIndex->pIndexDef();
  
  i8 nIdxCols = pIndexDef->nColumns();
  
  for (i8 i_IdxCol = 0; i_IdxCol < nIdxCols; i_IdxCol++) {
    
    // get the column from the index column vector
    Column* pColumn = pIndexDef->pGetColumn(i_IdxCol);
    
    // mark column to be retrieved
    i8 iColumn = pColumn->iColumnNo();
    hvRowSingle->m_abGetCol[iColumn] = true;
  }
  
  // get the inflated compact row
  pCrwBuffer->vGetRow_single(hvRowSingle, i_Row);
  
  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  
  if (KE_INT == eKeyKind()) {
    
    Column* pCol = pIndexDef->pGetColumn(0);
    i8 iVal = hvRowSingle->iColVal(pCol->iColumnNo());
    pEntWrk->aEnt()->vKind(KE_INT);
    pEntWrk->aEnt()->vIntElm0(iVal);
    
    return;
  }
  
  for (i8 i_Column = 0; i_Column < nIdxCols; i_Column++) {
    
    Column* pColumn = pIndexDef->pGetColumn(i_Column);
    
    // add the column value to the key
    pEntWrk->vAppendElement(hvRowSingle, pColumn);
  }
  
}

/*----------------------------------------------------------------------------*/
/* get tree debug mode?                                                       */
/*----------------------------------------------------------------------------*/
bool IndexTree::bTreeDebug(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_bTreeDebug;
}

/*----------------------------------------------------------------------------*/
/* set tree debug mode?                                                       */
/*----------------------------------------------------------------------------*/
void IndexTree::vTreeDebug(bool bDebug)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_bTreeDebug = bDebug;
}

/*----------------------------------------------------------------------------*/
/* get running delete count                                                   */
/*----------------------------------------------------------------------------*/
i8 IndexTree::nTreeDeleteCnt(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_nTreeDeleteCnt;
}

/*----------------------------------------------------------------------------*/
/* inc running delete count                                                   */
/*----------------------------------------------------------------------------*/
void IndexTree::vTreeDeleteInc(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_nTreeDeleteCnt++;
}

/*----------------------------------------------------------------------------*/
/* get running insert count                                                   */
/*----------------------------------------------------------------------------*/
i8 IndexTree::nTreeInsertCnt(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  return m_nTreeInsertCnt;
}

/*----------------------------------------------------------------------------*/
/* inc running insert count                                                   */
/*----------------------------------------------------------------------------*/
void IndexTree::vTreeInsertInc(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  m_nTreeInsertCnt++;
}


/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* visualize the index                                                        */
/*----------------------------------------------------------------------------*/
void IndexTree::vDumpLevel(EntBuffer* pEntBuffer)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  // get the first entry
  Ent* aEnt = pEntBuffer->aLeadEntry();
  
  while (aEnt) {
    
    // get the index buffer the first enetry poinst to
    EntBuffer* pEntryEntBuffer = EntBuffer::pRefdEntBuffer(aEnt);
    
    // print the decile of the buffer
    vTrace("%lld"_Stz, pEntryEntBuffer->iDecile());
    
    // insert spaces for no of entries in buffer
    if (pEntryEntBuffer->iBufferHeight() > 0) {
      
      // exclude the head entry
      i8 iEntries = pEntryEntBuffer->nItems() - 1;
      
      while (iEntries--)
        vTrace(" "_Stz);
    }
    
    // move to the next entry
    aEnt = pEntBuffer->aNextEntry(aEnt, 0);
  }
}

/*----------------------------------------------------------------------------*/
/* visualize the index                                                        */
/*----------------------------------------------------------------------------*/
void IndexTree::vVisualize(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_INDEXTREE,_FOOTER_);
  
  // start with the root buffer
  EntBuffer* pEntBuffer = m_pRootEntBuffer;
  
  if ( ! pEntBuffer)
    return;

  // print the decile of the root buffer
  vTrace("%lld\n"_Stz, pEntBuffer->iDecile());
  
  i8 iBufferHeight = pEntBuffer->iBufferHeight();
  
  // if there is only one buffer i.e root is at level 0, we are done
  if (iBufferHeight == 0) {
    vTrace("\n"_Stz);
    return;
  }
  
  // iterate through the buffers
  while (pEntBuffer) {
    
    // dump this buffer
    vDumpLevel(pEntBuffer);

    // if we are at level 1, iterate thru next buffers
    if (pEntBuffer->iBufferHeight() == 1) {
      pEntBuffer = (EntBuffer*)pEntBuffer->pNextEntBuffer();
    }
    else {
      vTrace("\n"_Stz);
      
      // get the first entry of the buffer
      Ent* aEnt = pEntBuffer->aLeadEntry();
      
      // get the index buffer this entry points to
      pEntBuffer = EntBuffer::pRefdEntBuffer(aEnt);
    }
  }
  
  vTrace("\n"_Stz);
}


/*----------------------------------------------------------------------------*/
/*-- Footer ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
__aFooterFunction(IndexTree);

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/




/*----------------------------------------------------------------------------*/
/* group by on one integer column in a hash table                             */
/*----------------------------------------------------------------------------*/
// A GROUP BY kept its groups in the payload index tree: a find for every row
// and an insert for every new group, with the splits and copies of the tree
// (TPC-H Q18: 1.5M groups of l_orderkey). DuckDB aggregates into a hash table.
// For a key of one integer column (KE_INT, ascending) the groups are kept in an
// open-addressing hash table here. Each group is a block laid out as an entry
// of the tree (struct Ent_int, 8 bytes, the payload), so the generated code
// reads the key and the payload at the same offsets. The groups are sorted by
// key when they are traversed (vEosPLIntKeyTraversal), so they leave in the
// order the tree gave them.
namespace
{
  struct GbyHash
  {
    i8                 nBlockBytes = 0;
    std::vector<char*> xChunks;       // blocks, allotted in chunks
    char*              pFree = nullptr;
    i8                 nFree = 0;
    // integer keys: open addressing, the key next to its block in one slot,
    // so that a probe reads one cache line (block null: empty)
    struct Slot { i8 iKey; char* pBlock; };
    std::vector<Slot>  axSlot;
    std::vector<char*> apBlock;       // general keys: block per slot (null: empty)
    u8                 uMask = 0;
    i8                 nUsed = 0;
    std::vector<char*> xSorted;       // the blocks in key order (traversal)
    std::vector<char*> xArrive;       // the blocks as they were made (in memory order)
    size_t             iNext = 0;
    bool               bSorted = false;
    // general keys (KE_GENERAL): the hash of the key per slot, the blocks are
    // copies of the work entry (header, key, payload) of variable size
    bool               bGen = false;
    std::vector<u8>    auHash;

    // groups that wait for rows of other buffers (iExtern_GbyEarly): the first
    // nKept of xArrive, their blocks in chunks of their own; the memory of the
    // others is used again for the next buffer
    size_t             nKept = 0;
    size_t             nGone = 0;     // the first of xArrive that have left already (bGbyNew)
    i8                 nLeft = 0;     // groups that have left early
    std::vector<char*> xKeptChunks;
    char*              pKeptFree = nullptr;
    i8                 nKeptFree = 0;

    ~GbyHash()
    {
      for (char* p : xChunks) free(p);
      for (char* p : xKeptChunks) free(p);
    }

    static u8 uHash(i8 iKey)
    {
      u8 u = (u8) iKey;
      u ^= u >> 33; u *= 0xff51afd7ed558ccdULL; u ^= u >> 33;
      return u;
    }

    void vGrow(void)
    {
      std::vector<Slot> axOld;
      axOld.swap(axSlot);
      u8 nSlots = axOld.empty() ? 1024 : axOld.size() * 2;
      axSlot.assign(nSlots, Slot{0, nullptr});
      uMask = nSlots - 1;
      for (const Slot& x : axOld) {
        if (! x.pBlock)
          continue;
        u8 u = uHash(x.iKey) & uMask;
        while (axSlot[u].pBlock)
          u = (u + 1) & uMask;
        axSlot[u] = x;
      }
    }

    char* pNewBlock(i8 nBytes = 0)
    {
      if (! nBytes)
        nBytes = nBlockBytes;
      nBytes = ((nBytes + 7) / 8) * 8;
      if (nFree < nBytes) {
        i8 nChunk = nBytes * 4096 > (1 << 20) ? nBytes * 4096 : (1 << 20);
        pFree = (char*) calloc(1, nChunk);
        xChunks.push_back(pFree);
        nFree = nChunk;
      }
      char* p = pFree;
      pFree += nBytes;
      nFree -= nBytes;
      return p;
    }

    static u8 uHashBytes(const i8* aiWords, i8 nBytes)
    {
      u8 u = 0x9e3779b97f4a7c15ULL ^ (u8) nBytes;
      for (i8 i = 0; i < nBytes / 8; i++) {
        u ^= (u8) aiWords[i];
        u *= 0xff51afd7ed558ccdULL;
        u ^= u >> 32;
      }
      return u;
    }

    void vGrowGen(void)
    {
      std::vector<u8> auOld;
      std::vector<char*> apOld;
      auOld.swap(auHash);
      apOld.swap(apBlock);
      u8 nSlots = apOld.empty() ? 1024 : apOld.size() * 2;
      auHash.assign(nSlots, 0);
      apBlock.assign(nSlots, nullptr);
      uMask = nSlots - 1;
      for (size_t i = 0; i < apOld.size(); i++) {
        if (! apOld[i])
          continue;
        u8 u = auOld[i] & uMask;
        while (apBlock[u])
          u = (u + 1) & uMask;
        auHash[u] = auOld[i];
        apBlock[u] = apOld[i];
      }
    }

    // the group of the key of the work entry; a new group is a copy of the
    // work entry with its payload created (as the tree inserts it)
    char* pFindInsertGen(Ent* pEntWrk, Key* aKey, i8 nPayloadBytes, bool* pbNew)
    {
      if ((u8)(nUsed + 1) * 2 > apBlock.size())
        vGrowGen();
      i8 nKeyBytes = aKey->nElmSeqSize();
      const i8* aiKey = (const i8*) aKey->aElmSeq_dtm();
      u8 uH = uHashBytes(aiKey, nKeyBytes);
      u8 u = uH & uMask;
      while (apBlock[u]) {
        if (auHash[u] == uH) {
          Key* aKeyAt = ((Ent*) apBlock[u])->aKey();
          if (aKeyAt->nElmSeqSize() == nKeyBytes &&
              0 == memcmp(aKeyAt->aElmSeq_dtm(), aiKey, nKeyBytes)) {
            *pbNew = false;
            return apBlock[u];
          }
        }
        u = (u + 1) & uMask;
      }
      Ent::vPayloadCreate(pEntWrk, nPayloadBytes);
      i8 nBytes = sizeof(Ent) + nKeyBytes + 8 + nPayloadBytes;
      char* p = pNewBlock(nBytes);
      memcpy(p, pEntWrk, nBytes);
      auHash[u] = uH;
      apBlock[u] = p;
      xArrive.push_back(p);
      nUsed++;
      bSorted = false;
      *pbNew = true;
      return p;
    }

    char* pFindInsert(i8 iKey, bool* pbNew)
    {
      if ((u8)(nUsed + 1) * 2 > axSlot.size())
        vGrow();
      u8 u = uHash(iKey) & uMask;
      while (axSlot[u].pBlock) {
        if (axSlot[u].iKey == iKey) {
          *pbNew = false;
          return axSlot[u].pBlock;
        }
        u = (u + 1) & uMask;
      }
      char* p = pNewBlock();
      ((Ent_int*) p)->m_iIntElm0 = iKey;
      axSlot[u] = Slot{iKey, p};
      xArrive.push_back(p);
      nUsed++;
      bSorted = false;
      *pbNew = true;
      return p;
    }
  };
}


/*----------------------------------------------------------------------------*/
/* HashJoin: the rows of a hash join's input, by key (DuckDB's build side).   */
/* A hash join stage first stores every arriving row (a copy of its cells,    */
/* with the strings copied too) under its integer join key; at the end of     */
/* its input it walks the joined table's index once in key order and, for     */
/* each entry whose key has stored rows, joins the entry's row with each of   */
/* them (CombinedSrc::vAppendCodeHashJoin). A stored row is laid out as       */
/* [next row with the same key][next stored row][key][the cells] (8 bytes      */
/* each before the cells). When few rows are stored compared with the entries  */
/* of the index, the probe instead looks each stored row up in the index       */
/* (replay, as an index join does); else it walks the index, skipping with a  */
/* Bloom filter the entries whose key has no stored row.                       */
/*----------------------------------------------------------------------------*/
namespace {
  struct HashJoin {
    struct Slot { i8 iKey; char* aFirst; char* aLast; };
    // (zeroed memory from calloc, not a vector filled with empty slots: the
    // pages of a large table are then first touched, and so made, by the
    // threads that fill it, vBuildParallel)
    struct Slots {
      Slot* a = nullptr;
      size_t n = 0;
      ~Slots() { free(a); }
      void assign(size_t nSlots) { free(a); a = (Slot*) calloc(nSlots, sizeof(Slot)); RASSERT(a); n = nSlots; }
      Slot* data(void) { return a; }
      bool empty(void) const { return 0 == n; }
      size_t size(void) const { return n; }
      Slot& operator[](size_t i) { return a[i]; }
      Slot* begin(void) { return a; }
      Slot* end(void) { return a + n; }
    };
    Slots axSlot;                        // aFirst null: empty
    u8 uMask = 0;
    u8 nUsed = 0;
    std::vector<char*> aaBlock;          // the memory of the rows and strings
    char* aFree = nullptr;
    u8 nFree = 0;
    char* aAllFirst = nullptr;           // the stored rows in arrival order
    char* aAllLast = nullptr;
    i8 nRows = 0;
    std::vector<u8> auBloom;             // Bloom filter of the keys (walk)
    // scan: the buffers of the joined table partition and the cached cells
    // of its key column, read in place of a walk of the index
    struct ScanBuf { i8 iBuffer; i8 nHeads; const i8* aiKeys; void* pPin; void* pCrw; std::vector<const i8*> vaiRange; std::vector<const i8*> vaiFilter; const i8* aiPair = nullptr; };
    std::vector<ScanBuf> vScan;
    // scan: ranges [lo, hi] of columns of the joined table that a row must be
    // in (the filter behind the join, CombinedSrc::vJoinEqPre), tested on the
    // cached cells before its key is looked up; the pins of those cells
    struct Range { i8 iCol; i8 iLo; i8 iHi; };
    std::vector<Range> vRange;
    std::vector<void*> vRangePin;
    // scan: join filters (vBloomPlans) that the join's constraint tests on a
    // column of the joined table (vExtern_HashJoinScanBloom, CombinedSrc::vJoinPred), tested on the
    // cached cells before the key is looked up
    struct FilterPre { i8 iCol; i8 iCode; };
    std::vector<FilterPre> vFilterPre;
    bool bTrace = false;                 // /hash_join_trace (iExtern_HashJoinMode)
    i8 nScanRows = 0, nScanLooked = 0;   // scan: rows of the buffers, rows looked up in the stored rows
    std::vector<i8> aiScanHit;           // the hits of the buffer being joined (iExtern_HashJoinScanHits)
    std::vector<unsigned int> aiScanSel;           // its rows in the ranges, then those in the Bloom filter too
    std::vector<unsigned char> abScanIn; // a row of it is in the ranges
    bool bScanBatch = true;              // the buffer is joined a test at a time (iExtern_HashJoinScanHits)
    bool bBuilt = true;                  // axSlot holds every stored row
    // node join: the stored rows, their slots and their Bloom filter are those
    // of the node (NodeJoin), made once and only read; this one holds what a
    // partition's own probe needs (its scan, its hits)
    std::shared_ptr<HashJoin> pShared;
    HashJoin* pStore(void) { return pShared ? pShared.get() : this; }
    // several threads scan (vExtern_HashJoinRun): the list the buffers are taken from
    STORE::StageHelp* pHelp = nullptr;
    bool bHelper = false;
    // several threads look the stored rows up (replay): every C_REPLAY_PIECE-th
    // row in arrival order, made once for the stored rows, and the rows left of
    // the piece at hand
    std::vector<char*> vaPiece;
    std::once_flag oPieces;
    i8 nPieceLeft = 0;
    static const i8 C_REPLAY_PIECE = 256;
    void vPieces(void)
    {
      std::call_once(oPieces, [this] {
        i8 i = 0;
        vaPiece.reserve(nRows / C_REPLAY_PIECE + 1);
        for (char* aRow = aAllFirst; aRow; aRow = *(char**) (aRow + 8), i++)
          if (i % C_REPLAY_PIECE == 0)
            vaPiece.push_back(aRow);
      });
    }

    static u8 uHash(i8 iKey) { u8 u = (u8) iKey * 0x9E3779B97F4A7C15ull; return u ^ (u >> 29); }

    // The Bloom filter: 16 bits a key or more, three bits a key, all in one
    // word, so that a key costs one cache miss (two bits in two words cost two;
    // TPC-H Q09 at SF100: a filter of 16 MB, asked 600 million times).
    static u8 uBloomBits(u8 u) { return (1ull << (u & 63)) | (1ull << ((u >> 6) & 63)) | (1ull << ((u >> 12) & 63)); }
    static u8 uBloomWord(u8 u, u8 uWordMask) { return (u >> 18) & uWordMask; }

    // pair: the filter behind the join has another equality of a cell of the
    // stored row with a column of the joined table (CombinedSrc::vJoinEqPre):
    // both make the hash, and a slot is of one key and one cell. TPC-H Q09
    // joins lineitem to partsupp by l_partkey and filters l_suppkey =
    // ps_suppkey: each of 33 million rows at SF100 went through the four stored
    // rows of its part, a cache miss each, for the one that passes. For the
    // scan only (a lookup by the key alone finds nothing here).
    // Job tag /optimiser_off_hash_join_pair: the key alone.
    i8 iPairCell = -1;                   // the cell of the stored rows, -1: none
    i8 iPairCol = -1;                    // the column of the joined table
    static u8 uHash2(i8 iKey, i8 iPair) { return uHash((i8) ((u8) iKey ^ ((u8) iPair * 0xC2B2AE3D27D4EB4Full))); }
    i8 iPairOf(const char* aRow) const { return ((const i8*) (aRow + 24))[iPairCell]; }
    u8 uHashOf(const char* aRow) const
    {
      const i8 iKey = *(const i8*) (aRow + 16);
      return iPairCell < 0 ? uHash(iKey) : uHash2(iKey, iPairOf(aRow));
    }
    bool bSame(const Slot& x, const char* aRow) const
    {
      return x.iKey == *(const i8*) (aRow + 16) && (iPairCell < 0 || iPairOf(x.aFirst) == iPairOf(aRow));
    }

    char* aAlloc(u8 nBytes)
    {
      nBytes = (nBytes + 7) & ~(u8)7;
      if (nBytes > nFree) {
        u8 nBlock = nBytes > (1u << 20) ? nBytes : (1u << 20);
        aFree = (char*) malloc(nBlock);
        aaBlock.push_back(aFree);
        nFree = nBlock;
      }
      char* a = aFree;
      aFree += nBytes;
      nFree -= nBytes;
      return a;
    }

    // A row is stored at the end of the arrival list and nothing else: the
    // slots are only needed to look keys up, which happens once all rows are
    // stored, and only when the index is walked (vBuild). Inserting into the
    // slots as rows arrived read a random slot per row and rehashed the table
    // at each doubling; a replay never used them at all.
    char* aInsert(i8 iKey, i8 nRowBytes)
    {
      char* aRow = aAlloc(24 + nRowBytes);
      *(char**) aRow = nullptr;
      *(char**) (aRow + 8) = nullptr;
      *(i8*) (aRow + 16) = iKey;
      if (aAllLast)
        *(char**) (aAllLast + 8) = aRow;
      else
        aAllFirst = aRow;
      aAllLast = aRow;
      nRows++;
      bBuilt = false;
      return aRow + 24;
    }

    // the slots of every stored row, sized once for their number; the rows of
    // a key are chained (nextSameKey) in arrival order, as before
    void vBuild(void)
    {
      u8 n = 1024;
      while (n < (u8) nRows * 2)
        n <<= 1;
      axSlot.assign(n);
      uMask = n - 1;
      nUsed = 0;
      for (char* aRow = aAllFirst; aRow; aRow = *(char**) (aRow + 8)) {
        *(char**) aRow = nullptr;
        i8 iKey = *(i8*) (aRow + 16);
        u8 u = uHashOf(aRow) & uMask;
        while (axSlot[u].aFirst && ! bSame(axSlot[u], aRow))
          u = (u + 1) & uMask;
        if (axSlot[u].aFirst) {
          *(char**) axSlot[u].aLast = aRow;
          axSlot[u].aLast = aRow;
        }
        else {
          axSlot[u] = Slot{iKey, aRow, aRow};
          nUsed++;
        }
      }
      bBuilt = true;
    }

    // The slots and the Bloom filter of a large number of rows, by nThreads
    // threads (a power of two). The table of the 4.35 million rows of TPC-H
    // Q9 at SF100 has 8 million slots, 200 MB: one thread made it while the
    // other partitions of the node waited. Here the slots are cut into
    // nThreads ranges: first every thread takes lists of rows (vaList: first
    // and last row of each) and sorts their rows by the range of their slot;
    // then thread r puts the rows of range r in, alone in its range. A row
    // that finds no place up to the end of its range is kept and put in at
    // the end by one thread, as vBuild would have (every slot from its own
    // to the end of the range is taken, so a lookup still comes past them to
    // it). The rows of a key are chained in the order the threads met them.
    void vBuildParallel(const std::vector<std::pair<char*, char*>>& vaList, i8 nThreads, bool bBloom)
    {
      u8 n = 1024;
      while (n < (u8) nRows * 2)
        n <<= 1;
      axSlot.assign(n);
      uMask = n - 1;
      i8 nShift = __builtin_ctzll(n) - __builtin_ctzll((u8) nThreads);
      auto vRun = [nThreads](const std::function<void(i8)>& f) {
        std::vector<std::thread> v;
        for (i8 i = 1; i < nThreads; i++)
          v.emplace_back(f, i);
        f(0);
        for (std::thread& t : v)
          t.join();
      };
      std::vector<std::vector<std::vector<char*>>> vaaPart(nThreads, std::vector<std::vector<char*>>(nThreads));
      std::atomic<size_t> iNext{0};
      vRun([&](i8 iThread) {
        for (size_t i; (i = iNext++) < vaList.size(); )
          for (char* aRow = vaList[i].first; aRow; aRow = aRow == vaList[i].second ? nullptr : *(char**) (aRow + 8))
            vaaPart[iThread][(uHashOf(aRow) & uMask) >> nShift].push_back(aRow);
      });
      std::vector<std::vector<char*>> vaOver(nThreads);
      std::vector<u8> vnUsed(nThreads, 0);
      Slot* ax = axSlot.data();
      vRun([&](i8 iRange) {
        const u8 uEnd = ((u8) iRange + 1) << nShift;
        u8 nNew = 0;
        for (i8 iFrom = 0; iFrom < nThreads; iFrom++) {
          const std::vector<char*>& va = vaaPart[iFrom][iRange];
          for (size_t i = 0; i < va.size(); i++) {
            if (i + 8 < va.size())
              __builtin_prefetch(&ax[uHashOf(va[i + 8]) & uMask], 1);
            char* aRow = va[i];
            *(char**) aRow = nullptr;
            i8 iKey = *(i8*) (aRow + 16);
            u8 u = uHashOf(aRow) & uMask;
            while (u < uEnd && ax[u].aFirst && ! bSame(ax[u], aRow))
              u++;
            if (u == uEnd)
              vaOver[iRange].push_back(aRow);
            else if (ax[u].aFirst) {
              *(char**) ax[u].aLast = aRow;
              ax[u].aLast = aRow;
            }
            else {
              ax[u] = Slot{iKey, aRow, aRow};
              nNew++;
            }
          }
        }
        vnUsed[iRange] = nNew;
      });
      nUsed = 0;
      for (u8 x : vnUsed)
        nUsed += x;
      for (const std::vector<char*>& va : vaOver)
        for (char* aRow : va) {
          i8 iKey = *(i8*) (aRow + 16);
          u8 u = uHashOf(aRow) & uMask;
          while (ax[u].aFirst && ! bSame(ax[u], aRow))
            u = (u + 1) & uMask;
          if (ax[u].aFirst) {
            *(char**) ax[u].aLast = aRow;
            ax[u].aLast = aRow;
          }
          else {
            ax[u] = Slot{iKey, aRow, aRow};
            nUsed++;
          }
        }
      bBuilt = true;
      if (! bBloom)
        return;
      u8 nBits = 64;
      while (nBits < (u8) nUsed * 16)
        nBits <<= 1;
      auBloom.assign(nBits / 64, 0);
      u8* au = auBloom.data();
      vRun([&](i8 iRange) {
        const u8 uEnd = ((u8) iRange + 1) << nShift;
        for (u8 i = (u8) iRange << nShift; i < uEnd; i++)
          if (ax[i].aFirst) {
            u8 u = uHashOf(ax[i].aFirst);
            __atomic_fetch_or(&au[uBloomWord(u, nBits / 64 - 1)], uBloomBits(u), __ATOMIC_RELAXED);
          }
      });
    }

    // the Bloom filter of the keys (uBloomBits)
    void vBloom(void)
    {
      u8 nBits = 64;
      while (nBits < (u8) nUsed * 16)
        nBits <<= 1;
      auBloom.assign(nBits / 64, 0);
      for (const Slot& x : axSlot)
        if (x.aFirst) {
          u8 u = uHashOf(x.aFirst);
          auBloom[uBloomWord(u, nBits / 64 - 1)] |= uBloomBits(u);
        }
    }

    char* aFirst(i8 iKey)
    {
      if (! bBuilt)
        vBuild();
      if (axSlot.empty())
        return nullptr;
      u8 u = uHash(iKey) & uMask;
      while (axSlot[u].aFirst) {
        if (axSlot[u].iKey == iKey)
          return axSlot[u].aFirst;
        u = (u + 1) & uMask;
      }
      return nullptr;
    }

    ~HashJoin()
    {
      for (char* a : aaBlock)
        free(a);
      for (const ScanBuf& x : vScan)
        vColCacheUnpin(x.pPin);
      for (void* pPin : vRangePin)
        vColCacheUnpin(pPin);
    }
  };
}

// how to probe, once all rows are stored: 0 none stored, 1 walk the index
// (and the Bloom filter of the keys is ready), 2 look each stored row up in
// the index (replay), 3 scan the cached key column of the joined table where
// it would walk (bHashJoinScanPrepare). A walk visits every entry of the index, mostly only
// testing the Bloom filter; a lookup descends the index. Measured on SF1,
// walking pays when the join's rows (those that went straight to the index
// too) are at least one per HJ_ENTRIES_PER_ROW entries: Q3, Q7 (1 per 41-50)
// and Q9 (1 per 75) are faster walking, Q19 (1 per 423) slower.
static const i8 HJ_ENTRIES_PER_ROW = 150;

// The probe of a walk without the index: each row of the joined table
// partition, read from the cached cells of the index's key column, buffer by
// buffer. A walk of the index read an entry of a tree buffer for each row
// (about 33 ns each; TPC-H Q7 walks 3M entries of lineitem a partition to
// join 60K rows); the cached cells are 8 bytes each, one after the other, as
// DuckDB scans the column. The rows found are the rows of the index: only when
// every buffer of the partition is a CRW buffer whose key column can be
// cached (no deleted rows, within the budget) and their rows are as many as
// the index's entries; otherwise the index is walked.
static bool bHashJoinScanPrepare(IndexInfo* pIndexInfo, HashJoin* pHash)
{
  for (const HashJoin::ScanBuf& x : pHash->vScan)
    vColCacheUnpin(x.pPin);
  pHash->vScan.clear();
  for (void* pPin : pHash->vRangePin)
    vColCacheUnpin(pPin);
  pHash->vRangePin.clear();
  TablePtn* pTablePtn = (TablePtn*) pIndexInfo->m_aTable;
  IndexDef* pIndexDef = (IndexDef*) pIndexInfo->m_aIndexDef;
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  if (! pTablePtn || ! pIndexDef || ! pIndexTree || pIndexDef->nColumns() != 1 ||
      ! pTablePtn->pCrwTablePtn())
    return false;
  Column* pKey = pTablePtn->pTable()->pStreamDef()->pFindColumn(pIndexDef->pGetColumn(0)->szColNm());
  if (! pKey)
    return false;
  i8 iCol = pKey->iColumnNo();
  i8 nRows = 0;
  bool bOk = pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
    i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
    if (nHeads <= 0)
      return true;
    // the buffer number of the row references (Ent_int Rrf): its first head
    // is at C_ADR_REGION + buffer * 1MB + C_CRW_FIRSTHEAD
    u8 uHead0 = (u8) pCrwBuffer->aGetHead(0) - (u8) 0x204800000000ull;
    if ((uHead0 & ((1u << 20) - 1)) != 640)
      return false;
    void* pPin = nullptr;
    const i8* aiKeys = aColCacheColumn(pCrwBuffer, iCol, &pPin);
    if (! aiKeys)
      return false;
    pHash->vScan.push_back(HashJoin::ScanBuf{(i8) (uHead0 >> 20), nHeads, aiKeys, pPin, (void*) pCrwBuffer, {}, {}, nullptr});
    if (pHash->pStore()->iPairCell >= 0) {
      void* pPinPair = nullptr;
      const i8* aiPair = aColCacheColumn(pCrwBuffer, pHash->pStore()->iPairCol, &pPinPair);
      if (! aiPair)
        return false;
      pHash->vRangePin.push_back(pPinPair);
      pHash->vScan.back().aiPair = aiPair;
    }
    nRows += nHeads;
    return true;
  });
  if (! bOk || nRows != pIndexTree->nEntriesNow()) {
    for (const HashJoin::ScanBuf& x : pHash->vScan)
      vColCacheUnpin(x.pPin);
    pHash->vScan.clear();
    return false;
  }
  return true;
}

// scan: buffer i of the joined table partition (*piBuffer its number, *paiKeys
// the cells of the key column); its rows, or -1 past the last
extern "C" i8 iExtern_HashJoinScanBuffer(void* aIndexInfo, i8 i, i8* piBuffer, void** paiKeys)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  if (! pHash || i < 0 || i >= (i8) pHash->vScan.size())
    return -1;
  *piBuffer = pHash->vScan[i].iBuffer;
  *paiKeys = (void*) pHash->vScan[i].aiKeys;
  return pHash->vScan[i].nHeads;
}

// scan, a buffer at a time: the rows of buffer i of the joined table partition
// whose key has stored rows, as pairs [item][first stored row of the key]
// (*paiHits; one pair of zeros behind the last), and their number, or -1 past
// the last buffer. The generated code tested the Bloom filter and looked the
// key up row by row, between its own jumps; here it is one loop over the
// cached keys of the buffer, and a key equal to the key before it (the lines
// of an order follow each other) takes that key's answer.
// the words of join filter iCode for this thread, or null when it lets every
// row pass (not made, or off): defined with the join filters below
static const std::atomic<u8>* auJoinFilterWords(i8 iCode, u8* puMask);
extern "C" i8 iExtern_BloomHas(i8 iKey, i8 iCode);

extern "C" i8 iExtern_HashJoinScanHits(void* aIndexInfo, i8 i, i8* piBuffer, void** paiHits)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  // (with helpers the next buffer nobody has taken yet; a helper goes when
  // the machine has more to run than threads for it)
  if (pHash && pHash->pHelp)
    i = pHash->bHelper && STORE::STAGEHELP::bMustLeave() ? -1 : pHash->pHelp->iTake();
  if (! pHash || i < 0 || i >= (i8) pHash->vScan.size())
    return -1;
  const HashJoin::ScanBuf& rBuf = pHash->vScan[i];
  *piBuffer = rBuf.iBuffer;
  std::vector<i8>& raiHit = pHash->aiScanHit;
  if ((i8) raiHit.size() < 2 * rBuf.nHeads + 2)
    raiHit.resize(2 * rBuf.nHeads + 2);
  i8* aiOut = raiHit.data();
  const i8* aiKeys = rBuf.aiKeys;
  const u8* auBloom = pIndexInfo->m_auHjBloom;
  const u8 uBloomMask = pIndexInfo->m_uHjBloomMask;
  const HashJoin* pSlots = pHash->pStore();
  const HashJoin::Slot* axSlot = pHash->pStore()->axSlot.data();
  const i8* const aiPair = pSlots->iPairCell < 0 ? nullptr : pHash->vScan[i].aiPair;
  const i8* const aiKeyCells = pHash->vScan[i].aiKeys;
  auto uHashAt = [aiPair, aiKeyCells](i8 k) {
    return aiPair ? HashJoin::uHash2(aiKeyCells[k], aiPair[k]) : HashJoin::uHash(aiKeyCells[k]);
  };
  // (the slot holds the key; its cell is that of its first row)
  auto bSlotOf = [aiPair, aiKeyCells, pSlots](const HashJoin::Slot& x, i8 k) {
    return x.iKey == aiKeyCells[k] && (! aiPair || pSlots->iPairOf(x.aFirst) == aiPair[k]);
  };
  const u8 uMask = pHash->pStore()->uMask;
  i8 nHits = 0;
  i8 iPrevKey = 0;
  char* aPrev = nullptr;
  bool bPrev = false;
  // the ranges of the filter behind the join, on the cached cells of the
  // buffer: a row out of one is not looked up (job tag
  // /optimiser_off_hash_join_scan_range: none set)
  HashJoin::ScanBuf& rBufW = pHash->vScan[i];
  if (rBufW.vaiRange.size() != pHash->vRange.size()) {
    rBufW.vaiRange.clear();
    for (const HashJoin::Range& x : pHash->vRange) {
      void* pPin = nullptr;
      const i8* ai = aColCacheColumn(rBufW.pCrw, x.iCol, &pPin);
      if (pPin)
        pHash->vRangePin.push_back(pPin);
      rBufW.vaiRange.push_back(ai);
    }
  }
  if (rBufW.vaiFilter.size() != pHash->vFilterPre.size()) {
    rBufW.vaiFilter.clear();
    for (const HashJoin::FilterPre& x : pHash->vFilterPre) {
      void* pPin = nullptr;
      const i8* ai = aColCacheColumn(rBufW.pCrw, x.iCol, &pPin);
      if (pPin)
        pHash->vRangePin.push_back(pPin);
      rBufW.vaiFilter.push_back(ai);
    }
  }
  const HashJoin::Range* axRange = pHash->vRange.data();
  const i8* const* aaiRange = rBufW.vaiRange.data();
  const i8 nRange = (i8) rBufW.vaiRange.size();
  // A test at a time over the whole buffer, each a loop without jumps that
  // depend on the data: the ranges into a byte per row (the compiler makes
  // vector compares of it), the rows that are in to a list, the Bloom filter
  // over that list to a shorter one, and only its rows are looked up, the slot
  // of the row eight ahead fetched meanwhile. Row by row each of these tests
  // was a jump the processor could not predict (job tag
  // /optimiser_off_hash_join_scan_batch: row by row).
  if (pHash->bScanBatch && rBuf.nHeads > 0) {
    const i8 nHeads = rBuf.nHeads;
    if ((i8) pHash->aiScanSel.size() < nHeads + 16) {
      pHash->aiScanSel.resize(nHeads + 16);
      pHash->abScanIn.resize(nHeads + 16);
    }
    unsigned int* __restrict aiSel = pHash->aiScanSel.data();
    i8 nSel = nHeads;
    bool bAll = true;                   // no range was tested: every row is in
    unsigned char* __restrict abIn = pHash->abScanIn.data();
    for (i8 r = 0; r < nRange; r++)
      if (aaiRange[r]) {
        const i8* __restrict aiV = aaiRange[r];
        const i8 iLo = axRange[r].iLo, iHi = axRange[r].iHi;
        if (bAll)
          for (i8 k = 0; k < nHeads; k++)
            abIn[k] = (unsigned char) ((aiV[k] != C_DATUM_NULL) & (aiV[k] >= iLo) & (aiV[k] <= iHi));
        else
          for (i8 k = 0; k < nHeads; k++)
            abIn[k] &= (unsigned char) ((aiV[k] != C_DATUM_NULL) & (aiV[k] >= iLo) & (aiV[k] <= iHi));
        bAll = false;
      }
    if (! bAll) {
      nSel = 0;
      for (i8 k = 0; k < nHeads; k++) {
        aiSel[nSel] = (unsigned int) k;
        nSel += abIn[k];
      }
    }
    // The join filters on a column of the joined table: TPC-H Q09 at SF100
    // joins lineitem to the orders stored here, 600 million rows of which the
    // filter of the green parts behind the join keeps 5%. Every row was
    // looked up in the stored orders (a table of 3 million keys a partition)
    // and decoded first, 215 ns a row. Here the filter is tested on the cached
    // l_partkey cells and only its rows are looked up (job tag
    // /optimiser_off_hash_join_scan_filter: none set).
    for (size_t f = 0; f < pHash->vFilterPre.size(); f++) {
      const i8* __restrict aiV = f < rBufW.vaiFilter.size() ? rBufW.vaiFilter[f] : nullptr;
      u8 uFilterMask = 0;
      const std::atomic<u8>* auWords = aiV ? auJoinFilterWords(pHash->vFilterPre[f].iCode, &uFilterMask) : nullptr;
      if (! auWords)
        continue;
      if (bAll) {
        for (i8 k = 0; k < nHeads; k++)
          aiSel[k] = (unsigned int) k;
        nSel = nHeads;
        bAll = false;
      }
      i8 nIn = 0;
      for (i8 j = 0; j < nSel; j++) {
        if (j + 16 < nSel)
          __builtin_prefetch(&auWords[(HashJoin::uHash(aiV[aiSel[j + 16]]) >> 18) & uFilterMask]);
        unsigned int k = aiSel[j];
        i8 iV = aiV[k];
        u8 u = HashJoin::uHash(iV);
        u8 uBits = (1ull << (u & 63)) | (1ull << ((u >> 6) & 63)) | (1ull << ((u >> 12) & 63));
        aiSel[nIn] = k;
        nIn += (i8) ((iV != C_DATUM_NULL) & ((auWords[(u >> 18) & uFilterMask].load(std::memory_order_relaxed) & uBits) == uBits));
      }
      nSel = nIn;
    }
    if (auBloom) {
      i8 nIn = 0;
      if (bAll)
        for (i8 k = 0; k < nHeads; k++) {
          const u8 u = uHashAt(k), uBits = HashJoin::uBloomBits(u);
          aiSel[nIn] = (unsigned int) k;
          nIn += (i8) ((auBloom[HashJoin::uBloomWord(u, uBloomMask)] & uBits) == uBits);
        }
      else
        for (i8 j = 0; j < nSel; j++) {
          unsigned int k = aiSel[j];
          const u8 u = uHashAt(k), uBits = HashJoin::uBloomBits(u);
          aiSel[nIn] = k;
          nIn += (i8) ((auBloom[HashJoin::uBloomWord(u, uBloomMask)] & uBits) == uBits);
        }
      nSel = nIn;
      bAll = false;
    }
    pHash->nScanRows += nHeads;
    pHash->nScanLooked += nSel;
    for (i8 j = 0; j < nSel; j++) {
      i8 k = bAll ? j : (i8) aiSel[j];
      if (j + 8 < nSel)
        __builtin_prefetch(&axSlot[uHashAt(bAll ? j + 8 : (i8) aiSel[j + 8]) & uMask]);
      // (a pair is compared with the stored row of the slot, and the row handler
      // reads that row next)
      if (aiPair && j + 4 < nSel)
        __builtin_prefetch(axSlot[uHashAt(bAll ? j + 4 : (i8) aiSel[j + 4]) & uMask].aFirst + 24);
      i8 iKey = aiKeys[k];
      char* aFirst;
      if (bPrev && iKey == iPrevKey && ! aiPair)
        aFirst = aPrev;
      else {
        aFirst = nullptr;
        u8 s = uHashAt(k) & uMask;
        while (axSlot[s].aFirst) {
          if (bSlotOf(axSlot[s], k)) {
            aFirst = axSlot[s].aFirst;
            break;
          }
          s = (s + 1) & uMask;
        }
        iPrevKey = iKey;
        aPrev = aFirst;
        bPrev = true;
      }
      if (aFirst) {
        aiOut[2 * nHits] = k;
        aiOut[2 * nHits + 1] = (i8) aFirst;
        nHits++;
      }
    }
  }
  else
  for (i8 k = 0; k < rBuf.nHeads; k++) {
    if (nRange) {
      bool bOut = false;
      for (i8 r = 0; r < nRange && ! bOut; r++)
        if (aaiRange[r]) {
          i8 iV = aaiRange[r][k];
          bOut = iV == C_DATUM_NULL || iV < axRange[r].iLo || iV > axRange[r].iHi;
        }
      if (bOut)
        continue;
    }
    {
      bool bOut = false;
      for (size_t f = 0; f < pHash->vFilterPre.size() && ! bOut; f++) {
        const i8* aiV = f < rBufW.vaiFilter.size() ? rBufW.vaiFilter[f] : nullptr;
        if (aiV)
          bOut = aiV[k] == C_DATUM_NULL || ! iExtern_BloomHas(aiV[k], pHash->vFilterPre[f].iCode);
      }
      if (bOut)
        continue;
    }
    i8 iKey = aiKeys[k];
    char* aFirst;
    if (bPrev && iKey == iPrevKey && ! aiPair)
      aFirst = aPrev;
    else {
      aFirst = nullptr;
      u8 u = uHashAt(k);
      if (! auBloom || (~auBloom[HashJoin::uBloomWord(u, uBloomMask)] & HashJoin::uBloomBits(u)) == 0) {
        u8 s = u & uMask;
        while (axSlot[s].aFirst) {
          if (bSlotOf(axSlot[s], k)) {
            aFirst = axSlot[s].aFirst;
            break;
          }
          s = (s + 1) & uMask;
        }
      }
      iPrevKey = iKey;
      aPrev = aFirst;
      bPrev = true;
    }
    if (aFirst) {
      aiOut[2 * nHits] = k;
      aiOut[2 * nHits + 1] = (i8) aFirst;
      nHits++;
    }
  }
  aiOut[2 * nHits] = 0;
  aiOut[2 * nHits + 1] = 0;
  *paiHits = (void*) aiOut;
  return nHits;
}

// scan: a range [iLo, iHi] that column iCol of a row of the joined table must
// be in for the row to be joined (iCol -1: forget the ranges set before). Only
// a shortcut: the filter of the stage still tests every joined row.
extern "C" void vExtern_HashJoinScanRange(void* aIndexInfo, i8 iCol, i8 iLo, i8 iHi)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  if (! pHash)
    return;
  if (iCol < 0) {
    pHash->vRange.clear();
    pHash->vFilterPre.clear();
    for (HashJoin::ScanBuf& x : pHash->vScan) {
      x.vaiRange.clear();
      x.vaiFilter.clear();
    }
    return;
  }
  if (pHash->vRange.size() < 8)
    pHash->vRange.push_back(HashJoin::Range{iCol, iLo, iHi});
}

// scan: a row of the joined table is joined only when join filter iCode has
// the cell of its column iCol (vExtern_HashJoinScanRange with iCol -1 forgets
// these too). Only a shortcut: the constraint of the join still tests every
// joined row.
extern "C" void vExtern_HashJoinScanBloom(void* aIndexInfo, i8 iCol, i8 iCode)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  if (! pHash || iCol < 0 || pHash->vFilterPre.size() >= 4)
    return;
  for (const HashJoin::FilterPre& x : pHash->vFilterPre)
    if (x.iCol == iCol && x.iCode == iCode)
      return;
  pHash->vFilterPre.push_back(HashJoin::FilterPre{iCol, iCode});
}

// iFlags (job tags, read when the code was made: the tag set is not read
// here, on a worker thread): 1 /hash_join_walk, 2 /hash_join_replay,
// 4 /optimiser_off_hash_join_bloom, 8 /hash_join_trace,
// 16 /optimiser_off_hash_join_scan, 32 /optimiser_off_hash_join_scan_batch.
// Returns 3 (scan) where a walk would be.
// How many of the rows of the joined table have a key among the stored rows,
// by a sample of its cached key column: true when one in HJ_ROWS_PER_HIT has.
// HJ_ENTRIES_PER_ROW counts the lookups and not what they find. TPC-H Q21 looks
// the 1 in 25 suppliers of a nation up in lineitem: few lookups, 600 rows
// each, every one at a random place of the table; and what comes out is in the
// order of the suppliers, so that the joins behind it, by order key, read at
// random too. The scan reads one column and keeps the order of the table (SF10,
// 6 partitions: 245 ms against 500). The scan is prepared and the slots of the
// stored rows are made when it returns true.
static const i8 HJ_ROWS_PER_HIT = 50;
static const i8 HJ_SAMPLE = 2048;

static bool bHashJoinManyHits(IndexInfo* pIndexInfo, HashJoin* pHash, i8 nEntries)
{
  if (nEntries < 32 * HJ_SAMPLE || ! bHashJoinScanPrepare(pIndexInfo, pHash))
    return false;
  HashJoin* pRows = pHash->pStore();
  if (pRows == pHash && ! pHash->bBuilt)
    pHash->vBuild();
  if (pRows->axSlot.empty())
    return false;
  const i8 nStep = nEntries / HJ_SAMPLE;
  i8 nSeen = 0, nHit = 0, iNext = 0;
  for (const HashJoin::ScanBuf& x : pHash->vScan) {
    for (; iNext < x.nHeads; iNext += nStep, nSeen++) {
      const i8 iKey = x.aiKeys[iNext];
      u8 u = (pRows->iPairCell < 0 ? HashJoin::uHash(iKey) : HashJoin::uHash2(iKey, x.aiPair[iNext])) & pRows->uMask;
      while (pRows->axSlot[u].aFirst && pRows->axSlot[u].iKey != iKey)
        u = (u + 1) & pRows->uMask;
      nHit += pRows->axSlot[u].aFirst != nullptr;
    }
    iNext -= x.nHeads;
  }
  return nHit * HJ_ROWS_PER_HIT >= nSeen;
}

static bool bJoinPartsNear(IndexInfo* pIndexInfo, HashJoin* pHash);

extern "C" i8 iExtern_HashJoinMode(void* aIndexInfo, i8 iFlags)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  // (node join: the rows are the node's, pStore; the probe is this partition's)
  HashJoin* pRows = pHash ? pHash->pStore() : nullptr;
  if (! pHash || pRows->nRows == 0)
    return 0;
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  i8 nEntries = pIndexTree->nEntriesNow();
  // (64: a left outer join, scanned or looked up row by row, never walked)
  if (iFlags & 64)
    iFlags &= ~(i8) (1 | 16);
  // (bits 16 and 24: a pair, HashJoin::iPairCell; not when a tag asks for the walk)
  const i8 iPair = iFlags >> 16;
  iFlags &= 0xFFFF;
  if (iPair && pRows == pHash && ! pHash->bBuilt && ! (iFlags & (1 | 4 | 16))) {
    pHash->iPairCell = (iPair & 0xFF) - 1;
    pHash->iPairCol = (iPair >> 8) - 1;
  }
  bool bWalk = (iFlags & 1) ||
               (! (iFlags & 2) &&
                (pRows->nRows + pIndexInfo->m_iHjSeen) * HJ_ENTRIES_PER_ROW >= nEntries);
  // the rows arrived in the order of the key, as the joined table is stored:
  // each is looked up next to the one before, and no hash table is made
  if (bWalk && ! (iFlags & (1 | 4 | 16 | 64 | 256)) && pRows == pHash && bJoinPartsNear(pIndexInfo, pHash)) {
    if (iFlags & 8)
      vTrace("hash join: %lld rows stored, %lld index entries: replay in the order of the key\n"_Stz,
             (long long) pRows->nRows, (long long) nEntries);
    return 2;
  }
  // (128: job tag /optimiser_off_hash_join_sample)
  if (! bWalk && ! (iFlags & (2 | 4 | 16 | 128)))
    bWalk = bHashJoinManyHits(pIndexInfo, pHash, nEntries);
  if (iFlags & 8)
    vTrace("hash join: %lld rows stored%s, %lld index entries: %s\n"_Stz,
           (long long) pRows->nRows, pRows != pHash ? " once for the node" : "", (long long) nEntries, bWalk ? "walk" : "replay");
  if ((iFlags & 8) && pIndexInfo->m_nKhSeen)
    vTrace("hash join: %lld of %lld arriving rows tested were not of this partition and not stored%s\n"_Stz,
           (long long) (pIndexInfo->m_nKhSeen - pIndexInfo->m_nKhPass), (long long) pIndexInfo->m_nKhSeen,
           pIndexInfo->m_iKeysHere < 0 ? " (test dropped)" : "");
  if (! bWalk)
    return 2;
  // (the node's rows have their slots and their filter: vNodeJoinBuild)
  if (pRows == pHash && ! pHash->bBuilt)
    pHash->vBuild();
  // the Bloom filter: 16 bits per key, two bits per key (job tag
  // /optimiser_off_hash_join_bloom: none, every entry looks in the hash)
  if (iFlags & 4)
    return (iFlags & 64) ? 2 : 1;
  if (pRows == pHash)
    pHash->vBloom();
  pIndexInfo->m_auHjBloom = pRows->auBloom.data();
  pIndexInfo->m_uHjBloomMask = (u8) pRows->auBloom.size() - 1;
  // scan the key column of the joined table instead of walking its index
  // (job tag /optimiser_off_hash_join_scan: walk)
  pHash->bScanBatch = ! (iFlags & 32);
  if (! (iFlags & 16) && bHashJoinScanPrepare(pIndexInfo, pHash)) {
    if (iFlags & 8)
      vTrace("hash join: scan of %lld buffers\n"_Stz, (long long) pHash->vScan.size());
    pHash->bTrace = (iFlags & 8) != 0;
    return 3;
  }
  if ((iFlags & 64) || pRows->iPairCell >= 0)
    return 2;
  return 1;
}

extern "C" void vExtern_GbyMerge(void* aDstT, void* aSrcT, void* aRest);

// The probe by several threads: a scan, or the stored rows looked up one by
// one (replay). The stored rows, their slots and
// their Bloom filter are only read, and the buffers of the joined table (or
// the pieces of the stored rows) are independent of each other: idle threads
// of the node (StageHelp) take them from the same list as the partition's own
// thread. A helper runs the same
// row handler with a state of its own: a Dynamic_T like the owner's, a view of
// the hash join, an empty tub and pot. The rows it made go into the owner's
// tub and pot when all are done, before the owner's end-of-rows code returns.
namespace {
  struct JoinHelpers
  {
    Dynamic_T* pOwner;                 // the state of the partition's thread
    IndexInfo xOwnerJ;                 // its joined table, before the probe
    i8 bProbe;                         // how to probe (iExtern_HashJoinMode): 2 or 3
    LogicUnit* pLogicUnit;
    Task* pTask;                       // whose job, tags and statistics the helpers use
    int (*afHandler)(Dynamic_T*);
    std::shared_ptr<HashJoin> pStore;  // the stored rows
    std::vector<HashJoin::ScanBuf> vScan;   // the buffers, without pins (the owner has them)
    bool bScanBatch;
    std::mutex oLock;                  // what follows
    std::vector<STORE::HelperState*> vpState;
    i8 iErrorCode = (i8) EC_NONE;
  };

  void vJoinHelp(STORE::StageHelp* pHelp)
  {
    JoinHelpers* pJ = (JoinHelpers*) pHelp->aContext;
    i8 iErrorCode = (i8) EC_NONE;
    STORE::HelperState* pState = nullptr;
    Task::vHelpTask(pJ->pTask);
    try {
      Dynamic_T* aO = pJ->pOwner;
      pState = new STORE::HelperState(aO, pJ->pLogicUnit);
      Dynamic_T* aT = pState->aT;
      // the joined table, as the owner's thread found it
      IndexInfo& rJ = aT->m_xIndexInfoJ[0];
      const IndexInfo& rO = pJ->xOwnerJ;
      rJ.m_bInitialize = false;
      memcpy(rJ.m_cTableName, rO.m_cTableName, sizeof(rJ.m_cTableName));
      memcpy(rJ.m_cIndexName, rO.m_cIndexName, sizeof(rJ.m_cIndexName));
      rJ.m_aTable = rO.m_aTable;
      rJ.m_aIndex = rO.m_aIndex;
      rJ.m_aIndexTree = rO.m_aIndexTree;
      rJ.m_aIndexDef = rO.m_aIndexDef;
      rJ.m_auHjBloom = rO.m_auHjBloom;
      rJ.m_uHjBloomMask = rO.m_uHjBloomMask;
      rJ.m_iHjEntries = rO.m_iHjEntries;
      rJ.m_aHjNode = rO.m_aHjNode;
      rJ.m_bHjNodeDone = 1;
      rJ.m_aJoinHash = rO.m_aJoinHash;       // (the owner's pin holds it)
      rJ.m_bJoinHashSmall = rO.m_bJoinHashSmall;
      rJ.m_iKeysHere = rO.m_iKeysHere;
      rJ.m_auKeysHere = rO.m_auKeysHere;
      rJ.m_uKeysHereMask = rO.m_uKeysHereMask;
      HashJoin* pView = new HashJoin;
      rJ.m_aHashJoin = pView;          // (freed with the Dynamic)
      pView->pShared = pJ->pStore;
      pView->vScan = pJ->vScan;
      pView->bScanBatch = pJ->bScanBatch;
      pView->pHelp = pHelp;
      pView->bHelper = true;
      aT->m_bHashProbe = pJ->bProbe;
      pState->vRest(false);
      (void) pJ->afHandler(aT);
      pState->vRest(true);
      iErrorCode = aT->m_iErrorCode;
    }
    catch (LowMemory xLowMemory) {
      iErrorCode = (i8) EC_LOW_MEMORY;
    }
    catch (...) {
      iErrorCode = (i8) EC_INTERNAL_ERROR;
    }
    Task::vHelpTask(nullptr);
    if (iErrorCode != (i8) EC_NONE)
      pHelp->iNext.store(pHelp->nPieces);     // no more buffers: the query fails
    std::lock_guard<std::mutex> oGuard(pJ->oLock);
    if (pState)
      pJ->vpState.push_back(pState);
    if (iErrorCode != (i8) EC_NONE && pJ->iErrorCode == (i8) EC_NONE)
      pJ->iErrorCode = iErrorCode;
  }
}

// The stage's end-of-rows code runs its row handler to probe. bHelp: parts of
// the probe may run at the same time (CombinedSrc::bStageHelp): nothing behind
// the join in the handler keeps anything from row to row but a GROUP BY, whose
// groups are merged afterwards.
extern "C" void vExtern_HashJoinRun(void* aDynamicT, void* afHandler, i8 bHelp)
{
  Dynamic_T* aO = (Dynamic_T*) aDynamicT;
  int (*afFun)(Dynamic_T*) = (int (*)(Dynamic_T*)) afHandler;
  HashJoin* pHash = (HashJoin*) aO->m_xIndexInfoJ[0].m_aHashJoin;
  LogicUnit* pLogicUnit = MY::pOpLogicUnit();
  // (a walk of the index has no pieces)
  i8 nPieces = 0;
  if (bHelp && pHash && pLogicUnit && STORE::STAGEHELP::bOn()) {
    if (aO->m_bHashProbe == 3)
      nPieces = (i8) pHash->vScan.size();
    else if (aO->m_bHashProbe == 2 && pHash->pStore()->nRows >= 4 * HashJoin::C_REPLAY_PIECE) {
      pHash->pStore()->vPieces();
      nPieces = (i8) pHash->pStore()->vaPiece.size();
    }
  }
  if (nPieces < 4) {
    (void) afFun(aO);
    return;
  }
  JoinHelpers xJ;
  xJ.pOwner = aO;
  xJ.xOwnerJ = aO->m_xIndexInfoJ[0];
  xJ.bProbe = aO->m_bHashProbe;
  xJ.pLogicUnit = pLogicUnit;
  xJ.pTask = MY::pTask();
  xJ.afHandler = afFun;
  // (the owner's rows outlive the helpers: vCloseAndWait)
  xJ.pStore = pHash->pShared ? pHash->pShared : std::shared_ptr<HashJoin>(std::shared_ptr<void>(), pHash);
  xJ.bScanBatch = pHash->bScanBatch;
  xJ.vScan.reserve(pHash->vScan.size());
  for (const HashJoin::ScanBuf& x : pHash->vScan)
    xJ.vScan.push_back(HashJoin::ScanBuf{x.iBuffer, x.nHeads, x.aiKeys, nullptr, x.pCrw, {}, {}, x.aiPair});

  STORE::StageHelp xHelp;
  xHelp.nPieces = nPieces;
  xHelp.fRun = vJoinHelp;
  xHelp.aContext = &xJ;
  pHash->pHelp = &xHelp;
  xHelp.vOpen();
  (void) afFun(aO);
  if (aO->m_iErrorCode != (i8) EC_NONE)
    xHelp.iNext.store(xHelp.nPieces);
  xHelp.vCloseAndWait();
  pHash->pHelp = nullptr;

  if (aO->m_iErrorCode == (i8) EC_NONE)
    aO->m_iErrorCode = xJ.iErrorCode;

  // the helpers' rows, a buffer at a time, and their groups
  try {
    std::vector<DataBuffer*> vTub;
    std::vector<std::pair<i8, DataBuffer*>> vPot;
    for (STORE::HelperState* pState : xJ.vpState) {
      if (aO->m_iErrorCode != (i8) EC_NONE)
        break;
      if (pState->aT->m_bGeneratePot)
        aO->m_bGeneratePot = true;
      pState->vTakeOutput(true, vTub, vPot);
      vExtern_GbyMerge(aO, pState->aT, pState->aRest);
    }
    for (DataBuffer* p : vTub)
      ((Tub*) aO->m_pTub)->vAddBuffer(p);
    for (const std::pair<i8, DataBuffer*>& x : vPot)
      ((Pot*) aO->m_pPot)->vAddBuffer(x.first, x.second);
  }
  catch (LowMemory xLowMemory) {
    if (aO->m_iErrorCode == (i8) EC_NONE)
      aO->m_iErrorCode = (i8) EC_LOW_MEMORY;
  }
  for (STORE::HelperState* pState : xJ.vpState)
    delete pState;

  if (pLogicUnit->m_xpDynamic.bIsNotNull()) {
    Dynamic* pDynamic = * pLogicUnit->m_xpDynamic;
    pDynamic->m_nStageHelpers += xHelp.nCame;
    pDynamic->m_nStageHelpNs += xHelp.nNs;
  }
}

// the entries of the joined index (the rows of its table partition)
extern "C" i8 iExtern_HashJoinEntries(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  i8 n = pIndexTree ? pIndexTree->nEntriesNow() : 0;
  // (the first rows are not looked up in a tree that is not filled)
  if (pIndexTree && pIndexTree->bDeferred() && ! pIndexInfo->m_aJoinHash)
    return -1;
  return n > 0 ? n : 1;
}

// the first stored row in arrival order (replay), or null; with helpers the
// first of the next piece nobody has taken yet
extern "C" void* aExtern_HashJoinAll(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  if (! pHash)
    return nullptr;
  if (! pHash->pHelp)
    return pHash->pStore()->aAllFirst;
  const std::vector<char*>& raPiece = pHash->pStore()->vaPiece;
  i8 i = pHash->bHelper && STORE::STAGEHELP::bMustLeave() ? -1 : pHash->pHelp->iTake();
  if (i < 0 || i >= (i8) raPiece.size())
    return nullptr;
  pHash->nPieceLeft = HashJoin::C_REPLAY_PIECE - 1;
  return raPiece[i];
}

// left outer join, after the scan: the first stored row behind aRow (null: of
// all) that no row was joined to (CombinedSrc::vHashJoinMark)
extern "C" void* aExtern_HashJoinUnmarked(void* aIndexInfo, void* aRow)
{
  HashJoin* pHash = (HashJoin*) ((IndexInfo*) aIndexInfo)->m_aHashJoin;
  char* a = aRow ? (char*) (*(u8*) ((char*) aRow + 8) & ~(u8) 1) : pHash ? pHash->pStore()->aAllFirst : nullptr;
  while (a && (*(u8*) (a + 8) & 1))
    a = (char*) (*(u8*) (a + 8) & ~(u8) 1);
  return a;
}

// the stored row after aRow
extern "C" void* aExtern_HashJoinAllNext(void* aIndexInfo, void* aRow)
{
  HashJoin* pHash = (HashJoin*) ((IndexInfo*) aIndexInfo)->m_aHashJoin;
  char* aNext = *(char**) ((char*) aRow + 8);
  if (! pHash->pHelp || ! aNext)
    return pHash->pHelp ? aExtern_HashJoinAll(aIndexInfo) : aNext;
  if (pHash->nPieceLeft-- > 0)
    return aNext;
  return aExtern_HashJoinAll(aIndexInfo);
}

// a place for the cells of a row with the key (nRowBytes of them)
extern "C" void* aExtern_HashJoinInsert(void* aIndexInfo, i8 iKey, i8 nRowBytes)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (! pIndexInfo->m_aHashJoin)
    pIndexInfo->m_aHashJoin = new HashJoin;
  return ((HashJoin*) pIndexInfo->m_aHashJoin)->aInsert(iKey, nRowBytes);
}

// a copy of a string of a stored row
extern "C" char* aExtern_HashJoinStr(void* aIndexInfo, const char* szStr)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHash = (HashJoin*) pIndexInfo->m_aHashJoin;
  size_t n = strlen(szStr) + 1;
  char* a = pHash->aAlloc(n);
  memcpy(a, szStr, n);
  return a;
}

// the first stored row with the key ([next][cells]), or null
extern "C" void* aExtern_HashJoinFirst(void* aIndexInfo, i8 iKey)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (! pIndexInfo->m_aHashJoin)
    return nullptr;
  return ((HashJoin*) pIndexInfo->m_aHashJoin)->pStore()->aFirst(iKey);
}

/*----------------------------------------------------------------------------*/
/* lazy indexes: an index a load leaves empty until something needs its tree  */
/*----------------------------------------------------------------------------*/
// By default (SE_INDEX_LAZY=0: off) an append does not put the rows of a buffer into the
// indexes of the table: it counts them (m_nDeferred). The joins that do not
// need the tree never fill it: the join hash of an integer-key index is made
// from a scan of the key column (pJoinHashBuildScan), the scanning hash join
// reads the key column, and the optimiser's statistics come from the column.
// Whatever does need the tree (a range position, an ordered walk, a string
// key, a delete) fills it first, once, from the buffers of the partition
// (vMaterialise), and the index is an ordinary one from then on.
// Measured on TPC-H SF1 the indexes were four fifths of the load time and
// half of the memory (doc/design/lazy-index.md).
namespace {
  std::mutex gaoDeferLatch[64];
  inline std::mutex& rDeferLatch(void* p) { return gaoDeferLatch[((u8) p >> 6) * 0x9E3779B97F4A7C15ull >> 58]; }
  thread_local IndexTree* t_pMaterialising = nullptr;
  std::atomic<i8> g_nMaterialised(0);
}

bool IndexTree::bLazy(void)
{
  // on unless SE_INDEX_LAZY=0 (then every append fills every index, as before)
  static const bool b = ! getenv("SE_INDEX_LAZY") || atoi(getenv("SE_INDEX_LAZY")) != 0;
  return b;
}

void IndexTree::vMaterialise(const char* azWhy)
{
  if (m_nDeferred < 0 || t_pMaterialising == this)
    return;
  std::lock_guard<std::mutex> oGuard(rDeferLatch(this));
  if (m_nDeferred < 0)
    return;
  Table* pTable = m_pIndex ? m_pIndex->pTable() : nullptr;
  TablePtn* pTablePtn = pTable ? pTable->pTablePtn(m_i_TablePtn) : nullptr;
  if (! pTablePtn || ! pTablePtn->pCrwTablePtn()) {
    m_nDeferred = -1;
    return;
  }
  i8 nRows = m_nDeferred;
  t_pMaterialising = this;
  pTablePtn->pCrwTablePtn()->bPopulateIndexTree(this);
  t_pMaterialising = nullptr;
  m_nDeferred = -1;
  g_nMaterialised++;
  if (getenv("SE_INDEX_LAZY_TRACE"))
    fprintf(stderr, "lazy index: filled %s.%s partition %lld (%lld rows) for: %s\n",
            (const char*) pTable->szTableNm()->azChar(), (const char*) m_pIndex->szIndexNm()->azChar(),
            (long long) m_i_TablePtn, (long long) nRows, azWhy);
}

namespace STORE {
  // An append of pCrwBuffer to a table partition, for one of its indexes: true when the rows
  // were only counted (lazy), false when the caller has to insert them.
  bool bIndexDeferAppend(IndexTree* pIndexTree, i8 nRows)
  {
    if (! IndexTree::bLazy())
      return false;
    std::lock_guard<std::mutex> oGuard(rDeferLatch(pIndexTree));
    if (! pIndexTree->bDeferred() && pIndexTree->nEntriesNow() != 0)
      return false;               // already an ordinary index with rows
    pIndexTree->vDeferRows(nRows);
    return true;
  }

  // The keys of the one integer column of a deferred index with the references of their rows
  // (the 8 bytes of an Ent_int Rrf), from a scan of the key column of the partition's buffers.
  // False when it cannot be had that way (the caller then fills the tree).
  bool bDeferredKeys(IndexTree* pIndexTree, std::vector<std::pair<i8, u8>>& vKeyRef)
  {
    Index* pIndex = pIndexTree->pIndex();
    IndexDef* pIndexDef = pIndex ? pIndex->pIndexDef() : nullptr;
    Table* pTable = pIndex ? pIndex->pTable() : nullptr;
    TablePtn* pTablePtn = pTable ? pTable->pTablePtn(pIndexTree->iTablePtnOfTree()) : nullptr;
    if (! pIndexDef || ! pTablePtn || ! pTablePtn->pCrwTablePtn() ||
        pIndexDef->nColumns() != 1 || pIndexDef->eKeyKind() != KE_INT)
      return false;
    Column* pKey = pTable->pStreamDef()->pFindColumn(pIndexDef->pGetColumn(0)->szColNm());
    if (! pKey)
      return false;
    i8 iCol = pKey->iColumnNo();
    vKeyRef.clear();
    vKeyRef.reserve((size_t) pIndexTree->nEntriesNow());
    bool bOk = pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
      i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
      if (nHeads <= 0)
        return true;
      void* pPin = nullptr;
      const i8* aiKeys = aColCacheColumn(pCrwBuffer, iCol, &pPin);
      if (! aiKeys)
        return false;
      Rrf xRowRef;
      xRowRef.vBuffer(pCrwBuffer->iBufferNo());
      for (i8 i_Row = 0; i_Row < nHeads; i_Row++) {
        xRowRef.vItem(i_Row);
        u8 uRef = 0;
        memcpy(&uRef, &xRowRef, 8);
        vKeyRef.push_back({aiKeys[i_Row], uRef});
      }
      vColCacheUnpin(pPin);
      return true;
    });
    return bOk && (i8) vKeyRef.size() == pIndexTree->nEntriesNow();
  }

  // Index::nEstKeyFanOut for a deferred index: the rows per key among the nSample smallest
  // keys, as the walk of the first nSample entries of the tree gives it. -1: fill the tree.
  i8 nDeferredFanOut(IndexTree* pIndexTree, i8 nSample)
  {
    struct FanOut { IndexTree* pTree; i8 iEpoch; i8 nFanOut; };
    static std::mutex oLock;
    static std::vector<FanOut> vKept;
    i8 iEpoch = STORE::iColCacheDataEpoch();
    {
      std::lock_guard<std::mutex> oGuard(oLock);
      for (FanOut& x : vKept)
        if (x.pTree == pIndexTree && x.iEpoch == iEpoch)
          return x.nFanOut;
    }
    std::vector<std::pair<i8, u8>> vKeyRef;
    if (! bDeferredKeys(pIndexTree, vKeyRef))
      return -1;
    std::vector<i8> aiKeys;
    aiKeys.reserve(vKeyRef.size());
    for (auto& x : vKeyRef)
      aiKeys.push_back(x.first);
    if ((i8) aiKeys.size() > nSample) {
      std::nth_element(aiKeys.begin(), aiKeys.begin() + nSample, aiKeys.end());
      aiKeys.resize(nSample);
    }
    std::sort(aiKeys.begin(), aiKeys.end());
    i8 nKeys = (i8) (std::unique(aiKeys.begin(), aiKeys.end()) - aiKeys.begin());
    i8 nEntries = (i8) std::min<size_t>(vKeyRef.size(), (size_t) nSample);
    i8 nFanOut = nKeys > 0 ? (nEntries + nKeys - 1) / nKeys : 1;
    std::lock_guard<std::mutex> oGuard(oLock);
    if (vKept.size() > 256)
      vKept.clear();
    vKept.push_back({pIndexTree, iEpoch, nFanOut});
    return nFanOut;
  }
}

/*----------------------------------------------------------------------------*/
/* join hash: the row references of an integer-key index by key                */
/*----------------------------------------------------------------------------*/
// An index join descends the index for every arriving row, a hash join scans
// the whole key column of the joined table for every query. Both repeat work
// that depends on the table only. The join hash is made once per index of a
// table partition, from a walk of the index, and kept between queries: an
// open-addressing table key -> (offset, count) into an array of the row
// references of the index, in the order of the index. A join then takes the
// range of a key with one probe (vExtern_IndexTreePositionGE_int), and the
// rows of the range are read as an index join reads them, in the same order.
// DuckDB builds the hash table of a join for each query; this one is an index
// that the first join on it builds.
//
// It is used when the rows of a key are few (two a key at most: a unique key
// or nearly) or are stored together (TPC-H lineitem by l_orderkey), so that
// reading them is one place in the table. Otherwise (lineitem by l_partkey:
// 30 rows a key, in 30 buffers) the scanning hash join, which reads the table
// in storage order, stays.
//
// Valid while the index is the same: the catalogue epoch of the column cache,
// the insert and delete counts of the tree and its root. A stale one is
// rebuilt by the next join; a running stage keeps the one it attached.
namespace {
  struct JoinHash {
    struct Slot { i8 iKey; uint32_t uOff; uint32_t nRows; };
    i8 iEpoch = 0; i8 nInsert = 0; i8 nDelete = 0; void* pRoot = nullptr;
    bool bUse = false;
    bool bAsked = false;               // made for a lookup, over the budget (bJoinHashNow)
    std::vector<Slot> axSlot;          // nRows 0: empty
    u8 uMask = 0;
    std::vector<u8> auRef;             // row references (Ent_int Rrf), one more at the end
    // A table that is stored in the order of the key needs neither (JoinParts
    // below): its buffers in parts of 64 rows or so, each ascending, sorted by
    // their first key, with the cached cells of the key column. In place of
    // slots and references, 24 bytes a row, less than one byte a row.
    struct Part { i8 iHi; i8 iMaxHi; const i8* ai; uint32_t uBuffer, uRow, nRows, uOrder; };   // iMaxHi: of the parts up to here
    std::vector<Part> xPart;
    std::vector<i8> aiPartLo;          // the first key of each
    std::vector<void*> vpPin;          // of the cells
    ~JoinHash() { for (void* p : vpPin) vColCacheUnpin(p); }
    size_t nBytes(void) const { return axSlot.size() * sizeof(Slot) + auRef.size() * 8 + xPart.size() * (sizeof(Part) + 8); }
    static u8 uHash(i8 iKey) { u8 u = (u8) iKey * 0x9E3779B97F4A7C15ull; return u ^ (u >> 29); }
  };
  std::mutex goJoinHashLock;
  std::map<IndexTree*, std::shared_ptr<JoinHash>> goJoinHash;
  // (SE_JOINHASH_MB: for tests)
  static const size_t C_JOINHASH_BUDGET = (size_t) (getenv("SE_JOINHASH_MB") ? atoll(getenv("SE_JOINHASH_MB")) : 2048) << 20;
  // A probe of a join hash of this size stays in the cache (TPC-H SF1: part,
  // partsupp, customer, supplier; not orders or lineitem, where a probe is a
  // cache miss or two and the scan of the stored keys wins once the join has
  // more than a few rows per hundred of the table).
  static const size_t C_JOINHASH_SMALL = (size_t) 16 << 20;

  std::shared_ptr<JoinHash> pJoinHashBuild(IndexTree* pIndexTree, size_t nBudget)
  {
    std::shared_ptr<JoinHash> pHash = std::make_shared<JoinHash>();
    pHash->iEpoch = STORE::iColCacheDataEpoch();
    pHash->nInsert = pIndexTree->nTreeInsertCnt();
    pHash->nDelete = pIndexTree->nTreeDeleteCnt();
    pHash->pRoot = pIndexTree->pRootBufferAsIs();
    i8 nEntries = pIndexTree->nEntriesNow();
    if (nEntries <= 0 || nEntries >= ((i8) 1 << 31) || (size_t) nEntries * 8 > nBudget)
      return pHash;
    pHash->auRef.reserve(nEntries + 1);
    std::vector<JoinHash::Slot> axKey;         // the keys in index order
    i8 nTogether = 0;                          // rows that follow a row of their key in its buffer
    void* aBuf = nullptr;
    u8 uPrevBuffer = 0;
    pIndexTree->vReady("join hash");        // before the read lock: filling takes the write lock
    IndexTree::ReadGuard oRead(pIndexTree);
    for (void* aEnt = aExtern_IndexTreeBegin(pIndexTree, &aBuf); aEnt;
         aEnt = aExtern_EntBufferNextEntry(&aBuf, aEnt)) {
      Ent_int* pEnt = (Ent_int*) aEnt;
      if ((i8) pHash->auRef.size() >= nEntries)
        return pHash;                          // not the entries it counts
      i8 iKey = pEnt->m_iIntElm0;
      if (axKey.empty() || axKey.back().iKey != iKey) {
        if (! axKey.empty() && axKey.back().iKey > iKey)
          return pHash;                        // not in ascending key order
        axKey.push_back(JoinHash::Slot{iKey, (uint32_t) pHash->auRef.size(), 0});
      }
      else if (pEnt->Rrf.m_uBuffer == uPrevBuffer)
        nTogether++;
      axKey.back().nRows++;
      uPrevBuffer = pEnt->Rrf.m_uBuffer;
      u8 uRef = 0;
      memcpy(&uRef, &pEnt->Rrf, 8);
      pHash->auRef.push_back(uRef);
    }
    if ((i8) pHash->auRef.size() != nEntries)
      return pHash;
    pHash->auRef.push_back(0);
    i8 nKeys = (i8) axKey.size();
    i8 nRepeats = nEntries - nKeys;
    if (nEntries > 2 * nKeys && nTogether * 10 < nRepeats * 9) {
      pHash->auRef.clear();
      pHash->auRef.shrink_to_fit();
      return pHash;                            // many rows a key, apart: the scan
    }
    u8 nSlots = 16;
    while (nSlots < (u8) nKeys * 2)
      nSlots <<= 1;
    if (nSlots * sizeof(JoinHash::Slot) + pHash->auRef.size() * 8 > nBudget) {
      pHash->auRef.clear();
      pHash->auRef.shrink_to_fit();
      return pHash;
    }
    pHash->axSlot.assign(nSlots, JoinHash::Slot{0, 0, 0});
    pHash->uMask = nSlots - 1;
    for (const JoinHash::Slot& x : axKey) {
      u8 u = JoinHash::uHash(x.iKey) & pHash->uMask;
      while (pHash->axSlot[u].nRows)
        u = (u + 1) & pHash->uMask;
      pHash->axSlot[u] = x;
    }
    pHash->bUse = true;
    return pHash;
  }
}

namespace {
  // The join hash of a deferred index: from the key column, not from a walk of the tree. The
  // rows of a key are in storage order. Always used when it fits the budget: there is no tree
  // to fall back to without filling it.
  std::shared_ptr<JoinHash> pJoinHashBuildScan(IndexTree* pIndexTree, size_t nBudget)
  {
    std::shared_ptr<JoinHash> pHash = std::make_shared<JoinHash>();
    pHash->iEpoch = STORE::iColCacheDataEpoch();
    pHash->nInsert = pIndexTree->nTreeInsertCnt();
    pHash->nDelete = pIndexTree->nTreeDeleteCnt();
    pHash->pRoot = pIndexTree->pRootBufferAsIs();
    i8 nEntries = pIndexTree->nEntriesNow();
    if (nEntries <= 0 || nEntries >= ((i8) 1 << 31) || (size_t) nEntries * 24 > nBudget)
      return pHash;
    std::vector<std::pair<i8, u8>> vKeyRef;
    if (! STORE::bDeferredKeys(pIndexTree, vKeyRef))
      return pHash;
    std::stable_sort(vKeyRef.begin(), vKeyRef.end(),
                     [](const std::pair<i8, u8>& a, const std::pair<i8, u8>& b) { return a.first < b.first; });
    pHash->auRef.reserve(vKeyRef.size() + 1);
    i8 nKeys = 0;
    for (size_t i = 0; i < vKeyRef.size(); i++)
      if (i == 0 || vKeyRef[i].first != vKeyRef[i - 1].first)
        nKeys++;
    u8 nSlots = 16;
    while (nSlots < (u8) nKeys * 2)
      nSlots <<= 1;
    pHash->axSlot.assign(nSlots, JoinHash::Slot{0, 0, 0});
    pHash->uMask = nSlots - 1;
    for (size_t i = 0; i < vKeyRef.size(); ) {
      size_t j = i;
      while (j < vKeyRef.size() && vKeyRef[j].first == vKeyRef[i].first) {
        pHash->auRef.push_back(vKeyRef[j].second);
        j++;
      }
      u8 u = JoinHash::uHash(vKeyRef[i].first) & pHash->uMask;
      while (pHash->axSlot[u].nRows)
        u = (u + 1) & pHash->uMask;
      pHash->axSlot[u] = JoinHash::Slot{vKeyRef[i].first, (uint32_t) i, (uint32_t) (j - i)};
      i = j;
    }
    pHash->auRef.push_back(0);
    pHash->bUse = true;
    return pHash;
  }
}

// JoinParts: the join hash of a table that is stored in the order of the key.
// A join hash of lineitem by l_orderkey takes 24 bytes a row, 14 GB at SF100,
// and the budget is 2 GB for all: the first partitions to ask had one, the
// others filled the index tree (minutes, and 100 GB, on the first TPC-H Q21)
// and descended it for each row, 4.8 us a row. But a load keeps the order of
// its file, so the rows of a key are together, and ascending runs of the key
// column can be searched as they are. A load fills several buffers in turn, so
// the ranges of the parts overlap: a key is looked for in every part that may
// have it, going back from the last one that starts at or before the key until
// no part before reaches it (iMaxHi). The rows that arrive often are in the
// order of the key too: the search starts at the part of the row before.
// Not used when the keys go down more often than once in 32 rows or a key is
// looked for in more than 4 parts on average.
namespace {
  const i8 C_PARTS_SEEN = 256;

  std::shared_ptr<JoinHash> pJoinPartsBuild(IndexTree* pIndexTree)
  {
    std::shared_ptr<JoinHash> pHash = std::make_shared<JoinHash>();
    pHash->iEpoch = STORE::iColCacheDataEpoch();
    pHash->nInsert = pIndexTree->nTreeInsertCnt();
    pHash->nDelete = pIndexTree->nTreeDeleteCnt();
    pHash->pRoot = pIndexTree->pRootBufferAsIs();
    Index* pIndex = pIndexTree->pIndex();
    IndexDef* pIndexDef = pIndex ? pIndex->pIndexDef() : nullptr;
    Table* pTable = pIndex ? pIndex->pTable() : nullptr;
    TablePtn* pTablePtn = pTable ? pTable->pTablePtn(pIndexTree->iTablePtnOfTree()) : nullptr;
    if (! pIndexDef || ! pTablePtn || ! pTablePtn->pCrwTablePtn() ||
        pIndexDef->nColumns() != 1 || pIndexDef->eKeyKind() != KE_INT)
      return pHash;
    Column* pKey = pTable->pStreamDef()->pFindColumn(pIndexDef->pGetColumn(0)->szColNm());
    if (! pKey)
      return pHash;
    const i8 iCol = pKey->iColumnNo(), C_PART = 64;
    // (a part ends too where the keys jump: one that reached over a jump would
    // be looked at for every key in between)
    i8 iMin = 0, iMax = 0, nCells = 0;
    (void) pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
      i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
      void* pPin = nullptr;
      const i8* ai = nHeads > 0 ? aColCacheColumn(pCrwBuffer, iCol, &pPin) : nullptr;
      if (ai) {
        for (i8 k : {(i8) 0, nHeads - 1}) {
          iMin = nCells == 0 || ai[k] < iMin ? ai[k] : iMin;
          iMax = nCells == 0 || ai[k] > iMax ? ai[k] : iMax;
          nCells += k == 0 ? nHeads : 0;
        }
        vColCacheUnpin(pPin);
      }
      return true;
    });
    if (nCells == 0)
      return pHash;
    const u8 uJump = ((u8) iMax - (u8) iMin) / (u8) nCells * 256 + 256;
    struct Raw { i8 iLo; JoinHash::Part x; };
    std::vector<Raw> xRaw;
    i8 nRows = 0, nDown = 0;
    uint32_t uOrder = 0;
    bool bOk = pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
      i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
      if (nHeads <= 0)
        return true;
      void* pPin = nullptr;
      const i8* ai = aColCacheColumn(pCrwBuffer, iCol, &pPin);
      if (! ai)
        return false;
      pHash->vpPin.push_back(pPin);
      i8 kLo = 0;
      nDown++;
      for (i8 k = 1; k <= nHeads; k++)
        if (k == nHeads || ai[k] < ai[k - 1] || (ai[k] != ai[k - 1] && (k - kLo >= C_PART || (u8) ai[k] - (u8) ai[k - 1] > uJump))) {
          nDown += k < nHeads && ai[k] < ai[k - 1];
          xRaw.push_back(Raw{ai[kLo], JoinHash::Part{ai[k - 1], 0, ai + kLo, (uint32_t) pCrwBuffer->iBufferNo(), (uint32_t) kLo,
                                                     (uint32_t) (k - kLo), uOrder}});
          kLo = k;
        }
      uOrder++;
      nRows += nHeads;
      return nDown * 32 < nRows + 4096;
    });
    if (bOk && nRows == pIndexTree->nEntriesNow() && nRows > 0) {
      std::sort(xRaw.begin(), xRaw.end(), [](const Raw& a, const Raw& b) { return a.iLo < b.iLo; });
      pHash->xPart.reserve(xRaw.size());
      pHash->aiPartLo.reserve(xRaw.size());
      i8 iMaxHi = xRaw[0].x.iHi;
      i8 nLook = 0;
      for (Raw& r : xRaw) {
        if (r.x.iHi > iMaxHi)
          iMaxHi = r.x.iHi;
        r.x.iMaxHi = iMaxHi;
        pHash->xPart.push_back(r.x);
        pHash->aiPartLo.push_back(r.iLo);
        for (size_t i = pHash->xPart.size(); i-- > 0 && nLook < 4 * (i8) xRaw.size() && pHash->xPart[i].iMaxHi >= r.iLo; )
          nLook++;
      }
      pHash->bUse = nLook < 4 * (i8) xRaw.size();
    }
    if (getenv("SE_JOIN_PARTS_TRACE"))
      fprintf(stderr, "join parts: %s.%s %lld rows, %lld parts, %lld times down%s\n", (const char*) pTable->szTableNm()->azChar(),
              (const char*) pIndex->szIndexNm()->azChar(), (long long) nRows, (long long) xRaw.size(), (long long) nDown,
              pHash->bUse ? "" : ": not used");
    if (! pHash->bUse) {
      pHash->xPart = {};
      pHash->aiPartLo = {};
      for (void* p : pHash->vpPin)
        vColCacheUnpin(p);
      pHash->vpPin.clear();
    }
    return pHash;
  }

  // the references of the rows of the key, in the order they are stored in
  void vJoinPartsRange(IndexInfo* pIndexInfo, JoinHash* pHash, i8 iKey)
  {
    const std::vector<i8>& aiLo = pHash->aiPartLo;
    const i8 nParts = (i8) aiLo.size();
    // the last part that starts at or before the key
    i8 i = pIndexInfo->m_iJoinPart;
    if (i < nParts && aiLo[i] <= iKey) {
      i8 nStep = 1;
      while (i + nStep < nParts && aiLo[i + nStep] <= iKey) {
        i += nStep;
        nStep *= 2;
      }
      i = std::upper_bound(aiLo.begin() + i, aiLo.begin() + std::min(nParts, i + nStep), iKey) - aiLo.begin() - 1;
    }
    else {
      // (often only a few back)
      const i8 iBack = std::max((i8) 0, i - 16);
      if (i < nParts && aiLo[iBack] <= iKey)
        i = std::upper_bound(aiLo.begin() + iBack, aiLo.begin() + i, iKey) - aiLo.begin() - 1;
      else
        i = std::upper_bound(aiLo.begin(), aiLo.end(), iKey) - aiLo.begin() - 1;
    }
    // Rows that arrive in the order of the key are joined as they arrive, and
    // no more are stored for a hash join (vHashJoinPosition_int): each finds
    // its part next to the one before. TPC-H Q09 at SF100 stored 33 million
    // rows, made a hash table of them and scanned orders for them, 1.5 us a
    // row; they come in the order of l_orderkey.
    // Not where the node has more threads than partitions: the others can look
    // stored rows up (JoinHelpers), and cannot help with rows joined as they
    // arrive. TPC-H Q07 at SF10 with 6 partitions on 12 threads: 370 ms against
    // 249. (Whether one is idle at this moment says little: they are often
    // still at the stage before.)
    // Job tag /optimiser_off_join_near: they are stored.
    if (pIndexInfo->m_nPartSeen < C_PARTS_SEEN) {
      pIndexInfo->m_nPartNear += i >= pIndexInfo->m_iJoinPart - 16 && i <= pIndexInfo->m_iJoinPart + 64;
      if (++pIndexInfo->m_nPartSeen == C_PARTS_SEEN && pIndexInfo->m_nPartNear * 8 >= C_PARTS_SEEN * 7 &&
          STORE::STAGEHELP::nThreads() <= AM::PTNMAP::nPtnsPerNode())
        pIndexInfo->m_bJoinHashSmall = 1;
    }
    i8 n = 0;
    if (i >= 0) {
      pIndexInfo->m_iJoinPart = i;
      uint32_t uOrder = 0;
      bool bSort = false;
      for (; i >= 0; i--) {
        const JoinHash::Part& x = pHash->xPart[i];
        if (x.iMaxHi < iKey)
          break;
        if (x.iHi < iKey)
          continue;
        i8 k = std::lower_bound(x.ai, x.ai + x.nRows, iKey) - x.ai;
        if (k == x.nRows || x.ai[k] != iKey)
          continue;
        bSort = bSort || n > 0;
        for (; k < x.nRows && x.ai[k] == iKey; k++) {
          if (n + 1 >= pIndexInfo->m_nJoinRef) {
            pIndexInfo->m_nJoinRef = std::max((i8) 64, 2 * pIndexInfo->m_nJoinRef);
            pIndexInfo->m_auJoinRef = (u8*) realloc(pIndexInfo->m_auJoinRef, pIndexInfo->m_nJoinRef * 8);
            RASSERT(pIndexInfo->m_auJoinRef);
          }
          Rrf xRowRef;
          xRowRef.vBuffer(x.uBuffer);
          xRowRef.vItem(x.uRow + k);
          memcpy(&pIndexInfo->m_auJoinRef[n++], &xRowRef, 8);
        }
      }
      // (a key in two buffers, seldom: as the buffers are listed)
      if (bSort) {
        std::vector<std::pair<uint32_t, u8>> xRef;
        for (i8 j = 0; j < n; j++) {
          Rrf xRowRef;
          memcpy(&xRowRef, &pIndexInfo->m_auJoinRef[j], 8);
          for (i8 m = pIndexInfo->m_iJoinPart; m >= 0 && pHash->xPart[m].iMaxHi >= iKey; m--)
            if (pHash->xPart[m].uBuffer == (uint32_t) xRowRef.iBuffer()) {
              uOrder = pHash->xPart[m].uOrder;
              break;
            }
          xRef.push_back({uOrder, pIndexInfo->m_auJoinRef[j]});
        }
        std::stable_sort(xRef.begin(), xRef.end(), [](const std::pair<uint32_t, u8>& a, const std::pair<uint32_t, u8>& b) {
          return a.first < b.first; });
        for (i8 j = 0; j < n; j++)
          pIndexInfo->m_auJoinRef[j] = xRef[j].second;
      }
    }
    if (! pIndexInfo->m_auJoinRef) {
      pIndexInfo->m_nJoinRef = 64;
      pIndexInfo->m_auJoinRef = (u8*) calloc(64, 8);
      RASSERT(pIndexInfo->m_auJoinRef);
    }
    char* aBase = (char*) pIndexInfo->m_auJoinRef - offsetof(Ent_int, Rrf);
    pIndexInfo->m_aEntInt = (Ent_int*) aBase;
    pIndexInfo->m_aEntUpper = (Ent_int*) (aBase + n * 8);
  }
}

// Are the rows a hash join has stored in the order of the key, or nearly, and
// has the joined table parts? A sample of runs of 16 rows: most have to find
// their part close to that of the row before. TPC-H Q09 on two nodes at SF100
// joins 32.6 million lineitem rows to orders: each partition made a hash table
// of its 680 thousand rows and scanned 3.1 million orders for them, 0.73 s of
// the 2 s of the query, though they had come in the order of l_orderkey.
// Job tag /optimiser_off_hash_join_near: the hash table and the scan.
// The parts are made for it when the table is not large enough to have them
// anyway (bJoinPartsWanted): they take less than a byte a row, and a join hash,
// which is faster for keys in any order, stays for the others.
static std::shared_ptr<JoinHash> pJoinPartsOf(IndexTree* pIndexTree)
{
  static std::mutex goLock;
  static std::map<IndexTree*, std::shared_ptr<JoinHash>> goParts;     // (also those that are of no use)
  const i8 iEpoch = STORE::iColCacheDataEpoch();
  auto bCurrent = [&](const JoinHash& x) {
    return x.iEpoch == iEpoch && x.nInsert == pIndexTree->nTreeInsertCnt() && x.nDelete == pIndexTree->nTreeDeleteCnt();
  };
  {
    std::lock_guard<std::mutex> oGuard(goLock);
    for (auto it = goParts.begin(); it != goParts.end(); )
      it = it->second->iEpoch != iEpoch ? goParts.erase(it) : std::next(it);
    auto it = goParts.find(pIndexTree);
    if (it != goParts.end() && bCurrent(*it->second))
      return it->second;
  }
  std::shared_ptr<JoinHash> p = pJoinPartsBuild(pIndexTree);
  std::lock_guard<std::mutex> oGuard(goLock);
  goParts[pIndexTree] = p;
  return p;
}

static bool bJoinPartsNear(IndexInfo* pIndexInfo, HashJoin* pHash)
{
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  IndexDef* pIndexDef = (IndexDef*) pIndexInfo->m_aIndexDef;
  static const bool bNever = getenv("SE_JOIN_PARTS") && atoll(getenv("SE_JOIN_PARTS")) == 0;
  if (bNever || pHash->nRows < 4096 || ! pIndexTree || ! pIndexDef || pIndexDef->eKeyKind() != KE_INT || pIndexDef->nColumns() != 1)
    return false;
  std::vector<i8> xStep;
  pHash->vPieces();
  const size_t nPieces = pHash->vaPiece.size(), nEvery = std::max((size_t) 1, nPieces / 64);
  i8 nBack = 0;
  for (size_t i = 0; i < nPieces; i += nEvery) {
    const char* aRow = pHash->vaPiece[i];
    for (int k = 0; k < 16; k++) {
      const char* aNext = *(char* const*) (aRow + 8);
      if (! aNext)
        break;
      xStep.push_back(*(const i8*) (aNext + 16) - *(const i8*) (aRow + 16));
      nBack += xStep.back() < 0;
      aRow = aNext;
    }
  }
  if (xStep.empty() || nBack * 8 > (i8) xStep.size())
    return false;
  std::shared_ptr<JoinHash> pParts;
  const JoinHash* pHave = (const JoinHash*) pIndexInfo->m_aJoinHash;
  if (! pHave || pHave->xPart.empty()) {
    pParts = pJoinPartsOf(pIndexTree);
    pHave = pParts.get();
    if (! pHave->bUse || pHave->xPart.empty())
      return false;
  }
  const std::vector<i8>& aiLo = pHave->aiPartLo;
  const i8 iSpan = std::max((i8) 1, (aiLo.back() - aiLo.front()) / (i8) aiLo.size());
  i8 nNear = 0;
  for (i8 iStep : xStep)
    nNear += iStep >= -16 * iSpan && iStep <= 64 * iSpan;
  static const bool bTrace = getenv("SE_JOIN_PARTS_TRACE") != nullptr;
  if (bTrace)
    fprintf(stderr, "join parts: %lld of %lld rows near, %lld back, a part spans %lld\n", (long long) nNear, (long long) xStep.size(), (long long) nBack, (long long) iSpan);
  if (nNear * 8 < (i8) xStep.size() * 7)
    return false;
  if (pParts) {
    delete (std::shared_ptr<JoinHash>*) pIndexInfo->m_aJoinHashPin;
    pIndexInfo->m_aJoinHashPin = new std::shared_ptr<JoinHash>(pParts);
    pIndexInfo->m_aJoinHash = pParts.get();
    pIndexInfo->m_iJoinPart = 0;
  }
  return true;
}

// the bytes of the join hashes of all partitions of a table
static size_t nJoinHashAll(IndexTree* pIndexTree)
{
  return (size_t) std::max((i8) 0, pIndexTree->nEntriesNow()) * 24 * AM::PTNMAP::nPtnsPerNode();
}

// a table too large for the join hashes of all its partitions to be much less
// than the budget: parts, when it is in the order of the key
// (SE_JOIN_PARTS=0: never, 1: whatever its size)
static bool bJoinPartsWanted(IndexTree* pIndexTree)
{
  static const i8 iParts = getenv("SE_JOIN_PARTS") ? atoll(getenv("SE_JOIN_PARTS")) : -1;
  return iParts == 1 || (iParts != 0 && nJoinHashAll(pIndexTree) > C_JOINHASH_BUDGET / 2);
}

// Called once by a stage for an index join on an integer key (generated code,
// after vExtern_IndexFind): attach the join hash of the index, made now if
// there is none or the index has changed.
extern "C" void vExtern_JoinHashAttach(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  IndexDef* pIndexDef = (IndexDef*) pIndexInfo->m_aIndexDef;
  if (! pIndexTree || ! pIndexDef || pIndexDef->eKeyKind() != KE_INT || pIndexDef->nColumns() != 1 ||
      pIndexInfo->m_aJoinHash)
    return;
  std::shared_ptr<JoinHash> pHash;
  {
    std::lock_guard<std::mutex> oGuard(goJoinHashLock);
    auto it = goJoinHash.find(pIndexTree);
    if (it != goJoinHash.end()) {
      JoinHash* p = it->second.get();
      if (p->iEpoch == STORE::iColCacheDataEpoch() && p->nInsert == pIndexTree->nTreeInsertCnt() &&
          p->nDelete == pIndexTree->nTreeDeleteCnt() && p->pRoot == (void*) pIndexTree->pRootBufferAsIs())
        pHash = it->second;
      else
        goJoinHash.erase(it);
    }
  }
  if (! pHash) {
    // (made outside the lock: the partitions of a table make theirs at the
    // same time; two stages on one partition may both make it, one is kept)
    size_t nUsed = 0;
    {
      std::lock_guard<std::mutex> oGuard(goJoinHashLock);
      i8 iEpoch = STORE::iColCacheDataEpoch();
      for (auto it = goJoinHash.begin(); it != goJoinHash.end(); )
        if (it->second->iEpoch != iEpoch)
          it = goJoinHash.erase(it);           // of a dropped or changed table
        else {
          nUsed += it->second->bAsked ? 0 : it->second->nBytes();
          ++it;
        }
    }
    size_t nBudget = nUsed < C_JOINHASH_BUDGET ? C_JOINHASH_BUDGET - nUsed : 0;
    const size_t nAll = nJoinHashAll(pIndexTree);
    if (bJoinPartsWanted(pIndexTree))
      pHash = pJoinPartsBuild(pIndexTree);
    // (all partitions of a table have one or none has: the stage waits for the slowest)
    if (nAll > C_JOINHASH_BUDGET)
      nBudget = 0;
    if (pHash && pHash->bUse)
      ;
    else if (pIndexTree->bDeferred()) {
      pHash = pJoinHashBuildScan(pIndexTree, nBudget);
      // Over the budget: no join hash, and the tree is not filled for it. A
      // hash join with many rows scans the key column (iExtern_HashJoinMode)
      // and needs neither; the first lookup makes one all the same
      // (bJoinHashNow). At SF100 the first run of
      // TPC-H Q08, Q21 and Q03 filled the trees of lineitem and orders for
      // one to three minutes each, 100 GB, and most joins then scanned.
      if (! pHash->bUse && (size_t) pIndexTree->nEntriesNow() * 24 > nBudget)
        ;
      else if (! pHash->bUse) {        // not from the column: an ordinary index from now on
        pIndexTree->vReady("join hash");
        pHash = pJoinHashBuild(pIndexTree, nBudget);
      }
    }
    else
      pHash = pJoinHashBuild(pIndexTree, nBudget);
    std::lock_guard<std::mutex> oGuard(goJoinHashLock);
    goJoinHash[pIndexTree] = pHash;
  }
  if (! pHash->bUse)
    return;
  pIndexInfo->m_aJoinHashPin = new std::shared_ptr<JoinHash>(pHash);
  pIndexInfo->m_aJoinHash = pHash.get();
  pIndexInfo->m_bJoinHashSmall = pHash->nBytes() + (pHash->xPart.empty() ? 0 : (size_t) pIndexTree->nEntriesNow() * 8) <= C_JOINHASH_SMALL;
}

// A lookup in an index whose tree is not filled and that has no join hash,
// because it does not fit the budget: it is made now, over the budget. The
// tree in its place takes several times the memory and the time (a partition
// of 25 million rows: minutes), and a scan of the key column for a few rows
// reads all of it for every query. False: not from the key column.
static bool bJoinHashNow(IndexInfo* pIndexInfo)
{
  IndexTree* pIndexTree = (IndexTree*) pIndexInfo->m_aIndexTree;
  IndexDef* pIndexDef = (IndexDef*) pIndexInfo->m_aIndexDef;
  if (! pIndexTree || ! pIndexDef || pIndexDef->eKeyKind() != KE_INT || pIndexDef->nColumns() != 1 || pIndexInfo->m_aJoinHashPin)
    return false;
  // (one at a time for an index: who comes meanwhile waits and takes it)
  static std::mutex gaoMake[64];
  std::lock_guard<std::mutex> oMake(gaoMake[((u8) pIndexTree >> 6) * 0x9E3779B97F4A7C15ull >> 58]);
  std::shared_ptr<JoinHash> pHash;
  {
    std::lock_guard<std::mutex> oGuard(goJoinHashLock);
    auto it = goJoinHash.find(pIndexTree);
    if (it != goJoinHash.end() && it->second->bUse && it->second->iEpoch == STORE::iColCacheDataEpoch() &&
        it->second->nInsert == pIndexTree->nTreeInsertCnt() && it->second->nDelete == pIndexTree->nTreeDeleteCnt())
      pHash = it->second;
  }
  if (! pHash) {
    // (parts first, as vExtern_JoinHashAttach: it takes what it finds here)
    if (bJoinPartsWanted(pIndexTree))
      pHash = pJoinPartsBuild(pIndexTree);
    if (! pHash || ! pHash->bUse) {
      pHash = pJoinHashBuildScan(pIndexTree, (size_t) 1 << 62);
      if (! pHash->bUse)
        return false;
      pHash->bAsked = true;
    }
    std::lock_guard<std::mutex> oGuard(goJoinHashLock);
    goJoinHash[pIndexTree] = pHash;
  }
  pIndexInfo->m_aJoinHashPin = new std::shared_ptr<JoinHash>(pHash);
  pIndexInfo->m_aJoinHash = pHash.get();
  return true;
}

namespace {
  // The answers of an EXISTS / NOT EXISTS by key, for one stage of one
  // partition (CombinedSrc::vKeyMemo): open addressing, linear probing.
  // iAnswer 0: free slot, 1: a row of the key meets the condition, 2: none.
  struct KeyMemo {
    struct Slot { i8 iKey; i8 iAnswer; };
    std::vector<Slot> axSlot;
    u8 uMask;
    u8 uSlot;     // the free slot of the key asked for last
    i8 iKey;      // that key
    i8 nKeys;
    i8 nHits;

    KeyMemo() : axSlot(1024, Slot{0, 0}), uMask(1023), uSlot(0), iKey(0), nKeys(0), nHits(0) {}

    u8 uFind(i8 iFind) const
    {
      u8 u = JoinHash::uHash(iFind) & uMask;
      while (axSlot[u].iAnswer && axSlot[u].iKey != iFind)
        u = (u + 1) & uMask;
      return u;
    }
  };
  const i8 C_KEYMEMO_MAX = 1 << 20;     // keys kept, and entries of the joined index
  const i8 C_KEYMEMO_TRIAL = 1 << 16;   // keys after which it must have served as many rows
}

// the kept answer of the key in m_aEntKey, or 0
extern "C" i8 iExtern_KeyMemo(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (pIndexInfo->m_bKeyMemoOff)
    return 0;
  KeyMemo* pMemo = (KeyMemo*) pIndexInfo->m_aKeyMemo;
  if (! pMemo) {
    // (a large joined table, as lineitem in TPC-H Q4, has a key for each row
    // that arrives: nothing would be asked for twice)
    if (iExtern_HashJoinEntries(aIndexInfo) > C_KEYMEMO_MAX) {
      pIndexInfo->m_bKeyMemoOff = 1;
      return 0;
    }
    pIndexInfo->m_aKeyMemo = pMemo = new KeyMemo;
  }
  i8 iKey = *(i8*) pIndexInfo->m_aEntKey;
  u8 u = pMemo->uFind(iKey);
  if (pMemo->axSlot[u].iAnswer) {
    pMemo->nHits++;
    return pMemo->axSlot[u].iAnswer;
  }
  pMemo->uSlot = u;
  pMemo->iKey = iKey;
  return 0;
}

// keep the answer of the key asked for last
extern "C" void vExtern_KeyMemoSet(void* aIndexInfo, i8 iAnswer)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  KeyMemo* pMemo = (KeyMemo*) pIndexInfo->m_aKeyMemo;
  if (pIndexInfo->m_bKeyMemoOff || ! pMemo || pMemo->nKeys >= C_KEYMEMO_MAX)
    return;
  pMemo->axSlot[pMemo->uSlot] = KeyMemo::Slot{pMemo->iKey, iAnswer};
  pMemo->nKeys++;
  if (pMemo->nKeys == C_KEYMEMO_TRIAL && pMemo->nHits < pMemo->nKeys) {
    pIndexInfo->m_bKeyMemoOff = 1;      // hardly a key comes twice
    return;
  }
  if ((u8) pMemo->nKeys * 2 <= pMemo->uMask)
    return;
  std::vector<KeyMemo::Slot> axOld;
  axOld.swap(pMemo->axSlot);
  pMemo->axSlot.assign(axOld.size() * 2, KeyMemo::Slot{0, 0});
  pMemo->uMask = pMemo->axSlot.size() - 1;
  for (const KeyMemo::Slot& x : axOld)
    if (x.iAnswer)
      pMemo->axSlot[pMemo->uFind(x.iKey)] = x;
}

static void vJoinHashRange(IndexInfo* pIndexInfo)
{
  JoinHash* pHash = (JoinHash*) pIndexInfo->m_aJoinHash;
  i8 iKey = *(i8*) pIndexInfo->m_aEntKey;
  if (! pHash->xPart.empty()) {
    vJoinPartsRange(pIndexInfo, pHash, iKey);
    return;
  }
  // (the generated code reads the row reference of an entry: the address
  // handed out is that of an entry whose Rrf is the stored reference)
  char* aBase = (char*) pHash->auRef.data() - offsetof(Ent_int, Rrf);
  u8 u = JoinHash::uHash(iKey) & pHash->uMask;
  for (;;) {
    const JoinHash::Slot& x = pHash->axSlot[u];
    if (! x.nRows) {
      // no row: an empty range at the end
      pIndexInfo->m_aEntInt = (Ent_int*) (aBase + (pHash->auRef.size() - 1) * 8);
      pIndexInfo->m_aEntUpper = pIndexInfo->m_aEntInt;
      break;
    }
    if (x.iKey == iKey) {
      pIndexInfo->m_aEntInt = (Ent_int*) (aBase + (size_t) x.uOff * 8);
      pIndexInfo->m_aEntUpper = (Ent_int*) (aBase + ((size_t) x.uOff + x.nRows) * 8);
      break;
    }
    u = (u + 1) & pHash->uMask;
  }
  pIndexInfo->m_aEntBuffer = nullptr;
}

/*----------------------------------------------------------------------------*/
/* freeing the hash tables of a stage behind the query                        */
/*----------------------------------------------------------------------------*/
// The table of groups of a GROUP BY and the stored rows of a hash join are
// plain heap memory, hundreds of megabytes a partition at SF100 (TPC-H Q18:
// 3.1 million groups by l_orderkey; Q09: 4.35 million stored rows in front of
// lineitem). Giving such memory back unmaps it, the kernel does that for one
// thread of a process at a time, and every operator freed its own before it
// told the job that it was done: 24 partitions a node, one after the other,
// 483 ms after the last stage call for Q18 and 553 ms for Q09 (two
// r6a.12xlarge, 2026-12-23), an eighth of a second for the others together.
// Nothing reads those tables once the stage has ended, so the query does not
// have to wait: they are handed to one thread of the node that frees them.
// More than C_DEFER_MAX waiting: freed in place, as before (the memory of a
// node must not pile up behind that thread). SE_DEFER_FREE=0 or the job tag
// /optimiser_off_defer_free (read where the stage is made): in place.
namespace {
  struct Reaper {
    std::mutex oLock;
    std::condition_variable oWake;
    std::deque<std::function<void()>> xQueue;
    bool bStarted = false;
  };
  Reaper* gpReaper = new Reaper;   // never destroyed: its thread runs until the process ends
  static const size_t C_DEFER_MAX = 4096;

  void vReaperLoop(void)
  {
    for (;;) {
      std::function<void()> xFree;
      {
        std::unique_lock<std::mutex> oGuard(gpReaper->oLock);
        gpReaper->oWake.wait(oGuard, [] { return ! gpReaper->xQueue.empty(); });
        xFree = std::move(gpReaper->xQueue.front());
        gpReaper->xQueue.pop_front();
      }
      xFree();
    }
  }

  bool bDeferFreeEnv(void)
  {
    static const bool bOn = [] { const char* az = getenv("SE_DEFER_FREE"); return ! (az && az[0] == '0'); }();
    return bOn;
  }

  // false: not taken, free it yourself
  bool bDeferFree(std::function<void()> xFree)
  {
    if (! bDeferFreeEnv())
      return false;
    {
      std::lock_guard<std::mutex> oGuard(gpReaper->oLock);
      if (gpReaper->xQueue.size() >= C_DEFER_MAX)
        return false;
      if (! gpReaper->bStarted) {
        std::thread(vReaperLoop).detach();
        gpReaper->bStarted = true;
      }
      gpReaper->xQueue.push_back(std::move(xFree));
    }
    gpReaper->oWake.notify_one();
    return true;
  }
}

static void vKeysHereUnpin(IndexInfo* pIndexInfo);
// A sort with a limit of N behind it put every row into the sorted tree with
// all its columns, and the limit took the first N at the end (TPC-H Q10 at
// SF100: 3.9 M rows of 200 bytes for 20). SortKeep holds the N best keys so
// far, the worst on top of a heap: a row whose key comes after that one has N
// rows before it and is dropped before its columns are copied. A row with an
// equal key is kept, so the rows that come out are the same as without it.
// Job tag /optimiser_off_sort_keep: not.
namespace {
  struct SortKeep {
    IndexDef* pIndexDef = nullptr;
    bool bInt = false;
    std::vector<i8> aiHeap;                    // KE_INT, ascending
    std::vector<std::vector<i8>> axHeap;       // copies of Key
  };
  inline Key* pKeyOf(std::vector<i8>& rx) { return (Key*) rx.data(); }
}

// 0: the row whose key is in the entry comes after nLimit others
extern "C" i8 iExtern_SortKeep(void* aIndexInfo, i8 nLimit)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  SortKeep* pKeep = (SortKeep*) pIndexInfo->m_aSortKeep;
  if (! pKeep) {
    pIndexInfo->m_aSortKeep = pKeep = new SortKeep;
    pKeep->pIndexDef = (IndexDef*) pIndexInfo->m_aIndexDef;
    pKeep->bInt = pKeep->pIndexDef->eKeyKind() == KE_INT;
  }
  IndexDef* pIndexDef = pKeep->pIndexDef;
  if (pKeep->bInt) {
    if (pIndexDef->bHasDescending())
      return 1;                                // (the tree of integer keys knows no descending order)
    const i8 iKey = ((Ent*) pIndexInfo->m_aEntInt)->iIntElm0();
    std::vector<i8>& ai = pKeep->aiHeap;
    if ((i8) ai.size() >= nLimit) {
      if (iKey > ai.front()) return 0;
      if (iKey == ai.front()) return 1;
      std::pop_heap(ai.begin(), ai.end());
      ai.pop_back();
    }
    ai.push_back(iKey);
    std::push_heap(ai.begin(), ai.end());
    return 1;
  }
  Key* pKey = ((Ent*) pIndexInfo->m_aEntInt)->aKey();
  std::vector<std::vector<i8>>& ax = pKeep->axHeap;
  auto bBefore = [pIndexDef](std::vector<i8>& a, std::vector<i8>& b) {
    return Key::eCompare(pIndexDef, pKeyOf(a), pKeyOf(b)) == KC_BEFORE; };
  std::vector<i8> xCopy;
  if ((i8) ax.size() >= nLimit) {
    eKC eOrder = Key::eCompare(pIndexDef, pKey, pKeyOf(ax.front()));
    if (eOrder == KC_AFTER) return 0;
    if (eOrder != KC_BEFORE) return 1;
    std::pop_heap(ax.begin(), ax.end(), bBefore);
    xCopy.swap(ax.back());
    ax.pop_back();
  }
  const i8 nBytes = (i8) sizeof(i8) + pKey->nElmSeqSize();
  xCopy.assign((size_t) (nBytes + 15) / 8, 0);
  memcpy(xCopy.data(), pKey, (size_t) nBytes);
  ax.push_back(std::move(xCopy));
  std::push_heap(ax.begin(), ax.end(), bBefore);
  return 1;
}

extern "C" void vExtern_HashJoinFree(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  vKeysHereUnpin(pIndexInfo);
  free(pIndexInfo->m_auJoinRef);
  pIndexInfo->m_auJoinRef = nullptr;
  pIndexInfo->m_nJoinRef = 0;
  if (pIndexInfo->m_aKeyMemo)
    delete (KeyMemo*) pIndexInfo->m_aKeyMemo;
  pIndexInfo->m_aKeyMemo = nullptr;
  if (pIndexInfo->m_aJoinHashPin)
    delete (std::shared_ptr<JoinHash>*) pIndexInfo->m_aJoinHashPin;
  pIndexInfo->m_aJoinHashPin = nullptr;
  pIndexInfo->m_aJoinHash = nullptr;
  pIndexInfo->m_bJoinHashSmall = 0;
  if (pIndexInfo->m_aHashJoin && ((HashJoin*) pIndexInfo->m_aHashJoin)->bTrace)
    vTrace("hash join: scan read %lld rows, looked %lld up (%lld join filters tested first)\n"_Stz,
           ((HashJoin*) pIndexInfo->m_aHashJoin)->nScanRows, ((HashJoin*) pIndexInfo->m_aHashJoin)->nScanLooked,
           (i8) ((HashJoin*) pIndexInfo->m_aHashJoin)->vFilterPre.size());
  delete (HashJoin*) pIndexInfo->m_aHashJoin;
  pIndexInfo->m_aHashJoin = nullptr;
  pIndexInfo->m_auHjBloom = nullptr;
  pIndexInfo->m_uHjBloomMask = 0;
}

/*----------------------------------------------------------------------------*/
/* join filters (Bloom filters) of a job                                      */
/*----------------------------------------------------------------------------*/
// StatementCache.hpp BloomPlan. The stages in front of the query put the keys
// of the rows of T that pass the filter into the Bloom filter of the node
// (every partition of the node receives every key: inserting one twice changes
// nothing). The join of L tests its rows against it (the expression bloomHas
// in its constraint) and drops a row whose key is not in it. Three bits a key,
// in one 64-bit word (one cache line a test). A filter that got more than half
// the rows of T keys lets every row pass: it would drop too few to pay.
namespace {
  struct Bloom {
    std::vector<std::atomic<u8>> au;
    u8 uMask = 0;                  // words - 1
    std::atomic<i8> nKeys{0};      // keys that set a new bit (about the distinct keys)
    i8 nMaxKeys = 0;
    std::atomic<bool> bOff{false};
    i8 iJob = 0;                   // the job that made it: freed at its end
    i8 iMade = 0;                  // (the order filters were made in)
  };
  // A filter is found by its code (iCode, below), which holds the mark of the
  // statement (Stencil::vBloomPlans): a test finds only the filter the stages
  // of its own statement fill, whichever job its thread takes for its own.
  std::mutex goBloomLock;
  std::map<i8, std::shared_ptr<Bloom>> goBloom;
  i8 giBloomMade = 0;
  std::mutex goBloomPlanLock;
  std::map<i8, std::vector<STORE::BloomPlan>> goBloomPlan;      // by job
  std::atomic<i8> giBloomEpoch{1};

  // The job of the statement the running operator belongs to. MY::pJob()
  // gives the job of the thread's task first, which for a worker of the
  // stages can be the job of another statement (the one that gave the task
  // its work before): a test of TPC-H Q09 at SF100 then found the filter of
  // Q08 (the same table part, so the same code) and let 0.7% of the rows
  // through instead of 5.4%, now and then. The operator's outer job is the
  // statement's.
  i8 iBloomJob(void)
  {
    Op* pOp = MY::pOp();
    Job* pJob = pOp ? pOp->pOuterJobOfOp() : nullptr;
    if (! pJob)
      pJob = MY::pJob();
    return pJob ? pJob->tJobId().iAsI8() : 0;
  }

  // (diagnostic: the job MY::pJob() gives, when it is not the operator's)
  i8 iTaskJobIfOther(i8 iJob)
  {
    Job* pJob = MY::pJob();
    i8 i = pJob ? pJob->tJobId().iAsI8() : 0;
    return i != iJob ? i : 0;
  }

  // iCode: the number of the filter (bits 0-3), log2 of its bits (4-9), the
  // keys past which it lets every row pass (10-39), the mark of the statement
  // (40-54): the generated code passes it (Stencil::vBloomPlans), so every
  // node makes the same filter
  std::shared_ptr<Bloom> pBloomOf(i8 iJob, i8 iCode, bool bMake)
  {
    i8 iNo = iCode & 15;
    std::lock_guard<std::mutex> oGuard(goBloomLock);
    auto it = goBloom.find(iCode);
    if (it != goBloom.end())
      return it->second;
    if (! bMake)
      return nullptr;
    i8 nBits = (i8) 1 << ((iCode >> 4) & 63);
    i8 nMaxKeys = (iCode >> 10) & (((i8) 1 << 30) - 1);
    std::shared_ptr<Bloom> p = std::make_shared<Bloom>();
    u8 nWords = 1;
    while ((i8) nWords * 64 < nBits)
      nWords <<= 1;
    p->au = std::vector<std::atomic<u8>>(nWords);
    for (auto& x : p->au)
      x.store(0, std::memory_order_relaxed);
    p->uMask = nWords - 1;
    p->nMaxKeys = nMaxKeys > 0 ? nMaxKeys : INT64_MAX;
    p->iJob = iJob;
    p->iMade = ++giBloomMade;
    // a filter whose job ended under another number (its end frees the
    // filters it made) goes when 16 newer ones are there
    while (goBloom.size() >= 16) {
      auto itOld = goBloom.begin();
      for (auto i = goBloom.begin(); i != goBloom.end(); ++i)
        if (i->second->iMade < itOld->second->iMade)
          itOld = i;
      vTrace("join filter %lld of job %lld dropped: 16 newer filters\n"_Stz, itOld->first & 15, itOld->second->iJob);
      goBloom.erase(itOld);
    }
    goBloom[iCode] = p;
    giBloomEpoch++;
    vTrace("join filter %lld of job %lld made: %lld words, at most %lld keys, mark %lld\n"_Stz, iNo, iJob, (i8) nWords, p->nMaxKeys,
           (iCode >> 40) & 0x7FFF);
    return p;
  }

  inline u8 uBloomHash(i8 iKey)
  {
    u8 u = (u8) iKey * 0x9E3779B97F4A7C15ull;
    return u ^ (u >> 29);
  }

  // the filters this thread tested or filled last, by number and code
  // (looked up again when a filter is made or freed). A test of a filter that
  // was never made (its stages put no key in) lets the row pass: never fewer
  // rows than without.
  struct BloomCache {
    i8 iEpoch = -1;
    i8 aiCode[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    std::shared_ptr<Bloom> ax[8];
  };
  thread_local BloomCache gxBloomCache;

  inline Bloom* pBloomFast(i8 iCode, bool bMake)
  {
    i8 iNo = iCode & 15;
    if (iCode < 0 || iNo >= 8)
      return nullptr;
    BloomCache& c = gxBloomCache;
    i8 iEpoch = giBloomEpoch.load(std::memory_order_relaxed);
    if (c.iEpoch != iEpoch) {
      for (int i = 0; i < 8; i++) { c.aiCode[i] = -1; c.ax[i].reset(); }
      c.iEpoch = iEpoch;
    }
    if (c.aiCode[iNo] != iCode || (bMake && ! c.ax[iNo])) {
      i8 iJob = iBloomJob();
      c.ax[iNo] = pBloomOf(iJob, iCode, bMake);
      c.aiCode[iNo] = iCode;
      c.iEpoch = giBloomEpoch.load(std::memory_order_relaxed);
      // (which filter a thread's tests use: one line per thread and filter)
      if (! bMake || iTaskJobIfOther(iJob))
        vTrace("join filter %lld (mark %lld) %s by job %lld: %s, %lld keys so far (the thread's task's job: %lld)\n"_Stz,
               iNo, (iCode >> 40) & 0x7FFF, bMake ? "filled"_Stz : "tested"_Stz, iJob,
               c.ax[iNo] ? "found"_Stz : "not made yet: every row passes"_Stz,
               c.ax[iNo] ? c.ax[iNo]->nKeys.load(std::memory_order_relaxed) : (i8) 0, iTaskJobIfOther(iJob));
    }
    return c.ax[iNo].get();
  }
}

STORE::TopLatePlan& STORE::rTopLatePlan(void)
{
  static thread_local TopLatePlan xPlan;
  return xPlan;
}

std::vector<STORE::BloomPlan>* STORE::pBloomPlans(bool bMake)
{
  i8 iJob = iBloomJob();
  std::lock_guard<std::mutex> oGuard(goBloomPlanLock);
  auto it = goBloomPlan.find(iJob);
  if (it != goBloomPlan.end())
    return &it->second;
  return bMake ? &goBloomPlan[iJob] : nullptr;
}

bool& STORE::rbPreStagesNested(void)
{
  static thread_local bool bNested = false;
  return bNested;
}

/*----------------------------------------------------------------------------*/
/* redistributed inner side of a join (doc/design/stream-join.md)              */
/*----------------------------------------------------------------------------*/
// An outer join, EXISTS or NOT EXISTS whose inner table is not partitioned on
// the joined column cannot be answered partition by partition: the rows of a
// key are in every partition. The optimiser then puts stages in front of the
// query that scan the inner table, send each row (the columns the join reads,
// and the key) to the partition of the hash of its key and store it there
// (the hash join's store of arriving rows, HashJoin, with m_iRedist set). At
// the end of that input the stage gives the stored rows of its partition to
// this registry (vExtern_RedistDonate), by job, number of the join and
// partition. The join itself then runs in the partition of the hash of its
// key: it takes the rows from here as a join hash (vExtern_RedistAttach)
// whose row references are the addresses of the stored rows, and its code
// reads the cells from them instead of a row of the table
// (CombinedSrc::vRedistInflate). Freed with the job (STORE::vRedistFreeJob).
namespace {
  struct RedistPart {
    HashJoin* pRows = nullptr;
    std::shared_ptr<JoinHash> pHash;
    std::mutex oLock;
    ~RedistPart() { delete pRows; }
  };
  struct RedistKey {
    i8 iJob, iNo, iPtn;
    bool operator<(const RedistKey& r) const
    { return iJob != r.iJob ? iJob < r.iJob : iNo != r.iNo ? iNo < r.iNo : iPtn < r.iPtn; }
  };
  std::mutex goRedistLock;
  std::map<RedistKey, std::shared_ptr<RedistPart>> goRedist;

  std::shared_ptr<RedistPart> pRedistPart(i8 iNo, i8 iPtn, bool bMake)
  {
    Job* pJob = MY::pJob();
    RedistKey xKey{pJob ? pJob->tJobId().iAsI8() : 0, iNo, iPtn};
    std::lock_guard<std::mutex> oGuard(goRedistLock);
    auto it = goRedist.find(xKey);
    if (it != goRedist.end())
      return it->second;
    if (! bMake)
      return nullptr;
    std::shared_ptr<RedistPart> pPart = std::make_shared<RedistPart>();
    goRedist[xKey] = pPart;
    return pPart;
  }
}

namespace {
  std::mutex goRedistPlanLock;
  std::map<i8, std::vector<STORE::RedistPlan>> goRedistPlan;     // by job
}

std::vector<STORE::RedistPlan>* STORE::pRedistPlans(bool bMake)
{
  Job* pJob = MY::pJob();
  i8 iJob = pJob ? pJob->tJobId().iAsI8() : 0;
  std::lock_guard<std::mutex> oGuard(goRedistPlanLock);
  auto it = goRedistPlan.find(iJob);
  if (it != goRedistPlan.end())
    return &it->second;
  return bMake ? &goRedistPlan[iJob] : nullptr;
}

bool& STORE::rbRedistNested(void)
{
  static thread_local bool bNested = false;
  return bNested;
}

void STORE::vBloomFreeJob(i8 iJob)
{
  std::vector<std::shared_ptr<Bloom>> vGone;          // freed outside the lock
  std::vector<i8> viNo;
  {
    std::lock_guard<std::mutex> oGuard(goBloomLock);
    for (auto it = goBloom.begin(); it != goBloom.end(); ) {
      if (it->second->iJob != iJob) {
        ++it;
        continue;
      }
      vGone.push_back(it->second);
      viNo.push_back(it->first & 15);
      it = goBloom.erase(it);
    }
  }
  // what each filter of the node held: a filter whose test lets few rows
  // through while it holds the keys it should points at the tested column
  for (size_t i = 0; i < vGone.size(); i++) {
    Bloom* p = vGone[i].get();
    i8 nBitsSet = 0;
    for (auto& x : p->au)
      nBitsSet += __builtin_popcountll(x.load(std::memory_order_relaxed));
    vTrace("join filter %lld of job %lld: %lld words, %lld bits set, %lld keys that set a new bit, %s\n"_Stz,
           viNo[i], iJob, (i8) p->au.size(), nBitsSet, p->nKeys.load(std::memory_order_relaxed),
           p->bOff.load(std::memory_order_relaxed) ? "off (too many keys)"_Stz : "on"_Stz);
  }
  {
    std::lock_guard<std::mutex> oGuard(goBloomPlanLock);
    goBloomPlan.erase(iJob);
  }
  if (! vGone.empty())
    giBloomEpoch++;
}

extern "C" i8 iExtern_BloomAdd(i8 iKey, i8 iCode)
{
  Bloom* p = pBloomFast(iCode, true);
  if (! p)
    return 0;
  u8 u = uBloomHash(iKey);
  u8 uBits = (1ull << (u & 63)) | (1ull << ((u >> 6) & 63)) | (1ull << ((u >> 12) & 63));
  u8 uOld = p->au[(u >> 18) & p->uMask].fetch_or(uBits, std::memory_order_relaxed);
  if ((uOld & uBits) != uBits && p->nKeys.fetch_add(1, std::memory_order_relaxed) + 1 > p->nMaxKeys)
    p->bOff.store(true, std::memory_order_relaxed);
  return 0;
}

static const std::atomic<u8>* auJoinFilterWords(i8 iCode, u8* puMask)
{
  Bloom* p = pBloomFast(iCode, false);
  if (! p || p->bOff.load(std::memory_order_relaxed))
    return nullptr;
  *puMask = p->uMask;
  return p->au.data();
}

extern "C" i8 iExtern_BloomHas(i8 iKey, i8 iCode)
{
  Bloom* p = pBloomFast(iCode, false);
  if (! p || p->bOff.load(std::memory_order_relaxed))
    return 1;
  u8 u = uBloomHash(iKey);
  u8 uBits = (1ull << (u & 63)) | (1ull << ((u >> 6) & 63)) | (1ull << ((u >> 12) & 63));
  return (p->au[(u >> 18) & p->uMask].load(std::memory_order_relaxed) & uBits) == uBits;
}

void STORE::vRedistFreeJob(i8 iJob)
{
  {
    std::lock_guard<std::mutex> oGuard(goRedistPlanLock);
    goRedistPlan.erase(iJob);
  }
  std::vector<std::shared_ptr<RedistPart>> vGone;      // freed outside the lock
  {
    std::lock_guard<std::mutex> oGuard(goRedistLock);
    for (auto it = goRedist.lower_bound(RedistKey{iJob, INT64_MIN, INT64_MIN}); it != goRedist.end() && it->first.iJob == iJob; ) {
      vGone.push_back(it->second);
      it = goRedist.erase(it);
    }
  }
}

// the end of the input of a storing stage: its rows to the registry
extern "C" void vExtern_RedistDonate(void* aIndexInfo, i8 iNo, i8 iPtn)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pRows = (HashJoin*) pIndexInfo->m_aHashJoin;
  if (! pRows)
    return;
  pIndexInfo->m_aHashJoin = nullptr;
  std::shared_ptr<RedistPart> pPart = pRedistPart(iNo, iPtn, true);
  std::lock_guard<std::mutex> oGuard(pPart->oLock);
  if (pPart->pRows) {                // (a second task of the partition: both are kept)
    HashJoin* pOld = pPart->pRows;
    for (char* aRow = pRows->aAllFirst; aRow; ) {
      char* aNext = *(char**) (aRow + 8);
      *(char**) (aRow + 8) = nullptr;
      if (pOld->aAllLast)
        *(char**) (pOld->aAllLast + 8) = aRow;
      else
        pOld->aAllFirst = aRow;
      pOld->aAllLast = aRow;
      pOld->nRows++;
      aRow = aNext;
    }
    for (char* a : pRows->aaBlock)
      pOld->aaBlock.push_back(a);
    pRows->aaBlock.clear();
    delete pRows;
  }
  else
    pPart->pRows = pRows;
  pPart->pHash.reset();
}

// the join in partition iPtn: the stored rows of its key's partition as a join hash
extern "C" void vExtern_RedistAttach(void* aIndexInfo, i8 iNo, i8 iPtn)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (pIndexInfo->m_aJoinHashPin)
    delete (std::shared_ptr<JoinHash>*) pIndexInfo->m_aJoinHashPin;
  pIndexInfo->m_aJoinHashPin = nullptr;
  std::shared_ptr<RedistPart> pPart = pRedistPart(iNo, iPtn, true);
  std::lock_guard<std::mutex> oGuard(pPart->oLock);
  if (! pPart->pHash) {
    std::shared_ptr<JoinHash> pHash = std::make_shared<JoinHash>();
    i8 nRows = pPart->pRows ? pPart->pRows->nRows : 0;
    RASSERT(nRows < ((i8) 1 << 31));
    u8 nSlots = 16;
    while (nSlots < (u8) nRows * 2)
      nSlots <<= 1;
    pHash->axSlot.assign(nSlots, JoinHash::Slot{0, 0, 0});
    pHash->uMask = nSlots - 1;
    std::vector<uint32_t> auSlotOf((size_t) nRows);
    size_t i = 0;
    for (char* aRow = nRows ? pPart->pRows->aAllFirst : nullptr; aRow; aRow = *(char**) (aRow + 8), i++) {
      i8 iKey = *(i8*) (aRow + 16);
      u8 u = JoinHash::uHash(iKey) & pHash->uMask;
      while (pHash->axSlot[u].nRows && pHash->axSlot[u].iKey != iKey)
        u = (u + 1) & pHash->uMask;
      pHash->axSlot[u].iKey = iKey;
      pHash->axSlot[u].nRows++;
      auSlotOf[i] = (uint32_t) u;
    }
    uint32_t iNext = 0;
    for (JoinHash::Slot& x : pHash->axSlot)
      if (x.nRows) {
        x.uOff = iNext;
        iNext += x.nRows;
        x.nRows = 0;
      }
    pHash->auRef.assign((size_t) nRows + 1, 0);
    i = 0;
    for (char* aRow = nRows ? pPart->pRows->aAllFirst : nullptr; aRow; aRow = *(char**) (aRow + 8), i++) {
      JoinHash::Slot& x = pHash->axSlot[auSlotOf[i]];
      pHash->auRef[x.uOff + x.nRows++] = (u8) (aRow + 24);       // the cells of the stored row
    }
    pHash->bUse = true;
    pPart->pHash = pHash;
  }
  // (the rows live as long as the registry entry: until the job ends)
  pIndexInfo->m_aJoinHashPin = new std::shared_ptr<JoinHash>(pPart->pHash);
  pIndexInfo->m_aJoinHash = pPart->pHash.get();
  pIndexInfo->m_bJoinHashSmall = 0;
}

// m_aGbyHash: the groups are in the tree (job tag /optimiser_off_hash_gbyagg)
static void* const C_GBYHASH_OFF = (void*) 1;

extern "C" void vExtern_GbyHashFree(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  delete (SortKeep*) pIndexInfo->m_aSortKeep;
  pIndexInfo->m_aSortKeep = nullptr;
  if (pIndexInfo->m_aGbyHash && pIndexInfo->m_aGbyHash != C_GBYHASH_OFF)
    delete (GbyHash*) pIndexInfo->m_aGbyHash;
  pIndexInfo->m_aGbyHash = nullptr;
}

// the same two, with the tables handed to the thread that frees behind the
// query (bDeferFree above)
extern "C" void vExtern_HashJoinFreeDeferred(void* aIndexInfo, i8 bDefer)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  HashJoin* pHashJoin = (HashJoin*) pIndexInfo->m_aHashJoin;
  // only the stored rows and their table: the rest is small, and the trace
  // of vExtern_HashJoinFree belongs to this thread
  if (bDefer && pHashJoin && ! pHashJoin->bTrace && bDeferFree([pHashJoin] { delete pHashJoin; }))
    pIndexInfo->m_aHashJoin = nullptr;
  vExtern_HashJoinFree(aIndexInfo);
}

extern "C" void vExtern_GbyHashFreeDeferred(void* aIndexInfo, i8 bDefer)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (bDefer && pIndexInfo->m_aGbyHash && pIndexInfo->m_aGbyHash != C_GBYHASH_OFF) {
    GbyHash* pGbyHash = (GbyHash*) pIndexInfo->m_aGbyHash;
    if (bDeferFree([pGbyHash] { delete pGbyHash; }))
      pIndexInfo->m_aGbyHash = nullptr;
  }
  vExtern_GbyHashFree(aIndexInfo);
}

// the group of the key (a block laid out as a tree entry); *pbNew when it is
// new, and then its payload is to be initialised
// The slots of the keys of rows [iRow + 64, iRow + 128) of a buffer, asked
// for before their rows are reached (CombinedSrc::vGbyPrefetch, every 64 rows
// of a column cache scan). A group by of 750 thousand keys a partition (TPC-H
// Q18, l_orderkey) has a table of 2M slots (32 MB): each new key was a cache
// miss that the row waited for, one at a time. Here 64 misses are in flight at
// once, as DuckDB's hash aggregate hashes a vector of keys and then probes it.
// The hashes are made in one pass over the keys (vectorized), the prefetches
// in another. Only a hint: nothing is changed.
extern "C" void vExtern_GbyHashPrefetchInt(void* aIndexInfo, const i8* aiKeys, i8 iRow, i8 nRows)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash || pIndexInfo->m_aGbyHash == C_GBYHASH_OFF || pHash->bGen || pHash->axSlot.empty() || ! aiKeys)
    return;
  // (a table in the cache: nothing to fetch)
  if (pHash->axSlot.size() <= 16384)
    return;
  i8 a = iRow == 0 ? 0 : iRow + 64, z = iRow + 128;
  if (z > nRows)
    z = nRows;
  if (a >= z)
    return;
  u8 au[128];
  const i8* ai = aiKeys + a;
  i8 n = z - a;
  for (i8 k = 0; k < n; k++) {
    u8 u = (u8) ai[k];
    u ^= u >> 33; u *= 0xff51afd7ed558ccdULL; u ^= u >> 33;
    au[k] = u;
  }
  const GbyHash::Slot* axSlot = pHash->axSlot.data();
  const u8 uMask = pHash->uMask;
  for (i8 k = 0; k < n; k++)
    if (k == 0 || ai[k] != ai[k - 1])
      __builtin_prefetch(&axSlot[au[k] & uMask], 0, 1);
}

extern "C" void* aExtern_GbyHashFindInt(void* aIndexInfo, i8 iKey, i8 nPayloadBytes, bool* pbNew)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash) {
    pHash = new GbyHash;
    pHash->nBlockBytes = ((sizeof(Ent_int) + 8 + nPayloadBytes + 7) / 8) * 8;
    pIndexInfo->m_aGbyHash = pHash;
  }
  return pHash->pFindInsert(iKey, pbNew);
}

// The groups of an integer key in key order: an LSD radix sort of the
// (key, block) pairs on key - min, 16 bits a pass, as many passes as the
// range of the keys needs (2 for keys below 2^32 apart). A comparison sort of
// 1.5M groups (TPC-H Q18, group by l_orderkey) was a fifth of the query's
// active stacks on the CI runner. The keys of the groups are distinct.
static void vSortSlotsByKey(std::vector<GbyHash::Slot>& rxSlots)
{
  size_t n = rxSlots.size();
  if (n < 256) {
    std::sort(rxSlots.begin(), rxSlots.end(), [](const GbyHash::Slot& a, const GbyHash::Slot& b) {
      return a.iKey < b.iKey; });
    return;
  }
  i8 iMin = rxSlots[0].iKey, iMax = rxSlots[0].iKey;
  for (const GbyHash::Slot& x : rxSlots) {
    if (x.iKey < iMin) iMin = x.iKey;
    if (x.iKey > iMax) iMax = x.iKey;
  }
  u8 uRange = (u8)iMax - (u8)iMin;
  std::vector<GbyHash::Slot> axTmp(n);
  std::vector<GbyHash::Slot>* pFrom = &rxSlots;
  std::vector<GbyHash::Slot>* pTo = &axTmp;
  for (int iShift = 0; iShift < 64 && (uRange >> iShift) != 0; iShift += 16) {
    std::vector<size_t> anCount(65537, 0);
    for (const GbyHash::Slot& x : *pFrom)
      anCount[(((u8)x.iKey - (u8)iMin) >> iShift & 0xFFFF) + 1]++;
    for (size_t i = 1; i < anCount.size(); i++)
      anCount[i] += anCount[i - 1];
    for (const GbyHash::Slot& x : *pFrom)
      (*pTo)[anCount[((u8)x.iKey - (u8)iMin) >> iShift & 0xFFFF]++] = x;
    std::swap(pFrom, pTo);
  }
  if (pFrom != &rxSlots)
    rxSlots.swap(*pFrom);
}

// first entry of the payload: the first group in key order, or the tree's
extern "C" void* aExtern_PLBegin(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash || pIndexInfo->m_aGbyHash == C_GBYHASH_OFF)
    return aExtern_IndexTreeBegin(pIndexInfo->m_aIndexTree, &pIndexInfo->m_aEntBuffer);
  if (! pHash->bSorted) {
    pHash->xSorted.clear();
    pHash->xSorted.reserve(pHash->nUsed);
    if (pHash->bGen) {
      for (char* p : pHash->apBlock)
        if (p)
          pHash->xSorted.push_back(p);
      std::sort(pHash->xSorted.begin(), pHash->xSorted.end(), [](char* a, char* b) {
        return KC_BEFORE == Key::eCompareAsc(((Ent*) a)->aKey(), ((Ent*) b)->aKey()); });
    } else {
      // sorted as (key, block) pairs, so that the comparisons read the keys
      // from one array instead of from each block (a cache miss each)
      std::vector<GbyHash::Slot> axUsed;
      axUsed.reserve(pHash->nUsed);
      for (const GbyHash::Slot& x : pHash->axSlot)
        if (x.pBlock)
          axUsed.push_back(x);
      vSortSlotsByKey(axUsed);
      for (const GbyHash::Slot& x : axUsed)
        pHash->xSorted.push_back(x.pBlock);
    }
    pHash->bSorted = true;
  }
  pHash->iNext = 0;
  if (pHash->xSorted.empty())
    return nullptr;
  return pHash->xSorted[pHash->iNext++];
}

// first entry of the payload when the groups may leave in any order (the
// stages after this one group, join or look the rows up again before anything
// sees their order: Stencil::eSynthesise): the groups of a hash table in the
// order they were made, not sorted by key
extern "C" void* aExtern_PLBeginAnyOrder(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash || pIndexInfo->m_aGbyHash == C_GBYHASH_OFF || pHash->bSorted)
    return aExtern_PLBegin(aIndexInfo);
  // (in the order they were made, which is the order of their memory: in the
  // order of the slots each group was a cache miss)
  pHash->xSorted.assign(pHash->xArrive.begin() + pHash->nGone, pHash->xArrive.end());
  pHash->bSorted = true;   // (the traversal list is made: a second traversal reads it)
  pHash->iNext = 0;
  if (pHash->xSorted.empty())
    return nullptr;
  return pHash->xSorted[pHash->iNext++];
}

// next entry of the payload
extern "C" void* aExtern_PLNext(void* aIndexInfo, void* aPrevEntry)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash || pIndexInfo->m_aGbyHash == C_GBYHASH_OFF)
    return aExtern_EntBufferNextEntry(&pIndexInfo->m_aEntBuffer, aPrevEntry);
  if (pHash->iNext >= pHash->xSorted.size())
    return nullptr;
  return pHash->xSorted[pHash->iNext++];
}

// the group of a general key in the hash table, or nullptr when the groups
// are kept in the tree (job tag /optimiser_off_hash_gbyagg, decided once per
// index)
static void* aGbyHashFindGen(void* aIndexInfo, void* pEntWrk, void* aKey, i8 nPayloadBytes, bool* pbNew)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (pIndexInfo->m_aGbyHash == C_GBYHASH_OFF)
    return nullptr;
  GbyHash* pHash = (GbyHash*) pIndexInfo->m_aGbyHash;
  if (! pHash) {
    if (AM::JOB::bHasTag("<optimiser_off_hash_gbyagg>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
      pIndexInfo->m_aGbyHash = C_GBYHASH_OFF;
      return nullptr;
    }
    pHash = new GbyHash;
    pHash->bGen = true;
    pIndexInfo->m_aGbyHash = pHash;
  }
  return pHash->pFindInsertGen((Ent*) pEntWrk, (Key*) aKey, nPayloadBytes, pbNew);
}

// the groups a state has now (0: none, or not in a hash table)
extern "C" i8 iExtern_GbyGroups(void* aT)
{
  GbyHash* pHash = (GbyHash*) ((Dynamic_T*) aT)->m_xIndexInfoPL[0].m_aGbyHash;
  return pHash && pHash != C_GBYHASH_OFF ? (i8) pHash->nUsed : 0;
}

// The groups a helper made of a stage's rows (StageHelp.cpp) go to those of the
// stage. A group the stage does not have is taken as it is (its block and the
// memory of the helper's blocks change hands); the payload of the others is
// merged by the stage's generated function (CombinedSrc::bStageHelp). aRest:
// the helper's rests of DECIMAL sums. The slot of the group eight ahead is
// fetched meanwhile: the groups of a helper come in no order of the slots.
extern "C" void vExtern_GbyMerge(void* aDstT, void* aSrcT, void* aRest)
{
  Dynamic_T* aDst = (Dynamic_T*) aDstT;
  Dynamic_T* aSrc = (Dynamic_T*) aSrcT;
  void (*afMerge)(Dynamic_T*, i8*, i8*, void*) = (void (*)(Dynamic_T*, i8*, i8*, void*)) aDst->m_afGbyMerge;
  // an aggregate of all rows: the one row
  if (aDst->m_iAggHelp) {
    RowInfo& rTo = aDst->m_xRowInfoAT[0];
    RowInfo& rFrom = aSrc->m_xRowInfoAT[0];
    if (rFrom.m_bInitialize)
      return;                               // it had no row to add
    if (rTo.m_bInitialize) {
      for (i8 i = 0; i < (i8) (sizeof(rTo.m_iCell) / sizeof(rTo.m_iCell[0])); i++)
        ((i8*) rTo.m_aRowCellArray)[i] = C_DATUM_NULL;
      rTo.m_bInitialize = false;
    }
    afMerge(aDst, (i8*) rTo.m_aRowCellArray, (i8*) rFrom.m_aRowCellArray, aRest);
    aDst->m_iRowsProcessed += aSrc->m_iRowsProcessed;
    return;
  }
  IndexInfo& rDst = aDst->m_xIndexInfoPL[0];
  IndexInfo& rSrc = aSrc->m_xIndexInfoPL[0];
  GbyHash* pSrc = (GbyHash*) rSrc.m_aGbyHash;
  if (! pSrc || pSrc->nUsed == 0)
    return;
  RASSERT(rSrc.m_aGbyHash != C_GBYHASH_OFF && rDst.m_aGbyHash != C_GBYHASH_OFF && aDst->m_afGbyMerge);
  aDst->m_iRowsProcessed += aSrc->m_iRowsProcessed;
  // (the merge reads the sums' rests by the address of their cells, which are
  // the same after the exchange: nothing to merge then)
  if (! rDst.m_aGbyHash) {
    rDst.m_aGbyHash = rSrc.m_aGbyHash;
    rSrc.m_aGbyHash = nullptr;
    return;
  }
  GbyHash* pDst = (GbyHash*) rDst.m_aGbyHash;
  RASSERT(pDst->bGen == pSrc->bGen && pDst->nBlockBytes == pSrc->nBlockBytes);
  const size_t n = pSrc->xArrive.size();
  pDst->bSorted = false;
  if (pDst->bGen) {
    for (size_t i = 0; i < n; i++) {
      if ((u8)(pDst->nUsed + 1) * 2 > pDst->apBlock.size())
        pDst->vGrowGen();
      char* p = pSrc->xArrive[i];
      Key* aKey = ((Ent*) p)->aKey();
      i8 nKeyBytes = aKey->nElmSeqSize();
      const i8* aiKey = (const i8*) aKey->aElmSeq_dtm();
      u8 uH = GbyHash::uHashBytes(aiKey, nKeyBytes);
      u8 u = uH & pDst->uMask;
      char* pAt;
      while ((pAt = pDst->apBlock[u]) != nullptr) {
        if (pDst->auHash[u] == uH) {
          Key* aKeyAt = ((Ent*) pAt)->aKey();
          if (aKeyAt->nElmSeqSize() == nKeyBytes && 0 == memcmp(aKeyAt->aElmSeq_dtm(), aiKey, nKeyBytes))
            break;
        }
        u = (u + 1) & pDst->uMask;
      }
      if (pAt) {
        const i8 nHead = sizeof(Ent_int) + nKeyBytes + 8;
        afMerge(aDst, (i8*) (pAt + nHead), (i8*) (p + nHead), aRest);
        if (aDst->m_iErrorCode != (i8) EC_NONE)
          break;
      }
      else {
        pDst->auHash[u] = uH;
        pDst->apBlock[u] = p;
        pDst->xArrive.push_back(p);
        pDst->nUsed++;
      }
    }
  }
  else {
    while ((u8)(pDst->nUsed + pSrc->nUsed + 1) * 2 > pDst->axSlot.size())
      pDst->vGrow();
    const i8 nHead = sizeof(Ent_int) + 8;
    GbyHash::Slot* axSlot = pDst->axSlot.data();
    for (size_t i = 0; i < n; i++) {
      if (i + 8 < n)
        __builtin_prefetch(&axSlot[GbyHash::uHash(((Ent_int*) pSrc->xArrive[i + 8])->m_iIntElm0) & pDst->uMask], 1);
      char* p = pSrc->xArrive[i];
      i8 iKey = ((Ent_int*) p)->m_iIntElm0;
      u8 u = GbyHash::uHash(iKey) & pDst->uMask;
      while (axSlot[u].pBlock && axSlot[u].iKey != iKey)
        u = (u + 1) & pDst->uMask;
      if (axSlot[u].pBlock) {
        afMerge(aDst, (i8*) (axSlot[u].pBlock + nHead), (i8*) (p + nHead), aRest);
        if (aDst->m_iErrorCode != (i8) EC_NONE)
          break;
      }
      else {
        axSlot[u] = GbyHash::Slot{iKey, p};
        pDst->xArrive.push_back(p);
        pDst->nUsed++;
      }
    }
  }
  pDst->xChunks.insert(pDst->xChunks.end(), pSrc->xChunks.begin(), pSrc->xChunks.end());
  pSrc->xChunks.clear();
  pDst->xKeptChunks.insert(pDst->xKeptChunks.end(), pSrc->xKeptChunks.begin(), pSrc->xKeptChunks.end());
  pSrc->xKeptChunks.clear();
  vExtern_GbyHashFree(&rSrc);
}

/*----------------------------------------------------------------------------*/
/* groups that are complete after one buffer of the table leave at once       */
/*----------------------------------------------------------------------------*/
// A GROUP BY kept every group until the last row. TPC-H Q18 groups lineitem by
// l_orderkey: at SF100 6 million groups a partition of 24, a table of 500 MB
// that each new group missed the caches in, 86 ns a row; and no idle thread
// could help, because its groups would have to be put into that table one by
// one. But lineitem is loaded in the order of its orders, so nearly every key
// has its rows in one buffer. For each key column a list is kept of the keys
// that are in more than one buffer of the table partition (once per data
// epoch, from the cached cells). Any other group is complete when its buffer
// has been read. Such groups go through the stage's end-of-rows code right
// after the buffer (HAVING, the columns, the tub), and their memory is used
// for the groups of the next buffer, so the table stays in the cache. The
// others stay as before and leave, or are merged with those of the other
// threads, at the end.
// The list is found by a radix sort of the keys of all buffers. (Parts of two
// buffers whose key ranges overlap were compared instead: a load fills the
// buffers of a partition from many streams, and with 12 partitions or more so
// many ranges overlapped that it was given up. On two nodes with 48 partitions
// Q18 did not get faster for that reason.)
// Only for a key that is a column of the scanned table, when the order the
// groups leave in does not matter and the stage may be run by several threads
// (CombinedSrc::bStageHelp). Not when the table is not stored in the order of
// the key: its keys go down too often.
namespace {
  struct KeyRuns {
    i8 iEpoch = -1;
    std::once_flag oMade;
    bool bUsable = false;
    std::unordered_map<const void*, std::vector<i8>> mShared;   // of each buffer, ascending
  };
  std::mutex goKeyRunsLock;
  std::map<std::pair<TablePtn*, i8>, std::shared_ptr<KeyRuns>> gmKeyRuns;

  void vKeyRunsMake(KeyRuns* p, TablePtn* pTablePtn, i8 iCol)
  {
    static const bool bTrace = getenv("SE_GBY_EARLY_TRACE") != nullptr;
    std::vector<GbyHash::Slot> xKey;         // (key, the list of its buffer), once for rows that follow each other
    i8 nRows = 0, nDown = 0;
    bool bOk = pTablePtn->pCrwTablePtn() && pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
      std::vector<i8>* pShared = &p->mShared[pCrwBuffer];   // (its address stays)
      i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
      if (nHeads <= 0)
        return true;
      void* pPin = nullptr;
      const i8* ai = aColCacheColumn(pCrwBuffer, iCol, &pPin);
      if (! ai)
        return false;
      for (i8 k = 0; k < nHeads; k++)
        if (k == 0 || ai[k] != ai[k - 1]) {
          nDown += k == 0 || ai[k] < ai[k - 1];
          xKey.push_back(GbyHash::Slot{ai[k], (char*) pShared});
        }
      vColCacheUnpin(pPin);
      nRows += nHeads;
      return nDown * 8 < nRows + 4096;
    });
    i8 nShared = 0;
    if (bOk) {
      vSortSlotsByKey(xKey);                 // (stable, so it is enough to look at neighbours)
      for (size_t i = 0, j; i < xKey.size(); i = j) {
        bool bTwo = false;
        for (j = i + 1; j < xKey.size() && xKey[j].iKey == xKey[i].iKey; j++)
          bTwo |= xKey[j].pBlock != xKey[i].pBlock;
        if (! bTwo)
          continue;
        nShared++;
        for (size_t m = i; m < j; m++) {
          std::vector<i8>* pTo = (std::vector<i8>*) xKey[m].pBlock;
          if (pTo->empty() || pTo->back() != xKey[m].iKey)
            pTo->push_back(xKey[m].iKey);    // (ascending)
        }
      }
    }
    if (bTrace)
      fprintf(stderr, "groups leaving early: %lld rows in %lld buffers, %lld keys, %lld times down, %lld keys in two buffers%s\n",
              (long long) nRows, (long long) p->mShared.size(), (long long) xKey.size(), (long long) nDown, (long long) nShared,
              bOk ? "" : ": not used");
    p->bUsable = bOk;
    if (! bOk)
      p->mShared.clear();
  }

  std::shared_ptr<KeyRuns> pKeyRuns(TablePtn* pTablePtn, i8 iCol)
  {
    std::shared_ptr<KeyRuns> p;
    {
      i8 iEpoch = STORE::iColCacheDataEpoch();
      std::lock_guard<std::mutex> oGuard(goKeyRunsLock);
      std::shared_ptr<KeyRuns>& rp = gmKeyRuns[{pTablePtn, iCol}];
      if (! rp || rp->iEpoch != iEpoch) {
        rp = std::make_shared<KeyRuns>();
        rp->iEpoch = iEpoch;
      }
      p = rp;
    }
    std::call_once(p->oMade, [&] { vKeyRunsMake(p.get(), pTablePtn, iCol); });
    return p;
  }
}

// after the rows of table buffer pBuffer: the groups that are complete leave
// through the end-of-rows code afEos. False: it failed (m_iErrorCode).
bool STORE::bGbyEarly(void* aDynamicT, void* pBuffer, bool (*afEos)(void*))
{
  Dynamic_T* aT = (Dynamic_T*) aDynamicT;
  IndexInfo& rPL = aT->m_xIndexInfoPL[0];
  GbyHash* pHash = (GbyHash*) rPL.m_aGbyHash;
  if (aT->m_iGbyKeyCol <= 0 || ! pHash || rPL.m_aGbyHash == C_GBYHASH_OFF || pHash->bGen || ! afEos)
    return true;
  const size_t n = pHash->xArrive.size(), n0 = pHash->nKept;
  if (n == n0)
    return true;
  // more of them wait than leave: the usual way
  if (n0 > 65536 && (i8) n0 > pHash->nLeft) {
    static const bool bTrace = getenv("SE_GBY_EARLY_TRACE") != nullptr;
    if (bTrace)
      fprintf(stderr, "groups leaving early: given up, %lld wait and %lld have left\n", (long long) n0, (long long) pHash->nLeft);
    aT->m_iGbyKeyCol = 0;
    return true;
  }
  CrwBuffer* pCrwBuffer = (CrwBuffer*) pBuffer;
  Table* pTable = pCrwBuffer->pTable_dbuff();
  if (! pTable) {
    aT->m_iGbyKeyCol = 0;
    return true;
  }
  LglPtn tLglPtn;
  tLglPtn = aT->m_iOpLglPtn;
  std::shared_ptr<KeyRuns> pRuns = pKeyRuns(pTable->pTablePtn(pTable->iPtnNoToTablePtn(tLglPtn)), aT->m_iGbyKeyCol - 1);
  if (! pRuns->bUsable) {
    aT->m_iGbyKeyCol = 0;
    return true;
  }
  auto it = pRuns->mShared.find(pBuffer);
  if (it == pRuns->mShared.end() || pRuns->iEpoch != STORE::iColCacheDataEpoch()) {
    aT->m_iGbyKeyCol = 0;                  // (the table changed: nothing is known of this buffer)
    return true;
  }

  const std::vector<i8>& xShared = it->second;
  const i8 nBlock = pHash->nBlockBytes;
  std::vector<char*> xOut;
  xOut.reserve(n - n0);
  size_t nKept = n0;
  for (size_t i = n0; i < n; i++) {
    char* p = pHash->xArrive[i];
    const i8 iKey = ((Ent_int*) p)->m_iIntElm0;
    if (xShared.empty() || ! std::binary_search(xShared.begin(), xShared.end(), iKey)) {
      xOut.push_back(p);
      continue;
    }
    if (pHash->nKeptFree < nBlock) {
      const i8 nChunk = nBlock * 512;
      pHash->pKeptFree = (char*) calloc(1, nChunk);
      RASSERT(pHash->pKeptFree);
      pHash->xKeptChunks.push_back(pHash->pKeptFree);
      pHash->nKeptFree = nChunk;
    }
    memcpy(pHash->pKeptFree, p, nBlock);
    pHash->xArrive[nKept++] = pHash->pKeptFree;
    pHash->pKeptFree += nBlock;
    pHash->nKeptFree -= nBlock;
  }
  pHash->xArrive.resize(nKept);
  pHash->nKept = nKept;
  pHash->nLeft += (i8) xOut.size();

  // the end-of-rows code over the groups that leave
  bool bOk = true;
  if (! xOut.empty()) {
    void* aEntInt = rPL.m_aEntInt;
    // (as the list a traversal has made: one in key order would make its own
    // from the slots, where those that wait are too)
    pHash->xSorted.swap(xOut);
    pHash->bSorted = true;
    bOk = afEos(aT) && aT->m_iErrorCode == (i8) EC_NONE;
    rPL.m_aEntInt = (Ent_int*) aEntInt;
  }
  pHash->bSorted = false;
  pHash->xSorted.clear();

  // the memory of the first chunk, and an empty table but for those kept
  if (! pHash->xChunks.empty()) {
    for (size_t i = 1; i < pHash->xChunks.size(); i++)
      free(pHash->xChunks[i]);
    const bool bOne = pHash->xChunks.size() == 1;
    pHash->xChunks.resize(1);
    char* p = pHash->xChunks[0];
    const i8 nChunk = nBlock * 4096 > (1 << 20) ? nBlock * 4096 : (1 << 20);     // (pNewBlock)
    memset(p, 0, bOne ? (size_t) (pHash->pFree - p) : (size_t) nChunk);
    pHash->pFree = p;
    pHash->nFree = nChunk;
  }
  std::fill(pHash->axSlot.begin(), pHash->axSlot.end(), GbyHash::Slot{0, nullptr});
  for (char* p : pHash->xArrive) {
    const i8 iKey = ((Ent_int*) p)->m_iIntElm0;
    u8 u = GbyHash::uHash(iKey) & pHash->uMask;
    while (pHash->axSlot[u].pBlock)
      u = (u + 1) & pHash->uMask;
    pHash->axSlot[u] = GbyHash::Slot{iKey, p};
  }
  pHash->nUsed = (i8) nKept;
  rPL.m_aEntLast = nullptr;                // (its block is another group's now)
  return bOk;
}

// A GROUP BY without aggregates (a DISTINCT) whose groups may leave in any
// order: a group is complete when it is made. Those made from the buffer just
// read go through the end-of-rows code at once, while their blocks are still in
// the cache, and stay in the table to find their duplicates; the end of the
// rows is left with nothing. TPC-H Q16 at SF100 kept 11.9 million groups
// (brand, type, size, supplier) until the last row, and the stage that counts
// them started then. Job tag /optimiser_off_gby_distinct: at the end.
bool STORE::bGbyNew(void* aDynamicT, bool (*afEos)(void*))
{
  Dynamic_T* aT = (Dynamic_T*) aDynamicT;
  IndexInfo& rPL = aT->m_xIndexInfoPL[0];
  GbyHash* pHash = (GbyHash*) rPL.m_aGbyHash;
  if (! pHash || rPL.m_aGbyHash == C_GBYHASH_OFF || ! afEos || pHash->nGone == pHash->xArrive.size())
    return true;
  const size_t n = pHash->xArrive.size();
  void* aEntInt = rPL.m_aEntInt;
  pHash->xSorted.assign(pHash->xArrive.begin() + pHash->nGone, pHash->xArrive.end());
  pHash->bSorted = true;
  const bool bOk = afEos(aT) && aT->m_iErrorCode == (i8) EC_NONE;
  rPL.m_aEntInt = (Ent_int*) aEntInt;
  pHash->bSorted = false;
  pHash->xSorted.clear();
  pHash->nGone = n;
  return bOk;
}

/*----------------------------------------------------------------------------*/
/* partition directory: which partition holds the rows of a key               */
/*----------------------------------------------------------------------------*/
// A join on a column that the joined table is not partitioned by sent each
// arriving row to every partition (broadcast): TPC-H Q09 joins about 320
// thousand lineitem rows to orders by o_orderkey, orders being partitioned by
// o_custkey, and every partition stored all of them. When the table lives in
// this process (a grid of one node) and every key of an integer index is in
// one partition only (o_orderkey, unique), the directory maps each key to its
// partition and the row is sent there alone (Card_Deck, the stage cast of the
// join; vExtern_PotAllotRowPdsDir). A key the table does not have goes where
// its hash says: no partition has it. A directory is made once per table data
// epoch (STORE::iColCacheDataEpoch) and index; dense keys take a byte each,
// others a hash map.
namespace {
  // every key of an integer-key index of a table partition: from the key column when the
  // index is a lazy one that was not filled (no order then), else from a walk of the tree
  template <class F> void vForEachIndexKey(IndexTree* pTree, F fKey)
  {
    if (pTree->bDeferred()) {
      std::vector<std::pair<i8, u8>> vKeyRef;
      if (STORE::bDeferredKeys(pTree, vKeyRef)) {
        for (auto& x : vKeyRef)
          if (! fKey(x.first))
            return;
        return;
      }
    }
    pTree->vReady("keys");                  // before the read lock: filling takes the write lock
    IndexTree::ReadGuard oRead(pTree);
    void* aBuf = nullptr;
    for (void* aEnt = aExtern_IndexTreeBegin(pTree, &aBuf); aEnt; aEnt = aExtern_EntBufferNextEntry(&aBuf, aEnt))
      if (! fKey(((Ent_int*) aEnt)->m_iIntElm0))
        return;
  }
}

/*----------------------------------------------------------------------------*/
/* an inner join: arriving rows that have no match in this partition of the   */
/* joined table are dropped before the lookup                                 */
/*----------------------------------------------------------------------------*/
// A join on a column the joined table is not partitioned by gets its rows by
// broadcast: every partition gets every row and looks it up (an index join)
// or stores it (a hash join), although about one row in the number of
// partitions can match there. TPC-H Q12 at SF100 on 48 partitions sent 3.1
// million lineitem rows to each partition of orders (joined by o_orderkey,
// partitioned by o_custkey): 150 million lookups, 44 CPU seconds, the
// largest stage of the query.
// Each partition keeps a filter of the keys of its part of the index (two
// bits a key in one 64-bit word, 16 bits a key; from the keys of the index,
// once per table data epoch, STORE::iColCacheDataEpoch, and kept between
// queries) and drops an arriving row whose key is not in it: the join is an
// inner or a semi join, so such a row had no result here.
// Only when the index is on one integer column that is not the partition
// column of its table, and has 4096 entries or more. When more than half of
// the first 4096 rows pass, the test is dropped (the rows came by a hash cast
// of the partition directory, or most keys are here).
// Job tag /optimiser_off_join_keys_here: no test.
namespace {
  struct KeysHere {
    i8 iEpoch = -1;
    std::once_flag oMade;
    bool bUsable = false;
    std::vector<u8> au;
    u8 uMask = 0;
  };
  std::mutex goKeysHereLock;
  // Each stage that reads one holds it (m_aKeysHerePin). It was freed one
  // replacement later instead, and two stages of a statement that joined the
  // same index and met it first at the same time each made one: the second
  // replaced the first while its stage read it, and the next partition's
  // second freed it. A node died that way on the first run of TPC-H Q21 at
  // SF5 with 12 threads.
  std::map<IndexTree*, std::shared_ptr<KeysHere>> gmKeysHere;

  void vKeysHereMake(KeysHere* p, IndexTree* pTree)
  {
    Index* pIndex = pTree->pIndex();
    IndexDef* pIndexDef = pIndex ? pIndex->pIndexDef() : nullptr;
    Table* pTable = pIndex ? pIndex->pTable() : nullptr;
    i8 nEntries = pTree->nEntriesNow();
    Column* pKey = pIndexDef && pTable && pIndexDef->nColumns() == 1 && pIndexDef->eKeyKind() == KE_INT
                     ? pTable->pStreamDef()->pFindColumn(pIndexDef->pGetColumn(0)->szColNm()) : nullptr;
    if (pKey && ! pKey->bIsPtnKey() && AM::PTNMAP::nPtnsInGrid() > 1 &&
        nEntries >= 4096 && nEntries <= ((i8) 1 << 28)) {
      u8 nBits = 4096;
      while (nBits < (u8) nEntries * 16)
        nBits <<= 1;
      p->au.assign(nBits / 64, 0);
      p->uMask = nBits - 1;
      vForEachIndexKey(pTree, [&](i8 iKey) {
        u8 u = (u8) iKey * 0x9E3779B97F4A7C15ull;
        u ^= u >> 29;
        p->au[(u & p->uMask) >> 6] |= (1ull << ((u >> 40) & 63)) | (1ull << ((u >> 46) & 63));
        return true;
      });
      p->bUsable = true;
    }
  }

  // made once per index tree and epoch; a stage that comes meanwhile waits
  std::shared_ptr<KeysHere> pKeysHere(IndexTree* pTree)
  {
    std::shared_ptr<KeysHere> p;
    {
      i8 iEpoch = STORE::iColCacheDataEpoch();
      std::lock_guard<std::mutex> oGuard(goKeysHereLock);
      std::shared_ptr<KeysHere>& rp = gmKeysHere[pTree];
      if (! rp || rp->iEpoch != iEpoch) {
        rp = std::make_shared<KeysHere>();
        rp->iEpoch = iEpoch;
      }
      p = rp;
    }
    std::call_once(p->oMade, [&] { vKeysHereMake(p.get(), pTree); });
    return p;
  }
}

static void vKeysHereUnpin(IndexInfo* pIndexInfo)
{
  delete (std::shared_ptr<KeysHere>*) pIndexInfo->m_aKeysHerePin;
  pIndexInfo->m_aKeysHerePin = nullptr;
  pIndexInfo->m_auKeysHere = nullptr;
  pIndexInfo->m_iKeysHere = 0;
}

// the key of the arriving row (m_aEntKey): 1 it may be in this partition of
// the joined index, 0 it is not
extern "C" i8 iExtern_IndexKeyHere(void* aIndexInfo)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  if (pIndexInfo->m_iKeysHere < 0)
    return 1;
  if (0 == pIndexInfo->m_iKeysHere) {
    IndexTree* pTree = (IndexTree*) pIndexInfo->m_aIndexTree;
    std::shared_ptr<KeysHere> p;
    if (pTree)
      p = pKeysHere(pTree);
    if (! p || ! p->bUsable) {
      pIndexInfo->m_iKeysHere = -1;
      return 1;
    }
    pIndexInfo->m_aKeysHerePin = new std::shared_ptr<KeysHere>(p);
    pIndexInfo->m_auKeysHere = p->au.data();
    pIndexInfo->m_uKeysHereMask = p->uMask;
    pIndexInfo->m_iKeysHere = 1;
  }
  u8 u = (u8) *(i8*) pIndexInfo->m_aEntKey * 0x9E3779B97F4A7C15ull;
  u ^= u >> 29;
  u8 uBits = (1ull << ((u >> 40) & 63)) | (1ull << ((u >> 46) & 63));
  i8 bPass = (pIndexInfo->m_auKeysHere[(u & pIndexInfo->m_uKeysHereMask) >> 6] & uBits) == uBits;
  pIndexInfo->m_nKhSeen++;
  pIndexInfo->m_nKhPass += bPass;
  if (4096 == pIndexInfo->m_nKhSeen && pIndexInfo->m_nKhPass * 2 > pIndexInfo->m_nKhSeen)
    pIndexInfo->m_iKeysHere = -1;
  return bPass;
}

namespace {
  struct PtnDir {
    Table* pTable = nullptr;
    i8 iIndexNo = 0;
    i8 iEpoch = -1;
    bool bUsable = false;
    i8 iMin = 0;
    std::vector<signed char> aiDense;            // partition + 1, 0: none
    std::unordered_map<i8, signed char> mSparse;
  };
  std::mutex goPtnDirLock;
  std::vector<std::atomic<PtnDir*>*> gapPtnDir;    // by directory number
  std::vector<std::pair<Table*, i8>> gaxPtnDirKey;
  std::vector<PtnDir*> gapPtnDirRetired;           // freed one replacement later

  // An index number with C_PTNDIR_LOCAL added: the directory of the
  // partitions of this node alone (a broadcast that goes by key,
  // bExtern_BroadcastKeyed). A key that is also in a partition of another
  // node does not matter to it: each node hands the row to its own partition.
  const i8 C_PTNDIR_LOCAL = 1 << 20;

  PtnDir* pPtnDirBuild(Table* pTable, i8 iIndexNoAndLocal)
  {
    const bool bLocal = iIndexNoAndLocal >= C_PTNDIR_LOCAL;
    const i8 iIndexNo = bLocal ? iIndexNoAndLocal - C_PTNDIR_LOCAL : iIndexNoAndLocal;
    PtnDir* p = new PtnDir;
    p->pTable = pTable;
    p->iIndexNo = iIndexNoAndLocal;
    p->iEpoch = STORE::iColCacheDataEpoch();
    i8 nPtns = AM::PTNMAP::nPtnsInGrid();
    if ((! bLocal && AM::GRID::nKnownNodes() != 1) || nPtns < 2 || nPtns > 120)
      return p;
    const i8 iThisNode = AM::NODE::iThisNodeId();
    std::vector<IndexTree*> apTree;              // by logical partition; null: of another node
    for (i8 t = 0; t < nPtns; t++) {
      LglPtn tLglPtn;
      tLglPtn = t;
      if (bLocal && AM::pLglPtnMap()->iNodeId(tLglPtn) != iThisNode) {
        apTree.push_back(nullptr);
        continue;
      }
      TablePtn* pTablePtn = pTable->pTablePtn(pTable->iPtnNoToTablePtn(tLglPtn));
      IndexTree* pTree = pTablePtn ? pTablePtn->pIndexTree(iIndexNo) : nullptr;
      if (! pTree)
        return p;
      apTree.push_back(pTree);
    }
    // the range of the keys
    i8 iMin = 0, iMax = 0, nKeys = 0;
    for (IndexTree* pTree : apTree)
      if (pTree)
        vForEachIndexKey(pTree, [&](i8 iKey) {
        if (iKey == C_DATUM_NULL) return true;
        if (nKeys == 0 || iKey < iMin) iMin = iKey;
        if (nKeys == 0 || iKey > iMax) iMax = iKey;
        nKeys++;
        return true;
      });
    if (nKeys == 0)
      return p;
    // a byte per key of the range while that is under 4 GB and at most 64
    // bytes per key (the order keys of TPC-H are one in four of their range,
    // and half of those are in the partitions of one of two nodes: at SF100
    // 600 MB a node), else a hash map
    bool bDense = (u8) (iMax - iMin) < (u8) 4096 << 20 && (u8) (iMax - iMin) <= (u8) nKeys * 64;
    if (bDense)
      p->aiDense.assign((size_t) (iMax - iMin + 1), 0);
    p->iMin = iMin;
    bool bApart = true;
    for (i8 t = 0; t < nPtns && bApart; t++)
      if (apTree[t])
        vForEachIndexKey(apTree[t], [&](i8 iKey) {
        if (iKey == C_DATUM_NULL)
          return true;
        signed char& c = bDense ? p->aiDense[(size_t) (iKey - iMin)] : p->mSparse[iKey];
        if (c == 0)
          c = (signed char) (t + 1);
        else if (c != (signed char) (t + 1))
          bApart = false;
        return bApart;
      });
    if (! bApart) {
      p->aiDense.clear();                      // a key in two partitions: no directory
      p->mSparse.clear();
      return p;
    }
    p->bUsable = true;
    return p;
  }

  PtnDir* pPtnDirCurrent(i8 iDir)
  {
    std::atomic<PtnDir*>* pa;
    {
      std::lock_guard<std::mutex> oGuard(goPtnDirLock);
      if (iDir < 0 || iDir >= (i8) gapPtnDir.size())
        return nullptr;
      pa = gapPtnDir[iDir];
      PtnDir* p = pa->load(std::memory_order_acquire);
      if (p && p->iEpoch == STORE::iColCacheDataEpoch())
        return p;
      if (! gaxPtnDirKey[iDir].first)
        return nullptr;                        // the table was dropped
      PtnDir* pNew = pPtnDirBuild(gaxPtnDirKey[iDir].first, gaxPtnDirKey[iDir].second);
      pa->store(pNew, std::memory_order_release);
      // a lookup reads a directory only while the epoch it was made at holds
      // (iExtern_PtnDirectoryLookup), so the one replaced now is freed at the
      // next replacement
      if (p) {
        for (PtnDir* q : gapPtnDirRetired)
          delete q;
        gapPtnDirRetired.assign(1, p);
      }
      return pNew;
    }
  }
}

namespace STORE {
  // the directory of the partitions of the keys of an index (plan time):
  // its number, or -1 when the rows of a key may be in more than one
  // partition, or the table is not all in this process
  i8 iPtnDirectory(Table* pTable, i8 iIndexNo)
  {
    i8 iDir = -1;
    {
      std::lock_guard<std::mutex> oGuard(goPtnDirLock);
      for (size_t i = 0; i < gaxPtnDirKey.size(); i++)
        if (gaxPtnDirKey[i].first == pTable && gaxPtnDirKey[i].second == iIndexNo)
          iDir = (i8) i;
      if (iDir < 0) {
        iDir = (i8) gapPtnDir.size();
        gapPtnDir.push_back(new std::atomic<PtnDir*>(nullptr));
        gaxPtnDirKey.push_back({pTable, iIndexNo});
      }
    }
    PtnDir* p = pPtnDirCurrent(iDir);
    return p && p->bUsable ? iDir : -1;
  }

  // a table or index is dropped: its directories go (a new table may get the
  // address of the old one)
  void vPtnDirectoryForget(Table* pTable)
  {
    std::lock_guard<std::mutex> oGuard(goPtnDirLock);
    for (size_t i = 0; i < gaxPtnDirKey.size(); i++)
      if (gaxPtnDirKey[i].first == pTable) {
        gaxPtnDirKey[i].first = nullptr;
        PtnDir* p = gapPtnDir[i]->exchange(nullptr, std::memory_order_acq_rel);
        if (p)
          gapPtnDirRetired.push_back(p);
      }
  }
}

namespace STORE {
  // the directory of the partitions of this node of the keys of an index: its
  // number, or -1 when a key may be in two of them
  i8 iPtnDirectoryLocal(Table* pTable, i8 iIndexNo)
  {
    return iPtnDirectory(pTable, iIndexNo + C_PTNDIR_LOCAL);
  }
}

// the partition (logical partition number) of the rows of the key, or -1:
// the table has no such key, or the directory no longer holds (the data
// changed since the plan and a key is now in two partitions)
extern "C" i8 iExtern_PtnDirectoryLookup(i8 iDir, i8 iKey)
{
  static thread_local i8 st_iDir = -1;
  static thread_local i8 st_iEpoch = -1;
  static thread_local PtnDir* st_pDir = nullptr;
  i8 iEpoch = STORE::iColCacheDataEpoch();
  PtnDir* p = st_pDir;
  if (iDir != st_iDir || iEpoch != st_iEpoch) {
    p = pPtnDirCurrent(iDir);
    st_iDir = iDir;
    st_iEpoch = p ? p->iEpoch : -1;
    st_pDir = p;
  }
  if (! p || ! p->bUsable)
    return -1;
  if (! p->aiDense.empty()) {
    u8 u = (u8) (iKey - p->iMin);
    if (u >= p->aiDense.size())
      return -1;
    return (i8) p->aiDense[u] - 1;
  }
  auto it = p->mSparse.find(iKey);
  return it == p->mSparse.end() ? -1 : (i8) it->second - 1;
}

/*----------------------------------------------------------------------------*/
/* A broadcast that goes by key.                                              */
/*                                                                            */
/* A broadcast hands every partition a copy of each buffer. When the stage it */
/* goes to starts with an inner join by one integer key, and the table is not */
/* partitioned by that key, only the partition that holds a row's key can     */
/* match it: with 48 partitions 47 copies of every row were made, sent to a   */
/* handler and dropped there (TPC-H Q9 and Q21 joining orders by o_orderkey,  */
/* partitioned by o_custkey: at SF100 Q9 sends 33 M rows this way).           */
/* On one node the plan turns such a broadcast into a cast by the partition   */
/* directory (Card_Deck). On more nodes no node knows the keys of the others, */
/* so the plan keeps the broadcast: every node still gets each buffer once.   */
/* Here, where a node hands an arriving (or its own) buffer to its            */
/* partitions, each row is copied into a buffer for the one partition of this */
/* node that holds its key, by the directory of the node's own partitions; a  */
/* key the node does not have is dropped, as its join would find nothing.     */
/* The weaver writes what is needed on the stage ("dynamic keyed <table>      */
/* <index> <column> <columns> <string columns>", Weaver::vDynamic); job tag   */
/* /optimiser_off_broadcast_keyed: a broadcast goes to every partition.       */
/* Returns false when the stage is not such a stage or the directory cannot   */
/* be used (a key in two partitions of this node): the caller broadcasts.     */
/*----------------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
/* Node join: the rows of a broadcast, stored once a node.                    */
/*                                                                            */
/* A broadcast to a stage that starts with a hash join handed every partition */
/* of the node a copy of each buffer, and every partition stored the rows and */
/* made its own table of them. TPC-H Q9 at SF100 on 2 x 24 partitions         */
/* (2026-12-24): the 4.35 million rows of part and partsupp were stored 48    */
/* times, 0.74 s of the 2.74 s of every partition, where DuckDB makes one     */
/* table that all its threads probe.                                          */
/* Now the node keeps the rows itself: where it hands the buffers of the      */
/* broadcast out (bExtern_BroadcastOnce, next to the cast by key), each row   */
/* is copied into the node's store, in the layout of a stored row of a hash   */
/* join, by the thread that brings the buffer (a partition of this node or    */
/* the reader of a connection: each takes one of C_ARENAS lists, so they do   */
/* not wait for each other). The partitions get no rows. A partition's rows   */
/* have ended when every sender's marker has come, and a sender's marker      */
/* comes behind its buffers (doc/design/node-data-connections.md), so by then */
/* every row is in the store: the first partition to get there links the      */
/* lists, makes the slots and the Bloom filter (the others wait for it), and  */
/* each partition probes that one table with its own scan                     */
/* (vExtern_HashJoinNodeAttach, called by the stage's end-of-rows code).      */
/* Which stages: the weaver marks them ("dynamic keyed ... 1", vDynamic), for */
/* a table of at least a million rows a partition: with a smaller one the     */
/* join hash of the index fits the cache and each row is joined as it comes.  */
/* When the stage can go by key (bExtern_BroadcastKeyed) it does.             */
/* Job tag /optimiser_off_hash_join_node: every partition stores its rows.    */
/*----------------------------------------------------------------------------*/
namespace {
  struct NodeJoin {
    static const i8 C_ARENAS = 64;
    struct Arena { std::mutex oLock; HashJoin oRows; };
    Arena axArena[C_ARENAS];
    std::mutex oBuild;
    std::shared_ptr<HashJoin> pStore;     // made by the first partition whose rows have ended
    std::atomic<bool> bBuilt{false};
    i8 i_Column = 0;                      // the key in the arriving rows
    i8 nColumns = 0;
    u8 uStrings = 0;                      // their string columns
    bool bTimes = false;                  // job tag /stageTimes or /hash_join_trace: a line when the stage goes
    std::atomic<i8> nNs{0}, nBuffers{0}, nRows{0}, nViews{0}, nLate{0};
    i8 nBuildUs = 0;
    i8 nBuildThreads = 1;
  };
  const i8 C_NODE_JOIN_PARALLEL = 200000;

  void vNodeJoinStore(NodeJoin* pN, Pds* pPds)
  {
    struct timespec xT0;
    if (pN->bTimes)
      clock_gettime(CLOCK_MONOTONIC, &xT0);
    NodeJoin::Arena& rArena = pN->axArena[std::hash<std::thread::id>()(std::this_thread::get_id()) % NodeJoin::C_ARENAS];
    i8 nRows = 0;
    {
      std::lock_guard<std::mutex> oGuard(rArena.oLock);
      // A buffer behind the table: every sender's marker has passed, which a
      // sender's buffers do not do in a statement that runs to its end; the
      // rows of one that is being ended early are counted and left out.
      if (pN->bBuilt.load()) {
        for (Row* pRow = pPds->pFirstRow(); pRow; pRow = pPds->pNextRow(pRow))
          pN->nLate++;
        return;
      }
      const i8 nBytes = 8 * pN->nColumns;
      for (Row* pRow = pPds->pFirstRow(); pRow; pRow = pPds->pNextRow(pRow)) {
        i8* aiCells = (i8*) pRow->aCellArray();
        i8 iKey = aiCells[pN->i_Column];
        if (C_DATUM_NULL == iKey)
          continue;
        i8* aiStored = (i8*) rArena.oRows.aInsert(iKey, nBytes);
        memcpy(aiStored, aiCells, nBytes);
        // (a string cell of a buffered row holds the offset of the string from the cell)
        for (u8 u = pN->uStrings; u; u &= u - 1) {
          i8 k = __builtin_ctzll(u);
          if (C_DATUM_NULL == aiCells[k])
            continue;
          const char* sz = (const char*) &aiCells[k] + aiCells[k];
          size_t n = strlen(sz) + 1;
          char* a = rArena.oRows.aAlloc(n);
          memcpy(a, sz, n);
          aiStored[k] = (i8) a;
        }
        nRows++;
      }
    }
    if (pN->bTimes) {
      struct timespec xT1;
      clock_gettime(CLOCK_MONOTONIC, &xT1);
      pN->nNs += (xT1.tv_sec - xT0.tv_sec) * 1000000000LL + (xT1.tv_nsec - xT0.tv_nsec);
      pN->nBuffers++;
      pN->nRows += nRows;
    }
  }

  // the lists of the arenas as one, its slots and its Bloom filter (oBuild held)
  void vNodeJoinBuild(NodeJoin* pN, bool bBloom, i8 iPair)
  {
    struct timespec xT0, xT1;
    clock_gettime(CLOCK_MONOTONIC, &xT0);
    std::shared_ptr<HashJoin> pS = std::make_shared<HashJoin>();
    if (iPair) {
      pS->iPairCell = (iPair & 0xFF) - 1;
      pS->iPairCol = (iPair >> 8) - 1;
    }
    std::vector<std::pair<char*, char*>> vaList;
    for (NodeJoin::Arena& rArena : pN->axArena) {
      std::lock_guard<std::mutex> oGuard(rArena.oLock);
      pN->bBuilt.store(true);
      HashJoin& r = rArena.oRows;
      if (r.nRows > 0) {
        vaList.push_back({r.aAllFirst, r.aAllLast});
        if (pS->aAllLast)
          *(char**) (pS->aAllLast + 8) = r.aAllFirst;
        else
          pS->aAllFirst = r.aAllFirst;
        pS->aAllLast = r.aAllLast;
        pS->nRows += r.nRows;
      }
      pS->aaBlock.insert(pS->aaBlock.end(), r.aaBlock.begin(), r.aaBlock.end());
      r.aaBlock.clear();
      r.aFree = nullptr;
      r.nFree = 0;
      r.aAllFirst = r.aAllLast = nullptr;
      r.nRows = 0;
    }
    // (by more threads from C_NODE_JOIN_PARALLEL rows: half the processors,
    // which the waiting partitions of the node leave free, at most 16;
    // SE_NODE_JOIN_THREADS in the environment of the node: that many, a
    // power of two, for any number of rows; 1: always one)
    static const i8 nEnv = getenv("SE_NODE_JOIN_THREADS") ? atoll(getenv("SE_NODE_JOIN_THREADS")) : 0;
    i8 nThreads = 1;
    if (nEnv > 0)
      nThreads = nEnv;
    else if (pS->nRows >= C_NODE_JOIN_PARALLEL)
      nThreads = (i8) std::thread::hardware_concurrency() / 2;
    while (nThreads & (nThreads - 1))
      nThreads &= nThreads - 1;
    if (nThreads > 16)
      nThreads = 16;
    pN->nBuildThreads = nThreads > 1 && pS->nRows > 0 ? nThreads : 1;
    if (pS->nRows > 0) {
      if (nThreads > 1)
        pS->vBuildParallel(vaList, nThreads, bBloom);
      else {
        pS->vBuild();
        if (bBloom)
          pS->vBloom();
      }
    }
    pN->pStore = pS;
    clock_gettime(CLOCK_MONOTONIC, &xT1);
    pN->nBuildUs = ((xT1.tv_sec - xT0.tv_sec) * 1000000000LL + (xT1.tv_nsec - xT0.tv_nsec)) / 1000;
  }
}

namespace {
  struct KeyedCast {
    // a stage whose broadcast is stored once a node (NodeJoin above), not by key
    NodeJoin* pNode = nullptr;
    ~KeyedCast() {
      if (pNode && pNode->pStore) {
        // (the last partition to go frees the rows: not here, in the way of the stage)
        std::shared_ptr<HashJoin> pS = std::move(pNode->pStore);
        bDeferFree([pS] { });
      }
      delete pNode;
    }
    bool bUsable = false;
    i8 iDir = -1;                // the directory of this node's partitions
    i8 i_Column = 0;             // the key in the arriving rows
    i8 nColumns = 0;
    u8 uStrings = 0;             // their string columns
    Op* apOp[128] = {};          // by logical partition: the first operator of its stream here
    // job tag /stageTimes: what the hand-over cost (a line "keyedCast ..." when the stage goes)
    bool bTimes = false;
    std::atomic<i8> nNs{0}, nBuffersIn{0}, nRowsIn{0}, nRowsOut{0}, nBuffersOut{0}, nRemoteRows{0}, nRemoteKept{0};
    // the index is declared unique: a row whose key is on this node is not sent to the others
    bool bUniqueRemote = false;
  };

  i8 iTagValue(TagSet* pTags, Stz* szName, bool* pbOk)
  {
    Tag* pTag = pTags->pFind(szName);
    if (! pTag) {
      *pbOk = false;
      return 0;
    }
    if (pTag->m_szValue)
      return atoll((const char*) pTag->m_szValue->azChar());
    return pTag->m_iValue;
  }

  KeyedCast* pKeyedCastMake(Stage* pStage)
  {
    KeyedCast* pK = new KeyedCast;
    pK->bTimes = AM::JOB::bHasTag("<stageTimes>"_Stz);
    StageSpec* pStageSpec = pStage->pStageSpec();
    OpSpec* pOpSpec = pStageSpec ? pStageSpec->pFindOpSpec("dynamic"_Stz) : nullptr;
    if (! pOpSpec || YG_ALL_PARTITIONS != pStageSpec->eStageTopology())
      return pK;
    // (the arguments of the operator, by position: keyed <table> <index>
    // <column> <columns> <string columns>)
    TagSet* pTags = pOpSpec->pArgTags();
    Tag* pKeyed = pTags->pFind("<arg_0>"_Stz);
    Tag* pTable = pTags->pFind("<arg_1>"_Stz);
    Tag* pIndex = pTags->pFind("<arg_2>"_Stz);
    if (! pKeyed || ! pKeyed->m_szValue || ! pKeyed->m_szValue->bSame("keyed"_Stz) ||
        ! pTable || ! pIndex || ! pTable->m_szValue || ! pIndex->m_szValue)
      return pK;
    bool bOk = true;
    pK->i_Column = iTagValue(pTags, "<arg_3>"_Stz, &bOk);
    pK->nColumns = iTagValue(pTags, "<arg_4>"_Stz, &bOk);
    pK->uStrings = (u8) iTagValue(pTags, "<arg_5>"_Stz, &bOk);
    if (! bOk || pK->nColumns < 1 || pK->nColumns > 64 || pK->i_Column < 0 || pK->i_Column >= pK->nColumns)
      return pK;
    Table* pTbl = AM::pTableFind(pTable->m_szValue);
    Index* pIdx = pTbl ? pTbl->pFindIndex(pIndex->m_szValue) : nullptr;
    if (! pIdx || pIdx->pIndexDef()->eKeyKind() != KE_INT || pIdx->pIndexDef()->nColumns() != 1)
      return pK;
    pK->iDir = STORE::iPtnDirectoryLocal(pTbl, pIdx->iIndexNo());
    if (pK->iDir < 0) {
      // not by key: once a node, when the weaver marked the stage for it (<arg_6> 1)
      bool bNodeOk = true;
      if (1 == iTagValue(pTags, "<arg_6>"_Stz, &bNodeOk) && bNodeOk) {
        pK->pNode = new NodeJoin;
        pK->pNode->i_Column = pK->i_Column;
        pK->pNode->nColumns = pK->nColumns;
        pK->pNode->uStrings = pK->uStrings;
        pK->pNode->bTimes = pK->bTimes || AM::JOB::bHasTag("<hash_join_trace>"_Stz);
      }
      return pK;
    }
    pK->bUniqueRemote = pIdx->pIndexDef()->bDeclaredUnique();
    const i8 iThisNode = AM::NODE::iThisNodeId();
    for (i8 i_Stream = 0; i_Stream < pStage->nItems(); i_Stream++) {
      Stream* pStream = pStage->pGet(i_Stream);
      LglPtn tLglPtn = pStream->tLglPtn();
      i8 t = tLglPtn.iAsI8();
      if (t < 0 || t >= 128)
        return pK;
      if (AM::pLglPtnMap()->iNodeId(tLglPtn) == iThisNode)
        pK->apOp[t] = pStream->pGet(0);
    }
    pK->bUsable = true;
    return pK;
  }
}

namespace {
  // what the stage needs, made once (two tasks may both make it: one stays)
  KeyedCast* pKeyedCastOf(Stage* pStage)
  {
    void** paKeyed = pStage->paKeyedCast();
    KeyedCast* pK = (KeyedCast*) __atomic_load_n(paKeyed, __ATOMIC_SEQ_CST);
    if (! pK) {
      KeyedCast* pNew = pKeyedCastMake(pStage);
      void* pSeen = nullptr;
      if (__atomic_compare_exchange_n(paKeyed, &pSeen, (void*) pNew, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
        pK = pNew;
      else {
        delete pNew;
        pK = (KeyedCast*) pSeen;
      }
    }
    return pK;
  }

  // the partition of this node that holds the key, -1: none
  inline i8 iKeyedPtn(PtnDir* pDir, i8 iKey)
  {
    if (! pDir->aiDense.empty()) {
      u8 u = (u8) (iKey - pDir->iMin);
      return u < pDir->aiDense.size() ? (i8) pDir->aiDense[u] - 1 : -1;
    }
    auto it = pDir->mSparse.find(iKey);
    return it != pDir->mSparse.end() ? (i8) it->second - 1 : -1;
  }
}

// The rows of a broadcast buffer that another node can need: those whose key
// no partition of this node holds. For a stage that goes by key through a
// UNIQUE index: the one row of a key is in one partition of the grid, so a
// row whose key is here has no match anywhere else and is not sent (TPC-H Q9
// on two nodes sent every lineitem row to the other node for its order, half
// of them for nothing). Returns a new buffer with those rows, or null when the
// stage does not go by key, the index is not declared unique or the directory
// does not hold: the whole buffer is then sent, as before. Job tag
// /optimiser_off_broadcast_keyed_local: always the whole buffer.
extern "C" void* aExtern_BroadcastKeyedRemote(void* aStage, void* aOperand)
{
  Stage* pStage = (Stage*) aStage;
  Operand* pOperand = (Operand*) aOperand;
  if (! pStage || ! pOperand || CN_PDS != pOperand->eGetClassNo())
    return nullptr;
  Pds* pPds = (Pds*) pOperand;
  if (BT_DATA != pPds->eBufferType())
    return nullptr;
  KeyedCast* pK = pKeyedCastOf(pStage);
  if (! pK->bUsable)
    return nullptr;
  // The index is declared unique (CREATE UNIQUE INDEX), or the statement says
  // with the job tag /broadcast_keyed_unique that the key is in one row of the
  // grid. (The tags are read here, in the thread of the stage that sends: what
  // the stage needs may have been made by a receiver, which is another job.)
  if (! pK->bUniqueRemote && ! AM::JOB::bHasTag("<broadcast_keyed_unique>"_Stz))
    return nullptr;
  if (AM::JOB::bHasTag("<optimiser_off_broadcast_keyed_local>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return nullptr;
  if (! pK->bTimes && AM::JOB::bHasTag("<stageTimes>"_Stz))
    pK->bTimes = true;
  PtnDir* pDir = pPtnDirCurrent(pK->iDir);
  if (! pDir || ! pDir->bUsable)
    return nullptr;
  Pds* pOut = new Pds(pPds);
  i8 nKept = 0, nRows = 0;
  for (Row* pRow = pPds->pFirstRow(); pRow; pRow = pPds->pNextRow(pRow)) {
    nRows++;
    i8 iKey = pRow->iColVal_int(pK->i_Column);
    if (C_DATUM_NULL == iKey || iKeyedPtn(pDir, iKey) >= 0)
      continue;
    if (! pOut->pCopyRowLike(pK->nColumns, pK->uStrings, pRow)) {
      // (does not fit: the whole buffer goes)
      delete pOut;
      return nullptr;
    }
    nKept++;
  }
  if (pK->bTimes) {
    pK->nRemoteRows += nRows;
    pK->nRemoteKept += nKept;
  }
  return pOut;
}

extern "C" bool bExtern_BroadcastKeyed(void* aStage, void* aOperand, void* aTask)
{
  Stage* pStage = (Stage*) aStage;
  Operand* pOperand = (Operand*) aOperand;
  if (! pStage || ! pOperand || CN_PDS != pOperand->eGetClassNo())
    return false;
  Pds* pPds = (Pds*) pOperand;
  if (BT_DATA != pPds->eBufferType())
    return false;

  KeyedCast* pK = pKeyedCastOf(pStage);
  if (! pK->bUsable)
    return false;

  // the directory as it is now (the data may have changed since the stage
  // began: one that no longer holds sends this buffer to every partition,
  // which is right next to buffers that went by key)
  PtnDir* pDir = pPtnDirCurrent(pK->iDir);
  if (! pDir || ! pDir->bUsable)
    return false;

  struct timespec xT0;
  i8 nRowsIn = 0, nRowsOut = 0, nBuffersOut = 0;
  if (pK->bTimes)
    clock_gettime(CLOCK_MONOTONIC, &xT0);
  Pds* apOut[128] = {};
  for (Row* pRow = pPds->pFirstRow(); pRow; pRow = pPds->pNextRow(pRow)) {
    nRowsIn++;
    i8 iKey = pRow->iColVal_int(pK->i_Column);
    if (C_DATUM_NULL == iKey)
      continue;
    i8 t = iKeyedPtn(pDir, iKey);
    if (t < 0 || t >= 128 || ! pK->apOp[t])
      continue;                                  // no partition of this node has the key
    if (! apOut[t])
      apOut[t] = new Pds(pPds);
    if (! apOut[t]->pCopyRowLike(pK->nColumns, pK->uStrings, pRow)) {
      AM::OP::vPipeToOp(pK->apOp[t], apOut[t], (Task*) aTask);
      nBuffersOut++;
      apOut[t] = new Pds(pPds);
      Row* pCopied = apOut[t]->pCopyRowLike(pK->nColumns, pK->uStrings, pRow);
      RASSERT(pCopied);
    }
    nRowsOut++;
  }
  for (i8 t = 0; t < 128; t++)
    if (apOut[t]) {
      AM::OP::vPipeToOp(pK->apOp[t], apOut[t], (Task*) aTask);
      nBuffersOut++;
    }
  if (pK->bTimes) {
    struct timespec xT1;
    clock_gettime(CLOCK_MONOTONIC, &xT1);
    pK->nNs += (xT1.tv_sec - xT0.tv_sec) * 1000000000LL + (xT1.tv_nsec - xT0.tv_nsec);
    pK->nBuffersIn++;
    pK->nRowsIn += nRowsIn;
    pK->nRowsOut += nRowsOut;
    pK->nBuffersOut += nBuffersOut;
  }
  return true;
}

// A broadcast buffer for a stage whose rows are stored once a node: its rows
// go into the node's store and no partition gets the buffer. False: not such
// a stage (or not a buffer of rows), the caller hands the buffer to every
// partition.
extern "C" bool bExtern_BroadcastOnce(void* aStage, void* aOperand, void* aTask)
{
  UNUSED(aTask);
  Stage* pStage = (Stage*) aStage;
  Operand* pOperand = (Operand*) aOperand;
  if (! pStage || ! pOperand || CN_PDS != pOperand->eGetClassNo())
    return false;
  Pds* pPds = (Pds*) pOperand;
  if (BT_DATA != pPds->eBufferType())
    return false;
  KeyedCast* pK = pKeyedCastOf(pStage);
  if (! pK->pNode)
    return false;
  vNodeJoinStore(pK->pNode, pPds);
  return true;
}

// The node's store of the stage, or null (Steps_Dynamic.cpp: IndexInfo::m_aHjNode).
// Only looked at, never made here: it is made when the first buffer of a
// broadcast comes (bExtern_BroadcastOnce), which is before the rows of any
// partition end. Making it asks for the directory of the index's keys, which
// for a stage that is not sent a broadcast nothing else asks for: at SF100
// (2026-12-24) that read the key columns of lineitem and orders into the
// column cache on every node and every join through those tables ran two to
// five times longer, in a run where this function made it.
extern "C" void* aExtern_HashJoinNodeOf(void* aStage)
{
  Stage* pStage = (Stage*) aStage;
  if (! pStage)
    return nullptr;
  KeyedCast* pK = (KeyedCast*) __atomic_load_n(pStage->paKeyedCast(), __ATOMIC_SEQ_CST);
  return pK ? (void*) pK->pNode : nullptr;
}

// The rows of this partition have ended (the stage's end-of-rows code, before
// it asks how to probe): the node's rows become the rows of this partition's
// hash join. The first partition to come makes the table; the others wait for
// it here. nColumns: the cells of an arriving row as the stage's code has
// them, which must be those the rows were stored with; iFlags as in
// iExtern_HashJoinMode.
extern "C" void vExtern_HashJoinNodeAttach(void* aIndexInfo, i8 nColumns, i8 iFlags)
{
  IndexInfo* pIndexInfo = (IndexInfo*) aIndexInfo;
  NodeJoin* pN = (NodeJoin*) pIndexInfo->m_aHjNode;
  if (! pN)
    return;
  pIndexInfo->m_bHjNodeDone = 1;
  if (pIndexInfo->m_aHashJoin)
    return;
  RASSERT(nColumns == pN->nColumns);
  std::shared_ptr<HashJoin> pS;
  {
    std::lock_guard<std::mutex> oGuard(pN->oBuild);
    if (! pN->pStore)
      vNodeJoinBuild(pN, ! (iFlags & 4), iFlags & (1 | 4 | 16) ? 0 : iFlags >> 16);
    pS = pN->pStore;
  }
  if (pS->nRows == 0)
    return;
  HashJoin* pView = new HashJoin;
  pView->pShared = pS;
  pIndexInfo->m_aHashJoin = pView;
  pN->nViews++;
}

// the stage goes (Stage.cpp)
extern "C" void vExtern_BroadcastKeyedFree(void* aKeyedCast)
{
  KeyedCast* pK = (KeyedCast*) aKeyedCast;
  if (pK && pK->pNode && pK->pNode->nLate > 0)
    vTrace("nodeJoin: %lld rows came behind the table and were left out\n"_Stz, (long long) pK->pNode->nLate);
  if (pK && pK->pNode && pK->pNode->bTimes && pK->pNode->nBuffers > 0)
    vTrace("nodeJoin stored %lld rows of %lld buffers in %lld us (summed over the threads that brought them), table made in %lld us by %lld thread(s), probed by %lld partitions\n"_Stz,
           (long long) pK->pNode->nRows, (long long) pK->pNode->nBuffers, (long long) (pK->pNode->nNs / 1000),
           (long long) pK->pNode->nBuildUs, (long long) pK->pNode->nBuildThreads, (long long) pK->pNode->nViews);
  if (pK && pK->bTimes && (pK->nBuffersIn > 0 || pK->nRemoteRows > 0))
    vTrace("keyedCast %lld us buffersIn %lld rowsIn %lld rowsOut %lld buffersOut %lld toOtherNodes %lld of %lld\n"_Stz, (long long) (pK->nNs / 1000),
           (long long) pK->nBuffersIn, (long long) pK->nRowsIn, (long long) pK->nRowsOut, (long long) pK->nBuffersOut,
           (long long) pK->nRemoteKept, (long long) pK->nRemoteRows);
  delete pK;
}

/*----------------------------------------------------------------------------*/
/* is every key of an integer column in one row only (the data as it is now) */
/*----------------------------------------------------------------------------*/
// For the SQL compiler (eager aggregation, SqlPlanner.cpp): a join on such a
// column matches one row at most. True for an index declared unique, else
// read from the index of the column in every partition (a grid of one node),
// once per table data epoch: statements are planned again when the epoch
// moves (Steps_SqlCompiler.cpp), so the answer holds for the plan.
namespace {
  struct UniqueKeys { STORE::Table* pTable; std::string sCol; i8 iEpoch; bool bUnique; };
  std::mutex goUniqueLock;
  std::vector<UniqueKeys> gaxUnique;
}

namespace STORE {
  bool bColumnKeysUnique(Table* pTable, const char* azCol)
  {
    std::string sCol = azCol;
    for (char& c : sCol) c = (char) toupper((unsigned char) c);
    i8 iEpoch = STORE::iColCacheDataEpoch();
    std::lock_guard<std::mutex> oGuard(goUniqueLock);
    for (UniqueKeys& x : gaxUnique)
      if (x.pTable == pTable && x.sCol == sCol && x.iEpoch == iEpoch)
        return x.bUnique;

    bool bUnique = false;
    Index* pIndex = nullptr;
    IdxVec* pIdxVec = pTable->pIdxVec();
    for (i8 i = 0; i < pIdxVec->nItems() && ! pIndex; i++) {
      Index* p = pIdxVec->pGet(i);
      IndexDef* pDef = p->pIndexDef();
      if (pDef->nColumns() != 1 || pDef->eKeyKind() != KE_INT)
        continue;
      std::string sIx = (const char*) pDef->pGetColumn(0)->szColNm()->azChar();
      for (char& c : sIx) c = (char) toupper((unsigned char) c);
      if (sIx == sCol)
        pIndex = p;
    }
    if (pIndex && pIndex->pIndexDef()->bIsUnique())
      bUnique = true;
    else if (pIndex && AM::GRID::nKnownNodes() == 1) {
      i8 nPtns = AM::PTNMAP::nPtnsInGrid();
      std::vector<i8> aiKeys;
      bool bAll = true;
      for (i8 t = 0; t < nPtns && bAll; t++) {
        LglPtn tLglPtn;
        tLglPtn = t;
        TablePtn* pTablePtn = pTable->pTablePtn(pTable->iPtnNoToTablePtn(tLglPtn));
        IndexTree* pTree = pTablePtn ? pTablePtn->pIndexTree(pIndex->iIndexNo()) : nullptr;
        if (! pTree) { bAll = false; break; }
        vForEachIndexKey(pTree, [&](i8 iKey) {
          if (iKey != C_DATUM_NULL)
            aiKeys.push_back(iKey);
          return true;
        });
      }
      if (bAll) {
        std::sort(aiKeys.begin(), aiKeys.end());
        bUnique = std::adjacent_find(aiKeys.begin(), aiKeys.end()) == aiKeys.end();
      }
    }
    if (gaxUnique.size() > 256)
      gaxUnique.clear();
    gaxUnique.push_back({pTable, sCol, iEpoch, bUnique});
    return bUnique;
  }

  // The number of distinct values of column iCol of a table (its cells as
  // the column cache holds them: a string by its characters), counted on its
  // CRW buffers: all of them up to 64K rows, else a sample of about 64K rows
  // spread over the partitions; a sample whose values are mostly distinct is
  // scaled to the table. -1 when unknown (a buffer that cannot
  // be cached, another column type). Kept per table, column and data epoch.
  // For the cost of a filter column = constant (Card_FiltPredList).
  struct DistinctCount { Table* pTable; i8 iCol; i8 iEpoch; i8 nDistinct; };
  std::vector<DistinctCount> gaxDistinct;

  i8 nColumnDistinct(Table* pTable, i8 iCol)
  {
    if (! pTable || iCol < 0 || iCol >= 64)
      return -1;
    // Several nodes: the sample is taken from the partitions of this node and the rows are
    // scaled by the nodes (rows are spread over the nodes by hash, so this node's partitions
    // are a sample of the table). It was "unknown" there, and a filter column = constant then
    // kept the default share of the rows: TPC-H Q08 on two nodes did not start from part.
    i8 nNodes = AM::GRID::nKnownNodes();
    if (nNodes < 1)
      return -1;
    i8 iEpoch = STORE::iColCacheDataEpoch();
    {
      std::lock_guard<std::mutex> oGuard(goUniqueLock);
      for (DistinctCount& x : gaxDistinct)
        if (x.pTable == pTable && x.iCol == iCol && x.iEpoch == iEpoch)
          return x.nDistinct;
    }
    Column* pColumn = pTable->pStreamDef()->pGetColumn(iCol);
    eCT eType = pColumn ? pColumn->eColumnType() : CT_UNKNOWN;
    bool bString = eType == CT_VARCHAR || eType == CT_CHAR;
    bool bFixed = eType == CT_INTEGER || eType == CT_DECIMAL || eType == CT_DATE || eType == CT_BOOLEAN;
    i8 nDistinct = -1;
    if (bString || bFixed) {
      static const i8 C_SAMPLE = 65536;
      i8 nPtns = AM::PTNMAP::nPtnsInGrid() / nNodes;   // the table partitions of this node
      std::vector<std::vector<CrwBuffer*>> vvBuf(nPtns);
      i8 nRows = 0;
      bool bOk = nPtns > 0;
      for (i8 t = 0; t < nPtns && bOk; t++) {
        TablePtn* pTablePtn = pTable->pTablePtn(t);
        if (! pTablePtn || ! pTablePtn->pCrwTablePtn()) {
          bOk = false;
          break;
        }
        pTablePtn->pCrwTablePtn()->bForEachCrwBuffer([&](CrwBuffer* pCrwBuffer) {
          i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
          if (nHeads > 0) {
            vvBuf[t].push_back(pCrwBuffer);
            nRows += nHeads;
          }
          return true;
        });
      }
      if (! pTable->bIsReplicated())
        nRows *= nNodes;
      std::unordered_set<u8> xSeen;
      i8 nSampled = 0;
      // the buffers of each partition in turn, first buffers first, until the
      // sample is full
      for (size_t b = 0; bOk && nSampled < C_SAMPLE; b++) {
        bool bAny = false;
        for (i8 t = 0; t < nPtns && bOk && nSampled < C_SAMPLE; t++) {
          if (b >= vvBuf[t].size())
            continue;
          bAny = true;
          CrwBuffer* pCrwBuffer = vvBuf[t][b];
          i8 nHeads = pCrwBuffer->pRowTray()->pNub()->nHeads();
          void* pPin = nullptr;
          const i8* ai = aColCacheColumn(pCrwBuffer, iCol, &pPin);
          if (! ai) {
            bOk = false;
            break;
          }
          for (i8 k = 0; k < nHeads; k++) {
            i8 iV = ai[k];
            u8 uH;
            if (iV == C_DATUM_NULL)
              uH = 0x9e3779b97f4a7c15ull;
            else if (bString) {
              const char* az = (const char*) iV;
              uH = (u8) std::hash<std::string_view>()(std::string_view(az, strlen(az)));
            }
            else
              uH = (u8) iV * 0x9e3779b97f4a7c15ull;
            xSeen.insert(uH);
          }
          nSampled += nHeads;
          vColCacheUnpin(pPin);
        }
        if (! bAny)
          break;
      }
      if (bOk && nSampled > 0) {
        i8 nSeen = (i8) xSeen.size();
        nDistinct = nSeen;
        // most values distinct: the column is near unique, as many as rows
        if (nSampled < nRows && nSeen * 2 > nSampled)
          nDistinct = (i8) ((d8) nSeen * (d8) nRows / (d8) nSampled);
      }
    }
    std::lock_guard<std::mutex> oGuard(goUniqueLock);
    if (gaxDistinct.size() > 256)
      gaxDistinct.clear();
    gaxDistinct.push_back({pTable, iCol, iEpoch, nDistinct});
    return nDistinct;
  }

  void vColumnKeysForget(Table* pTable)
  {
    std::lock_guard<std::mutex> oGuard(goUniqueLock);
    for (DistinctCount& x : gaxDistinct)
      if (x.pTable == pTable)
        x.pTable = nullptr;
    for (UniqueKeys& x : gaxUnique)
      if (x.pTable == pTable)
        x.pTable = nullptr;
  }
}
