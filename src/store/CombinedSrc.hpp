/*============================================================================*/
/* CombinedSrc.hpp -- Combined Source                                         */
/*============================================================================*/
#pragma once
#include <string>

#include "Tub.hpp"
#include "ePE.h"
#include "ePL.h"
#include "eEK.h"
#include "eFM.h"
#include "eKE.h"
#include "IndexDef.hpp"
#include "FunMatrix.h"
#include "OpSketch.hpp"

namespace STORE {

  static const i8 C_FLATTEN_SOURCE_V2 = C_256K; //C_SIZE_LARGE_OBJECT - C_1KB;

  class Stencil;

  //----------------------------------------------------------------------------

  class CombinedSrc : public Object {
  private:

    File* m_pFileHeader;
    File* m_pFunctionHeader;
    File* m_pFunctionFooter;
    File* m_pCommonCode;

    char m_caCode[C_FLATTEN_SOURCE_V2];
    char *m_azCodeCrs;
    i8 m_iHavingGroupsHere = 0;   // 1: this stage's group by is the last one; 2: the one of the partitions before it, its groups final (Stencil.cpp)
    i8 m_iHgBefore = -1;    // having over the groups: where its first pass goes
    i8 m_iHgInside = -1;    // and where its test goes
    i8 m_iHjKeyCol = -1;    // the hash join of the stage: the key's column of the joined table
    i8 m_iHjPairCell = -1;  // and a cell of its arriving rows the filter wants equal to
    i8 m_iHjPairCol = -1;   // this column of the joined table (vJoinEqPre)

    // must be last
    Footer m_xFooter;

  public:
    // between two consecutive stages (Stencil::eSynthesise)
    static bool bPruneTub(std::string& rsStageA, const std::string& rsStageB);
    void vJoinHashAttach(OpSketch* pOpSketch, char* azInit);
    void vKeyMemo(OpSketch* pOpSketch, char* azPosition);
    void vScanOnce(char* azHandler);
    void vJoinPred(void);
    void vAggLocals(void);
    void vJoinEqPre(void);
    void vGbyPrefetch(void);
    void vNullPasses(OpSketch* pOpSketch, char* azNullCheck);
    static bool bFilterInEos(std::string& rsStageA, const std::string& rsStageB);
    static bool bStageHelp(std::string& rsStage, const std::string& rsStageNm, bool bGby, bool bAggreg);
    void vHavingGroupsHere(i8 i) { m_iHavingGroupsHere = i; }
    void *operator new(size_t);

    void operator delete(void *);

    CombinedSrc(void);
    ~CombinedSrc(void) noexcept(false);

    void vSynthesizeCode(Stencil* pStencil, bool bFirstStage, bool bLastStage);

    char *azCode(void);

    void vPrint(void);

    void vReset(void);


  private:
    void vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, i8 iKeyColumn);
    void vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, File* pCodeFile = nullptr);
    void vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, Column* pColumn, File* pCodeFile = nullptr);
		void vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, Column* pColumnFrom, Column* pColumnTo, File* pCodeFile = nullptr);
    void vAppendCodeFragmentPL(OpSketch* pOpSketch, Stz* szFunction, Column* pColumn, i8 iPayLoad);
    void vAppendCodeFragmentKEY(OpSketch* pOpSketch, Stz* szFunction, File* pCodeFile, i8 iKeyColumn);
		void vAppendCodePLToHashCols(OpSketch* pOpSketch);
		void vAppendCodePpgCols(OpSketch* pOpSketch, Stz* szFunction);
		void vAppendCodeHashCols(OpSketch* pOpSketch);
		void vAppendCodeHashCols2(OpSketch* pOpSketch);
    void vPruneInflate(char* azStart, char* azEnd);
    void vColCacheInflate(char* azStart, char* azEnd);
    void vColCacheJoin(char* azStart, char* azEnd);
    void vVecFilter(void);
    void vGbyKeyCache(void);
    void vAppendCodeHavingGroups(void);
    bool bHavingGroupsFits(void);
    void vInsertText(char* azAt, const char* szText);
    bool bHashJoinEligible(Stencil* pStencil, i8 iOpSketch, eHK eHandler);
    static i8 iRedistMark(OpSketch* pOpSketch, const char* szMark);
    static i8 iRedistStore(OpSketch* pOpSketch);
    static i8 iRedistProbe(OpSketch* pOpSketch);
    void vRedistInit(char* azInit, const char* szLine);
    bool bRedistInit(Stencil* pStencil, OpSketch* pOpSketch, char* azInit);
    void vRedistConstraint(OpSketch* pOpSketch, char* azCode, i8 iNo);
    void vRedistInflate(char* azStart, char* azEnd, i8 iNo);
    void vAppendText(const char* szText);
    void vHashJoinMark(char* azFrom);
    void vHashJoinCount(void);
    void vAppendCodeHashJoin(OpSketch* pOpSketch, File* pOperatorFile);
    void vAppendCodeInflateCols(OpSketch* pOpSketch, Stz* szReturnPrefix, File* pCodeFile = nullptr);
    void vAppendCodeInflateInjCols(OpSketch* pOpSketch, Stz* szReturnPrefix, File* pCodeFile = nullptr);
		void vAppendCodeInflateRightCols(OpSketch* pOpSketch, Stz* szReturnPrefix, File* pCodeFile = nullptr);
    void vAppendCodeInflateRowCols(OpSketch* pOpSketch, Stz* szFunction, File* pCodeFile);
    void vAppendFileHeaders(void);
    void vAppendFunctionFooter(OpSketch* pOpSketch, eHK eHandlerKind, bool& bHasIndexInflate, bool bHasOrdAgg = false);
    void vAppendFunctionHeader(OpSketch* pOpSketch, eHK eHandlerKind, Stz* szStageNm, bool bHasIndexInflate);
    void vAppendStencilTo(OpSketch* pOpSketch);
    void vAppendCodeCopyCols(OpSketch* pOpSketch, Stz* szFunction);
		void vAppendCodeTubCols(OpSketch* pOpSketch, Stz* szFunction);
    void vAppendCodeNullRightCols(OpSketch* pOpSketch, Stz* szFunction);
    void vAppendCodePopulatePayloadCols(OpSketch* pOpSketch);
    void vAppendCodeToTubCols(OpSketch* pOpSketch);
    void vAppendCodePixCols(OpSketch* pOpSketch, bool bLastStage = false);
    void vAppendCodeIndexCols(OpSketch* pOpSketch);
    void vCloseCodeFiles(void);
    void vGenerateExprCode(TypedStack* pTypedStack, Stz* sIndent);
    bool bOpenCodeFiles(void);

    void vOperatorBegin(OpSketch* pOpSketch);

    const char* azCodeLastChar();

    Footer *aFooter(void);
  };

  CombinedSrc *_pCombinedSrc(void *aAddr);

}
/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
