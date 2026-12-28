/*============================================================================*/
/* ClangStuff.h -- CLANG stuff                                                */
/*============================================================================*/
#pragma once

// Entry Buffer
extern void* aExtern_EntBufferNextEntry(void** ppEntBuffer, void* aPrevEntry) __attribute__((weak_import));
extern i8 iExtern_ColCache(void* aDynamicT, u8 uColMask) __attribute__((weak_import));
extern void* aExtern_ColCacheJoin(i8 iBuffer, i8 iItem, u8 uColMask) __attribute__((weak_import));
extern void  vExtern_EntPayloadCreate(void* pEntWrk, i8 nPayloadBytes) __attribute__((weak_import));
extern void  vExtern_EntWrkAppendElementInt(void* pEntWrk, i8 iInt) __attribute__((weak_import));
extern void  vExtern_EntWrkAppendElementStz(void* pEntWrk, char* sValue) __attribute__((weak_import));
extern void  vExtern_EntWrkReset(void* pEntWrk) __attribute__((weak_import));

// Index
extern void* vExtern_IndexFind(void* aIndexInfo,char*,char*) __attribute__((weak_import));
extern void* vExtern_IndexNew(void* aDynamicT, i8 nNumCols, void* pColumnInfo, bool bPayload) __attribute__((weak_import));

// IndexTree
extern void* aExtern_IndexTreeAllotPayStr(void* pIndexTree, char* sStr) __attribute__((weak_import));
extern void* aExtern_IndexTreeBegin(void* pIndexTree, void** ppEntBuffer) __attribute__((weak_import));
extern void* aExtern_GbyHashFindInt(void* aIndexInfo, i8 iKey, i8 nPayloadBytes, bool* pbNew) __attribute__((weak_import));
extern void* aExtern_PLBegin(void* aIndexInfo) __attribute__((weak_import));
extern void* aExtern_PLBeginAnyOrder(void* aIndexInfo) __attribute__((weak_import));
extern void vExtern_GbyHashPrefetchInt(void* aIndexInfo, const i8* aiKeys, i8 iRow, i8 nRows) __attribute__((weak_import));
extern void* aExtern_PLNext(void* aIndexInfo, void* aPrevEntry) __attribute__((weak_import));
extern void* aExtern_HashJoinInsert(void* aIndexInfo, i8 iKey, i8 nRowBytes) __attribute__((weak_import));
extern i8 iExtern_IndexKeyHere(void* aIndexInfo) __attribute__((weak_import));
extern char* aExtern_HashJoinStr(void* aIndexInfo, const char* szStr) __attribute__((weak_import));
extern void* aExtern_HashJoinFirst(void* aIndexInfo, i8 iKey) __attribute__((weak_import));
extern void vExtern_JoinHashAttach(void* aIndexInfo) __attribute__((weak_import));
extern i8 iExtern_KeyMemo(void* aIndexInfo) __attribute__((weak_import));
extern i8 iExtern_SortKeep(void* aIndexInfo, i8 nLimit) __attribute__((weak_import));
extern void vExtern_KeyMemoSet(void* aIndexInfo, i8 iAnswer) __attribute__((weak_import));
extern unsigned char* aExtern_ColCacheJoinPred(i8 iBuffer, u8 uPredId, i8* pnRows) __attribute__((weak_import));
extern void vExtern_PotAllotRowPdsDir(void* aDynamicT, i8 iDir, byte* aMixIn, i8 iMixInLen, char** aazStrArea, i8* pnMaxStrAreaLen) __attribute__((weak_import));
extern i8 iExtern_HashJoinScanHits(void* aIndexInfo, i8 i, i8* piBuffer, void** paiHits) __attribute__((weak_import));
extern void vExtern_HashJoinScanRange(void* aIndexInfo, i8 iCol, i8 iLo, i8 iHi) __attribute__((weak_import));
extern void vExtern_HashJoinScanBloom(void* aIndexInfo, i8 iCol, i8 iCode) __attribute__((weak_import));
extern void vExtern_HashJoinRun(void* aDynamicT, void* afHandler, i8 bHelp) __attribute__((weak_import));
extern i8 iExtern_HashJoinMode(void* aIndexInfo, i8 iFlags) __attribute__((weak_import));
extern void vExtern_HashJoinNodeAttach(void* aIndexInfo, i8 nColumns, i8 iFlags) __attribute__((weak_import));
extern i8 iExtern_HashJoinScanBuffer(void* aIndexInfo, i8 i, i8* piBuffer, void** paiKeys) __attribute__((weak_import));
extern i8 iExtern_BloomAdd(i8 iKey, i8 iCode) __attribute__((weak_import));
extern i8 iExtern_BloomHas(i8 iKey, i8 iCode) __attribute__((weak_import));
extern void vExtern_RedistDonate(void* aIndexInfo, i8 iNo, i8 iPtn) __attribute__((weak_import));
extern void vExtern_RedistAttach(void* aIndexInfo, i8 iNo, i8 iPtn) __attribute__((weak_import));
extern i8 iExtern_HashJoinEntries(void* aIndexInfo) __attribute__((weak_import));
extern void* aExtern_HashJoinAll(void* aIndexInfo) __attribute__((weak_import));
extern void* aExtern_HashJoinAllNext(void* aIndexInfo, void* aRow) __attribute__((weak_import));
extern void* aExtern_HashJoinUnmarked(void* aIndexInfo, void* aRow) __attribute__((weak_import));
extern void* aExtern_IndexTreeInsertEntTop(void* aIndexTree, void* aEnt, void** aaEntBottom, i8 iTopCount, i8* piErrorCode)
__attribute__((weak_import));
extern void vExtern_IndexTreeTop(void* aDynamic, i8 iTopCol, i8 iTopCount) __attribute__((weak_import));

extern void* aExtern_IndexTreeFindEntryAsc(void* aIndexTree, void* aKey) __attribute__((weak_import));
extern void* aExtern_IndexTreeFindEntryAscDsc(void* aIndexTree, void* aKey) __attribute__((weak_import));
extern void* aExtern_IndexTreeFindInsertGenAsc(void* aDynamicT, i8 nPayloadBytes, bool* pbInsertedEntry) __attribute__((weak_import));
extern void* aExtern_IndexTreeInsertEnt(void* aIndexDef, void* aEnt, i8* piErrorCode) __attribute__((weak_import));

extern void  vExtern_IndexTreePositionGE_gen(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionGT_gen(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionLE_gen(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionLT_gen(void* aIndexInfo) __attribute__((weak_import));

extern void  vExtern_IndexTreePositionGE_int(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionGT_int(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionLE_int(void* aIndexInfo) __attribute__((weak_import));
extern void  vExtern_IndexTreePositionLT_int(void* aIndexInfo) __attribute__((weak_import));

extern void  vExtern_PotAllotRowPds(void* aDynamic, byte* aMixIn, i8 iMixInLen, char** aazStrArea, i8* pnMaxStrAreaLen) __attribute__((weak_import));
extern void* aExtern_PdsFirstRowCellArray(void* aPdsRowBuffer, void** aCurrentRow) __attribute__((weak_import));
extern void* aExtern_PdsNextRowCellArray(void* aPdsRowBuffer, void** aCurrentRow) __attribute__((weak_import));

extern void  vExtern_PotRowStrSize(void* pPot, i8 nRowStrSize) __attribute__((weak_import));

extern void* aExtern_StreamDefNew(i8 nNumCols, void* pColumnInfo) __attribute__((weak_import));

extern i8    iExtern_StrLibLike2(char* azStr, char* azRegExp) __attribute__((weak_import));
extern i8    iExtern_StrLibLike3(char* azStr, char* azRegExp, char cEsc) __attribute__((weak_import));

extern void  vExtern_TubAllotRowPds(void* aDynamic, char** aazStrArea, i8* pnMaxStrAreaLen) __attribute__((weak_import));
extern void  vExtern_TubRowStrSize(void* aDynamic, i8 nRowStrSize) __attribute__((weak_import));

/*
 * extern void  vExtern_EntWrkEntKind(void* pEntWrk, i8 bPayLoad, i8 iKeyKind) __attribute__((weak_import));
extern void  vExtern_EntWrkPayloadCreate(void* pEntWrk, i8 nPayloadBytes) __attribute__((weak_import));
extern void  vExtern_EntWrkPrint(void* pEntWrk, void* pIndexDef) __attribute__((weak_import));

extern void* aExtern_FindTable(void* aTableName) __attribute__((weak_import));
extern void* aExtern_FindIndex(void* aTable, void* aIndexName) __attribute__((weak_import));

extern void* aExtern_GetIndexDef(void* aIndex) __attribute__((weak_import));

extern void* aExtern_GetIndexTree(void* aTable, void* aIndex) __attribute__((weak_import));
extern void* aExtern_IndexTreeFindEntry(void* aIndexTree, void* aKey) __attribute__((weak_import));

extern void* aExtern_IndexDefNew(i8 nNumCols, void* pColumnInfo) __attribute__((weak_import));

extern void* aExtern_IndexTreeFindEntry_hint(void* aIndexTree, void* aKey, void* aEnt_recent) __attribute__((weak_import));

extern void  vExtern_IndexTreeNew(void* aIndexDef, i8* aiKeyKind) __attribute__((weak_import));

extern void vExtern_RunningHash(i8* piKeyHash, byte* aMixVal, i8 iSize) __attribute__((weak_import));

extern void* aExtern_PdsRowBufferCellArray(void* aPdsRowBuffer, i8 iRow) __attribute__((weak_import));

extern void* aExtern_RowBufferCellArray(void* aRowBuffer, i8 iRow) __attribute__((weak_import));
extern i8    iExtern_StrLibWordFlipBack(char* psDst, i8 iDstBufSize, char* psSrc) __attribute__((weak_import));
extern i8    iExtern_StrLibWordFlipSize(char* psSrc) __attribute__((weak_import));

//extern void vExtern_TubCreate(void* pDynamic, i8 nCols, void* pColumnInfo);

 */
/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
