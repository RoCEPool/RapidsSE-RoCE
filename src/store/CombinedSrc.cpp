
/*============================================================================*/
/* CombinedSrc.cpp -- Combined source                                         */
/*============================================================================*/

#include <climits>
#include <map>
#include <set>
#include <string>
#include <cstring>
#include <vector>
#include <sstream>
#include <atomic>
#include <ctime>
#include <unistd.h>
#include "BASE.h"

#include "Stream.hpp"
#include "StreamDef.hpp"
#include "LogicUnit.hpp"
#include "Index.hpp"
#include "SN_Dte.hpp"
#include "SN_Tme.hpp"
#include "SN_Tsp.hpp"
#include "SN_Bol.hpp"
#include "SN_Flt.hpp"
#include "SN_Bcd.hpp"
#include "CodeSynthUtils.hpp"
#include "AM.hpp"
#include "StatementCache.hpp"

// the initialisation of the join of the hash join stage made last (vAppendCodeHashJoin to its caller)
static thread_local std::string st_sHashJoinInit;

/*----------------------------------------------------------------------------*/
/*-- LifeCycle ---------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

__pCastFunction(STORE,CombinedSrc,CN_COMBINEDSRC)
__aNewFunction(CombinedSrc,CN_COMBINEDSRC)
__vDeleteFunction(CombinedSrc,CN_COMBINEDSRC)
__aFooterFunction(CombinedSrc)

/*----------------------------------------------------------------------------*/
/* constructor                                                                */
/*----------------------------------------------------------------------------*/
CombinedSrc::CombinedSrc(void)
: Object(CN_COMBINEDSRC)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

#ifdef WITH_CHECK_INITIALISED
  MemLib::vZero(m_caCode,sizeof(m_caCode),CN_COMBINEDSRC);
#endif

  m_azCodeCrs   = m_caCode;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Open the common code fragment files
  bool bOpen = bOpenCodeFiles();
  if ( ! bOpen ) {
    return;
  }

  _checkInitialised_(CN_COMBINEDSRC);
  
  _postcondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);
}


/*----------------------------------------------------------------------------*/
/* destructor                                                                 */
/*----------------------------------------------------------------------------*/
CombinedSrc::~CombinedSrc(void) noexcept(false)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  // close the files

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // Close the common code fragment files
  vCloseCodeFiles();

  delete(m_pFileHeader);
  delete(m_pFunctionHeader);
  delete(m_pFunctionFooter);
  delete(m_pCommonCode);
}

/*----------------------------------------------------------------------------*/
/*-- Static ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/*-- Public ------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* Synthesize code for the combined operators                                 */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vSynthesizeCode(Stencil* pStencil, bool bFirstStage, bool bLastStage)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  bool bOpened;
  bool bHasIndexInflate = false;
	bool bHasOrdAgg = false;
  char* azPruneStart = nullptr;   // start of a table-scan inflate whose columns may be pruned
  char* azHandlerStart = nullptr; // the table-buffer handler being made
  i8 iPruneEnd = -1;              // sketch that ends the consumers of the inflated row
  std::vector<char*> vJoinPrune;  // starts of index joins whose unread columns may be skipped
  bool bStageGbyAgg = false;      // the stage has a group by (its EOS emits the groups)
  if (bFirstStage) {
    m_iHgBefore = -1;
    m_iHgInside = -1;
  }
  std::vector<std::string> vsHashJoinStages;   // stages whose first operator is a hash join
  std::vector<std::string> vsHashJoinOuter;    // of them those whose join is a left outer one
  std::map<std::string, i8> mHashJoinColumns;  // the cells of their arriving rows
  std::map<std::string, std::string> mHashJoinInit;   // the initialisation of their join (vAppendCodeHashJoin)
  const bool bJoinPrune = ! AM::JOB::bHasTag("<optimiser_off_join_prune>"_Stz) &&
                          ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz);
  // An index (or cross) join inflates the columns of the joined table into its
  // row; every later reader in the handler names the cells it reads, so a
  // column no code of the handler names is skipped (see vPruneInflate). This
  // runs when the handler is complete, just before its footer.
  // Then (columnar index join) the columns still decoded are read from the
  // column cache of the joined buffer when it has them (vColCacheJoin); last
  // join first, as each insertion moves the code after it. Job tag
  // /optimiser_off_col_cache_join decodes every joined row.
  const bool bColCacheJoin = bJoinPrune &&
                             ! AM::JOB::bHasTag("<optimiser_off_col_cache>"_Stz) &&
                             ! AM::JOB::bHasTag("<optimiser_off_col_cache_join>"_Stz);
  std::vector<i8> vJoinRedist;    // for each of them: the number of the redistributed rows it reads, or -1
  i8 iStageRedistStore = -1;      // the stage stores redistributed rows of this number (iRedistStore)
  auto vJoinPruneFlush = [this, &vJoinPrune, &vJoinRedist, bColCacheJoin]() {
    for (char* azStart : vJoinPrune)
      vPruneInflate(azStart, m_azCodeCrs);
    for (size_t i = vJoinPrune.size(); i-- > 0; ) {
      if (vJoinRedist[i] >= 0)
        vRedistInflate(vJoinPrune[i], m_azCodeCrs, vJoinRedist[i]);
      else if (bColCacheJoin)
        vColCacheJoin(vJoinPrune[i], m_azCodeCrs);
    }
    vJoinPrune.clear();
    vJoinRedist.clear();
  };
	s32 sLabel_ordAgg;

  eHK ePreviousHandler = HK_NONE;
  eHK eCurrentHandler  = HK_NONE;

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // new the file pointers
  File* pOperatorFile = new File(this);
  File* pIndexFile    = new File(this);
  File* pInflateFile  = new File(this);
  File* pFilterFile   = new File(this);

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // append the file headers if firstStage
  if (bFirstStage)
    vAppendFileHeaders();

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // generate code for each operator
  for (i8 iOpSketch = 0; iOpSketch < pStencil->nItems(); iOpSketch++) {

    OpSketch* pOpSketch = pStencil->pGet(iOpSketch);

    eCurrentHandler = pOpSketch->m_eHandlerKind;

    switch(pOpSketch->eSketchKind()) {

      case SK_ANTIJOIN:
      case SK_SEMIJOIN: {

        bHasIndexInflate = true;
        // (the joined row is read by the join's constraint only: the columns
        // it does not name are skipped, the others come from the column cache)
        if ((bJoinPrune && ! AM::JOB::bHasTag("<optimiser_off_semi_join_prune>"_Stz)) ||
            iRedistProbe(pOpSketch) >= 0) {
          vJoinPrune.push_back(m_azCodeCrs);
          vJoinRedist.push_back(iRedistProbe(pOpSketch));
        }

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the index, indexJoin, inflate  and filter code fragments file

        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/IndexJoin.cpp"_Stz);
        RASSERT ( bOpened );

        bOpened = pInflateFile->bOpenRead("../src/store/Fragments/InflateCrw.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator begin
        vOperatorBegin(pOpSketch);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // initialize the indexJoin
        if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT) {
          char* azInit = m_azCodeCrs;
          vAppendCodeFragment(pOpSketch, "vIndexJoinIntKey"_Stz, pOperatorFile);
          if (! bRedistInit(pStencil, pOpSketch, azInit))
            vJoinHashAttach(pOpSketch, azInit);
        }
        else
          vAppendCodeFragment(pOpSketch, "vIndexJoinGenKey"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // generate expressions for null check
        if (pOpSketch->m_pNullStack->nValues()) {
            char* azNullCheck = m_azCodeCrs;
            vAppendCodeFragment(pOpSketch, "vNullCheck"_Stz);
            // NOT EXISTS: a row whose key is NULL has no match and goes on
            if (pOpSketch->m_bNullPasses)
              vNullPasses(pOpSketch, azNullCheck);
        }

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // generate expressions for populating the key
        vAppendCodeFragment(pOpSketch, "vExprStack"_Stz);
        char* azPosition = m_azCodeCrs;

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // position at lower bound
				if (pOpSketch->eSketchKind() == SK_ANTIJOIN) {
					if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
						vAppendCodeFragment(pOpSketch, "vIndexAntiJoinPosition_int"_Stz, pOperatorFile);
					else
						vAppendCodeFragment(pOpSketch, "vIndexAntiJoinPosition_gen"_Stz, pOperatorFile);
				}
				else {
					if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
					  vAppendCodeFragment(pOpSketch, "vIndexJoinPosition_int"_Stz, pOperatorFile);
					else
						vAppendCodeFragment(pOpSketch, "vIndexJoinPosition_gen"_Stz, pOperatorFile);
				}

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // dereference the join
        vAppendCodeFragment(pOpSketch, "vIndexJoinDereference"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // inflate the right table columns
        vAppendCodeInflateRightCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // generate code for the constraint
        RASSERT(pOpSketch->m_pConstraintStack->nValues());

        {
          char* azConstraint = m_azCodeCrs;
          if (pOpSketch->eSketchKind() == SK_ANTIJOIN)
            vAppendCodeFragment(pOpSketch, "iIndexAntiJoinConstraint"_Stz, pOperatorFile);
          else
            vAppendCodeFragment(pOpSketch, "iIndexSemiJoinConstraint"_Stz, pOperatorFile);
          if (iRedistProbe(pOpSketch) >= 0)
            vRedistConstraint(pOpSketch, azConstraint, iRedistProbe(pOpSketch));
        }
        if (iRedistProbe(pOpSketch) < 0)
          vKeyMemo(pOpSketch, azPosition);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the indexJoin code fragments file
        pInflateFile->vClose();
        pOperatorFile->vClose();

        break;
      }

      case SK_EOS:
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // end previous handler (by appending its footer)
				pOpSketch->m_sLabelOrdAgg = sLabel_ordAgg;
        vJoinPruneFlush();
        m_iHjPairCell = m_iHjPairCol = -1;
        vAppendFunctionFooter(pOpSketch, ePreviousHandler, bHasIndexInflate, bHasOrdAgg);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // begin new EOS handler (by appending its function header)
        vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);

        // a hash join probes now, through the row handler of the stage
        for (const std::string& sStage : vsHashJoinStages)
          if (sStage == pStencil->szStageNm()->azChar() && iStageRedistStore >= 0) {
            // (the stage stores for a join of a later stage: its rows to the registry)
            vAppendText(("  vExtern_RedistDonate(&aDynamicT->m_xIndexInfoJ[0], " +
                         std::to_string((long long) iStageRedistStore) + ", aDynamicT->m_iOpLglPtn);\n").c_str());
          }
          else if (sStage == pStencil->szStageNm()->azChar()) {
            i8 iHjFlags = (AM::JOB::bHasTag("<hash_join_walk>"_Stz) ? 1 : 0) |
                          (AM::JOB::bHasTag("<hash_join_replay>"_Stz) ? 2 : 0) |
                          (AM::JOB::bHasTag("<optimiser_off_hash_join_bloom>"_Stz) ? 4 : 0) |
                          (AM::JOB::bHasTag("<hash_join_trace>"_Stz) ? 8 : 0) |
                          (AM::JOB::bHasTag("<optimiser_off_hash_join_scan>"_Stz) ? 16 : 0) |
                          (AM::JOB::bHasTag("<optimiser_off_hash_join_scan_batch>"_Stz) ? 32 : 0) |
                          (AM::JOB::bHasTag("<optimiser_off_hash_join_sample>"_Stz) ? 128 : 0) |
                          (AM::JOB::bHasTag("<optimiser_off_hash_join_near>"_Stz) ? 256 : 0);
            const bool bOuter = std::find(vsHashJoinOuter.begin(), vsHashJoinOuter.end(), sStage) != vsHashJoinOuter.end();
            if (bOuter)
              iHjFlags |= 64;
            else if (m_iHjPairCell >= 0 && ! AM::JOB::bHasTag("<optimiser_off_hash_join_pair>"_Stz))
              iHjFlags |= (m_iHjPairCell + 1) << 16 | (m_iHjPairCol + 1) << 24;
            // (rows stored once for the node become this partition's: IndexTree.cpp, NodeJoin)
            std::string sProbe =
                "  if (aDynamicT->m_xIndexInfoJ[0].m_aHjNode) {\n" + mHashJoinInit[sStage] + "  }\n"
                "  vExtern_HashJoinNodeAttach(&aDynamicT->m_xIndexInfoJ[0], " + std::to_string((long long) mHashJoinColumns[sStage]) +
                ", " + std::to_string((long long)iHjFlags) + ");\n"
                "  if (aDynamicT->m_xIndexInfoJ[0].m_aHashJoin &&\n"
                "      (aDynamicT->m_bHashProbe = iExtern_HashJoinMode(&aDynamicT->m_xIndexInfoJ[0], " +
                std::to_string((long long)iHjFlags) + ")) != 0) {\n"
                "    vExtern_HashJoinRun(aDynamicT, (void*) iPdsRowHandler_" + sStage + ", 0);\n" +
                (bOuter ? "    // the stored rows no row was joined to\n"
                          "    if (aDynamicT->m_bHashProbe == 3 && aDynamicT->m_iErrorCode == (i8)EC_NONE) {\n"
                          "      aDynamicT->m_bHashProbe = 4;\n"
                          "      (void) iPdsRowHandler_" + sStage + "(aDynamicT);\n"
                          "    }\n" : std::string()) +
                "    aDynamicT->m_bHashProbe = 0;\n"
                "    if (aDynamicT->m_iErrorCode != (i8)EC_NONE)\n"
                "      return 0;\n"
                "  }\n";
            vAppendText(sProbe.c_str());
          }
        break;

      case SK_AGGREG:

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the aggregate code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Aggreg.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator begin
        //vOperatorBegin(pOpSketch);

				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilTo(pOpSketch);
				vAppendCodeFragment(pOpSketch, "vAggregBegin"_Stz, pOperatorFile);

        vAppendCodeFragment(pOpSketch, "vAggregInitBegin"_Stz, pOperatorFile);
        vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
        vAppendCodeFragment(pOpSketch, "iAggregInitEnd"_Stz, pOperatorFile);

        vAppendCodeFragment(pOpSketch, "vAggregColsBegin"_Stz, pOperatorFile);
        vGenerateExprCode(pOpSketch->m_pExprStack, "    "_Stz);
        vAppendCodeFragment(pOpSketch, "iAggregColsEnd"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the aggregate code fragments file
        pOperatorFile->vClose();

        break;

      case SK_FILTER:
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the filter code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Filter.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator begin
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

        //vAppendStencilTo(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vFilterBegin"_Stz, pOperatorFile);
        vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);
        vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);
        vAppendCodeFragment(pOpSketch, "vFilterEnd"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the filter code fragments file
        pOperatorFile->vClose();
        break;

      case SK_GBYAGG:
        bStageGbyAgg = true;

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the gbyagg code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/GbyAgg.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

        // create indexDef and indexTree
        vAppendCodeFragment(pOpSketch, "iGbyAggBegin"_Stz, pOperatorFile);
        vAppendCodeFragment(pOpSketch, "vIndexDefBegin"_Stz);
        vAppendCodeIndexCols(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vIndexDefContinue"_Stz);

				// populate the payload key
				vAppendCodeFragment(pOpSketch, "iResetPLKey"_Stz);
				vGenerateExprCode(pOpSketch->m_pGbyStack, "  "_Stz);
				vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);

				if ( ! pOpSketch->m_pIndexDef->bHasDescending() &&
				       pOpSketch->m_pIndexDef->eKeyKind() == KE_GENERAL) {
					vAppendCodeFragment(pOpSketch, "iGbyAggFindInsertGenAsc"_Stz, pOperatorFile);
					vAppendCodeFragment(pOpSketch, "iGbyAggGenAscBegin"_Stz, pOperatorFile);
					vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
					vAppendCodeFragment(pOpSketch, "iGbyAggGenAscEnd"_Stz, pOperatorFile);
				}
				else if ( ! pOpSketch->m_pIndexDef->bHasDescending() &&
				          pOpSketch->m_pIndexDef->eKeyKind() == KE_INT &&
				          ! AM::JOB::bHasTag("<optimiser_off_hash_gbyagg>"_Stz) &&
				          ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
					// the groups in a hash table (Fragments/GbyAgg.cpp, IndexTree.cpp)
					vAppendCodeFragment(pOpSketch, "vGbyAggHashIntKey"_Stz, pOperatorFile);
					vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
					vAppendCodeFragment(pOpSketch, "iGbyAggIntKeyEnd"_Stz, pOperatorFile);
				}
				else {

					// find the key
					if (pOpSketch->m_pIndexDef->bHasDescending())
						vAppendCodeFragment(pOpSketch, "vGbyAggFindKeyAscDsc"_Stz, pOperatorFile);
					else if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
						vAppendCodeFragment(pOpSketch, "vGbyAggFindIntKeyAsc"_Stz, pOperatorFile);
					else
						vAppendCodeFragment(pOpSketch, "vGbyAggFindKeyAsc"_Stz, pOperatorFile);

					// create the payload
					if (pOpSketch->m_nPayloadBytes)
						vAppendCodeFragment(pOpSketch, "vCreatePayLoad"_Stz);

					// insert key
					if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT) {
						vAppendCodeFragment(pOpSketch, "iIndexInsertIntKey"_Stz);
						vAppendCodeFragment(pOpSketch, "vIndexInsertContinue"_Stz);
						vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
						vAppendCodeFragment(pOpSketch, "iGbyAggIntKeyEnd"_Stz, pOperatorFile);
					}
					else {
						vAppendCodeFragment(pOpSketch, "iIndexInsertVchKey"_Stz);
						vAppendCodeFragment(pOpSketch, "vIndexInsertContinue"_Stz);
						vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
						vAppendCodeFragment(pOpSketch, "iGbyAggGenKeyEnd"_Stz, pOperatorFile);
					}
				}

        // populate the payload
        vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);
        vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the gbyAgg code fragments file
        pOperatorFile->vClose();
        break;

      case SK_ORDAGG:

				bHasOrdAgg = true;
				sLabel_ordAgg = pOpSketch->m_sLabel;

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// open the aggregate code fragments file
				bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/OrdAgg.cpp"_Stz);
				RASSERT ( bOpened );

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// operator begin
				//vOperatorBegin(pOpSketch);

				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilTo(pOpSketch);
				vAppendCodeFragment(pOpSketch, "iOrdAggBegin"_Stz, pOperatorFile);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// close the aggregate code fragments file
				pOperatorFile->vClose();

        break;

      case SK_PROJECT:

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the project code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Project.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator begin
        vOperatorBegin(pOpSketch);

        vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);
        vAppendCodeFragment(pOpSketch, "iProjectEnd"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the project code fragments file
        pOperatorFile->vClose();

        break;

			case SK_PRJPOT:

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// open the project code fragments file
				bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Project.cpp"_Stz);
				RASSERT ( bOpened );

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// operator stub
				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilTo(pOpSketch);

				vAppendCodeFragment(pOpSketch, "iPotTubBegin"_Stz);
				vAppendCodePixCols(pOpSketch);
				vAppendCodeFragment(pOpSketch, "vPotTubRowPix"_Stz);

				vAppendCodeHashCols2(pOpSketch);

				vAppendCodeFragment(pOpSketch, "iPotTubContinue_pds"_Stz);

				vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// close the project code fragments file
				pOperatorFile->vClose();

				break;

			case SK_PRJTUB:

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// open the project code fragments file
				bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Project.cpp"_Stz);
				RASSERT ( bOpened );

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// operator stub
				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilTo(pOpSketch);

				vAppendCodeFragment(pOpSketch, "iPotTubBegin"_Stz);
				vAppendCodePixCols(pOpSketch);
				vAppendCodeFragment(pOpSketch, "vPotTubRowPix"_Stz);

				vAppendCodeFragment(pOpSketch, "iPotTubContinue_pds"_Stz);

				vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// close the project code fragments file
				pOperatorFile->vClose();

				break;

      case SK_INDEXSCAN:

        bHasIndexInflate = true;

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the indexScan code fragments file
        bOpened = pIndexFile->bOpenRead("../src/store/Fragments/Index.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the index code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/IndexScan.cpp"_Stz);
        RASSERT ( bOpened );
        
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // new INDEXBUFFER handler
        azHandlerStart = m_azCodeCrs;
        vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);
        // a stream of replicated tables only: read in the first partition
        if (pOpSketch->m_bScanOnce)
          vScanOnce(azHandlerStart);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
        vAppendStencilTo(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vIndexScanBegin"_Stz, pOperatorFile);

        // No lower bound
        if (pOpSketch->m_eLowerIP == IP_NONE) {
          vAppendCodeFragment(pOpSketch, "vIndexPositionBegin"_Stz, pIndexFile);
        }
        else {
          vGenerateExprCode(pOpSketch->m_pLowerStack, "  "_Stz);
          vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);
          vAppendCodeFragment(pOpSketch, "vIndexPositionLower"_Stz, pIndexFile);
        }

        if (pOpSketch->m_eUpperIP != IP_NONE) {
          vGenerateExprCode(pOpSketch->m_pUpperStack, "  "_Stz);
          vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);
          vAppendCodeFragment(pOpSketch, "vIndexPositionUpper"_Stz, pIndexFile);
          vAppendCodeFragment(pOpSketch, "vIndexDereferenceUB"_Stz, pIndexFile);
        }
        else {
          vAppendCodeFragment(pOpSketch, "vIndexDereferenceLB"_Stz, pIndexFile);
        }

        // open the inflateCrw code fragments file
        bOpened = pInflateFile->bOpenRead("../src/store/Fragments/InflateCrw.cpp"_Stz);
        RASSERT ( bOpened );
        vAppendCodeInflateCols(pOpSketch, "L_RetT_ColIS"_Stz, pInflateFile);

        vAppendCodeFragment(pOpSketch, "vIndexReturn"_Stz, pIndexFile);

        vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the indexScan code fragments file
        pInflateFile->vClose();
        pOperatorFile->vClose();
        pIndexFile->vClose();

        break;

      case SK_INDEXJOIN:

        bHasIndexInflate = true;
        if (iRedistStore(pOpSketch) >= 0)
          iStageRedistStore = iRedistStore(pOpSketch);
        if (bJoinPrune || iRedistProbe(pOpSketch) >= 0) {
          vJoinPrune.push_back(m_azCodeCrs);
          vJoinRedist.push_back(iRedistProbe(pOpSketch));
        }

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the indexJoin code fragments file

        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/IndexJoin.cpp"_Stz);
        RASSERT ( bOpened );

        bOpened = pInflateFile->bOpenRead("../src/store/Fragments/InflateCrw.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator begin
				vOperatorBegin(pOpSketch);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // initialize with key kind
        if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT) {
          char* azInit = m_azCodeCrs;
          vAppendCodeFragment(pOpSketch, "vIndexJoinIntKey"_Stz, pOperatorFile);
          if (! bRedistInit(pStencil, pOpSketch, azInit))
            vJoinHashAttach(pOpSketch, azInit);
        }
        else
          vAppendCodeFragment(pOpSketch, "vIndexJoinGenKey"_Stz, pOperatorFile);

        if (pOpSketch->m_bCrossJoin) {

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for null check
					if (pOpSketch->m_pNullStack->nValues()) {
							vAppendCodeFragment(pOpSketch, "vNullCheck"_Stz);
					}

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for populating the key
					vAppendCodeFragment(pOpSketch, "vExprStack"_Stz);

          vAppendCodeFragment(pOpSketch, "vIndexJoinCrossPosition"_Stz, pOperatorFile);
          vAppendCodePpgCols(pOpSketch, "vCopyVchCol"_Stz);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // dereference the join
          vAppendCodeFragment(pOpSketch, "vIndexJoinDereference"_Stz, pOperatorFile);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // inflate the right tables injected columns
					//vAppendCodeInflateInjCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);
          vAppendCodeInflateCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);

          if (pOpSketch->m_pConstraintStack->nValues()) {
            char* azConstraint = m_azCodeCrs;
            vAppendCodeFragment(pOpSketch, "iIndexJoinConstraint"_Stz, pOperatorFile);
            if (iRedistProbe(pOpSketch) >= 0 && ! pOpSketch->m_bCrossJoin)
              vRedistConstraint(pOpSketch, azConstraint, iRedistProbe(pOpSketch));
          }
          else {
            vAppendCodeFragment(pOpSketch, "vIndexJoinReturn"_Stz, pOperatorFile);
          }

        }

        else if (pOpSketch->m_bLeftOuter) {

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for null check
					if (pOpSketch->m_pNullStack->nValues()) {
						vAppendCodeFragment(pOpSketch, "vIndexLeftOuterNullCheck"_Stz, pOperatorFile);
					}

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for populating the key
					vAppendCodeFragment(pOpSketch, "vExprStack"_Stz);

					char* azOuterHash = nullptr;
					if (bHashJoinEligible(pStencil, iOpSketch, eCurrentHandler)) {
						azOuterHash = m_azCodeCrs;
						vAppendCodeHashJoin(pOpSketch, pOperatorFile);
						vsHashJoinStages.push_back(pStencil->szStageNm()->azChar());
						mHashJoinColumns[pStencil->szStageNm()->azChar()] = pOpSketch->m_pStreamDefLft->nColumns();
						mHashJoinInit[pStencil->szStageNm()->azChar()] = st_sHashJoinInit;
						vsHashJoinOuter.push_back(pStencil->szStageNm()->azChar());
					}
					else if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
						vAppendCodeFragment(pOpSketch, "vIndexLeftOuterJoinPosition_int"_Stz, pOperatorFile);
					else
						vAppendCodeFragment(pOpSketch, "vIndexLeftOuterJoinPosition_gen"_Stz, pOperatorFile);

					vAppendCodePpgCols(pOpSketch, "vCopyVchCol"_Stz);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // dereference the join
          vAppendCodeFragment(pOpSketch, "vIndexJoinDereference"_Stz, pOperatorFile);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // inflate the right tables injected columns
					//vAppendCodeInflateInjCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);
          vAppendCodeInflateCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);

          if (pOpSketch->m_pConstraintStack->nValues()) {
            char* azConstraint = m_azCodeCrs;
            vAppendCodeFragment(pOpSketch, "iIndexJoinConstraint"_Stz, pOperatorFile);
            if (iRedistProbe(pOpSketch) >= 0 && ! pOpSketch->m_bCrossJoin)
              vRedistConstraint(pOpSketch, azConstraint, iRedistProbe(pOpSketch));
          }
          else {
            vAppendCodeFragment(pOpSketch, "vIndexJoinReturn"_Stz, pOperatorFile);
          }
					if (azOuterHash)
						vHashJoinMark(azOuterHash);

					vAppendCodeFragment(pOpSketch, "vIndexJoinContinueLO1"_Stz, pOperatorFile);
					vAppendCodePpgCols(pOpSketch, "vCopyVchCol"_Stz);

					vAppendCodeNullRightCols(pOpSketch, "vCopyNulls"_Stz);
					vAppendCodeFragment(pOpSketch, "vIndexJoinContinueLO2"_Stz, pOperatorFile);
        }

        else {
					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for null check
					if (pOpSketch->m_pNullStack->nValues()) {
					  vAppendCodeFragment(pOpSketch, "vNullCheck"_Stz);
					}

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// generate expressions for populating the key
					vAppendCodeFragment(pOpSketch, "vExprStack"_Stz);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // position the index (or build and probe a hash join)
          if (bHashJoinEligible(pStencil, iOpSketch, eCurrentHandler)) {
            vAppendCodeHashJoin(pOpSketch, pOperatorFile);
            vsHashJoinStages.push_back(pStencil->szStageNm()->azChar());
            mHashJoinColumns[pStencil->szStageNm()->azChar()] = pOpSketch->m_pStreamDefLft->nColumns();
            mHashJoinInit[pStencil->szStageNm()->azChar()] = st_sHashJoinInit;
          }
					else if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
            vAppendCodeFragment(pOpSketch, "vIndexJoinPosition_int"_Stz, pOperatorFile);
					else
						vAppendCodeFragment(pOpSketch, "vIndexJoinPosition_gen"_Stz, pOperatorFile);

					vAppendCodePpgCols(pOpSketch, "vCopyVchCol"_Stz);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // dereference the join
          vAppendCodeFragment(pOpSketch, "vIndexJoinDereference"_Stz, pOperatorFile);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // inflate the right tables injected columns
					//vAppendCodeInflateInjCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);
          vAppendCodeInflateCols(pOpSketch, "L_RetT_ColIJ"_Stz, pInflateFile);

          if (pOpSketch->m_pConstraintStack->nValues()) {
            char* azConstraint = m_azCodeCrs;
            vAppendCodeFragment(pOpSketch, "iIndexJoinConstraint"_Stz, pOperatorFile);
            if (iRedistProbe(pOpSketch) >= 0 && ! pOpSketch->m_bCrossJoin)
              vRedistConstraint(pOpSketch, azConstraint, iRedistProbe(pOpSketch));
          }
          else {
            vAppendCodeFragment(pOpSketch, "vIndexJoinReturn"_Stz, pOperatorFile);
          }
        }


        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the indexJoin code fragments file
        pInflateFile->vClose();
        pOperatorFile->vClose();

        break;

      case SK_INFLATE_CRW:
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the inflateCrw code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/InflateCrw.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // new CRWBUFFER handler
        azHandlerStart = m_azCodeCrs;
        vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

        // a stream of replicated tables only: read in the first partition
        if (pOpSketch->m_bScanOnce)
          vScanOnce(azHandlerStart);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // append to-stencil
        vAppendStencilTo(pOpSketch);

        // Projection pushdown into the scan (DuckDB reads only the columns a query
        // uses): when the inflated row is read only by filters and then a project
        // in this handler, columns those operators never name are skipped, not
        // inflated (see vPruneInflate).
        if (! AM::JOB::bHasTag("<optimiser_off_scan_prune>"_Stz) &&
            ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz)) {
          i8 j = iOpSketch + 1;
          while (j < pStencil->nItems() &&
                 pStencil->pGet(j)->eSketchKind() == SK_FILTER &&
                 pStencil->pGet(j)->m_eHandlerKind == eCurrentHandler)
            j++;
          if (j < pStencil->nItems() &&
              pStencil->pGet(j)->eSketchKind() == SK_PROJECT &&
              pStencil->pGet(j)->m_eHandlerKind == eCurrentHandler) {
            azPruneStart = m_azCodeCrs;
            iPruneEnd = j;
          }
          // An aggregation without GROUP BY right behind the scan (count(*) of a
          // table): it reads the cells it names and nothing else, so the columns
          // it does not name are skipped as well. Without this a count(*) asked
          // the column cache for every column of the table (16 for lineitem:
          // 0.9 GB per scale factor decoded to count rows). Job tag
          // /optimiser_off_scan_prune_agg keeps the scan as it was.
          else if (j < pStencil->nItems() &&
                   pStencil->pGet(j)->eSketchKind() == SK_AGGREG &&
                   pStencil->pGet(j)->m_eHandlerKind == eCurrentHandler &&
                   ! AM::JOB::bHasTag("<optimiser_off_scan_prune_agg>"_Stz)) {
            azPruneStart = m_azCodeCrs;
            iPruneEnd = j;
          }
        }
        {
          char* azInflateStart = m_azCodeCrs;
          vAppendCodeFragment(pOpSketch, "vInflateCrwBegin"_Stz, pOperatorFile);
          vAppendCodeInflateCols(pOpSketch, "L_RetT_ColT"_Stz, pOperatorFile);
          vAppendCodeFragment(pOpSketch, "vInflateCrwReturn"_Stz, pOperatorFile);
          // a scan whose columns are not pruned (no filter and project behind
          // it, e.g. a GROUP BY right after the scan) reads all of them: the
          // column cache serves them now; a pruned scan is served after pruning
          if (! azPruneStart &&
              ! AM::JOB::bHasTag("<optimiser_off_col_cache>"_Stz) &&
              ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
            vColCacheInflate(azInflateStart, m_azCodeCrs);
        }

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the inflateCrw code fragments file
        pOperatorFile->vClose();
        break;

      case SK_INFLATE_ROW:

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// open the inflateRow code fragments file
				bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/InflateRow.cpp"_Stz);
				RASSERT ( bOpened );

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// new ROWBUFFER handler
				vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// operator stub
				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// append to stencil
				vAppendStencilTo(pOpSketch);

				vAppendCodeFragment(pOpSketch, "vInflatePdsRowBegin"_Stz, pOperatorFile);
				//vAppendCodeInflateRowCols(pOpSketch, "vInflatePdsRowCol"_Stz, pOperatorFile);
        vAppendCodeFragment(pOpSketch, "vInflateRowReturn"_Stz, pOperatorFile);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// close the inflateRow code fragments file
				pOperatorFile->vClose();

        break;

      case SK_LIMIT:
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // open the limit code fragments file
        bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/Limit.cpp"_Stz);
        RASSERT ( bOpened );

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
        vAppendStencilTo(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vLimit"_Stz, pOperatorFile);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // close the inflateRow code fragments file
        pOperatorFile->vClose();

        break;

      case SK_SORT:
      case SK_TOP:
#ifdef TOP_FULLBUFFER
        // Apply an optimisation where we can send the pdsBuffer as is to the indexTreeTop function
        if (pOpSketch->eSketchKind() == SK_TOP && pOpSketch->m_iOperatorNo == 1) {
          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // new ROWBUFFER handler
          vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);

          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // operator stub
          vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

          vAppendCodeFragment(pOpSketch, "vIndexDefBegin"_Stz);
          vAppendCodeIndexCols(pOpSketch);
          vAppendCodeFragment(pOpSketch, "vIndexDefContinue"_Stz);
          vAppendCodeFragment(pOpSketch, "vIndexTreeTop"_Stz);
          break;
        }
#endif
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

        vAppendCodeFragment(pOpSketch, "iSortBegin"_Stz);
        vAppendCodeFragment(pOpSketch, "iResetPLKey"_Stz);
        vAppendCodeFragment(pOpSketch, "vIndexDefBegin"_Stz);
        vAppendCodeIndexCols(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vIndexDefContinue"_Stz);
        vGenerateExprCode(pOpSketch->m_pExprStack, "  "_Stz);
        vAppendCodeFragment(pOpSketch, "vExprCheck"_Stz);
        if (pOpSketch->m_nSortKeep > 0 && ! pOpSketch->m_sLabelLoop.bSame(""_Stz)) {
          std::string sKeep = "  // rows behind the limit (IndexTree.cpp, SortKeep)\n"
              "  if (! iExtern_SortKeep(&aDynamicT->m_xIndexInfoPL[" + std::to_string((long long) pOpSketch->m_iDupOpNo) + "], " +
              std::to_string((long long) pOpSketch->m_nSortKeep) + " - aDynamicT->m_iLimitRows))\n    goto " + pOpSketch->m_sLabelLoop.azChar() + ";\n";
          vAppendText(sKeep.c_str());
        }

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // create the pay load
        if (pOpSketch->m_nPayloadBytes)
          vAppendCodeFragment(pOpSketch, "vCreatePayLoad"_Stz);

        if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT) {
          vAppendCodeFragment(pOpSketch, "iIndexInsertIntKey"_Stz);
        }
        else {
          vAppendCodeFragment(pOpSketch, "iIndexInsertVchKey"_Stz);
        }
        vAppendCodePopulatePayloadCols(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vCloseBraces"_Stz);
        break;

      case SK_STREAMDEF:

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // end previous handler function
				vJoinPruneFlush();
        vAppendFunctionFooter(pOpSketch, ePreviousHandler, bHasIndexInflate, bHasOrdAgg);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // begin new StreamDef handler function
        vAppendFunctionHeader(pOpSketch, eCurrentHandler, pStencil->szStageNm(), bHasIndexInflate);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // StreamDefOut generation
        vAppendCodeFragment(pOpSketch, "iStreamDefBegin"_Stz);
        vAppendCodePixCols(pOpSketch, bLastStage );
        vAppendCodeFragment(pOpSketch, "vStreamDefEnd"_Stz);
        break;

      case SK_TUB:
      case SK_POT:

#ifdef WITH_ROWBUFFER
        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // operator stub
        vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilFrom(pOpSketch);
        vAppendStencilTo(pOpSketch);

        vAppendCodeFragment(pOpSketch, "iPotTubBegin"_Stz);
        vAppendCodePixCols(pOpSketch);
        vAppendCodeFragment(pOpSketch, "vPotTubRowPix"_Stz);

        // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
        // POT/TUB in EOS handler
        if (pOpSketch->m_eHandlerKind == HK_EOS) {
          if (pOpSketch->m_eStencilFrom == SR_PL) {

            // (the groups of the last group by may be filtered: <havingGroups>)
            bool bHg = bStageGbyAgg && m_iHavingGroupsHere && bHavingGroupsFits() && pOpSketch->m_pIndexDef->eKeyKind() == KE_INT &&
                       AM::JOB::bHasTag("<havingGroups>"_Stz);
            if (bHg)
              m_iHgBefore = m_azCodeCrs - m_caCode;
            if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
              vAppendCodeFragment(pOpSketch, "vEosPLIntKeyTraversal"_Stz);
            else
              vAppendCodeFragment(pOpSketch, "vEosPLGenKeyTraversal"_Stz);
            if (bHg)
              m_iHgInside = m_azCodeCrs - m_caCode;

						// generate code for the hash value
						if (pOpSketch->eSketchKind() == SK_POT)
							vAppendCodePLToHashCols(pOpSketch);

            if ( ! pOpSketch->m_sLimitExpr.bSame(""_Stz)) {
              vAppendCodeFragment(pOpSketch, "vEosPotTubLimit"_Stz);
            }

            vAppendCodeFragment(pOpSketch, "iEosPLPotTub"_Stz);
            vAppendCodeToTubCols(pOpSketch);
            vAppendCodeFragment(pOpSketch, "vEosPLPotTubEnd"_Stz);
          }
          else {
            vAppendCodeFragment(pOpSketch, "iEosPotTubBegin"_Stz);
            vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
            vAppendCodeFragment(pOpSketch, "iEosPotTubBody"_Stz);
						vAppendCodeTubCols(pOpSketch, "vPotTubVchCol"_Stz);
          }

        }
        else {
          // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
          // POT/TUB in CRW/ROW/INDEX handler

					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// does the tub have an ordAgg constraint to apply ?
					if (pOpSketch->m_pConstraintStack->nValues()) {
						// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
						// open the ordAgg code fragments file
						bOpened = pOperatorFile->bOpenRead("../src/store/Fragments/OrdAgg.cpp"_Stz);
						RASSERT ( bOpened );

						pOpSketch->m_sLabelOrdAgg = sLabel_ordAgg;
						vAppendCodeFragment(pOpSketch, "iOrdAggConstraint"_Stz, pOperatorFile);

						// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
						// close the ordAgg code fragments file
						pOperatorFile->vClose();
					}

          // generate code for the hash value
          if (pOpSketch->eSketchKind() == SK_POT)
						vAppendCodeHashCols(pOpSketch);

          vAppendCodeFragment(pOpSketch, "iPotTubContinue"_Stz);
          vAppendCodeTubCols(pOpSketch, "vPotTubVchCol"_Stz);
        }
        break;

#endif

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// operator stub
				vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
				vAppendStencilTo(pOpSketch);

				vAppendCodeFragment(pOpSketch, "iPotTubBegin"_Stz);
				vAppendCodePixCols(pOpSketch);
				vAppendCodeFragment(pOpSketch, "vPotTubRowPix"_Stz);

				// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
				// POT/TUB in EOS handler
				if (pOpSketch->m_eHandlerKind == HK_EOS) {
					if (pOpSketch->m_eStencilFrom == SR_PL) {

            // (the groups of the last group by may be filtered: <havingGroups>)
            bool bHg = bStageGbyAgg && m_iHavingGroupsHere && bHavingGroupsFits() && pOpSketch->m_pIndexDef->eKeyKind() == KE_INT &&
                       AM::JOB::bHasTag("<havingGroups>"_Stz);
            if (bHg)
              m_iHgBefore = m_azCodeCrs - m_caCode;
						if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT)
							vAppendCodeFragment(pOpSketch, "vEosPLIntKeyTraversal"_Stz);
						else
							vAppendCodeFragment(pOpSketch, "vEosPLGenKeyTraversal"_Stz);
            if (bHg)
              m_iHgInside = m_azCodeCrs - m_caCode;

						// generate code for the hash value
						if (pOpSketch->eSketchKind() == SK_POT)
							vAppendCodePLToHashCols(pOpSketch);

						if ( ! pOpSketch->m_sLimitExpr.bSame(""_Stz)) {
							vAppendCodeFragment(pOpSketch, "vEosPotTubLimit"_Stz);
						}

						vAppendCodeFragment(pOpSketch, "iEosPLPotTub_pds"_Stz);
						vAppendCodeToTubCols(pOpSketch);
						vAppendCodeFragment(pOpSketch, "vEosPLPotTubEnd"_Stz);
					}
					else {
						vAppendCodeFragment(pOpSketch, "iEosPotTubBegin"_Stz);
						vGenerateExprCode(pOpSketch->m_pInitStack, "    "_Stz);
						vAppendCodeFragment(pOpSketch, "iEosPotTubBody_pds"_Stz);
						vAppendCodeTubCols(pOpSketch, "vPotTubVchCol"_Stz);
					}

				}
				else {
					// - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
					// POT/TUB in CRW/ROW/INDEX handler

					// generate code for the hash value
					if (pOpSketch->eSketchKind() == SK_POT)
						vAppendCodeHashCols(pOpSketch);

					vAppendCodeFragment(pOpSketch, "iPotTubContinue_pds"_Stz);
					vAppendCodeTubCols(pOpSketch, "vPotTubVchCol"_Stz);
				}
				break;

      default:
        NEVER_REACH
    }

    if (iOpSketch == iPruneEnd) {
      vPruneInflate(azPruneStart, m_azCodeCrs);
      // Columnar scan (doc/design/columnar-scan.md): read the cells from the
      // column cache of the buffer. Job tag /optimiser_off_col_cache decodes
      // the rows as before.
      if (! AM::JOB::bHasTag("<optimiser_off_col_cache>"_Stz) &&
          ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
        vColCacheInflate(azPruneStart, m_azCodeCrs);
      azPruneStart = nullptr;
      iPruneEnd = -1;
    }

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // save previous handler
    ePreviousHandler = eCurrentHandler;
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // end StreamDef handler
  RASSERT(eCurrentHandler == HK_STREAMDEF);
  vJoinPruneFlush();
  vAppendFunctionFooter(nullptr, eCurrentHandler, bHasIndexInflate);

  if (m_iHgInside >= 0)
    vAppendCodeHavingGroups();

  // The expression stack of a handler is an array of the handler
  // (vFLAT_FunctionLocals.h) and no longer the one of Dynamic_T: only
  // generated code uses it, a handler leaves it empty, and the C compiler can
  // keep a stack that nothing else points to in registers, where every push
  // to the shared one was a store that might change any other field read
  // through aDynamicT. Same length, in place (the code is found by offsets).
  if (! AM::JOB::bHasTag("<optimiser_off_local_stack>"_Stz)) {
    static const char szShared[] = "aDynamicT->m_aW[0]";
    static const char szLocal[]  = "aLocalW[0]        ";
    for (char* a = strstr(m_caCode, szShared); a; a = strstr(a, szShared))
      memcpy(a, szLocal, sizeof(szLocal) - 1);
  }

  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
  // delete the code file pointers
  delete pOperatorFile;
  delete pIndexFile;
  delete pInflateFile;
  delete pFilterFile;
}

/*----------------------------------------------------------------------------*/
/* HAVING over the groups kept in memory (job tag <havingGroups>, set by the  */
/* SQL compiler: Steps_SqlCompiler.cpp, bRewriteHavingGroups). At the end of  */
/* the input of the last group by (at the origin) all the groups are in its  */
/* payload: a first pass over them aggregates one DECIMAL payload column (sum */
/* or max), and the pass that emits the groups skips those whose value * den  */
/* does not compare as asked with that aggregate * num.                       */
/* <havingGroups> = <sum|max>.<payload column>.<gt|ge|lt|le|eq>.<num>.<den>   */
/*----------------------------------------------------------------------------*/
bool CombinedSrc::bHavingGroupsFits(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (2 != m_iHavingGroupsHere)
    return true;
  if (! AM::JOB::bHasTag("<havingGroups>"_Stz))
    return false;
  std::string s(AM::JOB::szTagValue("<havingGroups>"_Stz)->azChar());
  return 0 == s.compare(0, 4, "max.") && s.find('-') == std::string::npos &&
         (s.find(".eq.") != std::string::npos || s.find(".ge.") != std::string::npos || s.find(".gt.") != std::string::npos);
}

void CombinedSrc::vAppendCodeHavingGroups(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  std::string sSpec(AM::JOB::szTagValue("<havingGroups>"_Stz)->azChar());
  std::vector<std::string> as;
  for (size_t p = 0, e; p <= sSpec.size(); p = e + 1) {
    e = sSpec.find('.', p);
    if (e == std::string::npos) e = sSpec.size();
    as.push_back(sSpec.substr(p, e - p));
  }
  RASSERT(as.size() == 5);
  std::string sFn = as[0], sIdx = as[1], sCmp = as[2];
  std::string sNum = std::to_string(std::stoll(as[3])), sDen = std::to_string(std::stoll(as[4]));
  std::string sOp = sCmp == "gt" ? ">" : sCmp == "ge" ? ">=" : sCmp == "lt" ? "<" : sCmp == "le" ? "<=" : "==";
  RASSERT(sFn == "sum" || sFn == "max");

  // In a partition, whose groups are final, before the origin does this over
  // the groups of all of them (m_iHavingGroupsHere 2, bHavingGroupsFits: max,
  // and =, > or >= a share of it that is not negative): the largest of all is
  // at least the largest here, so a group below the share of the one here
  // cannot pass there. The largest here goes too, whatever the share: the
  // origin needs it for its max. TPC-H Q15 at SF100 on 48 partitions: the
  // origin merged 1,000,000 final groups in one thread, 160 of 550 ms, for
  // the one supplier with the largest revenue.
  std::string sKeep = "xV * (__int128)" + sDen + " " + sOp + " xA * (__int128)" + sNum;
  if (2 == m_iHavingGroupsHere)
    sKeep = "xV == xA || xV * (__int128)" + sDen + " >= xA * (__int128)" + sNum;

  std::string sInside =
    "    // having over the groups: skip a group that does not pass\n"
    "    {\n"
    "      union Bcd_T xHgV;\n"
    "      xHgV.m_iAsI8 = aDynamicT->m_aiPayload[" + sIdx + "];\n"
    "      bool bHgKeep = false;\n"
    "      if (bHgAny && xHgV.m_iAsI8 != C_DATUM_NULL) {\n"
    "        __int128 xV = xHgV.m_iMantissa, xA = xHgAgg;\n"
    "        int iSV = xHgV.m_iScale, iSA = iHgScale;\n"
    "        while (iSV < iSA) { xV *= 10; iSV++; }\n"
    "        while (iSA < iSV) { xA *= 10; iSA++; }\n"
    "        bHgKeep = " + sKeep + ";\n"
    "      }\n"
    "      if ( ! bHgKeep) {\n"
    "        aDynamicT->m_xIndexInfoPL[0].m_aEntInt = (struct Ent_int*)aExtern_PLNext(\n"
    "            &aDynamicT->m_xIndexInfoPL[0], aDynamicT->m_xIndexInfoPL[0].m_aEntInt);\n"
    "        continue;\n"
    "      }\n"
    "    }\n";
  std::string sAccum = sFn == "sum" ? "      xHgAgg += xV;\n"
                                    : "      if ( ! bHgAny || xV > xHgAgg) xHgAgg = xV;\n";
  std::string sBefore =
    "  // having over the groups: first pass, the " + sFn + " of payload column " + sIdx + "\n"
    "  __int128 xHgAgg = 0;\n"
    "  int iHgScale = 0;\n"
    "  bool bHgAny = false;\n"
    "  for (void* aHgEnt = aExtern_PLBegin(&aDynamicT->m_xIndexInfoPL[0]); aHgEnt;\n"
    "       aHgEnt = aExtern_PLNext(&aDynamicT->m_xIndexInfoPL[0], aHgEnt)) {\n"
    "    union Bcd_T xHgV;\n"
    "    xHgV.m_iAsI8 = ((i8*)((char*)aHgEnt + sizeof(struct Ent_int) + 8))[" + sIdx + "];\n"
    "    if (xHgV.m_iAsI8 == C_DATUM_NULL)\n"
    "      continue;\n"
    "    {\n"
    "      __int128 xV = xHgV.m_iMantissa;\n"
    "      int iSV = xHgV.m_iScale;\n"
    "      while (iHgScale < iSV) { xHgAgg *= 10; iHgScale++; }\n"
    "      while (iSV < iHgScale) { xV *= 10; iSV++; }\n" + sAccum +
    "      bHgAny = true;\n"
    "    }\n"
    "  }\n";
  vInsertText(m_caCode + m_iHgInside, sInside.c_str());
  vInsertText(m_caCode + m_iHgBefore, sBefore.c_str());
  m_iHgBefore = m_iHgInside = -1;
}

/*----------------------------------------------------------------------------*/
/* Hash join (DuckDB's build and probe) in place of an index join. The rows   */
/* of the stage's input are stored by key as they arrive (build); at the end  */
/* of the input the EOS handler calls the row handler again to probe: it     */
/* walks the joined table's index once in key order and joins each entry     */
/* with the stored rows of its key, instead of descending the index for every */
/* arriving row (about 1 us each for a large table). For now only an inner    */
/* join on one integer key that is the first operator of a row handler, and   */
/* only with job tag /hash_join.                                              */
/*----------------------------------------------------------------------------*/

bool CombinedSrc::bHashJoinEligible(Stencil* pStencil, i8 iOpSketch, eHK eHandler)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  OpSketch* pOpSketch = pStencil->pGet(iOpSketch);
  // a join on redistributed rows looks each arriving row up; the stage that
  // stores them is a hash join that never probes, whatever the tags say
  if (iRedistProbe(pOpSketch) >= 0)
    return false;
  if (iRedistStore(pOpSketch) < 0 &&
      (AM::JOB::bHasTag("<optimiser_off_hash_join>"_Stz) ||
       AM::JOB::bHasTag("<optimiser_off_all>"_Stz)))
    return false;
  if (pOpSketch->m_bCrossJoin || pOpSketch->m_iDupOpNo != 0 ||
      pOpSketch->m_pIndexDef->eKeyKind() != KE_INT)
    return false;
  // A left outer join: the scan marks the stored rows it has joined, and those
  // left without a mark come out with NULLs at the end. TPC-H Q13 at SF100
  // looked the 150 million orders of 15 million customers up one by one, each
  // in another place of the table: 107 CPU seconds, the largest stage of the
  // query. Here orders is read once, in storage order.
  // Job tag /optimiser_off_hash_join_outer: an index join.
  if (pOpSketch->m_bLeftOuter &&
      (AM::JOB::bHasTag("<optimiser_off_hash_join_outer>"_Stz) || pOpSketch->m_eLowerIP != IP_GE ||
       pOpSketch->m_pIndexDef->nColumns() != 1))
    return false;
  // (only with a GROUP BY next, which may let the scan count: vHashJoinCount.
  // Without that, rows that look their group up one by one lose what the scan
  // wins, and an index join with a join hash is faster.)
  if (pOpSketch->m_bLeftOuter) {
    i8 j = iOpSketch + 1;
    while (j < pStencil->nItems() && pStencil->pGet(j)->eSketchKind() == SK_PROJECT)
      j++;
    if (j >= pStencil->nItems() || pStencil->pGet(j)->eSketchKind() != SK_GBYAGG)
      return false;
  }
  if (eHandler != HK_PDSROWBUFFER && eHandler != HK_PDSROWBUFFER_FULL)
    return false;
  if (iOpSketch == 0 || pStencil->pGet(iOpSketch - 1)->eSketchKind() != SK_INFLATE_ROW)
    return false;
  // the joined rows come out in another order (stored rows at the end, in
  // key order): not behind an operator that needs the arriving order, nor a
  // second join of the same handler
  for (i8 j = iOpSketch + 1; j < pStencil->nItems(); j++) {
    eSK eKind = pStencil->pGet(j)->eSketchKind();
    if (eKind == SK_ORDAGG || eKind == SK_TOP || eKind == SK_LIMIT || eKind == SK_SORT ||
        eKind == SK_INDEXJOIN || eKind == SK_SEMIJOIN || eKind == SK_ANTIJOIN)
      return false;
  }
  return true;
}

// a left outer hash join: a stored row that has been joined is marked (the low
// bit of its link to the next stored row, which the scan does not read;
// several threads may do it, aExtern_HashJoinUnmarked)
void CombinedSrc::vHashJoinMark(char* azFrom)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  std::string sCode(azFrom, m_azCodeCrs - azFrom);
  static const std::string sJoined = "aDynamicT->m_iJoinedRows++;\n";
  size_t p = sCode.find(sJoined);
  RASSERT(p != std::string::npos && sCode.find(sJoined, p + 1) == std::string::npos);
  sCode.insert(p + sJoined.size(),
               "  if (aDynamicT->m_bHashProbe == 3 && ! (__atomic_load_n((u8*)(hjNode + 8), __ATOMIC_RELAXED) & 1))\n"
               "    (void) __atomic_fetch_or((u8*)(hjNode + 8), 1, __ATOMIC_RELAXED);\n");
  m_azCodeCrs = azFrom;
  *m_azCodeCrs = '\0';
  vAppendText(sCode.c_str());
}

// A left outer hash join and behind it a GROUP BY of arriving columns with one
// COUNT of a column of the joined table (TPC-H Q13: the orders of each
// customer): every joined row looked its group up, another place of a large
// table each time, and helper threads made groups of their own that had to be
// merged. Here the scan counts in the stored row; at the end each stored row
// makes its group and gives it the count. The rows a scan did not join are
// those with a count of 0, so no mark is needed.
// Only when nothing but a projection is between the two.
// Job tag /optimiser_off_hash_join_count: not.
void CombinedSrc::vHashJoinCount(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_hash_join_count>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;
  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if (strncmp(a, "int iPdsRowHandler_", 19) == 0 && a[-1] == '\n') {
      azHandler = a;
      break;
    }
  if (! azHandler || m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);
  auto pOnly = [&sCode](const std::string& s) {      // the one place of s, or npos
    size_t p = sCode.find(s);
    return p != std::string::npos && sCode.find(s, p + 1) == std::string::npos ? p : std::string::npos;
  };
  if (sCode.find("  L_HJNullFirst") == std::string::npos || sCode.find("  L_Filter_") != std::string::npos)
    return;
  // the mark (vHashJoinMark)
  static const std::string sMark = "  if (aDynamicT->m_bHashProbe == 3 && ! (__atomic_load_n((u8*)(hjNode + 8), __ATOMIC_RELAXED) & 1))\n"
                                   "    (void) __atomic_fetch_or((u8*)(hjNode + 8), 1, __ATOMIC_RELAXED);\n";
  size_t pMark = pOnly(sMark);
  // the count, alone
  static const std::string sInc = "  _PSH_COL(aiAggPl[0])\n  _INC_IFNOTNULL(iAggErr)\n  _ASSIGN(aiAggPl[0])\n",
                           sEnd = "  aDynamicT->m_iErrorCode = iAggErr;\n  }\n",
                           sKeyAt = "  // populate the payload key\n",
                           sSize = ", sizeof(struct SR_IT_0));\n    memcpy(";
  size_t pInc = pOnly(sInc), pEnd = pOnly(sEnd), pKeyAt = pOnly(sKeyAt), pSize = pOnly(sSize);
  if (pMark == std::string::npos || pInc == std::string::npos || pEnd == std::string::npos || pKeyAt == std::string::npos ||
      pSize == std::string::npos || pEnd < pInc || pKeyAt > pInc || pMark > pKeyAt ||
      sCode.find("aiAggPl[1]") != std::string::npos || sCode.find("_ASSIGN(aiAggPl[0])", pInc + sInc.size()) != std::string::npos)
    return;
  auto sPushBefore = [&sCode](size_t p) {            // the cell pushed in the line before p
    size_t q = sCode.rfind('\n', p - 2);
    std::string s = sCode.substr(q + 1, p - q - 2);
    static const std::string sPsh = "  _PSH_COL(pSR_", sEnd1 = ".m_iAsI8)";
    if (s.compare(0, sPsh.size(), sPsh) != 0 || s.size() < sPsh.size() + sEnd1.size() ||
        s.compare(s.size() - sEnd1.size(), sEnd1.size(), sEnd1) != 0)
      return std::string();
    return s.substr(11, s.size() - 12);
  };
  std::string sCount = sPushBefore(pInc);
  if (sCount.empty() || sCode.find("_PSH_", sCode.rfind("i8* aiAggPl", pInc)) != sCode.rfind("_PSH_COL(", pInc - 1))
    return;
  // each key cell comes from the arriving row, through the projection
  auto sFrom = [&sCode, &sPushBefore](std::string sCell) {
    for (int n = 0; n < 3 && sCell.compare(0, 9, "pSR_IT_0-") != 0; n++) {
      size_t pPop = sCode.find("  _ASSIGN(" + sCell + ")\n");
      if (pPop != std::string::npos) {
        sCell = sPushBefore(pPop);
        if (sCell.empty())
          return sCell;
        continue;
      }
      size_t p = sCode.find("  " + sCell + " = pSR_");
      if (p == std::string::npos)
        return std::string();
      p += sCell.size() + 5;
      sCell = sCode.substr(p, sCode.find(';', p) - p);
    }
    return sCell;
  };
  static const std::string sKey = "_ASSIGN(*(i8*)aDynamicT->m_xIndexInfoPL[0].m_aEntKey)\n";
  size_t pKey = pOnly("  " + sKey);
  if (pKey == std::string::npos || pKey < pKeyAt || pKey > pInc)
    return;
  std::string sKeyCell = sFrom(sPushBefore(pKey));
  if (sKeyCell.compare(0, 9, "pSR_IT_0-") != 0 || sFrom(sCount).compare(0, 9, "pSR_IT_0-") == 0)
    return;
  size_t pNext = sCode.find("\n  L_AdvanceNextRowJ_");
  if (pNext == std::string::npos)
    return;
  const std::string sNext = "goto " + sCode.substr(pNext + 3, sCode.find(':', pNext) - pNext - 3) + ";";

  // (from the last to the first)
  sCode.insert(pEnd + sEnd.size() - 4,
               "  // the rows the scan counted (CombinedSrc::vHashJoinCount)\n"
               "  if (aDynamicT->m_bHashProbe == 4 && *(i8*)(hjNode + 24 + sizeof(struct SR_IT_0)) != 0)\n"
               "    aiAggPl[0] = (aiAggPl[0] == C_DATUM_NULL ? 0 : aiAggPl[0]) + *(i8*)(hjNode + 24 + sizeof(struct SR_IT_0));\n");
  sCode.insert(pKeyAt,
               "  // counted in the stored row (CombinedSrc::vHashJoinCount)\n"
               "  if (aDynamicT->m_bHashProbe == 3) {\n"
               "    if (" + sCount + " != C_DATUM_NULL)\n"
               "      (void) __atomic_fetch_add((i8*)(hjNode + 24 + sizeof(struct SR_IT_0)), 1, __ATOMIC_RELAXED);\n"
               "    " + sNext + "\n  }\n");
  sCode.replace(pMark, sMark.size(), "");
  sCode.replace(pSize, sSize.size(), ", sizeof(struct SR_IT_0) + 8);\n    *(i8*)(aHjRow + sizeof(struct SR_IT_0)) = 0;\n    memcpy(");
  // (counted by the scan, whatever the join hash: idle threads help with it,
  // not with the rows that arrive)
  static const std::string sDirect = "    if (aDynamicT->m_xIndexInfoJ[0].m_aJoinHash)\n      goto L_HJPosition";
  size_t pDirect = sCode.find(sDirect);
  if (pDirect != std::string::npos)
    sCode.replace(pDirect, sDirect.size(), "    if (0)\n      goto L_HJPosition");

  m_azCodeCrs = azHandler;
  *m_azCodeCrs = '\0';
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.c_str());
}

// Redistributed joins (doc/design/stream-join.md, IndexTree.cpp
// vExtern_RedistDonate). A stage whose arriving rows have a column named
// RD_KEY_<letter> stores them: its index join is a hash join that only
// stores. The join that reads them carries REDIST_<letter> in its expression
// (OpSketch::m_iRedistProbe); a column named RD_PROBE_<letter> in its arriving
// rows does the same in a pipeline written by hand.
// (a column of the arriving row whose name ends in szMark and a letter A to H: its number)
i8 CombinedSrc::iRedistMark(OpSketch* pOpSketch, const char* szMark)
{
  if (! pOpSketch->m_pStreamDefLft)
    return -1;
  size_t nMark = strlen(szMark);
  for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefLft->nColumns(); i_Col++) {
    const char* azNm = (const char*) pOpSketch->m_pStreamDefLft->pGetColumn(i_Col)->szColNm()->azChar();
    size_t n = strlen(azNm);
    if (n > nMark && strncasecmp(azNm + n - nMark - 1, szMark, nMark) == 0) {
      char c = azNm[n - 1] >= 'a' ? azNm[n - 1] - 'a' : azNm[n - 1] - 'A';
      if (c >= 0 && c < 8)
        return c;
    }
  }
  return -1;
}

i8 CombinedSrc::iRedistStore(OpSketch* pOpSketch)
{
  return pOpSketch->eSketchKind() == SK_INDEXJOIN && pOpSketch->m_iDupOpNo == 0 ? iRedistMark(pOpSketch, "RD_KEY_") : -1;
}

i8 CombinedSrc::iRedistProbe(OpSketch* pOpSketch)
{
  return pOpSketch->m_iRedistProbe >= 0 ? pOpSketch->m_iRedistProbe : iRedistMark(pOpSketch, "RD_PROBE_");
}

// a line behind the lookup of the index in a join's initialisation (from
// azInit); %I in it is the index info of the join
void CombinedSrc::vRedistInit(char* azInit, const char* szLine)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  char* azFind = strstr(azInit, "m_fp_vExtern_IndexFind(&");
  RASSERT(azFind);
  char* azInfo = azFind + strlen("m_fp_vExtern_IndexFind(");
  char* azComma = strchr(azInfo, ',');
  char* azEol = strchr(azFind, '\n');
  RASSERT(azComma && azEol && azComma < azEol);
  std::string sInfo(azInfo, azComma - azInfo);
  std::string sLine(szLine);
  for (size_t p; (p = sLine.find("%I")) != std::string::npos; )
    sLine.replace(p, 2, sInfo);
  vInsertText(azEol + 1, sLine.c_str());
}

// the initialisation of a join that stores or reads redistributed rows; false: neither
bool CombinedSrc::bRedistInit(Stencil* pStencil, OpSketch* pOpSketch, char* azInit)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  i8 iProbe = iRedistProbe(pOpSketch);
  if (iProbe >= 0) {
    vRedistInit(azInit, ("    vExtern_RedistAttach(%I, " + std::to_string((long long) iProbe) +
                         ", aDynamicT->m_iOpLglPtn);\n").c_str());
    return true;
  }
  if (iRedistStore(pOpSketch) >= 0) {
    vRedistInit(azInit, "    (%I)->m_iRedist = 1;\n");
    return true;
  }
  return false;
}

// The constraint of a join on redistributed rows that reads the inner table
// only (no column of the arriving row: no $ in its expression) is tested by
// the stages that redistribute, before the rows are sent: here it is true.
// From azCode: the code of the constraint fragment.
void CombinedSrc::vRedistConstraint(OpSketch* pOpSketch, char* azCode, i8 iNo)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  std::string sRpn((const char*) pOpSketch->m_sConstraintExpr.azChar());
  bool bQuote = false, bStream = false, bAny = false;
  for (size_t i = 0; i < sRpn.size(); i++) {
    if (sRpn[i] == '\'')
      bQuote = ! bQuote;
    else if (! bQuote && sRpn[i] == '$')
      bStream = true;
    else if (! isspace((unsigned char) sRpn[i]))
      bAny = true;
  }
  std::vector<STORE::RedistPlan>* pvPlan = STORE::pRedistPlans(false);
  if (bStream || ! bAny || ! pvPlan || iNo >= (i8) pvPlan->size() || ! (*pvPlan)[iNo].sFilter.empty())
    return;
  std::string sCode(azCode, m_azCodeCrs - azCode);
  size_t a = sCode.find("// join constraint");
  size_t b = a == std::string::npos ? a : sCode.find("// check for error", a);
  if (b == std::string::npos)
    return;
  a = sCode.find('\n', a) + 1;
  size_t c = sCode.find("szStrArea = ", a);
  if (c != std::string::npos && c < b)
    a = sCode.find('\n', c) + 1;
  sCode.replace(a, b - a, "  bFilterResult = 1;   // (tested where the rows are redistributed)\n\n  ");
  m_azCodeCrs = azCode;
  *m_azCodeCrs = '\0';
  vAppendText(sCode.c_str());
  (*pvPlan)[iNo].sFilter = sRpn;
}

// The join reads the cells of a redistributed row in place of a row of the
// table. Runs after vPruneInflate on the code of the join (from azStart): the
// columns that still jump to L_InflateAColumn are the ones the handler reads;
// the stages that redistribute send exactly those, in this order, so cell j
// of the stored row is the j-th of them. The row reference of the entry is
// the address of the stored cells (vExtern_RedistAttach).
void CombinedSrc::vRedistInflate(char* azStart, char* azEnd, i8 iNo)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  auto vFail = [](const char* szWhy) {
    s256 sMsg;
    sMsg.vSprint("a join on redistributed rows: %s"_Stz, szWhy);
    Error xError(EC_NOT_IMPLEMENTED, sMsg.szStz(), (Stz*) __FILE__, __LINE__);
    throw xError;
  };
  std::string sCode(azStart, azEnd - azStart);
  static const std::string sDeref = "aIndexCrw    = (";
  static const std::string sColNo = "i_Col = ";
  static const std::string sDst   = "ayDstByte = (byte*)&";
  static const std::string sCell  = ".m_iAsI8;";
  static const std::string sRet   = "aSubReturnLabel = && L_RetT_ColIJ_";
  static const std::string sJump  = "goto L_InflateAColumn;";
  static const std::string sBuf   = "iIndexBuffer = ";
  static const std::string sRrf   = "->Rrf.m_uBuffer;";

  size_t pDeref = sCode.find(sDeref);
  size_t pBuf = pDeref == std::string::npos ? pDeref : sCode.rfind(sBuf, pDeref);
  size_t pRrf = pBuf == std::string::npos ? pBuf : sCode.find(sRrf, pBuf);
  if (pRrf == std::string::npos || pRrf > pDeref)
    vFail("no dereference");
  std::string sEnt = sCode.substr(pBuf + sBuf.size(), pRrf - pBuf - sBuf.size());
  size_t pFirst = sCode.find(sColNo, pDeref);
  size_t r = pFirst == std::string::npos ? pFirst : sCode.find(sRet, pFirst);
  size_t r2 = r == std::string::npos ? r : sCode.find('_', r + sRet.size());
  if (r2 == std::string::npos)
    vFail("no columns");
  std::string sLabel = "L_RetT_ColIJ_" + sCode.substr(r + sRet.size(), r2 - r - sRet.size()) + "_";

  std::vector<std::pair<i8, std::string>> vCols;
  size_t pLast = std::string::npos;
  size_t p = pFirst;
  while (p != std::string::npos) {
    i8 i_Col = atoll(sCode.c_str() + p + sColNo.size());
    size_t pNext = sCode.find(sColNo, p + 1);
    static const std::string sRetAny = "aSubReturnLabel = && ";
    size_t pRet = sCode.find(sRetAny, p);
    size_t pSemi = pRet == std::string::npos ? pRet : sCode.find(';', pRet);
    if (pSemi == std::string::npos || (pNext != std::string::npos && pSemi > pNext))
      break;
    std::string sThis = sCode.substr(pRet + sRetAny.size(), pSemi - pRet - sRetAny.size()) + ":";
    if (sThis.compare(0, sLabel.size(), sLabel) != 0)
      break;
    size_t pLab = sCode.find(sThis, pSemi);
    if (pLab == std::string::npos || (pNext != std::string::npos && pLab > pNext))
      break;
    size_t d = sCode.find(sDst, p);
    size_t g = sCode.find("goto L_", p);
    if (g == std::string::npos || g > pLab)
      vFail("a column without a jump");
    if (sCode.compare(g, sJump.size(), sJump) == 0) {
      size_t q = d == std::string::npos ? d : sCode.find(sCell, d);
      if (q == std::string::npos || q > pLab)
        vFail("a column without a cell");
      vCols.push_back({i_Col, sCode.substr(d + sDst.size(), q - d - sDst.size())});
    }
    pLast = sCode.find('\n', pLab);
    if (pLast == std::string::npos)
      vFail("the last column");
    if (pNext == std::string::npos)
      break;
    p = pNext;
  }
  if (pLast == std::string::npos)
    vFail("no column sequence");

  std::vector<std::string> vCopies;
  {
    size_t a = pFirst;
    while (a < pLast) {
      size_t e = sCode.find('\n', a);
      if (e == std::string::npos || e > pLast)
        break;
      std::string sLine = sCode.substr(a, e - a);
      size_t s0 = sLine.find_first_not_of(" \t");
      if (s0 != std::string::npos && sLine.compare(s0, 3, "pSR") == 0 &&
          sLine.find(".m_iAsI8 = pSR") != std::string::npos)
        vCopies.push_back(sLine.substr(s0));
      a = e + 1;
    }
  }

  std::vector<STORE::RedistPlan>* pvPlan = STORE::pRedistPlans(true);
  if ((i8) pvPlan->size() <= iNo)
    pvPlan->resize(iNo + 1);
  STORE::RedistPlan& rPlan = (*pvPlan)[iNo];
  if (rPlan.bCols)
    vFail("two joins read the same rows");
  rPlan.bCols = true;
  rPlan.viCols.clear();
  for (auto& rCol : vCols)
    rPlan.viCols.push_back(rCol.first);

  std::string sDone = "L_RdJoinRet_" + sLabel.substr(13);
  std::string sFast;
  sFast += "  // the cells of the redistributed row (IndexTree.cpp vExtern_RedistAttach)\n";
  sFast += "  {\n";
  sFast += "    i8* aiRd = (i8*)(*(u8*)&" + sEnt + "->Rrf);\n";
  for (size_t j = 0; j < vCols.size(); j++)
    sFast += "    " + vCols[j].second + ".m_iAsI8 = aiRd[" + std::to_string((long long) j) + "];\n";
  for (auto& rCopy : vCopies)
    sFast += "    " + rCopy + "\n";
  sFast += "    goto " + sDone + ";\n";
  sFast += "  }\n";

  vInsertText(azStart + pLast + 1, ("  " + sDone + ":\n").c_str());
  char* azAt = azStart + pFirst;
  while (azAt > azStart && azAt[-1] != '\n')
    azAt--;
  vInsertText(azAt, sFast.c_str());
}

// An index join on one integer key takes the ranges of its keys from the join
// hash of the index (IndexTree.cpp, JoinHash) when the index has one: the
// stage asks for it once, behind the lookup of the index in the join's
// initialisation (from azInit). Not a cross join, which reads every entry.
// Job tag /optimiser_off_join_hash: the index, or the scanning hash join.
void CombinedSrc::vJoinHashAttach(OpSketch* pOpSketch, char* azInit)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (pOpSketch->m_bCrossJoin || pOpSketch->m_pIndexDef->nColumns() != 1 ||
      AM::JOB::bHasTag("<optimiser_off_join_hash>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;
  char* azFind = strstr(azInit, "m_fp_vExtern_IndexFind(&");
  if (! azFind)
    return;
  char* azInfo = azFind + strlen("m_fp_vExtern_IndexFind(");
  char* azComma = strchr(azInfo, ',');
  char* azEol = strchr(azFind, '\n');
  if (! azComma || ! azEol || azComma > azEol)
    return;
  std::string sCall = "    vExtern_JoinHashAttach(" + std::string(azInfo, azComma - azInfo) + ");\n";
  if (AM::JOB::bHasTag("<optimiser_off_join_near>"_Stz))
    sCall += "    (" + std::string(azInfo, azComma - azInfo) + ")->m_nPartSeen = 1 << 30;    // (vJoinPartsRange)\n";
  vInsertText(azEol + 1, sCall.c_str());
}

// EXISTS / NOT EXISTS (IN / NOT IN) on one integer key with a condition on the
// joined table only: the answer is a matter of the key, so it is worked out
// once a key in each partition and kept (IndexTree.cpp, KeyMemo). TPC-H Q16
// looked the supplier up, decoded its row and matched s_comment with a LIKE for
// each of 12.3 million rows at SF100, for 21 thousand suppliers a partition:
// 11.8 s of handlers. The code of the join from azPosition (behind the key) to
// the end of what has been generated is completed here:
//   - before the lookup, a key met before takes its kept answer
//   - each way out of the lookup keeps the answer it found
// Job tag /optimiser_off_key_memo: every row looks its key up.
void CombinedSrc::vKeyMemo(OpSketch* pOpSketch, char* azPosition)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_key_memo>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz) ||
      pOpSketch->m_pIndexDef->eKeyKind() != KE_INT || pOpSketch->m_pIndexDef->nColumns() != 1)
    return;

  std::string sCode(azPosition, m_azCodeCrs - azPosition);
  // an equality: the range of the lookup is the key itself
  if (sCode.find("m_fp_vExtern_IndexTreePositionGE_int(") == std::string::npos ||
      sCode.find("m_fp_vExtern_IndexTreePositionLE_int(") == std::string::npos)
    return;
  // the condition reads cells of the joined row (pSR_IJ_) and constants only
  size_t pCond = sCode.find("// join constraint");
  size_t pCondEnd = pCond == std::string::npos ? pCond : sCode.find("// check for error", pCond);
  if (pCondEnd == std::string::npos)
    return;
  std::string sCond = sCode.substr(pCond, pCondEnd - pCond);
  for (size_t p = 0; (p = sCond.find("pSR_", p)) != std::string::npos; p += 4)
    if (sCond.compare(p, 7, "pSR_IJ_") != 0)
      return;
  if (sCond.find("aDynamicT->m_x") != std::string::npos)
    return;

  const bool bAnti = pOpSketch->eSketchKind() == SK_ANTIJOIN;
  const std::string sInfo = "&aDynamicT->m_xIndexInfoJ[" + std::to_string((long long) pOpSketch->m_iDupOpNo) + "]";
  if (sCode.find(sInfo) == std::string::npos)
    return;
  const std::string sNoMatch = std::string("goto ") +
      (bAnti ? pOpSketch->m_sLabelNext.azChar() : pOpSketch->m_sLabelOuterLoop.azChar()) + ";";
  const std::string sDone = "L_KeyMemoDone_" + std::to_string((long long) pOpSketch->m_iOperatorNo);

  // the two ways out without a match: no entry at or after the key, no entry
  // of the key (left)
  i8 nOut = 0;
  const std::string sSet = "vExtern_KeyMemoSet(" + sInfo + ", 2);\n    ";
  for (size_t p = sCode.rfind(sNoMatch, pCond); p != std::string::npos; p = p ? sCode.rfind(sNoMatch, p - 1) : std::string::npos) {
    sCode.insert(p, sSet);
    nOut++;
  }
  if (nOut != 2)
    return;

  std::string sHead =
      "  // the answer of a key met before (IndexTree.cpp, KeyMemo)\n"
      "  {\n"
      "    i8 iKeyMemo = iExtern_KeyMemo(" + sInfo + ");\n"
      "    if (iKeyMemo == 1) {\n"
      "      aDynamicT->m_bProcessRow = " + (bAnti ? "false" : "true") + ";\n"
      "      goto " + sDone + ";\n"
      "    }\n"
      "    if (iKeyMemo == 2) {\n"
      "      aDynamicT->m_bProcessRow = " + (bAnti ? "true" : "false") + ";\n"
      "      " + sNoMatch + "\n"
      "    }\n"
      "  }\n";
  sCode = sHead + sCode + "    vExtern_KeyMemoSet(" + sInfo + ", 1);\n  " + sDone + ":;\n";

  m_azCodeCrs = azPosition;
  *m_azCodeCrs = '\0';
  vAppendText(sCode.c_str());
}

// A scan of a replicated table whose stream meets no inner join to a
// partitioned table before it leaves the partitions is read in the first
// partition of the grid only (Card_Deck::vMarkReplicatedScanOnce): the
// handler that starts at azHandler returns at once in the others. (A
// replicated table's buffers carry partition 0 in every partition: the
// partition of the running operator decides.)
void CombinedSrc::vScanOnce(char* azHandler)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  char* azBody = azHandler ? strstr(azHandler, "(struct Dynamic_T* aDynamicT) {\n") : nullptr;
  RASSERT(azBody);
  azBody = strchr(azBody, '\n') + 1;
  vInsertText(azBody, "\n  if (aDynamicT->m_iOpLglPtn != 0)\n"
                      "    return 1;\n");
}

// The NULL check of an anti join (from azNullCheck) drops the row whose key
// is NULL. For NOT EXISTS (OpSketch::m_bNullPasses) the row has no match and
// passes: it goes to the operator after the join.
void CombinedSrc::vNullPasses(OpSketch* pOpSketch, char* azNullCheck)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  static const char* szDrop = "aDynamicT->m_bProcessRow = false;\n";
  char* azDrop = strstr(azNullCheck, szDrop);
  RASSERT(azDrop);
  char* azGoto = strstr(azDrop, "goto ");
  char* azEnd = azGoto ? strchr(azGoto, ';') : nullptr;
  RASSERT(azEnd && azEnd < m_azCodeCrs);
  std::string sTail(azEnd);
  std::string sNew = std::string("aDynamicT->m_bProcessRow = true;\n") +
                     std::string(azDrop + strlen(szDrop), azGoto - azDrop - strlen(szDrop)) +
                     "goto " + pOpSketch->m_sLabelNext.azChar();
  m_azCodeCrs = azDrop;
  *m_azCodeCrs = '\0';
  vAppendText(sNew.c_str());
  vAppendText(sTail.c_str());
}

// insert text at a place in the code already generated
void CombinedSrc::vInsertText(char* azAt, const char* szText)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  size_t n = strlen(szText);
  RASSERT(m_azCodeCrs + n < m_caCode + sizeof(m_caCode));
  memmove(azAt + n, azAt, (size_t)(m_azCodeCrs - azAt));
  memcpy(azAt, szText, n);
  m_azCodeCrs += n;
  *m_azCodeCrs = '\0';
}

// append text to the code
void CombinedSrc::vAppendText(const char* szText)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  vInsertText(m_azCodeCrs, szText);
}

void CombinedSrc::vAppendCodeHashJoin(OpSketch* pOpSketch, File* pOperatorFile)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  char* azStart = m_azCodeCrs;
  vAppendCodeFragment(pOpSketch, "vHashJoinPosition_int"_Stz, pOperatorFile);
  {
    Column* pKey = pOpSketch->m_pStreamDefRht ? pOpSketch->m_pStreamDefRht->pFindColumn(pOpSketch->m_pIndexDef->pGetColumn(0)->szColNm()) : nullptr;
    m_iHjKeyCol = pKey ? pKey->iColumnNo() : -1;
  }

  // the string cells of the arriving row, and the operator number of the labels
  std::string sVch = "{";
  for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefLft->nColumns(); i_Col++)
    if (pOpSketch->m_pStreamDefLft->pGetColumn(i_Col)->eColumnType() == CT_VARCHAR)
      sVch += std::to_string(i_Col) + ", ";
  sVch += "-1}";
  std::string sNo = std::to_string(pOpSketch->m_iOperatorNo);
  std::string sCode(azStart, m_azCodeCrs - azStart);
  for (size_t p; (p = sCode.find("__HJ_VCH__")) != std::string::npos; )
    sCode.replace(p, 10, sVch);
  for (size_t p; (p = sCode.find("__HJ_N__")) != std::string::npos; )
    sCode.replace(p, 8, sNo);
  // a left outer join: a row without a match goes on with NULLs, and so do the
  // stored rows without a mark once the scan is done (m_bHashProbe 4)
  if (pOpSketch->m_bLeftOuter) {
    const std::string sNulls = "goto " + ("L_JoinNulls_" + sNo) + ";",
                      sLoopGo = "goto " + std::string(pOpSketch->m_sLabelOuterLoop.azChar()) + ";";
    auto vRep = [&](const std::string& sFrom, const std::string& sTo) {
      size_t p = sCode.find(sFrom);
      RASSERT(p != std::string::npos && sCode.find(sFrom, p + 1) == std::string::npos);
      sCode.replace(p, sFrom.size(), sTo);
    };
    for (size_t p = 0; (p = sCode.find("if (1 && ", p)) != std::string::npos; )
      sCode.replace(p, 9, "if (0 && ");                 // (every row that arrives is needed)
    vRep("if (aDynamicT->m_xIndexInfoJ[0].m_bJoinHashSmall)", "if (aDynamicT->m_xIndexInfoJ[0].m_aJoinHash)");
    vRep("  if (aDynamicT->m_bHashProbe == 2)\n", "  if (aDynamicT->m_bHashProbe == 4)\n    goto L_HJNullFirst" + sNo +
         ";\n  if (aDynamicT->m_bHashProbe == 2)\n");
    size_t pPos = sCode.find("L_HJPosition" + sNo + ":\n");
    RASSERT(pPos != std::string::npos);
    size_t pGo = sCode.find(sLoopGo, pPos);
    RASSERT(pGo != std::string::npos);
    sCode.replace(pGo, sLoopGo.size(), sNulls);
    sCode.insert(sCode.find('\n', pPos) + 1, "  aDynamicT->m_iJoinedRows = 0;\n");
    size_t pEmpty = sCode.rfind(sLoopGo);
    RASSERT(pEmpty != std::string::npos && pEmpty > pGo);
    sCode.insert(sCode.rfind("\n", sCode.rfind("m_bProcessRow = false;", pEmpty)) + 1,
                 "\t\tif (aDynamicT->m_bHashProbe != 3 && aDynamicT->m_iJoinedRows == 0)\n\t\t\t" + sNulls + "\n");
    size_t pNext = sCode.find("  L_HJReplayNext" + sNo + ":\n");
    RASSERT(pNext != std::string::npos);
    size_t pUse = sCode.find("L_HJReplayRow" + sNo + ":\n");
    size_t pUse0 = sCode.find("  p", sCode.find("goto L_Return;", pUse)), pUse1 = sCode.find("  *(i8*)", pUse0);
    RASSERT(pUse0 != std::string::npos && pUse1 != std::string::npos && pUse1 < pPos);
    const std::string sUse = sCode.substr(pUse0, pUse1 - pUse0);
    sCode.insert(pNext, "  L_HJNullFirst" + sNo + ":\n  hjNode = 0;\n"
                        "  L_HJNullNext" + sNo + ":\n"
                        "  hjNode = (char*)aExtern_HashJoinUnmarked(&aDynamicT->m_xIndexInfoJ[0], hjNode);\n"
                        "  if ( ! hjNode)\n    goto L_Return;\n" + sUse +
                        "  aDynamicT->m_iJoinedRows = 0;\n  " + sNulls + "\n\n");
  }
  m_azCodeCrs = azStart;
  *m_azCodeCrs = '\0';
  vAppendText(sCode.c_str());

  // in the row handler: its locals, the entry to the probe, and the return to
  // the next stored row where an index join returns to the next arriving row
  char* azHandler = nullptr;
  for (char* a = azStart; a > m_caCode; a--)
    if (strncmp(a, "int iPdsRowHandler_", 19) == 0) {
      azHandler = a;
      break;
    }
  RASSERT(azHandler);
  const char* szPaW = "paW = &aDynamicT->m_aW[0];\n";
  char* azPaW = strstr(azHandler, szPaW);
  RASSERT(azPaW && azPaW < azStart);
  // A partition that was sent no row (its rows were stored once for the
  // node: IndexTree.cpp, NodeJoin) comes to the end of its rows without a run
  // of its handler: the initialisation of the join, which a first row runs,
  // is kept for the end-of-rows code (SK_EOS), without the handler's own local.
  {
    std::string sHandler(azHandler, azStart - azHandler);
    size_t pInit = sHandler.rfind("].m_bInitialize) {");
    size_t pDone = pInit == std::string::npos ? pInit : sHandler.find("].m_bInitialize = false;", pInit);
    size_t pEnd = pDone == std::string::npos ? pDone : sHandler.find("}", pDone);
    RASSERT(pEnd != std::string::npos);
    pInit = sHandler.rfind("\n", pInit) + 1;
    std::string sInit = sHandler.substr(pInit, pEnd + 1 - pInit) + "\n";
    st_sHashJoinInit.clear();
    for (size_t p = 0; p < sInit.size(); ) {
      size_t q = sInit.find('\n', p);
      std::string sLine = sInit.substr(p, q + 1 - p);
      if (sLine.find("bLeftOuterRow") == std::string::npos)
        st_sHashJoinInit += sLine;
      p = q + 1;
    }
  }
  std::string sEntry = "  void* hjEnt = 0; void* hjBuf = 0; void* hjNextEnt = 0; void* hjNextBuf = 0; char* hjNode = 0;\n"
                       "  i8 hjScanI = 0, hjScanN = 0, hjScanItem = 0, hjScanBuf = 0; i8* hjScanKeys = 0;\n"
                       "  struct Ent_int hjScanEnt[2];\n"
                       "  if (aDynamicT->m_bHashProbe)\n    goto L_HJProbe" + sNo + ";\n";
  vInsertText(azPaW + strlen(szPaW), sEntry.c_str());
  std::string sLoop = std::string(pOpSketch->m_sLabelOuterLoop.azChar()) + ":\n";
  char* azLoop = strstr(azHandler, sLoop.c_str());
  RASSERT(azLoop);
  std::string sNext = "  if (aDynamicT->m_bHashProbe == 1)\n    goto L_HJNext" + sNo + ";\n"
                      "  if (aDynamicT->m_bHashProbe == 2)\n    goto L_HJReplayNext" + sNo + ";\n"
                      "  if (aDynamicT->m_bHashProbe == 3)\n    goto L_HJScanNext" + sNo + ";\n";
  if (pOpSketch->m_bLeftOuter)
    sNext += "  if (aDynamicT->m_bHashProbe == 4)\n    goto L_HJNullNext" + sNo + ";\n";
  vInsertText(azLoop + sLoop.size(), sNext.c_str());
}

/*----------------------------------------------------------------------------*/
/* Skip the inflation of columns no operator reads. The code between azStart  */
/* and azEnd is a table-scan inflate followed by its only consumers (filters  */
/* and a project). Each inflated column stores to "&<struct>-><cell>.m_iAsI8";*/
/* when "<struct>-><cell>." appears nowhere else in that code, its jump to    */
/* the inflate routine becomes a jump to the skip routine, in place and with  */
/* the same length, so the column is stepped over instead of decoded.         */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vPruneInflate(char* azStart, char* azEnd)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (! azStart || azEnd <= azStart)
    return;

  std::string sCode(azStart, azEnd - azStart);
  static const std::string sDst  = "ayDstByte = (byte*)&";
  static const std::string sCell = ".m_iAsI8;";
  static const std::string sJump = "goto L_InflateAColumn;";
  static const std::string sSkip = "goto L_SkipAColumn;   ";   // same length as sJump

  auto nCount = [&sCode](const std::string& sWhat) {
    i8 n = 0;
    for (size_t p = sCode.find(sWhat); p != std::string::npos; p = sCode.find(sWhat, p + 1))
      n++;
    return n;
  };

  for (size_t p = sCode.find(sDst); p != std::string::npos; p = sCode.find(sDst, p + 1)) {
    size_t q = sCode.find(sCell, p);
    size_t g = sCode.find(sJump, p);
    size_t n = sCode.find(sDst, p + 1);
    if (q == std::string::npos || g == std::string::npos || (n != std::string::npos && g > n))
      continue;
    std::string sRef = sCode.substr(p + sDst.size(), q - p - sDst.size()) + ".";
    // The null row of an outer join (L_JoinNulls) assigns NULL to every cell
    // of the joined table; such an assignment writes the cell and does not
    // read it, so it does not keep the column from being skipped.
    if (nCount(sRef) - nCount(sRef + "m_iAsI8 = C_DATUM_NULL;") == 1)
      memcpy(azStart + g, sSkip.data(), sSkip.size());
  }
}

/*----------------------------------------------------------------------------*/
/* columnar scan: read the inflated cells of a table scan from the column    */
/* cache of the CRW buffer (store/ColCache.cpp) instead of decoding each row. */
/* Runs after vPruneInflate on the inflate code of the scan: the columns that */
/* still jump to L_InflateAColumn are the ones the handler reads. Before the  */
/* first of them it inserts: at the first row of the buffer, a request for    */
/* those columns; then, if the cache has them all, one load per column and a  */
/* jump past the decoding.                                                    */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vColCacheInflate(char* azStart, char* azEnd)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (! azStart || azEnd <= azStart)
    return;

  std::string sCode(azStart, azEnd - azStart);
  static const std::string sColNo = "i_Col = ";
  static const std::string sDst   = "ayDstByte = (byte*)&";
  static const std::string sCell  = ".m_iAsI8;";
  static const std::string sJump  = "goto L_InflateAColumn;";

  size_t pFirst = sCode.find(sColNo);
  if (pFirst == std::string::npos)
    return;

  std::string sHead(m_caCode, azStart - m_caCode);
  std::vector<std::pair<i8, std::string>> vCols;
  u8 uMask = 0;
  for (size_t p = pFirst; p != std::string::npos; p = sCode.find(sColNo, p + 1)) {
    i8 i_Col = atoll(sCode.c_str() + p + sColNo.size());
    size_t pNext = sCode.find(sColNo, p + 1);
    size_t d = sCode.find(sDst, p);
    size_t g = sCode.find("goto L_", p);
    if (g == std::string::npos || (pNext != std::string::npos && g > pNext))
      return;
    // a column the scan steps over (it may have no destination: the stencil
    // of a scan that feeds a GROUP BY directly names only the columns read)
    if (sCode.compare(g, sJump.size(), sJump) != 0)
      continue;
    if (d == std::string::npos || d > g)
      return;
    size_t q = sCode.find(sCell, d);
    if (q == std::string::npos || i_Col < 0 || i_Col >= 64)
      return;
    std::string sRef = sCode.substr(d + sDst.size(), q - d - sDst.size());
    // the cell type, from the declaration of the row struct
    size_t a = sRef.rfind("->");
    if (a == std::string::npos)
      return;
    std::string sMember = sRef.substr(a + 2);
    size_t t = sHead.rfind(" " + sMember + ";");
    if (t == std::string::npos)
      return;
    size_t l = sHead.rfind("union ", t);
    if (l == std::string::npos)
      return;
    vCols.push_back({i_Col, sRef});
    uMask |= (u8)1 << i_Col;
  }
  if (vCols.empty())
    return;

  std::string sFast;
  sFast += "  // column cache (store/ColCache.cpp)\n";
  sFast += "  if (i_Row == 0)\n";
  sFast += "    aDynamicT->m_bColCache = aDynamicT->m_fp_iExtern_ColCache(aDynamicT, (u8)" +
           std::to_string((unsigned long long)uMask) + "ULL) != 0;\n";
  sFast += "  if (aDynamicT->m_bColCache) {\n";
  for (auto& rCol : vCols)
    sFast += "    " + rCol.second + ".m_iAsI8 = aDynamicT->m_aaColCache[" +
             std::to_string((long long)rCol.first) + "][i_Row];\n";
  // the copies of repeated columns (vPriorCrwCol: select a, a ...), after
  // the loads
  for (size_t a = pFirst; a < sCode.size(); ) {
    size_t e = sCode.find('\n', a);
    if (e == std::string::npos)
      break;
    std::string sLine = sCode.substr(a, e - a);
    size_t s0 = sLine.find_first_not_of(" \t");
    if (s0 != std::string::npos && sLine.compare(s0, 3, "pSR") == 0 &&
        sLine.find(".m_iAsI8 = pSR") != std::string::npos)
      sFast += "    " + sLine.substr(s0) + "\n";
    a = e + 1;
  }
  sFast += "    goto L_InflateCrwRet;\n";
  sFast += "  }\n";

  // insert at the start of the line of the first column
  char* azAt = azStart + pFirst;
  while (azAt > azStart && azAt[-1] != '\n')
    azAt--;
  vInsertText(azAt, sFast.c_str());
}

/*----------------------------------------------------------------------------*/
/* The filter on the groups of a GROUP BY (HAVING), applied before a group    */
/* leaves its stage. Runs when the code of every stage is made                */
/* (Stencil::eSynthesise), on the code of two consecutive stages: stage A     */
/* ends in a GROUP BY whose EOS handler writes one row per group to its tub,  */
/* and the first operator of stage B is a filter on those rows.               */
/*                                                                            */
/* TPC-H Q18 groups lineitem by l_orderkey: 1.5 million groups were written   */
/* to the tub and read back by the next stage, whose filter                   */
/* (sum(l_quantity) > 300) kept 57. DuckDB filters the groups as it scans its */
/* hash table. Here the filter of B is copied into the traversal of A's EOS   */
/* handler, in front of the allocation of the row, with each cell of B's row  */
/* replaced by the expression A stores in that cell. B keeps its filter (it   */
/* passes every row it now gets). Only for a filter that reads fixed-width    */
/* cells whose values A stores with a plain assignment. Job tag               */
/* /optimiser_off_eos_filter: as before.                                      */
/*----------------------------------------------------------------------------*/
bool CombinedSrc::bFilterInEos(std::string& rsStageA, const std::string& rsStageB)
{
  _static_

  if (AM::JOB::bHasTag("<optimiser_off_eos_filter>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return false;

  // B: a row handler whose first operator is a filter
  static const std::string sPds = "\nint iPdsRowHandler_";
  size_t pB = rsStageB.find(sPds);
  if (pB == std::string::npos)
    return false;
  pB++;
  size_t pBEnd = rsStageB.find("\nint ", pB);
  std::string sB = rsStageB.substr(pB, pBEnd == std::string::npos ? std::string::npos : pBEnd + 1 - pB);

  // A: its EOS handler, and no stage but S<n>, S<n+1>
  static const std::string sEos = "\nint iEosHandler_";
  size_t pA = rsStageA.find(sEos);
  if (pA == std::string::npos || rsStageA.find(sEos, pA + 1) != std::string::npos)
    return false;
  pA++;
  size_t pAEnd = rsStageA.find("\nint ", pA);
  if (pAEnd == std::string::npos)
    return false;
  pAEnd++;
  std::string sA = rsStageA.substr(pA, pAEnd - pA);
  auto iStageNo = [](const std::string& sFun) -> i8 {
    size_t u = sFun.find("_S");
    size_t e = sFun.find('(');
    if (u == std::string::npos || e == std::string::npos || u > e || e - u - 2 < 1 || e - u - 2 > 6)
      return -1;
    std::string sNo = sFun.substr(u + 2, e - u - 2);
    if (sNo.find_first_not_of("0123456789") != std::string::npos)
      return -1;
    return atoll(sNo.c_str());
  };
  i8 iA = iStageNo(sA), iB = iStageNo(sB);
  if (iA < 0 || iB != iA + 1 || sA.find("L_EosSkipGroup") != std::string::npos)
    return false;

  // the members of a struct, one a line: "<type> <name>"
  auto bMembers = [](const std::string& sCode, size_t pStruct, std::vector<std::string>& rvType,
                     std::vector<std::string>& rvName) -> bool {
    size_t a = sCode.find("{\n", pStruct);
    if (a == std::string::npos)
      return false;
    a += 2;
    for (;;) {
      size_t b = sCode.find('\n', a);
      if (b == std::string::npos)
        return false;
      std::string sLine = sCode.substr(a, b - a);
      a = b + 1;
      size_t f = sLine.find_first_not_of(" \t");
      if (f == std::string::npos)
        continue;
      if (sLine.compare(f, 2, "};") == 0)
        return ! rvName.empty();
      size_t l = sLine.rfind(' ');
      if (sLine.back() != ';' || l == std::string::npos || l <= f)
        return false;
      rvType.push_back(sLine.substr(f, l - f));
      rvName.push_back(sLine.substr(l + 1, sLine.size() - l - 2));
    }
  };

  // B's row struct is A's tub struct (the same members)
  static const std::string sIt = "  struct SR_IT_0 {\n";
  size_t pIt = sB.find(sIt);
  static const std::string sTo = "  struct SR_TO_";
  // (its declaration: "struct SR_TO_<n> {"; the pointer to it is declared too)
  size_t pTo = std::string::npos, pToBrace = std::string::npos;
  for (size_t p = sA.find(sTo); p != std::string::npos; p = sA.find(sTo, p + 1)) {
    size_t e = sA.find_first_not_of("0123456789", p + sTo.size());
    if (e == std::string::npos || sA.compare(e, 3, " {\n") != 0)
      continue;
    if (pTo != std::string::npos)
      return false;
    pTo = p;
    pToBrace = e;
  }
  if (pIt == std::string::npos || pTo == std::string::npos)
    return false;
  std::string sToName = sA.substr(pTo + 9, pToBrace - pTo - 9);         // SR_TO_<n>
  std::vector<std::string> vTypeB, vNameB, vTypeA, vNameA;
  if (! bMembers(sB, pIt, vTypeB, vNameB) || ! bMembers(sA, pTo, vTypeA, vNameA) ||
      vNameA != vNameB || vTypeA != vTypeB)
    return false;

  // B's filter: the first operator behind the inflate of the row
  static const std::string sFilter = "\n  // FILTER\n";
  size_t pF = sB.find(sFilter);
  if (pF == std::string::npos)
    return false;
  for (const char* szOp : {"\n  // INDEXJOIN\n", "\n  // SEMIJOIN\n", "\n  // ANTIJOIN\n", "\n  // PROJECT\n",
                           "\n  // GBYAGG\n", "\n  // ORDAGG\n", "\n  // SORT\n", "\n  // TOP\n", "\n  // LIMIT\n",
                           "\n  // CROSSJOIN\n", "\n  // TUB\n", "\n  // POT\n"}) {
    size_t pOp = sB.find(szOp);
    if (pOp != std::string::npos && pOp < pF)
      return false;
  }
  static const std::string sPre = "    goto L_AdvanceNextRowT;\n  }\n";
  static const std::string sAssign = "  _ASSIGN(bFilterResult)\n";
  size_t pPre = sB.find(sPre, pF);
  size_t pAssign = sB.find(sAssign, pF);
  if (pPre == std::string::npos || pAssign == std::string::npos || pPre > pAssign)
    return false;
  std::string sExpr = sB.substr(pPre + sPre.size(), pAssign - pPre - sPre.size());
  // macros only, one a line
  {
    size_t a = 0;
    bool bAny = false;
    while (a < sExpr.size()) {
      size_t b = sExpr.find('\n', a);
      if (b == std::string::npos)
        return false;
      size_t f = sExpr.find_first_not_of(" \t", a);
      if (f < b) {
        if (sExpr[f] != '_')
          return false;
        bAny = true;
      }
      a = b + 1;
    }
    if (! bAny || sExpr.find("szStrArea") != std::string::npos || sExpr.find("pSR_TJ_") != std::string::npos)
      return false;
  }

  // A's traversal of the groups: the allocation of the row, the stores of
  // its cells, the step to the next group
  static const std::string sLoop  = "  while (aDynamicT->m_xIndexInfoPL[0].m_aEntInt) {\n";
  static const std::string sAllot = "  // allocate a row from the tub/pot\n";
  static const std::string sNext  = "    // move to next entry\n";
  size_t pLoop = sA.find(sLoop);
  size_t pAllot = pLoop == std::string::npos ? pLoop : sA.find(sAllot, pLoop);
  size_t pNext = pAllot == std::string::npos ? pAllot : sA.find(sNext, pAllot);
  if (pNext == std::string::npos || sA.find(sLoop, pLoop + 1) != std::string::npos ||
      sA.find(sAllot, pAllot + 1) != std::string::npos || sA.find(sNext, pNext + 1) != std::string::npos)
    return false;
  // the rule above the comment of the step belongs to it
  size_t pNextLine = pNext;
  {
    size_t r = sA.rfind('\n', pNext - 2);
    if (r != std::string::npos && sA.compare(r + 1, 9, "    // - ") == 0)
      pNextLine = r + 1;
  }

  // each cell of B's row in the filter: the expression A stores in it
  const std::string sCellB = "pSR_IT_0->";
  for (size_t p = sExpr.find(sCellB); p != std::string::npos; p = sExpr.find(sCellB, p)) {
    size_t e = sExpr.find(".m_iAsI8", p);
    if (e == std::string::npos)
      return false;
    std::string sName = sExpr.substr(p + sCellB.size(), e - p - sCellB.size());
    size_t k = 0;
    while (k < vNameB.size() && vNameB[k] != sName)
      k++;
    if (k == vNameB.size() || vTypeB[k].find("Vch_T") != std::string::npos)
      return false;
    std::string sStore = "p" + sToName + "->" + sName + ".m_iAsI8 = ";
    size_t pStore = sA.find(sStore, pAllot);
    if (pStore == std::string::npos || pStore > pNext || sA.find(sStore, pStore + 1) < pNext)
      return false;
    size_t pEol = sA.find('\n', pStore);
    if (pEol == std::string::npos || sA[pEol - 1] != ';')
      return false;
    std::string sRhs = sA.substr(pStore + sStore.size(), pEol - 1 - pStore - sStore.size());
    if (sRhs.empty() || sRhs.find("SR_TO_") != std::string::npos || sRhs.find("StrArea") != std::string::npos ||
        sRhs.find("azStringDyn") != std::string::npos)
      return false;
    sExpr.replace(p, e + 8 - p, "(" + sRhs + ")");
    p += sRhs.size() + 2;
  }

  std::string sTest =
    "  // the filter of the next stage, before the group gets a row (bFilterInEos)\n" +
    sExpr +
    "  _ASSIGN(bFilterResult)\n"
    "  if (aDynamicT->m_iErrorCode != (i8) EC_NONE) {\n"
    "    return 0;\n"
    "  }\n"
    "  if ( ! (bFilterResult && bFilterResult != C_DATUM_NULL))\n"
    "    goto L_EosSkipGroup;\n\n";
  // (the later insertion first)
  sA.insert(pNextLine, "    L_EosSkipGroup: ;\n");
  size_t pAllotLine = pAllot;
  {
    size_t r = sA.rfind('\n', pAllot - 2);
    if (r != std::string::npos && sA.compare(r + 1, 7, "  // - ") == 0)
      pAllotLine = r + 1;
  }
  sA.insert(pAllotLine, sTest);
  rsStageA.replace(pA, pAEnd - pA, sA);
  return true;
}

/*----------------------------------------------------------------------------*/
/* Columns of a tub that the next stage never reads. Runs when the code of    */
/* every stage is made (Stencil::eSynthesise), on the code of two consecutive */
/* stages: it edits the row handler of stage A, whose tub stage B reads.      */
/*                                                                            */
/* A stage that joins hands every column of both tables to the next stage     */
/* when its projection could not be kept in the stage (two aliases of a       */
/* table, as nation in TPC-H Q7 and Q8: Card_Stage::vReinstate_stages). Q7's  */
/* join with lineitem fetched all 16 columns of every joined row and copied   */
/* 19 columns, comments included, into the tub, of which the next stage read  */
/* 5. DuckDB carries only the columns a later operator reads.                 */
/*                                                                            */
/* B's row struct SR_IT_0 is A's tub struct SR_TO_<n> (the same members: B    */
/* reads the rows A wrote). A member that B's handler names through no        */
/* pointer to its row struct is dead: A stores NULL in it instead of copying  */
/* the value (the row keeps its layout), and a column of A's join that        */
/* nothing else in A reads is no longer fetched from the column cache or      */
/* decoded. Job tag /optimiser_off_tub_prune: as before.                      */
/*----------------------------------------------------------------------------*/
bool CombinedSrc::bPruneTub(std::string& rsStageA, const std::string& rsStageB)
{
  _static_

  if (AM::JOB::bHasTag("<optimiser_off_tub_prune>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return false;

  // the row handler of each stage: from its name to the next function
  static const std::string sPds = "\nint iPdsRowHandler_";
  static const std::string sCrw = "\nint iCrwHandler_";
  size_t pA = rsStageA.find(sPds);
  if (pA == std::string::npos)
    pA = rsStageA.find(sCrw);
  size_t pB = rsStageB.find(sPds);
  if (pA == std::string::npos || pB == std::string::npos)
    return false;
  pA++;
  pB++;
  size_t pAEnd = rsStageA.find("\nint ", pA);
  size_t pBEnd = rsStageB.find("\nint ", pB);
  if (pAEnd == std::string::npos)
    return false;
  pAEnd++;
  std::string sA = rsStageA.substr(pA, pAEnd - pA);
  std::string sB = rsStageB.substr(pB, pBEnd == std::string::npos ? std::string::npos : pBEnd + 1 - pB);
  // one row handler a stage
  if (rsStageA.find(sPds, pAEnd - 1) != std::string::npos || rsStageA.find(sCrw, pAEnd - 1) != std::string::npos)
    return false;

  // consecutive stages: S<n> and S<n+1>
  auto iStageNo = [](const std::string& sFun) -> i8 {
    size_t u = sFun.find("_S");
    size_t e = sFun.find('(');
    if (u == std::string::npos || e == std::string::npos || u > e || e - u - 2 < 1 || e - u - 2 > 6)
      return -1;
    std::string sNo = sFun.substr(u + 2, e - u - 2);
    if (sNo.find_first_not_of("0123456789") != std::string::npos)
      return -1;
    return atoll(sNo.c_str());
  };
  i8 iA = iStageNo(sA), iB = iStageNo(sB);
  if (iA < 0 || iB != iA + 1)
    return false;

  // the members of a struct, one a line: "<type> <name>"
  auto bMembers = [](const std::string& sCode, size_t pStruct, std::vector<std::string>& rvType,
                     std::vector<std::string>& rvName) -> bool {
    size_t a = sCode.find("{\n", pStruct);
    if (a == std::string::npos)
      return false;
    a += 2;
    for (;;) {
      size_t b = sCode.find('\n', a);
      if (b == std::string::npos)
        return false;
      std::string sLine = sCode.substr(a, b - a);
      a = b + 1;
      size_t f = sLine.find_first_not_of(" \t");
      if (f == std::string::npos)
        continue;
      if (sLine.compare(f, 2, "};") == 0)
        return ! rvName.empty();
      size_t l = sLine.rfind(' ');
      if (sLine.back() != ';' || l == std::string::npos || l <= f)
        return false;
      rvType.push_back(sLine.substr(f, l - f));
      rvName.push_back(sLine.substr(l + 1, sLine.size() - l - 2));
    }
  };

  // B's row struct
  static const std::string sIt = "  struct SR_IT_0 {\n";
  size_t pIt = sB.find(sIt);
  if (pIt == std::string::npos || sB.find(sIt, pIt + 1) != std::string::npos)
    return false;
  std::vector<std::string> vTypeB, vNameB;
  if (! bMembers(sB, pIt, vTypeB, vNameB))
    return false;

  // A's tub: one, written by the row handler through the tub extern
  // (a tub, or a pot: the rows hashed to the partitions of the next stage)
  size_t pTub = sA.find("  L_AddRowToTubPot:\n");
  if (pTub == std::string::npos)
    return false;
  bool bPot = sA.find("m_fp_vExtern_PotAllotRowPds", pTub) != std::string::npos;
  if (bPot == (sA.find("m_fp_vExtern_TubAllotRowPds", pTub) != std::string::npos))
    return false;
  const std::string sToDef = bPot ? "  struct SR_PO_" : "  struct SR_TO_";
  size_t pTo = sA.rfind(sToDef, pTub);
  if (pTo == std::string::npos || sA.find(sToDef) != pTo)
    return false;
  size_t pToEnd = sA.find(" {\n", pTo);
  if (pToEnd == std::string::npos)
    return false;
  std::string sToStruct = sA.substr(pTo + 9, pToEnd - pTo - 9);       // "SR_TO_<n>"
  std::string sToPtr = "p" + sToStruct;
  std::vector<std::string> vTypeA, vNameA;
  if (! bMembers(sA, pTo, vTypeA, vNameA) || vTypeA != vTypeB || vNameA != vNameB)
    return false;
  if (sA.find("struct " + sToStruct + "* " + sToPtr + ";") == std::string::npos)
    return false;

  // the pointers through which B reads its row struct
  std::vector<std::string> vsPtr;
  for (size_t a = sB.find("struct SR_IT_0"); a != std::string::npos; a = sB.find("struct SR_IT_0", a + 1)) {
    size_t b = a + strlen("struct SR_IT_0");
    while (b < sB.size() && (sB[b] == ' ' || sB[b] == '\t'))
      b++;
    if (b >= sB.size() || sB[b] != '*')
      continue;                               // the definition
    b++;
    while (b < sB.size() && (sB[b] == ' ' || sB[b] == '\t'))
      b++;
    if (sB[b] == ')')
      continue;                               // a cast
    size_t c = b;
    while (c < sB.size() && (isalnum((unsigned char) sB[c]) || sB[c] == '_'))
      c++;
    if (c == b || sB[c] != ';')
      return false;                                 // a use that is not understood
    vsPtr.push_back(sB.substr(b, c - b));
  }
  if (vsPtr.empty())
    return false;
  // the row must be read member by member only
  if (sB.find("sizeof(struct SR_IT_0)") != std::string::npos)
    return false;

  // dead members
  std::vector<bool> vbDead(vNameB.size(), false);
  i8 nDead = 0;
  for (size_t k = 0; k < vNameB.size(); k++) {
    bool bRead = false;
    for (const std::string& sPtr : vsPtr)
      bRead = bRead || sB.find(sPtr + "->" + vNameB[k] + ".") != std::string::npos;
    vbDead[k] = ! bRead;
    nDead += ! bRead;
  }
  if (! nDead)
    return false;

  // A's tub: the dead columns become NULL (last first, the places stay valid)
  static const std::string sSep = "  // - - - - - - - - - - - - - - - - - - - - - - - - - - - - -\n";
  for (size_t k = vNameB.size(); k-- > 0; ) {
    if (! vbDead[k])
      continue;
    std::string sHead = "  // column " + std::to_string((long long) k) + "\n";
    size_t pCol = sA.find(sHead, pTub);
    if (pCol == std::string::npos || sA.find(sHead, pCol + 1) != std::string::npos)
      return false;
    size_t pBody = pCol + sHead.size();
    // the block ends at the separator of the next column, or at the jump
    // that ends the tub
    size_t pEnd = sA.find(sSep + "  // column ", pBody);
    size_t pGoto = sA.find("goto ", pBody);
    if (pGoto != std::string::npos)
      pGoto = sA.rfind('\n', pGoto) + 1;     // the start of its line
    if (pEnd == std::string::npos || (pGoto != std::string::npos && pGoto < pEnd))
      pEnd = pGoto;
    if (pEnd == std::string::npos)
      return false;
    std::string sBody = sA.substr(pBody, pEnd - pBody);
    std::string sCell = sToPtr + "->" + vNameB[k] + ".";
    if (sBody.find(sCell) == std::string::npos || sBody.find(':') != std::string::npos ||
        sBody.find("goto") != std::string::npos || sBody.find("return") != std::string::npos)
      return false;                                 // not a plain copy of the column
    sA.replace(pBody, pEnd - pBody, "\n  " + sCell + "m_iAsI8 = C_DATUM_NULL;   // not read by the next stage\n\n");
  }

  // A's join: a cached column that nothing reads any more is not fetched, and
  // not decoded on the row path
  {
    static const std::string sLoad = " = aaCcJ[";
    static const std::string sJump = "goto L_InflateAColumn;";
    static const std::string sSkip = "goto L_SkipAColumn;   ";
    size_t a = sA.find(sLoad);
    while (a != std::string::npos) {
      size_t l = sA.rfind('\n', a) + 1;
      size_t e = sA.find('\n', a);
      std::string sLine = sA.substr(l, e - l);
      size_t f = sLine.find_first_not_of(" \t");
      size_t m = sLine.find(".m_iAsI8 = aaCcJ[");
      bool bGone = false;
      if (f != std::string::npos && m != std::string::npos && sLine.compare(f, 3, "pSR") == 0) {
        std::string sRef = sLine.substr(f, m - f) + ".";
        i8 n = 0;
        for (size_t q = sA.find(sRef); q != std::string::npos; q = sA.find(sRef, q + 1))
          n++;
        std::string sDst = "ayDstByte = (byte*)&" + sRef + "m_iAsI8;";
        size_t d = sA.find(sDst);
        if (n == 2 && d != std::string::npos && sA.find(sDst, d + 1) == std::string::npos) {
          size_t g = sA.find("goto L_", d);
          if (g != std::string::npos && sA.compare(g, sJump.size(), sJump) == 0) {
            sA.replace(g, sJump.size(), sSkip);
            sA.erase(l, e + 1 - l);
            bGone = true;
          }
        }
      }
      a = sA.find(sLoad, bGone ? l : a + 1);
    }
  }

  // A's join: a cell of its row that is only copied from the row it read and
  // never read is not copied; the member of the row it read may then be dead
  // for the stage before A
  {
    static const std::string sMid = ".m_iAsI8 = pSR_";
    size_t a = sA.find(sMid);
    while (a != std::string::npos) {
      size_t l = sA.rfind('\n', a) + 1;
      size_t e = sA.find('\n', a);
      std::string sLine = sA.substr(l, e - l);
      size_t f = sLine.find_first_not_of(" \t");
      size_t m = sLine.find(sMid);
      bool bGone = false;
      // "<cell of the join's row> = <cell>;"
      if (f != std::string::npos && m != std::string::npos && sLine.compare(f, 7, "pSR_TJ_") == 0 &&
          sLine.size() > m + 21 && sLine.compare(sLine.size() - 9, 9, ".m_iAsI8;") == 0) {
        std::string sRef = sLine.substr(f, m - f) + ".";
        std::string sFrom = sLine.substr(m + 12, sLine.size() - 9 - m - 12);
        bool bPlain = sRef.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_->.") == std::string::npos &&
                      sFrom.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_->") == std::string::npos;
        i8 n = 0;
        for (size_t q = sA.find(sRef); q != std::string::npos; q = sA.find(sRef, q + 1))
          n++;
        if (bPlain && n == 1) {
          sA.erase(l, e + 1 - l);
          bGone = true;
        }
      }
      a = sA.find(sMid, bGone ? l : a + 1);
    }
  }

  rsStageA.replace(pA, pAEnd - pA, sA);
  return true;
}

/*----------------------------------------------------------------------------*/
/* GROUP BY on strings: a cache of the groups of short keys. Runs on a        */
/* complete row handler, before its footer. For every row the general-key     */
/* GROUP BY copies each key string into a work entry (an extern call each),   */
/* then hashes and compares the entry in the hash table of the groups         */
/* (another call): TPC-H Q1 does this 6 million times for 4 groups. When all  */
/* keys are strings or integers, the handler first packs each string key      */
/* shorter than 16 bytes into two words and each integer into one (Q9: the    */
/* nation and the year) and looks the words up in a small direct-mapped cache */
/* of its own (group -> payload); only a miss, a longer or a NULL key goes    */
/* the old way, and its group is then cached (/optimiser_off_gby_key_cache_   */
/* wide: strings shorter than 8 bytes only). The payload of a group never moves */
/* while the groups are in the hash table (GbyHash); with the tree            */
/* (/optimiser_off_hash_gbyagg) nothing is cached. Job tag                    */
/* /optimiser_off_gby_key_cache: as before.                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vGbyKeyCache(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_gby_key_cache>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  // the handler
  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 20; a > m_caCode; a--)
    if (a[-1] == '\n' && (strncmp(a, "int iCrwHandler_", 16) == 0 || strncmp(a, "int iPdsRowHandler_", 19) == 0 ||
                          strncmp(a, "int iRowHandler_", 16) == 0)) {
      azHandler = a;
      break;
    }
  if (! azHandler)
    return;
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);
  if (sCode.find("\nint ", 1) != std::string::npos)
    return;                                   // not the last function
  size_t u = sCode.find('_');
  size_t e = sCode.find('(');
  if (u == std::string::npos || e == std::string::npos || u > e)
    return;
  std::string sStage = sCode.substr(u + 1, e - u - 1);
  if (sStage.empty() || sStage.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
    return;

  // one general-key GROUP BY on the first payload index
  static const std::string sFind = "aEntFound = aDynamicT->m_fp_aExtern_IndexTreeFindInsertGenAsc(aDynamicT, ";
  static const std::string sKey  = "  aDynamicT->m_xIndexInfoPL[0].m_aEntInt->m_iIntElm0 = 0;\n";
  static const std::string sAgg  = "// aggregate the payload\n";
  size_t pFind = sCode.find(sFind);
  if (pFind == std::string::npos || sCode.find(sFind, pFind + 1) != std::string::npos)
    return;
  size_t pKey = sCode.rfind(sKey, pFind);
  if (pKey == std::string::npos || sCode.find(sKey) != pKey)
    return;
  size_t pAgg = sCode.find(sAgg, pFind);
  if (pAgg == std::string::npos)
    return;
  while (pAgg > 0 && sCode[pAgg - 1] != '\n')
    pAgg--;
  // nothing after the group is found reads how it was found
  if (sCode.find("aEntFound", pAgg) != std::string::npos || sCode.find("bInsertedEntry", pAgg) != std::string::npos ||
      sCode.find("L_GbyKeyCached_") != std::string::npos)
    return;

  // the keys: each a string or integer cell pushed and appended to the work
  // entry; a string takes two words of the packed key (up to 15 bytes), an
  // integer one
  std::vector<std::string> vsCell;
  std::vector<bool> vbInt;
  {
    static const std::string sPush = "_PSH_COL(";
    static const std::string sApp  = "_ASSIGN_TO_ENTSTZ(aDynamicT->m_xIndexInfoPL[0].m_aEntWrk)";
    static const std::string sAppI = "_ASSIGN_TO_ENTINT(aDynamicT->m_xIndexInfoPL[0].m_aEntWrk)";
    bool bIntKeys = ! AM::JOB::bHasTag("<optimiser_off_gby_key_cache_wide>"_Stz);
    size_t pEnd = sCode.find("  // check for error\n", pKey);
    if (pEnd == std::string::npos || pEnd > pFind)
      return;
    bool bPushed = false;
    for (size_t a = pKey + sKey.size(); a < pEnd; ) {
      size_t b = sCode.find('\n', a);
      std::string sLine = sCode.substr(a, b - a);
      a = b + 1;
      size_t f = sLine.find_first_not_of(" \t");
      if (f == std::string::npos)
        continue;
      sLine = sLine.substr(f);
      if (! bPushed) {
        if (sLine.compare(0, sPush.size(), sPush) != 0 || sLine.size() < sPush.size() + 10 ||
            sLine.compare(sLine.size() - 9, 9, ".m_iAsI8)") != 0)
          return;
        std::string sCell = sLine.substr(sPush.size(), sLine.size() - sPush.size() - 1);
        if (sCell.compare(0, 3, "pSR") != 0 ||
            sCell.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_->.") != std::string::npos)
          return;
        vsCell.push_back(sCell);
        bPushed = true;
      }
      else {
        if (sLine == sApp)
          vbInt.push_back(false);
        else if (bIntKeys && sLine == sAppI)
          vbInt.push_back(true);
        else
          return;
        bPushed = false;
      }
    }
    if (bPushed || vsCell.empty() || vsCell.size() > 4)
      return;
  }
  // the words of the packed key: where each key starts
  bool bWide = ! AM::JOB::bHasTag("<optimiser_off_gby_key_cache_wide>"_Stz);
  std::vector<size_t> viWord;
  size_t nWords = 0;
  for (size_t k = 0; k < vsCell.size(); k++) {
    viWord.push_back(nWords);
    nWords += (vbInt[k] || ! bWide) ? 1 : 2;
  }
  std::string sN = std::to_string((long long) nWords);

  // back to front, the places stay valid
  //  - after the group is found the old way: cache it
  std::string sStore;
  sStore += "  // cache the group of a short key (CombinedSrc::vGbyKeyCache)\n";
  sStore += "  if (bGkShort && (u8)aDynamicT->m_xIndexInfoPL[0].m_aGbyHash > 1) {\n";
  for (size_t k = 0; k < nWords; k++)
    sStore += "    axGk[uGkSlot].auKey[" + std::to_string((long long) k) + "] = auGkKey[" + std::to_string((long long) k) + "];\n";
  sStore += "    axGk[uGkSlot].aiPayload = aDynamicT->m_aiPayload;\n  }\n";
  // Direct addressing of low-cardinality keys. One or two string keys of a
  // single byte each (TPC-H Q01: l_returnflag, l_linestatus) need no packing,
  // hashing or comparing: each byte has a small code, given when the byte is
  // first seen (a dictionary of the handler, as StarRocks does for
  // low-cardinality columns), and the codes index a table of the groups'
  // payloads. Up to 255 values of one key, 15 of each of two; a longer, empty
  // or NULL key, or a value past these: the cache above. Job tag
  // /optimiser_off_gby_direct.
  bool bDirect = vsCell.size() <= 2 && ! AM::JOB::bHasTag("<optimiser_off_gby_direct>"_Stz);
  for (size_t k = 0; k < vbInt.size(); k++)
    if (vbInt[k])
      bDirect = false;
  const std::string sGdMax = vsCell.size() == 1 ? "255" : "15";
  if (bDirect) {
    sStore += "  // the group of single-byte keys into the table of direct addressing (CombinedSrc::vGbyKeyCache)\n";
    sStore += "  if (bGdTry && (u8)aDynamicT->m_xIndexInfoPL[0].m_aGbyHash > 1) {\n    u8 uGd = 0;\n    int bGd = 1;\n";
    for (size_t k = 0; k < vsCell.size(); k++) {
      std::string sK = std::to_string((long long) k);
      sStore += "    {\n      unsigned char yGd = *(const unsigned char*)(" + vsCell[k] + ");\n";
      sStore += "      if (! ayGdCode[" + sK + "][yGd] && anGdCodes[" + sK + "] < " + sGdMax + ")\n";
      sStore += "        ayGdCode[" + sK + "][yGd] = ++anGdCodes[" + sK + "];\n";
      sStore += "      if (! ayGdCode[" + sK + "][yGd]) bGd = 0;\n";
      sStore += "      uGd = (uGd << 4) | ayGdCode[" + sK + "][yGd];\n    }\n";
    }
    sStore += "    if (bGd)\n      apGd[uGd] = aDynamicT->m_aiPayload;\n  }\n";
  }
  sStore += "  L_GbyKeyCached_" + sStage + ":;\n";
  sCode.insert(pAgg, sStore);
  //  - before the key is built: pack the keys and try the cache
  std::string sTry;
  sTry += "  // the group of a short key from the cache of the handler (CombinedSrc::vGbyKeyCache)\n";
  sTry += "  bGkShort = 1;\n";
  for (size_t k = 0; k < vsCell.size(); k++) {
    std::string sK = std::to_string((long long) viWord[k]);
    if (vbInt[k]) {
      sTry += "  {\n    i8 iGkCell = " + vsCell[k] + ";\n    auGkKey[" + sK + "] = (u8)iGkCell;\n";
      sTry += "    if (iGkCell == C_DATUM_NULL)\n      bGkShort = 0;\n  }\n";
      continue;
    }
    std::string sK1 = std::to_string((long long) viWord[k] + 1);
    std::string sMax = bWide ? "16" : "8";
    sTry += "  {\n    i8 iGkCell = " + vsCell[k] + ";\n    auGkKey[" + sK + "] = 0;\n";
    if (bWide)
      sTry += "    auGkKey[" + sK1 + "] = 0;\n";
    sTry += "    if (iGkCell == C_DATUM_NULL || iGkCell == 0)\n      bGkShort = 0;\n    else {\n";
    sTry += "      const unsigned char* ayGk = (const unsigned char*)iGkCell;\n      int nGk;\n";
    sTry += "      for (nGk = 0; nGk < 8 && ayGk[nGk]; nGk++)\n        auGkKey[" + sK + "] |= (u8)ayGk[nGk] << (8 * nGk);\n";
    if (bWide)
      sTry += "      if (nGk == 8)\n        for (; nGk < 16 && ayGk[nGk]; nGk++)\n          auGkKey[" + sK1 + "] |= (u8)ayGk[nGk] << (8 * (nGk - 8));\n";
    sTry += "      if (nGk == " + sMax + ")\n        bGkShort = 0;\n    }\n  }\n";
  }
  sTry += "  if (bGkShort) {\n    uGkSlot = 0;\n";
  for (size_t k = 0; k < nWords; k++)
    sTry += "    uGkSlot = (uGkSlot ^ auGkKey[" + std::to_string((long long) k) + "]) * 0x9E3779B97F4A7C15ull;\n";
  sTry += "    uGkSlot >>= 60;\n    if (axGk[uGkSlot].aiPayload";
  for (size_t k = 0; k < nWords; k++)
    sTry += " && axGk[uGkSlot].auKey[" + std::to_string((long long) k) + "] == auGkKey[" + std::to_string((long long) k) + "]";
  sTry += ") {\n      aDynamicT->m_aiPayload = axGk[uGkSlot].aiPayload;\n      goto L_GbyKeyCached_" + sStage + ";\n    }\n  }\n";
  if (bDirect) {
    std::string sGd;
    sGd += "  // the group of single-byte keys by direct addressing (CombinedSrc::vGbyKeyCache)\n";
    sGd += "  bGdTry = 0;\n  {\n";
    std::string sTest, sIdx = "0";
    for (size_t k = 0; k < vsCell.size(); k++) {
      std::string sK = std::to_string((long long) k);
      sGd += "    i8 iGd" + sK + " = " + vsCell[k] + ";\n";
      sTest += std::string(k ? " && " : "") + "iGd" + sK + " != C_DATUM_NULL && iGd" + sK + " != 0";
    }
    sGd += "    if (" + sTest + ") {\n";
    sTest.clear();
    for (size_t k = 0; k < vsCell.size(); k++) {
      std::string sK = std::to_string((long long) k);
      sGd += "      const unsigned char* ayGd" + sK + " = (const unsigned char*)iGd" + sK + ";\n";
      sTest += std::string(k ? " && " : "") + "ayGd" + sK + "[0] && ! ayGd" + sK + "[1]";
      sIdx = "((" + sIdx + ") << 4 | ayGdCode[" + sK + "][ayGd" + sK + "[0]])";
    }
    sGd += "      if (" + sTest + ") {\n";
    sTest.clear();
    for (size_t k = 0; k < vsCell.size(); k++) {
      std::string sK = std::to_string((long long) k);
      sTest += std::string(k ? " && " : "") + "ayGdCode[" + sK + "][ayGd" + sK + "[0]]";
    }
    sGd += "        i8* aiGd = (" + sTest + ") ? apGd[" + sIdx + "] : 0;\n";
    sGd += "        if (aiGd) {\n          aDynamicT->m_aiPayload = aiGd;\n          goto L_GbyKeyCached_" + sStage + ";\n        }\n";
    sGd += "        bGdTry = 1;\n      }\n    }\n  }\n";
    sTry = sGd + sTry;
  }
  sCode.insert(pKey, sTry);
  //  - its locals
  size_t pBrace = sCode.find("{\n");
  if (pBrace == std::string::npos || pBrace > pKey)
    return;
  sCode.insert(pBrace + 2, "  u8 auGkKey[" + sN + "]; int bGkShort = 0; u8 uGkSlot = 0;\n"
                           "  struct { u8 auKey[" + sN + "]; i8* aiPayload; } axGk[16] = {{{0}, 0}};\n");
  if (bDirect)
    sCode.insert(pBrace + 2, "  unsigned char ayGdCode[2][256] = {{0}}; unsigned char anGdCodes[2] = {0, 0};\n"
                             "  i8* apGd[256] = {0}; int bGdTry = 0;\n");

  RASSERT(azHandler + sCode.size() < m_caCode + sizeof(m_caCode));
  memcpy(azHandler, sCode.data(), sCode.size());
  m_azCodeCrs = azHandler + sCode.size();
  *m_azCodeCrs = '\0';
}

/*----------------------------------------------------------------------------*/
/* Equalities of the filter behind an inner index join, tested first.         */
/*                                                                            */
/* TPC-H Q09 joins lineitem by l_partkey to the partsupp rows of a part and   */
/* then filters l_suppkey = ps_suppkey: three of four joined rows were built  */
/* (arriving columns copied, the joined row read) only to be dropped. TPC-H   */
/* Q07 joins lineitem by l_orderkey and keeps l_shipdate in two years, a      */
/* third of the rows. The conjuncts of the filter that follows the join in    */
/* the stage that compare a column of the joined table in the column cache    */
/* with an arriving column (=) or a constant (=, <>, <, <=, >, >=, BETWEEN;   */
/* integers and dates) are tested on the entry before anything else; an      */
/* entry that fails goes to the next one. The filter still runs.              */
/* Not for outer joins. Job tag /optimiser_off_join_eq_pre.                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vJoinEqPre(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_join_eq_pre>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if ((strncmp(a, "int iPdsRowHandler_", 19) == 0 || strncmp(a, "int iRowHandler_", 16) == 0 ||
         strncmp(a, "int iCrwHandler_", 16) == 0) && a[-1] == '\n') {
      azHandler = a;
      break;
    }
  if (! azHandler)
    return;
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);
  bool bChanged = false;
  m_iHjPairCell = m_iHjPairCol = -1;

  for (int n = 1; n < 16; n++) {
    std::string sN = std::to_string(n);
    // "L_IndexReturn_<n>:", then the join's last lines and the jump to the filter
    size_t r = sCode.find("  L_IndexReturn_" + sN + ":\n");
    if (r == std::string::npos)
      continue;
    std::string sFilterNo;
    {
      std::istringstream xR(sCode.substr(r, 400));
      std::vector<std::string> vR;
      for (std::string sLine; std::getline(xR, sLine) && vR.size() < 4; )
        if (sLine.find_first_not_of(" \t") != std::string::npos)
          vR.push_back(sLine);
      if (vR.size() < 4 || vR[1] != "  aHeadLine = aHeadLineSav;" || vR[2] != "  aDynamicT->m_iJoinedRows++;" ||
          vR[3].compare(0, 16, "  goto L_Filter_") != 0)
        continue;
      sFilterNo = vR[3].substr(16, vR[3].size() - 17);
    }
    size_t d = sCode.find("\tL_IndexDeref_" + sN + ":\n");
    if (d == std::string::npos || d > r)
      continue;
    std::string sJoin = sCode.substr(d, r - d);
    if (sJoin.find("bLeftOuterRow = true") != std::string::npos)
      continue;

    // the joined entry and its index
    size_t b = sJoin.find("iIndexBuffer = aDynamicT->m_xIndexInfoJ[");
    if (b == std::string::npos)
      continue;
    std::string sIx = sJoin.substr(b + 40, sJoin.find(']', b) - b - 40);   // after "...m_xIndexInfoJ["
    // the column cache of the joined row: mask and cells
    static const std::string sCcCall = "m_fp_aExtern_ColCacheJoin(iIndexBuffer, iIndexItem, (u8)";
    size_t c = sJoin.find(sCcCall);
    if (c == std::string::npos)
      continue;
    c += sCcCall.size();
    std::string sMask = sJoin.substr(c, sJoin.find(')', c) - c);
    std::map<std::string, std::string> mCc;     // TJ cell -> its cache column
    std::map<std::string, std::string> mIn;     // TJ cell -> the arriving cell it copies
    std::istringstream xIn(sJoin);
    for (std::string sLine; std::getline(xIn, sLine); ) {
      size_t e = sLine.find(".m_iAsI8 = ");
      size_t t = sLine.find("pSR_TJ_");
      if (e == std::string::npos || t == std::string::npos || t > e || sLine.back() != ';')
        continue;
      std::string sCell = sLine.substr(t, e + 8 - t);
      std::string sSrc = sLine.substr(e + 11, sLine.size() - e - 12);
      if (sSrc.compare(0, 6, "aaCcJ[") == 0 && sSrc.size() >= 20 && sSrc.compare(sSrc.size() - 12, 12, "[iIndexItem]") == 0)
        mCc[sCell] = sSrc.substr(6, sSrc.find(']') - 6);
      else if (sSrc.compare(0, 4, "pSR_") == 0 && sSrc.compare(sSrc.size() - 8, 8, ".m_iAsI8") == 0 &&
               sSrc.find_first_of("()[]+* ") == std::string::npos)
        mIn[sCell] = sSrc;
    }
    if (mCc.empty())
      continue;

    // the filter that follows the join
    std::string sFilter = "L_Filter_" + sFilterNo + ":\n";
    size_t f = sCode.find(sFilter, r);
    if (f == std::string::npos)
      continue;
    size_t f1 = sCode.find("\n  _PSH_", f);
    if (f1 != std::string::npos)
      f1++;
    size_t f2 = sCode.find("  _ASSIGN(bFilterResult)\n", f);
    if (f1 == std::string::npos || f2 == std::string::npos || f1 > f2)
      continue;
    std::vector<std::string> vLines;
    std::istringstream xF(sCode.substr(f1, f2 - f1));
    for (std::string sLine; std::getline(xF, sLine); )
      if (sLine.find_first_not_of(" \t") != std::string::npos)
        vLines.push_back(sLine);
    // the filter read as its macros push and pop: an operand is a cell or a
    // constant, a boolean the tests that must all hold for it to be true
    // (none: unknown). An AND joins the tests of both sides; an OR or a NOT
    // keeps none. Comparisons of a cached cell of the joined row with an
    // arriving cell (=) or a constant (=, <>, <, <=, >, >=, BETWEEN) of
    // integers or dates give a test. Any other macro: no test at all.
    struct Range { std::string sCol; long long iLo; long long iHi; };
    struct Item { int iKind; std::string s; std::vector<std::string> vTest; std::vector<Range> vRange; };   // 0 cell, 1 constant, 2 boolean
    std::vector<Item> vStack;
    bool bOk = true;
    auto bConst = [](const std::string& sV) {
      size_t i = (sV.size() && sV[0] == '-') ? 1 : 0;
      return i < sV.size() && sV.find_first_not_of("0123456789", i) == std::string::npos;
    };
    for (size_t i = 0; i < vLines.size() && bOk; i++) {
      const std::string& sL = vLines[i];
      if (sL.compare(0, 2, "  ") != 0 || sL.compare(sL.size() - 1, 1, ")") != 0) { bOk = false; break; }
      size_t o = sL.find('(');
      if (o == std::string::npos) { bOk = false; break; }
      std::string sOp = sL.substr(2, o - 2), sArg = sL.substr(o + 1, sL.size() - o - 2);
      if (sOp == "_PSH_COL") { vStack.push_back(Item{0, sArg, {}, {}}); continue; }
      if (sOp == "_PSH_INT" || sOp == "_PSH_DTE") {
        if (! bConst(sArg)) { bOk = false; break; }
        vStack.push_back(Item{1, sArg, {}, {}});
        continue;
      }
      if (sArg != "aDynamicT->m_iErrorCode") { bOk = false; break; }
      if (sOp == "_AND_BOLBOL" || sOp == "_OR_BOLBOL") {
        if (vStack.size() < 2 || vStack[vStack.size() - 1].iKind != 2 || vStack[vStack.size() - 2].iKind != 2) { bOk = false; break; }
        Item xB = vStack.back(); vStack.pop_back();
        Item& rA = vStack.back();
        if (sOp == "_AND_BOLBOL") {
          rA.vTest.insert(rA.vTest.end(), xB.vTest.begin(), xB.vTest.end());
          rA.vRange.insert(rA.vRange.end(), xB.vRange.begin(), xB.vRange.end());
        }
        else {
          rA.vTest.clear();
          rA.vRange.clear();
        }
        continue;
      }
      std::string sCmp;
      bool bTyped = sOp.size() > 7 && (sOp.compare(sOp.size() - 7, 7, "_INTINT") == 0 || sOp.compare(sOp.size() - 7, 7, "_DTEDTE") == 0);
      std::string sBase = bTyped ? sOp.substr(0, sOp.size() - 7) : sOp;
      if (bTyped && sBase == "_BET") {
        // lo hi x: x between lo and hi
        if (vStack.size() < 3) { bOk = false; break; }
        Item xX = vStack.back(); vStack.pop_back();
        Item xHi = vStack.back(); vStack.pop_back();
        Item xLo = vStack.back(); vStack.pop_back();
        Item xR{2, "", {}, {}};
        if (xX.iKind == 0 && mCc.count(xX.s) && xLo.iKind == 1 && xHi.iKind == 1) {
          std::string sV = "aaPre[" + mCc[xX.s] + "][iPreItem]";
          xR.vTest.push_back(sV + " == C_DATUM_NULL || " + sV + " < " + xLo.s + "LL || " + sV + " > " + xHi.s + "LL");
          xR.vRange.push_back(Range{mCc[xX.s], std::stoll(xLo.s), std::stoll(xHi.s)});
        }
        vStack.push_back(xR);
        continue;
      }
      static const std::map<std::string, std::string> mFail =   // A op B fails: the negation
        {{"_EQ", "!="}, {"_NE", "=="}, {"_LT", ">="}, {"_LE", ">"}, {"_GT", "<="}, {"_GE", "<"}};
      static const std::map<std::string, std::string> mSwap =   // A op B as B op' A
        {{"_EQ", "_EQ"}, {"_NE", "_NE"}, {"_LT", "_GT"}, {"_LE", "_GE"}, {"_GT", "_LT"}, {"_GE", "_LE"}};
      if (! bTyped || ! mFail.count(sBase) || vStack.size() < 2) { bOk = false; break; }
      Item xB = vStack.back(); vStack.pop_back();
      Item xA = vStack.back(); vStack.pop_back();
      Item xR{2, "", {}, {}};
      if (xA.iKind == 1 && xB.iKind == 0) {   // constant op cell: cell op' constant
        std::swap(xA, xB);
        sBase = mSwap.at(sBase);
      }
      if (xA.iKind == 0 && mCc.count(xA.s)) {
        std::string sV = "aaPre[" + mCc[xA.s] + "][iPreItem]";
        if (xB.iKind == 1) {
          xR.vTest.push_back(sV + " == C_DATUM_NULL || " + sV + " " + mFail.at(sBase) + " " + xB.s + "LL");
          long long iC = std::stoll(xB.s);
          if (sBase != "_NE" && iC > LLONG_MIN + 1 && iC < LLONG_MAX - 1)
            xR.vRange.push_back(Range{mCc[xA.s], sBase == "_GT" ? iC + 1 : (sBase == "_LT" || sBase == "_LE") ? LLONG_MIN + 1 : iC,
                                      sBase == "_LT" ? iC - 1 : (sBase == "_GT" || sBase == "_GE") ? LLONG_MAX - 1 : iC});
        }
        else if (xB.iKind == 0 && mIn.count(xB.s) && sBase == "_EQ")
          xR.vTest.push_back(sV + " != " + mIn[xB.s] + " || " + mIn[xB.s] + " == C_DATUM_NULL");
      }
      else if (xB.iKind == 0 && mCc.count(xB.s) && xA.iKind == 0 && mIn.count(xA.s) && sBase == "_EQ") {
        std::string sV = "aaPre[" + mCc[xB.s] + "][iPreItem]";
        xR.vTest.push_back(sV + " != " + mIn[xA.s] + " || " + mIn[xA.s] + " == C_DATUM_NULL");
      }
      vStack.push_back(xR);
    }
    std::string sTest, sScanRange;
    if (bOk && vStack.size() == 1 && vStack[0].iKind == 2 &&
        ! AM::JOB::bHasTag("<optimiser_off_hash_join_scan_range>"_Stz))
      for (const Range& x : vStack[0].vRange)
        sScanRange += "  vExtern_HashJoinScanRange(&aDynamicT->m_xIndexInfoJ[" + sIx + "], " + x.sCol + ", " +
                      std::to_string(x.iLo) + "LL, " + std::to_string(x.iHi) + "LL);\n";
    if (bOk && vStack.size() == 1 && vStack[0].iKind == 2)
      for (const std::string& sT : vStack[0].vTest)
        sTest += std::string(sTest.empty() ? "" : " ||\n        ") + "(" + sT + ")";
    else
      bOk = false;
    if (! bOk || sTest.empty())
      continue;

    // after the end of the entries of the key
    std::string sUpper = "\t\tgoto L_AdvanceNextRowT;\n\t}\n";
    size_t u = sCode.find(sUpper, d);
    if (u == std::string::npos || u > r)
      continue;
    u += sUpper.size();
    std::string sPre =
      "  // the equalities of the filter on the cached columns first (CombinedSrc::vJoinEqPre)\n"
      "  {\n"
      "    i8 iPreBuffer = aDynamicT->m_xIndexInfoJ[" + sIx + "].m_aEntInt->Rrf.m_uBuffer;\n"
      "    i8 iPreItem   = aDynamicT->m_xIndexInfoJ[" + sIx + "].m_aEntInt->Rrf.m_uItem;\n"
      "    i8** aaPre = (i8**)aDynamicT->m_fp_aExtern_ColCacheJoin(iPreBuffer, iPreItem, (u8)" + sMask + ");\n"
      "    if (aaPre && (" + sTest + ")) {\n"
      "      aDynamicT->m_iJoinedRows++;\n"
      "      goto L_AdvanceNextRowJ_" + sN + ";\n"
      "    }\n"
      "  }\n";
    sCode.insert(u, sPre);
    // the ranges also in the scan of a hash join: rows out of them are not
    // looked up in the stored rows (vExtern_HashJoinScanRange)
    size_t h = sCode.find("  L_HJScan" + sN + ":\n");
    // an equality with a column that is not the key: HashJoin::iPairCell
    if (h != std::string::npos && h < d)
      for (const std::string& sT : vStack[0].vTest) {
        static const std::string sCol0 = "aaPre[", sCol1 = "][iPreItem] != pSR_IT_0->C";
        size_t e = sT.find(sCol1);
        if (sT.compare(0, sCol0.size(), sCol0) != 0 || e == std::string::npos)
          continue;
        const i8 iCol = atoll(sT.c_str() + sCol0.size()), iCell = atoll(sT.c_str() + e + sCol1.size());
        if (iCol != m_iHjKeyCol && iCol < 64 && iCell < 64) {
          m_iHjPairCol = iCol;
          m_iHjPairCell = iCell;
          break;
        }
      }
    if (! sScanRange.empty() && h != std::string::npos && h < d) {
      h += 12 + sN.size();
      sCode.insert(h, "  vExtern_HashJoinScanRange(&aDynamicT->m_xIndexInfoJ[" + sIx + "], -1, 0, 0);\n" + sScanRange);
    }
    bChanged = true;
  }
  if (! bChanged)
    return;

  m_azCodeCrs = azHandler;
  *m_azCodeCrs = '\0';
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.c_str());
}

/*----------------------------------------------------------------------------*/
/* the hash slots of the group keys of the next rows, asked for ahead         */
/*----------------------------------------------------------------------------*/
// A scan of cached columns that groups by an integer key read straight from a
// cached column (TPC-H Q18: l_orderkey of lineitem): every 64 rows the slots
// of the keys of the next 64 rows are prefetched
// (vExtern_GbyHashPrefetchInt), so that their cache misses overlap instead of
// each row waiting for its own. Job tag /optimiser_off_gby_prefetch.
void CombinedSrc::vGbyPrefetch(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_gby_prefetch>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if (strncmp(a, "int iCrwHandler_", 16) == 0 && a[-1] == '\n') {
      azHandler = a;
      break;
    }
  if (! azHandler)
    return;
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);

  // the key: one cell, assigned to the work entry of payload list n, found
  // with the integer hash
  static const std::string sAssign = "  _ASSIGN(*(i8*)aDynamicT->m_xIndexInfoPL[";
  size_t a = sCode.find(sAssign);
  if (a == std::string::npos || sCode.find(sAssign, a + 1) != std::string::npos)
    return;
  size_t n0 = a + sAssign.size(), n1 = sCode.find("].m_aEntKey)\n", n0);
  if (n1 == std::string::npos || n1 - n0 > 3)
    return;
  std::string sN = sCode.substr(n0, n1 - n0);
  if (sCode.find("aExtern_GbyHashFindInt(&aDynamicT->m_xIndexInfoPL[" + sN + "]") == std::string::npos)
    return;
  size_t p = sCode.rfind("\n", a - 1);
  if (p == std::string::npos)
    return;
  size_t q = sCode.rfind("\n", p - 1);
  std::string sPush = sCode.substr(q + 1, p - q - 1);
  static const std::string sPsh = "  _PSH_COL(";
  if (sPush.compare(0, sPsh.size(), sPsh) != 0 || sPush.back() != ')')
    return;
  std::string sCell = sPush.substr(sPsh.size(), sPush.size() - sPsh.size() - 1);
  // the cell from a cached column
  std::string sCache = "    " + sCell + " = aDynamicT->m_aaColCache[";
  size_t c = sCode.find(sCache);
  if (c == std::string::npos)
    return;
  size_t c0 = c + sCache.size(), c1 = sCode.find("][i_Row];\n", c0);
  if (c1 == std::string::npos || c1 - c0 > 2)
    return;
  std::string sCol = sCode.substr(c0, c1 - c0);
  static const std::string sBlock = "  if (aDynamicT->m_bColCache) {\n";
  size_t b = sCode.rfind(sBlock, c);
  if (b == std::string::npos)
    return;
  sCode.insert(b + sBlock.size(),
    "    // the slots of the keys of the next rows (CombinedSrc::vGbyPrefetch)\n"
    "    if ((i_Row & 63) == 0)\n"
    "      vExtern_GbyHashPrefetchInt(&aDynamicT->m_xIndexInfoPL[" + sN + "], aDynamicT->m_aaColCache[" + sCol + "], i_Row, aDynamicT->m_nRows);\n");

  m_azCodeCrs = azHandler;
  *m_azCodeCrs = '\0';
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.c_str());
}

/*----------------------------------------------------------------------------*/
/* The aggregates of a GROUP BY in fixed precision (called by vAggLocals).    */
/*                                                                            */
/* The macros of an aggregate work on a stack in memory, and each tests the   */
/* error code, both operands for NULL and the scales again: TPC-H Q01 runs    */
/* some thirty of them for every row of lineitem. DuckDB adds DECIMALs as     */
/* integers of a scale it knows. Here the block of macros is run once at      */
/* compile time on a stack of names, and what comes out is straight-line code */
/* on locals: every row cell loaded and tested for NULL once, the sums,       */
/* differences and products as 64-bit integers with their scales (the macros  */
/* _FX_... of MathMacros.h, the 64-bit paths of bBcd_add and bBcd_mul), the   */
/* new payload cells stored at the end. A row that needs anything else (a     */
/* NULL, the first row of a group, operands of different scales, a sum past   */
/* the mantissa) jumps to the macros, which follow unchanged, before anything */
/* is stored; the results are the same digit for digit.                       */
/* Only SUM, COUNT and AVG over +, - and * of DECIMALs; anything else in the   */
/* block: no fast path. rsBlock: the macros (locals of vAggLocals); sId: for  */
/* the labels. Job tag /optimiser_off_agg_fixed.                              */
/*----------------------------------------------------------------------------*/
static bool bAggFixed(const std::string& rsBlock, const std::string& sId, std::string* psFast)
{
  enum { V_RAW, V_CELL, V_BCD, V_INT, V_SUM };
  struct Val { int eKind; std::string s; };
  std::vector<Val> vStack;
  std::map<std::string, std::string> mLoaded;        // row cell -> its BCD local
  std::map<std::string, Val> mCse;                   // iAggCse<n> -> its value
  std::vector<std::pair<std::string, std::string>> vStore;
  std::set<std::string> setStored;
  std::string sCode, sDecl;
  const std::string sL = "L_AggFxGen_" + sId;
  int nBcd = 0, nInt = 0, nOps = 0, nSum = 0;
  std::string sSlow;
  auto sNewBcd = [&]() { std::string x = "xFx" + std::to_string(nBcd++); sDecl += "    union Bcd_T " + x + ";\n"; return x; };
  // a value as a BCD local: a row cell is loaded and tested once
  auto bBcd = [&](Val& r) {
    if (r.eKind == V_BCD)
      return true;
    if (r.eKind != V_RAW)
      return false;
    auto it = mLoaded.find(r.s);
    if (it == mLoaded.end()) {
      std::string x = sNewBcd();
      sCode += "    _FX_BCD(" + x + ", " + r.s + ", " + sL + ")\n";
      it = mLoaded.emplace(r.s, x).first;
    }
    r = {V_BCD, it->second};
    return true;
  };
  for (size_t a = 0; a < rsBlock.size(); ) {
    size_t e = rsBlock.find('\n', a);
    if (e == std::string::npos) e = rsBlock.size();
    std::string sLine = rsBlock.substr(a, e - a);
    a = e + 1;
    if (sLine.find_first_not_of(" \t") == std::string::npos)
      continue;
    size_t o = sLine.find('(');
    if (sLine.compare(0, 3, "  _") != 0 || o == std::string::npos || sLine.back() != ')')
      return false;
    std::string sOp = sLine.substr(2, o - 2);
    std::string sArg = sLine.substr(o + 1, sLine.size() - o - 2);
    if (sOp == "_PSH_COL") {
      if (sArg.compare(0, 8, "aiAggPl[") == 0) {
        if (setStored.count(sArg))
          return false;                         // a cell read after it was written
        vStack.push_back({V_CELL, sArg});
      }
      else if (sArg.compare(0, 7, "iAggCse") == 0) {
        auto it = mCse.find(sArg);
        if (it == mCse.end())
          return false;
        vStack.push_back(it->second);
      }
      else if (sArg.compare(0, 3, "pSR") == 0 && sArg.size() > 9 && sArg.compare(sArg.size() - 8, 8, ".m_iAsI8") == 0 &&
               sArg.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_->.") == std::string::npos)
        vStack.push_back({V_RAW, sArg});
      else
        return false;
    }
    else if (sOp == "_PSH_BCD") {
      if (sArg.empty() || sArg.find_first_not_of("-0123456789") != std::string::npos)
        return false;
      std::string x = sNewBcd();
      sCode += "    " + x + ".m_iAsI8 = (i8)" + sArg + "LL;\n";
      vStack.push_back({V_BCD, x});
    }
    else if (sOp == "_SUM_AT")
      ;                                         // the cell of the sum that follows: it is on the stack
    else if (sOp == "_ADD_BCDBCD" || sOp == "_SUB_BCDBCD" || sOp == "_MUL_BCDBCD") {
      if (sArg != "iAggErr" || vStack.size() < 2)
        return false;
      Val b = vStack.back(); vStack.pop_back();
      Val a2 = vStack.back(); vStack.pop_back();
      if (! bBcd(a2) || ! bBcd(b))
        return false;
      std::string x = sNewBcd();
      sCode += std::string("    ") + (sOp == "_ADD_BCDBCD" ? "_FX_ADD(" : sOp == "_SUB_BCDBCD" ? "_FX_SUB(" : "_FX_MUL(") +
               x + ", " + a2.s + ", " + b.s + ", " + sL + ")\n";
      vStack.push_back({V_BCD, x});
      nOps++;
    }
    else if (sOp == "_SUM_BCDBCD") {
      if (sArg != "iAggErr" || vStack.size() < 2)
        return false;
      Val c = vStack.back(); vStack.pop_back();     // the payload cell, pushed last
      Val v = vStack.back(); vStack.pop_back();
      if (c.eKind != V_CELL || ! bBcd(v))
        return false;
      // (a sum is only stored: its value may come late, from _FX_SUM_SLOW)
      if (nSum == 64)
        return false;
      std::string xC = sNewBcd(), x = sNewBcd();
      std::string sBit = "(u8)1 << " + std::to_string(nSum++);
      sCode += "    _FX_BCD(" + xC + ", " + c.s + ", " + sL + ")\n";
      sCode += "    _FX_SUM(" + x + ", " + xC + ", " + v.s + ", uFxSlow, " + sBit + ")\n";
      sSlow += "    _FX_SUM_SLOW(" + x + ", " + xC + ", " + v.s + ", " + c.s + ", uFxSlow, " + sBit + ", " + sL + ")\n";
      vStack.push_back({V_SUM, x});
      nOps++;
    }
    else if (sOp == "_INC_IFNOTNULL" || sOp == "_INC_INT") {
      if (sArg != "iAggErr" || vStack.empty())
        return false;
      Val c = vStack.back(); vStack.pop_back();     // the count
      if (c.eKind != V_CELL)
        return false;
      if (sOp == "_INC_IFNOTNULL") {
        if (vStack.empty())
          return false;
        Val v = vStack.back(); vStack.pop_back();
        if (v.eKind == V_RAW) {
          if (! mLoaded.count(v.s))                 // (a loaded cell is tested already)
            sCode += "    _FX_NOTNULL(" + v.s + ", " + sL + ")\n";
        }
        else if (v.eKind != V_BCD)
          return false;
      }
      else
        sCode += "    _FX_NOTNULL(" + c.s + ", " + sL + ")\n";
      std::string x = "iFx" + std::to_string(nInt++);
      sDecl += "    i8 " + x + ";\n";
      sCode += "    " + x + " = " + c.s + " + 1;\n";
      vStack.push_back({V_INT, x});
    }
    else if (sOp == "_ASSIGN") {
      if (vStack.empty())
        return false;
      Val v = vStack.back(); vStack.pop_back();
      if (sArg.compare(0, 7, "iAggCse") == 0) {
        if (! bBcd(v))
          return false;
        mCse[sArg] = v;
      }
      else if (sArg.compare(0, 8, "aiAggPl[") == 0) {
        if (v.eKind != V_BCD && v.eKind != V_INT && v.eKind != V_SUM)
          return false;
        if (! setStored.insert(sArg).second)
          return false;
        vStore.push_back({sArg, v.eKind == V_INT ? v.s : v.s + ".m_iAsI8"});
      }
      else
        return false;
    }
    else
      return false;
  }
  if (! vStack.empty() || vStore.empty() || nOps == 0)
    return false;
  std::string sOut = "  // fixed precision in locals; a row that needs more: the macros below (CombinedSrc bAggFixed)\n";
  sOut += "  if (iAggErr == (i8)EC_NONE) {\n" + sDecl + "    u8 uFxSlow = 0;\n" + sCode;
  if (nSum > 0)
    sOut += "    if (uFxSlow) {\n" + sSlow + "    }\n";
  for (const auto& x : vStore)
    sOut += "    " + x.first + " = " + x.second + ";\n";
  sOut += "    goto L_AggFxDone_" + sId + ";\n  }\n  " + sL + ":;\n";
  *psFast = sOut;
  return true;
}

/*----------------------------------------------------------------------------*/
/* The aggregates of a GROUP BY, computed with fewer loads and once.          */
/*                                                                            */
/* The macros of the aggregates read and write the error code and the payload */
/* through aDynamicT, and every value they push is an i8 store that may alias */
/* them, so each macro loads both again. Here they use locals, written back   */
/* at the end. An aggregate whose expression is the start of a later one      */
/* (TPC-H Q01: l_extendedprice * (1 - l_discount) in sum_disc_price and in    */
/* sum_charge) keeps its value in a local that the later one pushes.          */
/* Only blocks of macros on the row and the payload; job tag                  */
/* /optimiser_off_agg_locals.                                                 */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAggLocals(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_agg_locals>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  // the handler
  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if ((strncmp(a, "int iPdsRowHandler_", 19) == 0 || strncmp(a, "int iRowHandler_", 16) == 0 ||
         strncmp(a, "int iCrwHandler_", 16) == 0) && a[-1] == '\n') {
      azHandler = a;
      break;
    }
  if (! azHandler)
    return;
  // (the HAVING rewrite keeps offsets into this handler: leave it alone)
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);

  static const std::string sAgg = "// aggregate the payload\n";
  static const std::string sEnd = "  // check for error\n  if (aDynamicT->m_iErrorCode != (i8)EC_NONE) {\n";
  static const std::string sErr = "(aDynamicT->m_iErrorCode)";
  static const std::string sPl  = "aDynamicT->m_aiPayload[";
  bool bChanged = false;
  int nBlock = 0;
  size_t a = 0;
  while ((a = sCode.find(sAgg, a)) != std::string::npos) {
    a += sAgg.size();
    // the macros: from the first "  _" line to the error check
    size_t b = a;
    while (b < sCode.size() && sCode.compare(b, 3, "  _") != 0) {
      size_t e = sCode.find('\n', b);
      if (e == std::string::npos) break;
      b = e + 1;
    }
    size_t z = sCode.find(sEnd, b);
    if (z == std::string::npos)
      break;
    std::vector<std::string> vLines;
    bool bOk = true;
    for (size_t c = b; c < z; ) {
      size_t e = sCode.find('\n', c);
      std::string sLine = sCode.substr(c, e - c);
      c = e + 1;
      if (sLine.find_first_not_of(" \t") == std::string::npos)
        continue;
      if (sLine.compare(0, 3, "  _") != 0 || sLine.find("aExtern") != std::string::npos ||
          sLine.find("m_fp_") != std::string::npos || sLine.find("STR") != std::string::npos ||
          sLine.find("VCH") != std::string::npos) {
        bOk = false;
        break;
      }
      vLines.push_back(sLine);
    }
    if (! bOk || vLines.empty()) {
      a = z;
      continue;
    }

    // the aggregates: each ends with _ASSIGN of its payload cell; its
    // expression is what comes before the push of that cell
    struct Agg { size_t iFrom, iTo, nExpr; };
    std::vector<Agg> vAgg;
    for (size_t i = 0, iFrom = 0; i < vLines.size(); i++)
      if (vLines[i].compare(0, 10 + sPl.size(), "  _ASSIGN(" + sPl) == 0) {
        Agg x = {iFrom, i + 1, 0};
        std::string sCell = vLines[i].substr(10);
        sCell.pop_back();                       // ")"
        for (size_t k = iFrom; k < i; k++)
          if (vLines[k] == "  _PSH_COL(" + sCell + ")") { x.nExpr = k - iFrom; break; }
        vAgg.push_back(x);
        iFrom = i + 1;
      }
    if (vAgg.empty() || vAgg.back().iTo != vLines.size()) {
      a = z;
      continue;
    }

    // shared expressions: one aggregate's whole expression (two lines at
    // least) starting a later one
    std::vector<std::string> vOut;
    std::vector<int> viCse(vAgg.size(), -1);       // the local an aggregate keeps
    std::vector<std::pair<int,size_t>> vxUse(vAgg.size(), {-1, 0});  // local used, lines it replaces
    int nCse = 0;
    for (size_t i = 0; i < vAgg.size(); i++) {
      size_t n = vAgg[i].nExpr;
      if (n < 2)
        continue;
      for (size_t j = i + 1; j < vAgg.size(); j++) {
        if (vxUse[j].first >= 0 || vAgg[j].nExpr < n)
          continue;
        bool bSame = true;
        for (size_t k = 0; k < n && bSame; k++)
          bSame = vLines[vAgg[i].iFrom + k] == vLines[vAgg[j].iFrom + k];
        if (! bSame)
          continue;
        if (viCse[i] < 0)
          viCse[i] = nCse++;
        vxUse[j] = {viCse[i], n};
      }
    }
    std::string sBlock;
    for (size_t i = 0; i < vAgg.size(); i++) {
      size_t k = vAgg[i].iFrom;
      if (vxUse[i].first >= 0) {
        sBlock += "  _PSH_COL(iAggCse" + std::to_string(vxUse[i].first) + ")\n";
        k += vxUse[i].second;
      }
      for (; k < vAgg[i].iTo; k++) {
        if (viCse[i] >= 0 && k == vAgg[i].iFrom + vAgg[i].nExpr)
          sBlock += "  _ASSIGN(iAggCse" + std::to_string(viCse[i]) + ")\n  _PSH_COL(iAggCse" +
                    std::to_string(viCse[i]) + ")\n";
        sBlock += vLines[k] + "\n";
      }
      sBlock += "\n";
    }
    for (size_t p; (p = sBlock.find(sErr)) != std::string::npos; )
      sBlock.replace(p, sErr.size(), "(iAggErr)");
    for (size_t p; (p = sBlock.find(sPl)) != std::string::npos; )
      sBlock.replace(p, sPl.size(), "aiAggPl[");
    if (sBlock.find("aDynamicT") != std::string::npos) {
      a = z;
      continue;                                 // something else of aDynamicT: leave it
    }
    std::string sHead = "  {\n  i8 iAggErr = aDynamicT->m_iErrorCode;\n  i8* aiAggPl = aDynamicT->m_aiPayload;\n";
    for (int k = 0; k < nCse; k++)
      sHead += "  i8 iAggCse" + std::to_string(k) + ";\n";
    // the same in fixed precision first (bAggFixed)
    std::string sFast, sFastEnd;
    if (! AM::JOB::bHasTag("<optimiser_off_agg_fixed>"_Stz)) {
      size_t u = sCode.find('_'), o = sCode.find('(');
      std::string sId = (u != std::string::npos && o != std::string::npos && u < o ? sCode.substr(u + 1, o - u - 1) : std::string("X")) +
                        "_" + std::to_string(nBlock);
      if (sId.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos &&
          bAggFixed(sBlock, sId, &sFast))
        sFastEnd = "  L_AggFxDone_" + sId + ":;\n";
      else
        sFast.clear();
    }
    sBlock = sHead + sFast + sBlock + sFastEnd + "  aDynamicT->m_iErrorCode = iAggErr;\n  }\n";
    sCode.replace(b, z - b, sBlock);
    bChanged = true;
    nBlock++;
    a = b + sBlock.size();
  }
  if (! bChanged)
    return;

  m_azCodeCrs = azHandler;
  *m_azCodeCrs = '\0';
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.c_str());
}

/*----------------------------------------------------------------------------*/
/* A join constraint that reads the joined row only, from the column cache     */
/* (the cells loaded from aaCcJ), is evaluated a buffer at a time.             */
/*                                                                            */
/* TPC-H Q13 joins each customer with its orders and tests                    */
/* o_comment NOT LIKE '%special%requests%' on every joined row. The rows come */
/* in the order of the customers, so each comment was a cache miss and the   */
/* match ran on it in isolation: 200 ms of the stage's 313 (local, four      */
/* partitions), where a scan of all orders with the same test takes 35. Now  */
/* the first time a row of a buffer is joined, a generated function          */
/* (vJoinPred_<stage>_<n>) evaluates the constraint for every row of that     */
/* buffer in storage order, from the cached columns, into a byte per row     */
/* that the column cache keeps with the buffer's snapshot                    */
/* (aExtern_ColCacheJoinPred, keyed by a hash of the function). The join     */
/* reads the byte. A row whose test raised an error (byte 2), a buffer that   */
/* is not cached, or no slot left: the constraint as before.                  */
/* Job tag /optimiser_off_join_pred.                                          */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vJoinPred(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_join_pred>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  // the handler
  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if ((strncmp(a, "int iPdsRowHandler_", 19) == 0 || strncmp(a, "int iRowHandler_", 16) == 0 ||
         strncmp(a, "int iCrwHandler_", 16) == 0) && a[-1] == '\n') {
      azHandler = a;
      break;
    }
  if (! azHandler)
    return;
  // (the HAVING rewrite keeps offsets into this handler: leave it alone)
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);
  size_t pName = sCode.find(' ') + 1;
  size_t pParen = sCode.find('(');
  std::string sStage = sCode.substr(pName, pParen - pName);
  for (char& c : sStage)
    if (! isalnum((unsigned char) c))
      c = '_';

  static const std::string sCcj = "    i8** aaCcJ = (i8**)aDynamicT->m_fp_aExtern_ColCacheJoin(iIndexBuffer, iIndexItem, (u8)";
  static const std::string sJc  = "  // join constraint\n\tszStrArea = aDynamicT->m_xRowInfoTJ[0].m_acStrArea;\n";
  static const std::string sAsg = "    _ASSIGN(bFilterResult)\n";
  std::string sFuns;
  int nDone = 0;
  size_t pFrom = 0;
  for (;;) {
    // a join's column cache block, then its constraint
    size_t pC = sCode.find(sCcj, pFrom);
    if (pC == std::string::npos)
      break;
    pFrom = pC + sCcj.size();
    size_t pNextC = sCode.find(sCcj, pFrom);
    size_t pJ = sCode.find(sJc, pFrom);
    if (pJ == std::string::npos || (pNextC != std::string::npos && pJ > pNextC))
      continue;
    // the cells loaded: "      pSR_TJ_<n>->C..._X.m_iAsI8 = aaCcJ[k][iIndexItem];"
    std::map<std::string, int> oCellCol;
    size_t pLoad = sCode.find('\n', pC) + 1;
    size_t pLoadEnd = sCode.find("      goto L_CcJoinRet", pLoad);
    if (pLoadEnd == std::string::npos || pLoadEnd > pJ)
      continue;
    for (size_t a = pLoad; a < pLoadEnd; ) {
      size_t b = sCode.find('\n', a);
      std::string sLine = sCode.substr(a, b - a);
      a = b + 1;
      size_t q = sLine.find(" = aaCcJ[");
      size_t f = sLine.find_first_not_of(' ');
      if (q == std::string::npos || f == std::string::npos)
        continue;
      oCellCol[sLine.substr(f, q - f)] = atoi(sLine.c_str() + q + 9);
    }
    if (oCellCol.empty())
      continue;
    // the constraint: macros only, up to the assignment
    size_t pM = pJ + sJc.size();
    size_t pA = sCode.find(sAsg, pM);
    if (pA == std::string::npos || (pNextC != std::string::npos && pA > pNextC))
      continue;
    std::string sMacros = sCode.substr(pM, pA - pM);
    bool bOk = true;
    u8 uMask = 0;
    std::string sBody;
    for (size_t a = 0; a < sMacros.size() && bOk; ) {
      size_t b = sMacros.find('\n', a);
      std::string sLine = sMacros.substr(a, b - a);
      a = b + 1;
      size_t f = sLine.find_first_not_of(" \t");
      if (f == std::string::npos)
        continue;
      if (sLine[f] != '_' || sLine.find("ALLOC") != std::string::npos || sLine.find("szStrArea") != std::string::npos ||
          sLine.find("pSR_IT_") != std::string::npos || sLine.find("pSR_PT_") != std::string::npos ||
          sLine.find("pSR_TO_") != std::string::npos || sLine.find("_CELL_ADDRESS") != std::string::npos) {
        bOk = false;
        break;
      }
      // cells of the joined row: from the cached columns of the buffer
      for (size_t c = sLine.find("pSR_TJ_"); c != std::string::npos; c = sLine.find("pSR_TJ_", c)) {
        size_t e = sLine.find(".m_iAsI8", c);
        if (e == std::string::npos) { bOk = false; break; }
        std::string sCell = sLine.substr(c, e + 8 - c);
        auto it = oCellCol.find(sCell);
        if (it == oCellCol.end()) { bOk = false; break; }
        uMask |= (u8) 1 << it->second;
        std::string sNew = "aaCcJ[" + std::to_string(it->second) + "][i_JpRow]";
        sLine.replace(c, sCell.size(), sNew);
        c += sNew.size();
      }
      // nothing else of the handler's state
      if (bOk && sLine.find("aDynamicT->") != std::string::npos &&
          sLine.find("(aDynamicT->m_iErrorCode)") == std::string::npos)
        bOk = false;
      sBody += "    " + sLine.substr(f) + "\n";
    }
    if (! bOk || ! uMask)
      continue;

    // A join filter among the tests ("<cell> <code> bloomHas", put into the
    // constraint by Stencil::vBloomPlans), with nothing but ANDs behind it: a
    // row the filter does not have fails the constraint. The scan of a hash
    // join then tests the filter on the cached cells of the buffer before it
    // looks a key up in the stored rows (vExtern_HashJoinScanBloom). TPC-H Q09
    // at SF100 on two nodes: lineitem joined to the stored orders, 600 million
    // rows looked up and decoded (215 ns a row, 129 s over 48 partitions) for
    // the 5% whose part is green. Job tag /optimiser_off_hash_join_scan_filter.
    bool bHasJoinFilter = sBody.find("_BLOOM_HAS(") != std::string::npos;
    if (bHasJoinFilter && ! AM::JOB::bHasTag("<optimiser_off_hash_join_scan_filter>"_Stz)) {
      std::vector<std::string> vL;
      std::istringstream xB(sBody);
      for (std::string sLine; std::getline(xB, sLine); )
        vL.push_back(sLine.substr(sLine.find_first_not_of(' ')));
      std::string sScan;
      for (size_t i = 2; i < vL.size(); i++) {
        if (vL[i].compare(0, 11, "_BLOOM_HAS(") != 0)
          continue;
        bool bAnds = true;
        for (size_t j = i + 1; j < vL.size() && bAnds; j++)
          bAnds = vL[j].compare(0, 12, "_AND_BOLBOL(") == 0 || vL[j].compare(0, 11, "_BLOOM_HAS(") == 0 ||
                  vL[j].compare(0, 9, "_PSH_COL(") == 0 || vL[j].compare(0, 9, "_PSH_INT(") == 0;
        const std::string& sC = vL[i - 2];
        const std::string& sK = vL[i - 1];
        static const std::string sColPush = "_PSH_COL(aaCcJ[";
        if (! bAnds || sC.compare(0, sColPush.size(), sColPush) != 0 || sK.compare(0, 9, "_PSH_INT(") != 0 || sK.back() != ')')
          continue;
        std::string sCol = sC.substr(sColPush.size(), sC.find(']') - sColPush.size());
        std::string sKey = sK.substr(9, sK.size() - 10);
        if (sCol.find_first_not_of("0123456789") != std::string::npos || sKey.find_first_not_of("0123456789") != std::string::npos)
          continue;
        sScan += ", " + sCol + ", " + sKey + "LL);\n";
      }
      // at the start of the scan of this join: "  L_HJScan<n>:" in front of its "\tL_IndexDeref_<n>:"
      size_t pD = sCode.rfind("\tL_IndexDeref_", pC);
      if (! sScan.empty() && pD != std::string::npos) {
        size_t pN = pD + 14;
        std::string sN = sCode.substr(pN, sCode.find(':', pN) - pN);
        std::string sLabel = "  L_HJScan" + sN + ":\n";
        size_t pH = sCode.rfind(sLabel, pD);
        size_t pX = sCode.rfind("iIndexBuffer = aDynamicT->m_xIndexInfoJ[", pC);
        if (pH != std::string::npos && pX != std::string::npos && pX > pD) {
          std::string sIx = sCode.substr(pX + 40, sCode.find(']', pX) - pX - 40);
          std::string sCalls;
          for (size_t a = 0; a < sScan.size(); ) {
            size_t b = sScan.find('\n', a);
            sCalls += "  vExtern_HashJoinScanBloom(&aDynamicT->m_xIndexInfoJ[" + sIx + "]" + sScan.substr(a, b + 1 - a);
            a = b + 1;
          }
          // behind the lines vJoinEqPre put there (they forget the ranges first)
          size_t pIns = pH + sLabel.size();
          while (sCode.compare(pIns, 28, "  vExtern_HashJoinScanRange(") == 0)
            pIns = sCode.find('\n', pIns) + 1;
          sCode.insert(pIns, sCalls);
          pC += sCalls.size(); pJ += sCalls.size(); pM += sCalls.size(); pA += sCalls.size();
          pFrom += sCalls.size();
        }
      }
    }

    // the function and its id (a hash of its text)
    std::string sFun = "vJoinPred_" + sStage + "_" + std::to_string(nDone);
    u8 uId = 1469598103934665603ull;
    for (char c : sBody)
      uId = (uId ^ (unsigned char) c) * 1099511628211ull;
    uId = (uId ^ uMask) * 1099511628211ull;
    // The bytes of a buffer are kept by this id for the statements that come
    // after. With a join filter among the tests they hold what that filter
    // had: only this code may read them again. (Before the filters had a mark
    // of their statement, TPC-H Q08 and Q09 at SF100 made the same function,
    // and Q09 read the bytes of Q08's filter: the wrong rows of #105.) The
    // mark has 15 bits, so the id takes a number of this process as well.
    if (bHasJoinFilter) {
      static std::atomic<u8> st_uJoinPredNo{0};
      uId = (uId ^ (++st_uJoinPredNo + ((u8) getpid() << 32) + ((u8) time(nullptr) << 44))) * 1099511628211ull;
    }
    if (uId == 0)
      uId = 1;
    sFuns += "/* join constraint of " + sStage + " over the cached columns of a buffer, in storage order\n"
             "   (CombinedSrc::vJoinPred): a byte a row, 1 pass, 0 fail, 2 to test in the join */\n"
             "static void " + sFun + "(struct Dynamic_T* aDynamicT, i8** aaCcJ, i8 nJpRows, unsigned char* abJp) __attribute__((noinline));\n"
             "static void " + sFun + "(struct Dynamic_T* aDynamicT, i8** aaCcJ, i8 nJpRows, unsigned char* abJp)\n{\n"
             "  #include \"../src/store/Fragments/vFLAT_FunctionLocals.h\"\n"
             "  i8 aJpW[64];\n  i8 i_JpRow;\n  i8 iJpError = aDynamicT->m_iErrorCode;\n"
             "  for (i_JpRow = 0; i_JpRow < nJpRows; i_JpRow++) {\n"
             "    paW = aJpW;\n" + sBody +
             "    bFilterResult = *(--paW);\n"
             "    if (aDynamicT->m_iErrorCode != (i8)EC_NONE) {\n"
             "      aDynamicT->m_iErrorCode = (i8)EC_NONE;\n"
             "      abJp[i_JpRow] = 2;\n    }\n"
             "    else\n"
             "      abJp[i_JpRow] = (bFilterResult && bFilterResult != C_DATUM_NULL) ? 1 : 0;\n"
             "  }\n  aDynamicT->m_iErrorCode = iJpError;\n}\n\n";
    char szId[32];
    snprintf(szId, sizeof szId, "0x%llxULL", (unsigned long long) uId);
    std::string sLabel = "L_JpDone_" + sStage + "_" + std::to_string(nDone);
    std::string sFast =
      "  {\n"
      "    i8** aaCcJ = (i8**)aDynamicT->m_fp_aExtern_ColCacheJoin(iIndexBuffer, iIndexItem, (u8)" + std::to_string(uMask) + "ULL);\n"
      "    i8 nJpRows = 0;\n"
      "    unsigned char* abJp = aaCcJ ? aExtern_ColCacheJoinPred(iIndexBuffer, " + szId + ", &nJpRows) : 0;\n"
      "    if (abJp) {\n"
      "      if (__atomic_load_n(&abJp[nJpRows], __ATOMIC_ACQUIRE) == 0) {\n"
      "        " + sFun + "(aDynamicT, aaCcJ, nJpRows, abJp);\n"
      "        __atomic_store_n(&abJp[nJpRows], 1, __ATOMIC_RELEASE);\n"
      "      }\n"
      "      if (abJp[iIndexItem] != 2) {\n"
      "        bFilterResult = abJp[iIndexItem];\n"
      "        goto " + sLabel + ";\n"
      "      }\n"
      "    }\n"
      "  }\n";
    // into the handler: the fast path in front of the macros, the label
    // behind the assignment (later position first)
    size_t pAfter = pA + sAsg.size();
    sCode.insert(pAfter, "  " + sLabel + ":;\n");
    sCode.insert(pM, sFast);
    pFrom = pAfter + sFast.size();
    nDone++;
  }
  if (! nDone)
    return;

  m_azCodeCrs = azHandler;
  *m_azCodeCrs = '\0';
  vAppendText(sFuns.c_str());
  vAppendText(sCode.c_str());
}

/*----------------------------------------------------------------------------*/
/* Vectorized filter of a columnar scan. Runs on a complete CRW handler,      */
/* before its footer. When the scan reads its columns from the column cache   */
/* (vColCacheInflate) and its first operator is a filter made only of pure    */
/* expression macros over cached cells and constants, the filter is also      */
/* emitted as a function of its own, before the handler: one tight loop over  */
/* the cached column arrays of the buffer that writes the numbers of the rows */
/* that pass to a selection vector (as DuckDB's filter does): the conjuncts   */
/* that compare dates or integers as a byte mask over all rows (vector        */
/* compares, the generated code is compiled with -march=native), the others   */
/* with their macros for the rows left. The handler then visits only the      */
/* selected rows and skips its own filter; when a conjunct cannot be          */
/* evaluated here (strings, functions) the handler still filters the rows it  */
/* visits.                                                                     */
/* Without the cache for a buffer the handler runs as before. Job tag         */
/* /optimiser_off_vec_filter: as before.                                      */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vVecFilter(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (AM::JOB::bHasTag("<optimiser_off_vec_filter>"_Stz) || AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
    return;

  // the handler
  char* azHandler = nullptr;
  for (char* a = m_azCodeCrs - 16; a > m_caCode; a--)
    if (strncmp(a, "int iCrwHandler_", 16) == 0) {
      azHandler = a;
      break;
    }
  if (! azHandler || (azHandler > m_caCode && azHandler[-1] != '\n'))
    return;
  if (m_iHgBefore >= azHandler - m_caCode || m_iHgInside >= azHandler - m_caCode)
    return;
  std::string sCode(azHandler, m_azCodeCrs - azHandler);
  size_t e = sCode.find('(');
  std::string sStage = sCode.substr(16, e - 16);
  if (sStage.empty() || sStage.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") != std::string::npos)
    return;

  // the column cache block of the scan: its request and its loads
  static const std::string sBlock = "  // column cache (store/ColCache.cpp)\n  if (i_Row == 0)\n";
  static const std::string sIf    = "  if (aDynamicT->m_bColCache) {\n";
  size_t pBlock = sCode.find(sBlock);
  if (pBlock == std::string::npos || sCode.find(sBlock, pBlock + 1) != std::string::npos)
    return;
  size_t pReq = pBlock + sBlock.size();
  size_t pIf = sCode.find(sIf, pReq);
  size_t pReqEnd = sCode.find('\n', pReq);
  if (pIf == std::string::npos || pReqEnd + 1 != pIf)
    return;
  std::vector<std::pair<std::string, std::string>> vCols;     // cell, column number
  size_t p = pIf + sIf.size();
  for (;;) {
    size_t q = sCode.find('\n', p);
    if (q == std::string::npos)
      return;
    std::string sLine = sCode.substr(p, q - p);
    if (sLine == "    goto L_InflateCrwRet;")
      break;
    static const std::string sMid = ".m_iAsI8 = aDynamicT->m_aaColCache[";
    static const std::string sEnd = "][i_Row];";
    // the copy of a repeated column: the same cached column
    {
      static const std::string sCopy = ".m_iAsI8 = pSR";
      size_t c = sLine.find(sCopy);
      if (sLine.compare(0, 7, "    pSR") == 0 && c != std::string::npos && sLine.back() == ';') {
        std::string sFrom = sLine.substr(c + sCopy.size() - 3, sLine.size() - 1 - (c + sCopy.size() - 3));
        std::string sColNo;
        for (auto& rCol : vCols)
          if (rCol.first == sFrom)
            sColNo = rCol.second;
        if (sColNo.empty())
          return;
        vCols.push_back({sLine.substr(4, c - 4) + ".m_iAsI8", sColNo});
        p = q + 1;
        continue;
      }
    }
    size_t m = sLine.find(sMid);
    if (sLine.compare(0, 4, "    ") != 0 || m == std::string::npos ||
        sLine.size() < sEnd.size() || sLine.compare(sLine.size() - sEnd.size(), sEnd.size(), sEnd) != 0)
      return;
    vCols.push_back({sLine.substr(4, m - 4) + ".m_iAsI8",
                     sLine.substr(m + sMid.size(), sLine.size() - sEnd.size() - m - sMid.size())});
    p = q + 1;
  }
  if (vCols.empty())
    return;

  // the first operator after the scan is a filter
  size_t pRet = sCode.find("  L_InflateCrwRet:\n", p);
  if (pRet == std::string::npos)
    return;
  size_t pName = std::string::npos;
  for (size_t a = sCode.find('\n', pRet); a != std::string::npos; a = sCode.find('\n', a + 1)) {
    if (sCode.compare(a + 1, 5, "  // ") != 0)
      continue;
    size_t b = sCode.find('\n', a + 1);
    if (b == std::string::npos)
      return;
    std::string sName = sCode.substr(a + 6, b - a - 6);
    if (sName.find_first_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos ||
        sName.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ_ -") != std::string::npos)
      continue;
    if (sName != "FILTER")
      return;
    pName = a + 6;
    break;
  }
  if (pName == std::string::npos)
    return;
  static const std::string sPre = "  if ( ! aDynamicT->m_bProcessRow ) {\n    aDynamicT->m_bProcessRow = true;\n    goto L_AdvanceNextCrwT;\n  }\n";
  size_t pPre = sCode.find(sPre, pName);
  if (pPre == std::string::npos)
    return;
  size_t pExpr = pPre + sPre.size();
  static const std::string sAssign = "  _ASSIGN(bFilterResult)\n";
  size_t pAssign = sCode.find(sAssign, pExpr);
  if (pAssign == std::string::npos)
    return;
  static const std::string sPost =
    "  if (bFilterResult && bFilterResult != C_DATUM_NULL) {\n    aDynamicT->m_bProcessRow = true;\n  } else {\n    aDynamicT->m_bProcessRow = false;\n  }\n";
  size_t pPost = sCode.find(sPost, pAssign);
  if (pPost == std::string::npos)
    return;
  // between the expression and the result: only the error check
  {
    std::string sBetween = sCode.substr(pAssign + sAssign.size(), pPost - pAssign - sAssign.size());
    if (sBetween.find("goto") != std::string::npos || sBetween.find(':') != std::string::npos ||
        sBetween.find("_PSH") != std::string::npos)
      return;
  }

  // The expression is in postfix, one macro a line. The cells of the scan
  // become elements of the column arrays.
  std::string sExpr = sCode.substr(pExpr, pAssign - pExpr);
  std::vector<bool> vbUsed(vCols.size(), false);
  for (size_t i = 0; i < vCols.size(); i++) {
    const std::string& sCell = vCols[i].first;
    std::string sElem = "aVecCol" + vCols[i].second + "[i_VecRow]";
    for (size_t a = sExpr.find(sCell); a != std::string::npos; a = sExpr.find(sCell, a + sElem.size()))
      sExpr.replace(a, sCell.size(), sElem);
  }
  static const std::string sErr = "aDynamicT->m_iErrorCode";
  for (size_t a = sExpr.find(sErr); a != std::string::npos; a = sExpr.find(sErr, a + 1))
    sExpr.replace(a, sErr.size(), "iVecError");

  // Its tree: the operands of a node are the lines before it. The number of
  // operands is known for a push (none), NOT (1), BETWEEN (3), IN (the list,
  // its length and the value) and the macros named _<OP>_<type><type> (2);
  // with any other macro the filter stays as it is.
  auto bTypeCode = [](const std::string& sType) {
    static const char* aszType[] = {"BCD", "DTE", "INT", "BOL", "FLT", "TSP", "TME", "VCH", "IVD", "IVL", "IVY"};
    for (const char* sz : aszType)
      if (sType == sz)
        return true;
    return false;
  };
  struct Node { std::string sMacro, sArg; size_t iFirst; std::vector<int> viKid; };
  std::vector<Node> vNode;
  std::vector<std::string> vsLine;
  {
    std::vector<int> viStack;
    size_t a = 0;
    while (a < sExpr.size()) {
      size_t b = sExpr.find('\n', a);
      if (b == std::string::npos)
        b = sExpr.size();
      std::string sLine = sExpr.substr(a, b - a);
      a = b + 1;
      size_t f = sLine.find_first_not_of(" \t");
      if (f == std::string::npos)
        continue;
      size_t g = sLine.find('(', f);
      size_t h = sLine.rfind(')');
      if (sLine[f] != '_' || g == std::string::npos || h == std::string::npos || h < g ||
          sLine.find_first_not_of(" \t", h + 1) != std::string::npos)
        return;
      Node x;
      x.sMacro = sLine.substr(f, g - f);
      x.sArg = sLine.substr(g + 1, h - g - 1);
      x.iFirst = vsLine.size();
      size_t u = x.sMacro.find('_', 1);
      size_t nKids;
      if (x.sMacro.compare(0, 5, "_PSH_") == 0)
        nKids = 0;
      else if (x.sMacro == "_NOT_BOLBOL")
        nKids = 1;
      else if (x.sMacro.compare(0, 5, "_BET_") == 0 && x.sMacro.size() == 11)
        nKids = 3;
      else if (x.sMacro.compare(0, 5, "_INX_") == 0 && x.sMacro.size() == 11) {
        // <item> ... <number of items> <value>
        if (viStack.size() < 2)
          return;
        const Node& rCount = vNode[viStack[viStack.size() - 2]];
        if (rCount.sMacro != "_PSH_INT" || rCount.sArg.empty() || rCount.sArg.size() > 6 ||
            rCount.sArg.find_first_not_of("0123456789") != std::string::npos)
          return;
        nKids = (size_t) atoll(rCount.sArg.c_str()) + 2;
      }
      else if (u != std::string::npos && x.sMacro.size() == u + 7 &&
               x.sMacro.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ", 1) == u &&
               bTypeCode(x.sMacro.substr(u + 1, 3)) && bTypeCode(x.sMacro.substr(u + 4, 3)))
        nKids = 2;
      else
        return;
      if (viStack.size() < nKids)
        return;
      for (size_t k = 0; k < nKids; k++) {
        x.viKid.insert(x.viKid.begin(), viStack.back());
        viStack.pop_back();
      }
      if (nKids)
        x.iFirst = vNode[x.viKid[0]].iFirst;
      vsLine.push_back(sLine);
      viStack.push_back((int) vNode.size());
      vNode.push_back(x);
    }
    if (viStack.size() != 1)
      return;
  }
  // the conjuncts: the operands of the top-level ANDs; a row passes when
  // each of them is true
  std::vector<int> viConj;
  {
    std::vector<int> viTodo{(int) vNode.size() - 1};
    while (! viTodo.empty()) {
      int i = viTodo.back();
      viTodo.pop_back();
      if (vNode[i].sMacro == "_AND_BOLBOL") {
        viTodo.push_back(vNode[i].viKid[1]);
        viTodo.push_back(vNode[i].viKid[0]);
      }
      else
        viConj.push_back(i);
    }
  }
  // A comparison of two dates or two integers, each a cached cell or a
  // literal, is a plain comparison of the cells (false when one is NULL):
  // these conjuncts are evaluated for every row of the buffer into a byte
  // mask, in a loop the compiler turns into vector compares.
  auto sFast = [&vNode](int i) -> std::string {
    const Node& x = vNode[i];
    static const char* aszCmp[][2] = {{"_EQ_", "=="}, {"_NE_", "!="}, {"_LT_", "<"}, {"_LE_", "<="},
                                      {"_GT_", ">"}, {"_GE_", ">="}};
    const char* szOp = nullptr;
    for (auto& r : aszCmp)
      if (x.sMacro.compare(0, strlen(r[0]), r[0]) == 0 &&
          (x.sMacro.compare(strlen(r[0]), std::string::npos, "DTEDTE") == 0 ||
           x.sMacro.compare(strlen(r[0]), std::string::npos, "INTINT") == 0))
        szOp = r[1];
    if (! szOp || x.viKid.size() != 2)
      return "";
    std::string sOut;
    std::string asArg[2];
    for (int k = 0; k < 2; k++) {
      const Node& y = vNode[x.viKid[k]];
      bool bLiteral = ! y.sArg.empty() && y.sArg.size() < 19 &&
                      y.sArg.find_first_not_of("0123456789", y.sArg[0] == '-' ? 1 : 0) == std::string::npos;
      bool bCell = y.sMacro == "_PSH_COL" && y.sArg.compare(0, 7, "aVecCol") == 0 &&
                   y.sArg.find_first_not_of("0123456789", 7) == y.sArg.find("[i_VecRow]") &&
                   y.sArg.size() == y.sArg.find("[i_VecRow]") + 10;
      if (! (bCell || (bLiteral && (y.sMacro == "_PSH_DTE" || y.sMacro == "_PSH_INT"))))
        return "";
      asArg[k] = bLiteral ? "((i8)" + y.sArg + "LL)" : y.sArg;
      if (bCell)
        sOut += " & (" + y.sArg + " != C_DATUM_NULL)";
    }
    return "(" + asArg[0] + " " + szOp + " " + asArg[1] + ")" + sOut;
  };
  // Another conjunct is evaluated with its macros, for the rows that pass the
  // mask, when its macros read only their operands (comparisons, BETWEEN,
  // arithmetic and logic on fixed-width cells and literals) and it names
  // nothing of the row or of the handler but cached cells.
  auto bPure = [&vNode, &vsLine](int i) -> bool {
    for (size_t l = vNode[i].iFirst; l <= (size_t) i; l++) {
      const std::string& sMacro = vNode[l].sMacro;
      static const char* aszPush[] = {"_PSH_COL", "_PSH_BCD", "_PSH_DTE", "_PSH_INT", "_PSH_BOL", "_PSH_FLT",
                                      "_PSH_TSP", "_PSH_TME"};
      bool bOk = false;
      for (const char* sz : aszPush)
        bOk = bOk || sMacro == sz;
      static const char* aszOp[] = {"_EQ_", "_NE_", "_LT_", "_LE_", "_GT_", "_GE_", "_BET_", "_ADD_", "_SUB_",
                                    "_MUL_", "_AND_", "_OR_", "_NOT_"};
      static const char* aszType[] = {"BCD", "DTE", "INT", "BOL", "FLT", "TSP", "TME"};
      for (const char* sz : aszOp)
        if (sMacro.compare(0, strlen(sz), sz) == 0 && sMacro.size() == strlen(sz) + 6) {
          bool bTypes = true;
          for (size_t t = strlen(sz); t < sMacro.size(); t += 3) {
            bool bOne = false;
            for (const char* szT : aszType)
              bOne = bOne || sMacro.compare(t, 3, szT) == 0;
            bTypes = bTypes && bOne;
          }
          bOk = bOk || bTypes;
        }
      const std::string& sLine = vsLine[l];
      if (! bOk || sLine.find("->") != std::string::npos || sLine.find("szStrArea") != std::string::npos ||
          sLine.find("i_Row") != std::string::npos || sLine.find("goto") != std::string::npos ||
          sLine.find('&') != std::string::npos)
        return false;
    }
    return true;
  };
  std::string sMask, sRest;
  bool bAll = true;                     // every conjunct is evaluated here
  for (int i : viConj)
    if (sFast(i).empty() && ! bPure(i))
      bAll = false;
  for (int i : viConj) {
    std::string sOne = sFast(i);
    if (! sOne.empty()) {
      sMask += (sMask.empty() ? "" : " & ") + sOne;
      continue;
    }
    if (! bAll)
      continue;                         // left to the filter of the handler
    bool bFirst = sRest.empty();
    for (size_t l = vNode[i].iFirst; l <= (size_t) i; l++)
      sRest += "    " + vsLine[l] + "\n";
    if (! bFirst)
      sRest += "      _AND_BOLBOL(iVecError)\n";
  }
  if (sMask.empty() && ! bAll)
    return;
  for (size_t i = 0; i < vCols.size(); i++)
    vbUsed[i] = (sMask + sRest).find("aVecCol" + vCols[i].second + "[") != std::string::npos;

  // the function
  std::string sFun;
  sFun += "/* vectorized filter of the scan of " + sStage + " (CombinedSrc::vVecFilter): the rows of the\n";
  sFun += "   buffer that pass, from the cached columns, to a selection vector */\n";
  sFun += "static __thread unsigned short aiVecSel_" + sStage + "[65536];\n";
  if (! sMask.empty())
    sFun += "static __thread unsigned char abVecMask_" + sStage + "[65536];\n";
  sFun += "static i8 nVecFilter_" + sStage + "(struct Dynamic_T* aDynamicT, i8 nVecRows, unsigned short* aiVecSel) __attribute__((noinline));\n";
  sFun += "static i8 nVecFilter_" + sStage + "(struct Dynamic_T* aDynamicT, i8 nVecRows, unsigned short* aiVecSel)\n{\n";
  sFun += "  #include \"../src/store/Fragments/vFLAT_FunctionLocals.h\"\n";
  sFun += "  i8 aVecW[64];\n  i8 nVecSel = 0;\n  i8 iVecError = (i8)EC_NONE;\n  i8 i_VecRow;\n";
  for (size_t i = 0; i < vCols.size(); i++) {
    bool bSeen = false;                 // a repeated column: one array
    for (size_t j = 0; j < i; j++)
      bSeen = bSeen || vCols[j].second == vCols[i].second;
    if (vbUsed[i] && ! bSeen)
      sFun += "  const i8* __restrict aVecCol" + vCols[i].second + " = aDynamicT->m_aaColCache[" + vCols[i].second + "];\n";
  }
  if (! sMask.empty()) {
    sFun += "  unsigned char* __restrict abVecMask = abVecMask_" + sStage + ";\n";
    sFun += "  for (i_VecRow = 0; i_VecRow < nVecRows; i_VecRow++)\n";
    sFun += "    abVecMask[i_VecRow] = (unsigned char)(" + sMask + ");\n";
    sFun += "  for (i_VecRow = 0; i_VecRow < nVecRows; i_VecRow++) {\n";
    sFun += "    aiVecSel[nVecSel] = (unsigned short)i_VecRow;\n";
    sFun += "    nVecSel += abVecMask[i_VecRow];\n  }\n";
  }
  if (! sRest.empty()) {
    if (! sMask.empty()) {
      sFun += "  i8 nVecIn = nVecSel;\n  i8 i_VecSel;\n  nVecSel = 0;\n";
      sFun += "  for (i_VecSel = 0; i_VecSel < nVecIn; i_VecSel++) {\n";
      sFun += "    i_VecRow = aiVecSel[i_VecSel];\n    paW = aVecW;\n";
    }
    else
      sFun += "  for (i_VecRow = 0; i_VecRow < nVecRows; i_VecRow++) {\n    paW = aVecW;\n";
    sFun += sRest;
    sFun += "    bFilterResult = *(--paW);\n";
    sFun += "    aiVecSel[nVecSel] = (unsigned short)i_VecRow;\n";
    sFun += "    nVecSel += (bFilterResult && bFilterResult != C_DATUM_NULL) ? 1 : 0;\n  }\n";
  }
  sFun += "  if (iVecError != (i8)EC_NONE)\n    aDynamicT->m_iErrorCode = iVecError;\n";
  sFun += "  return nVecSel;\n}\n\n";

  // the handler: (back to front, the places stay valid)
  //  - skip the filter of a selected row
  if (bAll) {
    sCode.insert(pPost + sPost.size(), "  L_VecFilterDone_" + sStage + ":;\n");
    sCode.insert(pExpr, "  if (bVecSel)\n    goto L_VecFilterDone_" + sStage + ";\n");
  }
  //  - at the first row filter the buffer; then each time take the next
  //    selected row
  std::string sReq = sCode.substr(pReq, pReqEnd - pReq);        // "    aDynamicT->m_bColCache = ...;"
  std::string sSel;
  sSel += "  if (i_Row == 0) {\n  " + sReq + "\n";
  sSel += "    bVecSel = 0;\n";
  sSel += "    if (aDynamicT->m_bColCache && aDynamicT->m_nRows <= 65536) {\n";
  sSel += "      nVecSel = nVecFilter_" + sStage + "(aDynamicT, aDynamicT->m_nRows, aiVecSel_" + sStage + ");\n";
  sSel += "      if (aDynamicT->m_iErrorCode != (i8)EC_NONE)\n        return 0;\n";
  sSel += "      iVecSel = 0;\n      bVecSel = 1;\n    }\n  }\n";
  sSel += "  if (bVecSel) {\n";
  sSel += "    if (iVecSel >= nVecSel)\n      goto L_Return;\n";
  sSel += "    i8 iVecRow = aiVecSel_" + sStage + "[iVecSel++];\n";
  sSel += "    aHeadLine = ADDR_ADD(struct HeadLine_T*,aHeadLine,(iVecRow - i_Row) * iHeadSize);\n";
  sSel += "    i_Row = iVecRow;\n  }\n";
  size_t pIfLine = pBlock + sBlock.size() - strlen("  if (i_Row == 0)\n");
  sCode.replace(pIfLine, pIf - pIfLine, sSel);
  //  - its locals
  size_t pBrace = sCode.find("{\n");
  if (pBrace == std::string::npos)
    return;
  sCode.insert(pBrace + 2, "  i8 bVecSel = 0, iVecSel = 0, nVecSel = 0;\n");

  std::string sNew = sFun + sCode;
  RASSERT(azHandler + sNew.size() < m_caCode + sizeof(m_caCode));
  memcpy(azHandler, sNew.data(), sNew.size());
  m_azCodeCrs = azHandler + sNew.size();
  *m_azCodeCrs = '\0';
}

/*----------------------------------------------------------------------------*/
/* columnar index join: read the cells of the joined row from the column      */
/* cache of its buffer (store/ColCache.cpp aExtern_ColCacheJoin) instead of   */
/* decoding the row. Runs after vPruneInflate on the code of one index join   */
/* (from azStart): the columns of the join's first inflate sequence that      */
/* still jump to L_InflateAColumn are the ones the handler reads. Before the  */
/* first column it inserts a request for those columns of the row's buffer;  */
/* if the cache answers, one load per column (and the copies of repeated     */
/* columns) and a jump past the decoding, to a label after its last column.  */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vColCacheJoin(char* azStart, char* azEnd)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  if (! azStart || azEnd <= azStart)
    return;

  std::string sCode(azStart, azEnd - azStart);
  static const std::string sDeref = "aIndexCrw    = (";
  static const std::string sColNo = "i_Col = ";
  static const std::string sDst   = "ayDstByte = (byte*)&";
  static const std::string sCell  = ".m_iAsI8;";
  static const std::string sRet   = "aSubReturnLabel = && L_RetT_ColIJ_";
  static const std::string sJump  = "goto L_InflateAColumn;";

  // only a row reached by iIndexBuffer and iIndexItem (the request names them)
  static const std::string sDerefLine =
    "aIndexCrw    = ( (char*)C_ADR_REGION + iIndexBuffer * C_1MB + C_CRW_FIRSTHEAD + iIndexItem * C_CRW_HEADBYTES );";
  size_t pDeref = sCode.find(sDeref);
  if (pDeref == std::string::npos || sCode.compare(pDeref, sDerefLine.size(), sDerefLine) != 0)
    return;
  size_t pFirst = sCode.find(sColNo, pDeref);
  if (pFirst == std::string::npos ||
      sCode.substr(pDeref, pFirst - pDeref).find("m_fp_aExtern_ColCacheJoin") != std::string::npos)
    return;                                   // none, or done by a later join
  // the join's return labels: L_RetT_ColIJ_<op>_<column>
  size_t r = sCode.find(sRet, pFirst);
  if (r == std::string::npos)
    return;
  size_t r2 = sCode.find('_', r + sRet.size());
  if (r2 == std::string::npos)
    return;
  std::string sLabel = "L_RetT_ColIJ_" + sCode.substr(r + sRet.size(), r2 - r - sRet.size()) + "_";

  std::vector<std::pair<i8, std::string>> vCols;
  u8 uMask = 0;
  size_t pLast = std::string::npos;          // end of the line of the last label
  size_t p = pFirst;
  while (p != std::string::npos) {
    i8 i_Col = atoll(sCode.c_str() + p + sColNo.size());
    // the column's return label, as its own jump names it (a semi or anti
    // join numbers them from 1, an index join from 0)
    size_t pNext = sCode.find(sColNo, p + 1);
    static const std::string sRetAny = "aSubReturnLabel = && ";
    size_t pRet = sCode.find(sRetAny, p);
    size_t pSemi = pRet == std::string::npos ? pRet : sCode.find(';', pRet);
    if (pSemi == std::string::npos || (pNext != std::string::npos && pSemi > pNext))
      break;                                  // not a column of this join
    std::string sThis = sCode.substr(pRet + sRetAny.size(), pSemi - pRet - sRetAny.size()) + ":";
    if (sThis.compare(0, sLabel.size(), sLabel) != 0)
      break;
    size_t pLab = sCode.find(sThis, pSemi);
    if (pLab == std::string::npos || (pNext != std::string::npos && pLab > pNext))
      break;
    // (a column that is not in the join's row at all is stepped over without
    // a destination: TPC-H Q8, l_orderkey in the join of lineitem)
    size_t d = sCode.find(sDst, p);
    size_t g = sCode.find("goto L_", p);
    if (g == std::string::npos || g > pLab)
      return;
    if (sCode.compare(g, sJump.size(), sJump) == 0) {
      if (d == std::string::npos || d > pLab)
        return;
      size_t q = sCode.find(sCell, d);
      if (q == std::string::npos || q > pLab || i_Col < 0 || i_Col >= 64)
        return;
      vCols.push_back({i_Col, sCode.substr(d + sDst.size(), q - d - sDst.size())});
      uMask |= (u8)1 << i_Col;
    }
    pLast = sCode.find('\n', pLab);
    if (pLast == std::string::npos)
      return;
    if (pNext == std::string::npos)
      break;
    p = pNext;
  }
  if (vCols.empty() || pLast == std::string::npos)
    return;

  // copies of repeated columns (vPriorCrwCol) within the sequence
  std::vector<std::string> vCopies;
  {
    size_t a = pFirst;
    while (a < pLast) {
      size_t e = sCode.find('\n', a);
      if (e == std::string::npos || e > pLast)
        break;
      std::string sLine = sCode.substr(a, e - a);
      size_t s0 = sLine.find_first_not_of(" \t");
      if (s0 != std::string::npos && sLine.compare(s0, 3, "pSR") == 0 &&
          sLine.find(".m_iAsI8 = pSR") != std::string::npos)
        vCopies.push_back(sLine.substr(s0));
      a = e + 1;
    }
  }

  // named after the join's operator (the code must be the same each time it
  // is generated: the cache of compiled code is keyed by its text)
  std::string sDone = "L_CcJoinRet_" + sLabel.substr(13);   // "<op>_"

  std::string sFast;
  sFast += "  // column cache of the joined row (store/ColCache.cpp)\n";
  sFast += "  {\n";
  sFast += "    i8** aaCcJ = (i8**)aDynamicT->m_fp_aExtern_ColCacheJoin(iIndexBuffer, iIndexItem, (u8)" +
           std::to_string((unsigned long long)uMask) + "ULL);\n";
  sFast += "    if (aaCcJ) {\n";
  for (auto& rCol : vCols)
    sFast += "      " + rCol.second + ".m_iAsI8 = aaCcJ[" +
             std::to_string((long long)rCol.first) + "][iIndexItem];\n";
  for (auto& rCopy : vCopies)
    sFast += "      " + rCopy + "\n";
  sFast += "      goto " + sDone + ";\n";
  sFast += "    }\n";
  sFast += "  }\n";

  // the label after the last column first (it is later in the code)
  vInsertText(azStart + pLast + 1, ("  " + sDone + ":\n").c_str());
  char* azAt = azStart + pFirst;
  while (azAt > azStart && azAt[-1] != '\n')
    azAt--;
  vInsertText(azAt, sFast.c_str());
}

/*----------------------------------------------------------------------------*/
/* May several threads run the row handler of a stage at the same time, each  */
/* with a state of its own (StageHelp.cpp)? rsStage: the finished code of the */
/* stage; bGby: it ends in a GROUP BY, bAggreg: in an aggregate of all rows   */
/* (its only operator that keeps anything from row to row,                    */
/* Stencil::eSynthesise). Each thread then has groups, or the one row, of its */
/* own, merged at the end of the rows by the function vGbyMerge_<stage> made  */
/* here from the stage's aggregates: a SUM is the sum of the two, a COUNT     */
/* too. Any other aggregate (MIN, MAX, one of strings), groups in the tree,   */
/* or aggregates vAggLocals left alone: false, nothing changed.               */
/* DECIMAL sums past the mantissa keep a rest beside their cell, by thread    */
/* (MathMacros.h): vSumRest_<stage> saves and restores them for a state that  */
/* goes on in another thread, and the merge adds those of the merged cells.   */
/*----------------------------------------------------------------------------*/
bool CombinedSrc::bStageHelp(std::string& rsStage, const std::string& rsStageNm, bool bGby, bool bAggreg)
{
  _static_

  // (a stage that stores its rows for a join of a later stage gives them to the
  // registry from its own store at the end, vExtern_RedistDonate: one thread)
  if (rsStage.find("vExtern_RedistDonate(") != std::string::npos)
    return false;
  std::string sFun, sSet;
  if (bGby || bAggreg) {
    std::string sBlock;
    std::string sAssign = "_ASSIGN(aiAggPl[";      // followed by the number of the cell
    if (bGby) {
      if (AM::JOB::bHasTag("<optimiser_off_hash_gbyagg>"_Stz) ||
          (rsStage.find("aExtern_GbyHashFindInt(") == std::string::npos &&
           rsStage.find("m_fp_aExtern_IndexTreeFindInsertGenAsc(") == std::string::npos))
        return false;
      static const std::string sHead = "  i8* aiAggPl = aDynamicT->m_aiPayload;\n";
      size_t pBlock = rsStage.find(sHead);
      if (pBlock == std::string::npos || rsStage.find(sHead, pBlock + 1) != std::string::npos)
        return false;
      size_t pEnd = rsStage.find("  aDynamicT->m_iErrorCode = iAggErr;\n", pBlock);
      if (pEnd == std::string::npos)
        return false;
      sBlock = rsStage.substr(pBlock, pEnd - pBlock);
      size_t pGen = sBlock.find("  L_AggFxGen_" + rsStageNm);
      if (pGen != std::string::npos)
        sBlock = sBlock.substr(pGen);               // the macros, not the fast path
    }
    else {
      // the cells of the row are those of a struct, pSR_AT_<n>->C<cell>_<name>
      static const std::string sHead = "  if (aDynamicT->m_bProcessRow) {\n    aDynamicT->m_iRowsProcessed++;\n";
      size_t pBlock = rsStage.find(sHead);
      if (pBlock == std::string::npos || rsStage.find(sHead, pBlock + 1) != std::string::npos)
        return false;
      size_t pEnd = rsStage.find("    if (aDynamicT->m_iErrorCode != (i8) EC_NONE) {\n", pBlock);
      size_t pCell = rsStage.find("_ASSIGN(pSR_AT_", pBlock);
      if (pEnd == std::string::npos || pCell == std::string::npos || pCell > pEnd ||
          rsStage.find("m_xRowInfoAT[1]") != std::string::npos)
        return false;
      sBlock = rsStage.substr(pBlock, pEnd - pBlock);
      size_t pC = rsStage.find("->C", pCell);
      if (pC == std::string::npos || pC > pEnd)
        return false;
      sAssign = rsStage.substr(pCell, pC + 3 - pCell);
    }

    std::set<i8> setCell;
    std::string sMerge, sPrev;
    bool bRest = false;
    size_t p = 0;
    while (p < sBlock.size()) {
      size_t q = sBlock.find('\n', p);
      if (q == std::string::npos)
        q = sBlock.size();
      std::string sLine = sBlock.substr(p, q - p);
      p = q + 1;
      size_t pText = sLine.find_first_not_of(" \t");
      if (pText == std::string::npos)
        continue;
      sLine.erase(0, pText);
      if (sLine.compare(0, sAssign.size(), sAssign) == 0) {
        i8 iCell = atoll(sLine.c_str() + sAssign.size());
        std::string sOp = sPrev.substr(0, sPrev.find('('));
        const std::string sN = std::to_string((long long) iCell);
        const std::string sFrom = "aiSrc[" + sN + "]", sTo = "aiDst[" + sN + "]";
        if (! setCell.insert(iCell).second)
          return false;
        if (sOp == "_SUM_BCDBCD") {
          bRest = true;
          const std::string sAdd = "_PSH_COL(" + sTo + ")\n  _SUM_AT(" + sTo + ")\n  _SUM_BCDBCD(iErr)\n  _ASSIGN(" + sTo + ")\n";
          sMerge += "  _PSH_COL(" + sFrom + ")\n  " + sAdd +
                    "  pRest = &paxRest[((u8) &" + sFrom + " >> 3) & (C_BCD_SUM_CELLS - 1)];\n"
                    "  if (pRest->m_pCell == &" + sFrom + " && pRest->m_iRest != 0) {\n"
                    "    union Bcd_T xRest;\n"
                    "    xRest.m_iMantissa = pRest->m_iRest;\n"
                    "    xRest.m_iScale = pRest->m_iScale;\n"
                    "    _PSH_COL(xRest.m_iAsI8)\n  " + sAdd + "  }\n";
        }
        else if (sOp == "_SUM_INTINT" || sOp == "_INC_IFNOTNULL" || sOp == "_INC_INT" || sOp == "_SUM_FLTFLT")
          sMerge += "  _PSH_COL(" + sFrom + ")\n  _PSH_COL(" + sTo + ")\n  " +
                    (sOp == "_SUM_FLTFLT" ? "_SUM_FLTFLT" : "_SUM_INTINT") + "(iErr)\n  _ASSIGN(" + sTo + ")\n";
        else
          return false;
      }
      sPrev = sLine;
    }
    // every cell a new group is given a first value in is merged
    const std::string sInit = bGby ? "aDynamicT->m_aiPayload[" : sAssign.substr(strlen("_ASSIGN("));
    for (size_t i = rsStage.find(sInit); i != std::string::npos; i = rsStage.find(sInit, i + 1)) {
      size_t j = rsStage.find(bGby ? "] = " : ".m_iAsI8 = ", i);
      if (j != std::string::npos && j < rsStage.find('\n', i) && ! setCell.count(atoll(rsStage.c_str() + i + sInit.size())))
        return false;
    }
    if (setCell.empty())
      return false;

    sFun = "\n// the groups of helper threads (CombinedSrc::bStageHelp)\n"
           "static void vGbyMerge_" + rsStageNm + "(struct Dynamic_T* aDynamicT, i8* aiDst, i8* aiSrc, void* aRest)\n{\n"
           "  #include \"../src/store/Fragments/vFLAT_FunctionLocals.h\"\n"
           "  paW = &aLocalW[0];\n  paBcdSumRest = 0;\n"
           "  i8 iErr = aDynamicT->m_iErrorCode;\n" +
           (bRest ? "  struct BcdSumRest_T* paxRest = (struct BcdSumRest_T*) aRest;\n  struct BcdSumRest_T* pRest;\n" : "") +
           sMerge + "  aDynamicT->m_iErrorCode = iErr;\n}\n";
    sSet = "  aDynamicT->m_afGbyMerge = (void*) vGbyMerge_" + rsStageNm + ";\n";
    // the key is a cached column of the table scanned, and no pass over all
    // groups comes before the traversal (vHavingGroups): the groups no other
    // buffer has rows of may leave after their buffer (iExtern_GbyEarly).
    // Job tag /optimiser_off_gby_early: not.
    static const std::string sKeyCol = "vExtern_GbyHashPrefetchInt(&aDynamicT->m_xIndexInfoPL[0], aDynamicT->m_aaColCache[";
    size_t pKeyCol = rsStage.find(sKeyCol);
    if (bGby && pKeyCol != std::string::npos && rsStage.find("having over the groups") == std::string::npos &&
        ! AM::JOB::bHasTag("<optimiser_off_gby_early>"_Stz) && ! AM::JOB::bHasTag("<optimiser_off_all>"_Stz))
      sSet += "  aDynamicT->m_iGbyKeyCol = " +
              std::to_string((long long) atoll(rsStage.c_str() + pKeyCol + sKeyCol.size()) + 1) + ";\n";
    if (bAggreg)
      sSet += "  aDynamicT->m_iAggHelp = 1;\n";
    if (bRest) {
      sFun += "static void vSumRest_" + rsStageNm + "(void* aRest, i8 nBytes, i8 bSave)\n{\n"
              "  if (nBytes < (i8) sizeof(gaxBcdSumRest))\n    return;\n"
              "  if (bSave)\n    memcpy(aRest, gaxBcdSumRest, sizeof(gaxBcdSumRest));\n"
              "  else\n    memcpy(gaxBcdSumRest, aRest, sizeof(gaxBcdSumRest));\n}\n";
      sSet += "  aDynamicT->m_afSumRest = (void*) vSumRest_" + rsStageNm + ";\n";
    }
  }

  // a hash join stores the rows that arrive: its probe at the end of them is
  // what threads share. Any other stage: its rows, in the row handler.
  std::string sNew = rsStage;
  // (sSet too: groups that leave early may be helped with where the others were not)
  const std::string sKey = std::to_string((long long) (std::hash<std::string>()(rsStage + sSet) >> 2) + 1);
  size_t pFirst = std::string::npos;
  // (the first line of either handler; that of a table buffer goes from the
  // include after it straight into the loop over its rows)
  static const std::string sLocals = "vFLAT_Parameters.h\"\n";
  size_t pRun = sNew.find("vExtern_HashJoinRun(aDynamicT, (void*) iPdsRowHandler_" + rsStageNm + ", 0);");
  if (pRun != std::string::npos) {
    sNew.replace(sNew.find(", 0);", pRun), 5, ", 1);");
    sNew.insert(pRun, sSet + "    ");
  }
  for (const char* az : {"\nint iPdsRowHandler_", "\nint iCrwHandler_"}) {
    size_t pFn = sNew.find(az + rsStageNm + "(");
    if (pFn == std::string::npos)
      continue;
    if (pRun == std::string::npos || ! sSet.empty()) {
      size_t pIn = sNew.find(sLocals, pFn);
      size_t pNextFn = sNew.find("\nint i", pFn + 1);
      if (pIn == std::string::npos || (pNextFn != std::string::npos && pIn > pNextFn))
        return false;
      sNew.insert(pIn + sLocals.size(), (pRun == std::string::npos ? "  aDynamicT->m_iStageHelp = 1;     // (StageHelp.cpp)\n  aDynamicT->m_iHelpKey = " + sKey + ";\n" : "") + sSet);
    }
    if (pFirst == std::string::npos || pFn < pFirst)
      pFirst = pFn;
  }
  if (pFirst == std::string::npos)
    return false;
  sNew.insert(pFirst, sFun);
  rsStage = sNew;
  return true;
}

/*----------------------------------------------------------------------------*/
/* print the synthesized code                                                 */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vPrint(void) {
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  vTrace("%s\n"_Stz,m_caCode);
}

/*----------------------------------------------------------------------------*/
/* return source code                                                         */
/*----------------------------------------------------------------------------*/
  char *CombinedSrc::azCode(void) {
    _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

    return m_caCode;
  }

/*----------------------------------------------------------------------------*/
/* reset                                                                      */
/*----------------------------------------------------------------------------*/
  void CombinedSrc::vReset(void) {
    _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

    MemLib::vZero(m_caCode, sizeof(m_caCode), CN_COMBINEDSRC);
    m_azCodeCrs   = m_caCode;
  }

/*----------------------------------------------------------------------------*/
/*-- Private -----------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/

/*----------------------------------------------------------------------------*/
/* append code fragment                                                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, File* pOperatorFile)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  bool bExtracted;

  sCode = ""_Stz;
  if ( ! pOperatorFile )
    pOperatorFile = m_pCommonCode;

  pOperatorFile->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(pOperatorFile, pOpSketch, szFunction, sCode, nullptr, C_UNKNOWN);
  RASSERT(bExtracted);
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append code fragment                                                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, Column* pColumn, File* pOperatorFile)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  bool bExtracted;

  sCode = ""_Stz;
  if ( ! pOperatorFile )
    pOperatorFile = m_pCommonCode;

  pOperatorFile->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(pOperatorFile, pOpSketch, szFunction, sCode, pColumn, C_UNKNOWN);
  RASSERT(bExtracted);
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append code fragment                                                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeFragment(OpSketch* pOpSketch, Stz* szFunction, Column* pColumnFrom, Column* pColumnTo, File* pOperatorFile)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	s16KB sCode;
	bool bExtracted;

	sCode = ""_Stz;
	if ( ! pOperatorFile )
		pOperatorFile = m_pCommonCode;

	pOperatorFile->vSeekStart();
	bExtracted = CodeSynthUtils::bExtract(pOperatorFile, pOpSketch, szFunction, sCode, pColumnFrom, pColumnTo, C_UNKNOWN);
	RASSERT(bExtracted);
	StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append code fragment                                                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeFragmentPL(OpSketch* pOpSketch, Stz* szFunction, Column* pColumn,
                                      i8 iIndexColumn)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  bool bExtracted;

  sCode = ""_Stz;
  m_pCommonCode->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(m_pCommonCode, pOpSketch, szFunction, sCode, pColumn,
                                        iIndexColumn);
  RASSERT(bExtracted);
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append code fragment for inflate columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeInflateCols(OpSketch* pOpSketch, Stz* sReturnPrefix, File* pOperatorFile)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s256 sReturnToColumn;
  s16KB sCode;
  bool bExtracted;

	Column* pColumn;
	Column* pColumnPrior;
	i8 i_StreamLeftCol = 0;

	if ( ! pOpSketch->m_pColInj )
		return;

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColInj->m_nCols; i_Col++) {

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// same as prior column
		if (pOpSketch->m_pColInj->m_axCol[i_Col].m_bPriorCrwCol) {
			sCode = ""_Stz;
			pOperatorFile->vSeekStart();
			pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColInj->m_axCol[i_Col].m_i_StructCell);
			pColumnPrior = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColInj->m_axCol[i_Col-1].m_i_StructCell);
			bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, pColumnPrior, "vPriorCrwCol"_Stz, sCode);
			RASSERT(bExtracted);
			StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// skip columns not required
		while (i_StreamLeftCol < pOpSketch->m_pColInj->m_axCol[i_Col].m_i_CrwCol) {
			sReturnToColumn.vSprint("%s_%lld_%lld"_Stz, sReturnPrefix, pOpSketch->m_iOperatorNo, i_StreamLeftCol);

			sCode = ""_Stz;
			pOperatorFile->vSeekStart();

			//pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_StreamLeftCol);

			bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, nullptr, i_StreamLeftCol, sReturnToColumn, "vSkipCrwCol"_Stz, sCode);
			RASSERT(bExtracted);
			StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
			i_StreamLeftCol++;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// inflate columns required
		if (i_StreamLeftCol == pOpSketch->m_pColInj->m_axCol[i_Col].m_i_CrwCol) {
			sReturnToColumn.vSprint("%s_%lld_%lld"_Stz, sReturnPrefix, pOpSketch->m_iOperatorNo, i_StreamLeftCol);

			sCode = ""_Stz;
			pOperatorFile->vSeekStart();
			pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColInj->m_axCol[i_Col].m_i_StructCell);
			bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, i_StreamLeftCol, sReturnToColumn, "vInflateCrwCol"_Stz, sCode);
			RASSERT(bExtracted);
			StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
			i_StreamLeftCol++;
		}

	}
}

/*----------------------------------------------------------------------------*/
/* append code fragment for inflate of injected columns                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeInflateInjCols(OpSketch* pOpSketch, Stz* sReturnPrefix, File* pOperatorFile)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	s256 sReturnToColumn;
	s16KB sCode;
	bool bExtracted;

	Column* pColumn;
	i8 i_StreamRightCol = 0;

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColInj->m_nCols; i_Col++) {

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// skip columns not required
		while (i_StreamRightCol < pOpSketch->m_pColInj->m_axCol[i_Col].m_i_CrwCol) {
			sReturnToColumn.vSprint("%s_%lld_%lld"_Stz, sReturnPrefix, pOpSketch->m_iOperatorNo, i_StreamRightCol);

			sCode = ""_Stz;
			pOperatorFile->vSeekStart();

			pColumn = pOpSketch->m_pStreamDefRht->pGetColumn(i_StreamRightCol);

			bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, sReturnToColumn, "vSkipCrwCol"_Stz, sCode);
			RASSERT(bExtracted);
			StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
			i_StreamRightCol++;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// inflate columns required
		if (i_StreamRightCol == pOpSketch->m_pColInj->m_axCol[i_Col].m_i_CrwCol) {
			sReturnToColumn.vSprint("%s_%lld_%lld"_Stz, sReturnPrefix, pOpSketch->m_iOperatorNo, i_StreamRightCol);

			sCode = ""_Stz;
			pOperatorFile->vSeekStart();
			pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColInj->m_axCol[i_Col].m_i_StructCell);
      //pColumn = pOpSketch->m_pStreamDefRht->pGetColumn(i_StreamRightCol);
      bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, sReturnToColumn, "vInflateCrwCol"_Stz, sCode);
			RASSERT(bExtracted);
			StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
			i_StreamRightCol++;
		}

	}

}

/*----------------------------------------------------------------------------*/
/* append code fragment for inflate columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeInflateRightCols(OpSketch* pOpSketch, Stz* sReturnPrefix, File* pOperatorFile)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	s256 sReturnToColumn;
	s16KB sCode;
	bool bExtracted;

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefRht->nColumns(); i_Col++) {

		Column* pColumn = pOpSketch->m_pStreamDefRht->pGetColumn(i_Col);
		sReturnToColumn.vSprint("%s_%lld_%lld"_Stz, sReturnPrefix, pOpSketch->m_iOperatorNo,i_Col+1);

		sCode = ""_Stz;
		pOperatorFile->vSeekStart();

		bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, sReturnToColumn, "vInflateCrwCol"_Stz, sCode);
		RASSERT(bExtracted);
		StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
	}
}

/*----------------------------------------------------------------------------*/
/* append code fragment for inflate columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeInflateRowCols(OpSketch* pOpSketch, Stz* szFunction, File* pOperatorFile)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s256 sReturnToColumn;
  s16KB sCode;
  bool bExtracted;

  for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefLft->nColumns(); i_Col++) {

    Column *pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_Col);

    if (pColumn->eColumnType() == CT_VARCHAR ||
        pColumn->eColumnType() == CT_CHAR) {
      sCode = ""_Stz;
      pOperatorFile->vSeekStart();

      bExtracted = CodeSynthUtils::bExtractInflate(pOperatorFile, pOpSketch, pColumn, ""_Stz, szFunction, sCode);
      RASSERT(bExtracted);
      StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
    }
  }
}

/*----------------------------------------------------------------------------*/
/* append code fragment for populating payload columns                        */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodePopulatePayloadCols(OpSketch* pOpSketch)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  i8 iPayLoad = 0;

  i8 nColumns = pOpSketch->m_pStreamDefLft->nColumns();
  RASSERT(nColumns == pOpSketch->m_pColMap->m_nCols);

  for (i8 i_Col = 0; i_Col < nColumns; i_Col++) {

    i8 i_EmittedCol = pOpSketch->m_pColMap->m_axCol[i_Col].m_i_EmittedCol;
    Column *pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_EmittedCol-1);

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // is column in the payload ?
    bool bIsPayload = pOpSketch->bIsPayload(i_Col);

//    // is the column part of the aggregate group by key ?
//    Column* pIndexColumn = pOpSketch->m_pIndexDef->pFindColumn(i_Col);
//
//    if (pIndexColumn) {
//      continue;
//    }

    if ( ! bIsPayload ) {
      continue;
    }

    if ( pColumn->eColumnType() == CT_VARCHAR ||
         pColumn->eColumnType() == CT_CHAR ) {

      sCode = ""_Stz;
      m_pCommonCode->vSeekStart();

      vAppendCodeFragmentPL(pOpSketch, "vPopulateVchPL"_Stz, pColumn, iPayLoad);
      StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
    }
    else {
      sCode = ""_Stz;
      m_pCommonCode->vSeekStart();

      vAppendCodeFragmentPL(pOpSketch, "vPopulateIntPL"_Stz, pColumn, iPayLoad);
      StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
    }
    iPayLoad++;
  }
}

/*----------------------------------------------------------------------------*/
/* append file headers                                                        */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendFileHeaders(void) {
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  i8 nFileSize;
  s4K sCode;

  // zero the string area as reading into it and will not be null terminated
  sCode.vZero();

  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), "#define WITH_CLANG");

  // read the file header in
  sCode = ""_Stz;
  nFileSize = m_pFileHeader->iSize();
  m_pFileHeader->nReadBytes((void *) sCode.azChar(), nFileSize);
  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append function footer fragment                                            */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendFunctionFooter(OpSketch* pOpSketch, eHK eHandlerKind, bool &bHasIndexInflate, bool bHasOrdAgg)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s256 szFunction;

  switch(eHandlerKind) {
    case HK_CRWBUFFER:
			if (bHasOrdAgg)
				szFunction = "vInflateCrwEnd_OA";
			else
        szFunction = "vInflateCrwEnd";
      break;
    case HK_EOS:
      szFunction = "iEosEnd";
      break;
    case HK_INDEXBUFFER:
			if (bHasOrdAgg)
        szFunction = "vIndexScanEnd_OA";
			else
			  szFunction = "vIndexScanEnd";
      break;

    case HK_ROWBUFFER:
		case HK_PDSROWBUFFER:
			if (bHasOrdAgg) {
				if (bHasIndexInflate)
					szFunction = "vInflateRowIndexEnd_OA";
				else
					szFunction = "vInflateRowEnd_OA";
			}
			else {
				if (bHasIndexInflate)
					szFunction = "vInflateRowIndexEnd";
				else
					szFunction = "vInflateRowEnd";
			}

      break;

    case HK_PDSROWBUFFER_FULL:
      szFunction = "vNoInflateRowEnd";
      break;

    case HK_STREAMDEF:
      szFunction = "iStreamDefEnd";
      break;
    default:
      NEVER_REACH;
  }
  // the groups of short string keys, found without the hash table
  if ((eHandlerKind == HK_CRWBUFFER || eHandlerKind == HK_PDSROWBUFFER || eHandlerKind == HK_ROWBUFFER) && ! bHasOrdAgg)
    vGbyKeyCache();
  // vectorized filter of a columnar scan (see vVecFilter)
  if (eHandlerKind == HK_CRWBUFFER && ! bHasOrdAgg)
    vVecFilter();
  // join constraints on the cached columns of the joined row, per buffer
  if (eHandlerKind == HK_CRWBUFFER || eHandlerKind == HK_PDSROWBUFFER || eHandlerKind == HK_ROWBUFFER)
    vJoinPred();
  // the aggregates of a GROUP BY: shared expressions, error code in a local
  if (eHandlerKind == HK_CRWBUFFER || eHandlerKind == HK_PDSROWBUFFER || eHandlerKind == HK_ROWBUFFER)
    vAggLocals();
  // equalities of the filter behind an inner index join, before the join
  if (eHandlerKind == HK_CRWBUFFER || eHandlerKind == HK_PDSROWBUFFER || eHandlerKind == HK_ROWBUFFER)
    vJoinEqPre();
  // a left outer hash join whose joined rows are only counted
  if (eHandlerKind == HK_PDSROWBUFFER || eHandlerKind == HK_ROWBUFFER)
    vHashJoinCount();
  // the slots of the group keys of the next rows of a columnar scan, ahead
  if (eHandlerKind == HK_CRWBUFFER && ! bHasOrdAgg)
    vGbyPrefetch();

  s16KB sCode;
  bool bExtracted;

  sCode = ""_Stz;
  m_pFunctionFooter->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(m_pFunctionFooter, pOpSketch, szFunction, sCode, nullptr, C_UNKNOWN);
  RASSERT(bExtracted);

  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
  bHasIndexInflate = false;
}

/*----------------------------------------------------------------------------*/
/* append function header fragment                                            */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendFunctionHeader(OpSketch* pOpSketch, eHK eHandlerKind, Stz* szStageNm, bool bHasIndexInflate )
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  s256 sFunSignature;
  s256 sFunctionPrefix;
  bool bExtracted;
  bool bResult;

  s256 szFunction;

  switch(eHandlerKind) {
    case HK_CRWBUFFER:
      szFunction = "__FUNCTION_CRW__";
      sFunSignature = "iCrwHandler_";
      break;
    case HK_EOS:
      szFunction = "__FUNCTION_EOS__";
      sFunSignature = "iEosHandler_";
      break;
    case HK_INDEXBUFFER:
      szFunction = "__FUNCTION_INDEX__";
      sFunSignature = "iIndexHandler_";
      break;
    case HK_PDSROWBUFFER:
    case HK_PDSROWBUFFER_FULL:
      szFunction = "__FUNCTION_PDSROW__";
      sFunSignature = "iPdsRowHandler_";
      break;
    case HK_ROWBUFFER:
      szFunction = "__FUNCTION_ROW__";
      sFunSignature = "iRowHandler_";
      break;
    case HK_STREAMDEF:
      szFunction = "__FUNCTION_STREAMDEF__";
      sFunSignature = "iStreamDef_";
      break;
    default:
      NEVER_REACH;
  }

  // append header

  sCode = ""_Stz;
  m_pFunctionHeader->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(m_pFunctionHeader, nullptr, szFunction, sCode, nullptr, C_UNKNOWN);
  RASSERT(bExtracted);

  sFunSignature.vConcat(szStageNm);
  bResult = StrLib::bReplace(sCode.azChar(), sCode.nAreaBytes(), szFunction.azChar(), sFunSignature.azChar());
  RASSERT(bResult);

  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());

  if (eHandlerKind == HK_EOS || eHandlerKind == HK_STREAMDEF)
    return;

  // append vSetColumns

  sCode = ""_Stz;
  m_pFunctionHeader->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(m_pFunctionHeader, pOpSketch, "vSetColumns"_Stz, sCode, nullptr, C_UNKNOWN);
  RASSERT(bExtracted);

  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());

  // append function continue

  switch(eHandlerKind) {
    case HK_CRWBUFFER:
      szFunction = "vCrwContinue";
      break;
		case HK_PDSROWBUFFER:
    case HK_PDSROWBUFFER_FULL:
    case HK_ROWBUFFER:
      if (bHasIndexInflate)
        szFunction = "vRowIndexContinue";
      else
        szFunction = "vRowContinue";
      break;
    case HK_INDEXBUFFER:
      szFunction = "vIndexContinue";
      break;
    case HK_EOS:
      szFunction = "__FUNCTION_EOS__";
      break;
    case HK_STREAMDEF:
      szFunction = "__FUNCTION_STREAMDEF__";
      break;
    default:
      NEVER_REACH;
  }

  sCode = ""_Stz;
  m_pFunctionHeader->vSeekStart();
  bExtracted = CodeSynthUtils::bExtract(m_pFunctionHeader, nullptr, szFunction, sCode, nullptr, C_UNKNOWN);
  RASSERT(bExtracted);

  StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCode.azChar());
}

/*----------------------------------------------------------------------------*/
/* append stencil to                                                          */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendStencilTo(OpSketch* pOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;
  File* pStencilFile = new File(this);
  StreamDef* pStreamDef;

  bool bOpened = pStencilFile->bOpenRead("../src/store/Fragments/Stencil.cpp"_Stz);
  RASSERT ( bOpened );

  if (pOpSketch->m_eSketchKind == SK_SEMIJOIN || pOpSketch->m_eSketchKind == SK_ANTIJOIN) {
    pStreamDef = pOpSketch->m_pStreamDefRht;
  }
  else {
    pStreamDef = pOpSketch->m_pStreamDefOut;
  }

  sCode = ""_Stz;
  pStencilFile->vSeekStart();
  vAppendCodeFragment(pOpSketch, "vStencilToBegin"_Stz, pStencilFile);

  for (i8 i_Col = 0; i_Col < pStreamDef->nColumns(); i_Col++) {

    Column *pColumn = pStreamDef->pGetColumn(i_Col);

    sCode = ""_Stz;
    pStencilFile->vSeekStart();
    vAppendCodeFragment(pOpSketch, "vStencilToCol"_Stz, pColumn, pStencilFile);
  }

  sCode = ""_Stz;
  pStencilFile->vSeekStart();
  vAppendCodeFragment(pOpSketch, "vStencilToEnd"_Stz, pStencilFile);

  // close the stencil code fragments file
  pStencilFile->vClose();
  delete pStencilFile;
}

/*----------------------------------------------------------------------------*/
/* append code fragment for copying columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeCopyCols(OpSketch* pOpSketch, Stz* szFunction)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefLft->nColumns(); i_Col++) {

    m_pCommonCode->vSeekStart();

    Column *pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_Col);

    switch (pColumn->eColumnType()) {

			case CT_VARCHAR:
        vAppendCodeFragment(pOpSketch, szFunction, pColumn);
        break;

      default:
        vAppendCodeFragment(pOpSketch, "vCopyCol"_Stz, pColumn);
        break;
    }
  }
}

/*----------------------------------------------------------------------------*/
/* append code fragment for copying propagated columns                        */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodePpgCols(OpSketch* pOpSketch, Stz* szFunction)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	if ( ! pOpSketch->m_pColPpg ) {
		return;
	}

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColPpg->m_nPropagated; i_Col++) {

		m_pCommonCode->vSeekStart();

		Column* pColumnIn = pOpSketch->m_pStreamDefLft->pGetColumn(pOpSketch->m_pColPpg->m_axCol[i_Col].m_i_CellIn);
		Column* pColumnOut = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColPpg->m_axCol[i_Col].m_i_StructCell);

		switch (pColumnIn->eColumnType()) {

			case CT_VARCHAR:
				vAppendCodeFragment(pOpSketch, szFunction, pColumnIn, pColumnOut);
				break;

			default:
				vAppendCodeFragment(pOpSketch, "vCopyCol"_Stz, pColumnIn, pColumnOut);
				break;
		}
	}
}

/*----------------------------------------------------------------------------*/
/* append code fragment for copying columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeTubCols(OpSketch* pOpSketch, Stz* szFunction)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pStreamDefLft->nColumns(); i_Col++) {

    m_pCommonCode->vSeekStart();

    Column *pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_Col);

    switch (pColumn->eColumnType()) {

      case CT_VARCHAR:

        if (pOpSketch->m_eStencilTo == SR_TO)
          vAppendCodeFragment(pOpSketch, "vPotTubVchCol"_Stz, pColumn);
        else
          vAppendCodeFragment(pOpSketch, szFunction, pColumn);
        break;

      default:
        vAppendCodeFragment(pOpSketch, "vCopyCol"_Stz, pColumn);
        break;
    }
  }

}

/*----------------------------------------------------------------------------*/
/* append code fragment for hash columns                                      */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodePLToHashCols(OpSketch* pOpSketch)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	s16KB sCode;

	vAppendCodeFragment(pOpSketch, "vPLToHashBegin"_Stz);

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColHsh->m_nCols; i_Col++) {

		m_pCommonCode->vSeekStart();

		i8 i_StreamCol = pOpSketch->m_pColHsh->m_axCols[i_Col].m_i_Col;

		Column *pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(i_StreamCol);

		bool bIsPayload = pOpSketch->bIsEmittedColPayload(i_StreamCol+1);

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// payload column
		if (bIsPayload) {

			switch (pColumn->eColumnType()) {

				case CT_VARCHAR:
				case CT_CHAR:
					RASSERT(0);
					break;

				default:
					vAppendCodeFragmentPL(pOpSketch, "vPayLoadToHash"_Stz, pColumn,
                                pOpSketch->m_pColMap->m_axCol[i_Col].m_i_Cell - 1);
					break;
			}
			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// key column
		sCode = ""_Stz;
		m_pCommonCode->vSeekStart();

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// KE_INT
		if (pOpSketch->m_pIndexDef->eKeyKind() == KE_INT) {
			switch (pColumn->eColumnType()) {

				case CT_VARCHAR:
				case CT_CHAR:
					RASSERT(0);
					break;

				default:
					vAppendCodeFragment(pOpSketch, "vPLIntKeyToHash"_Stz, pColumn);
					break;
			}

			continue;
		}

		// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
		// KE_GENERAL
		RASSERT(pOpSketch->m_pIndexDef->eKeyKind() == KE_GENERAL);

		// get colMap columns
		i8 nColumns = pOpSketch->m_pColMap->m_nCols;

		for (i8 i_ColMap = 0; i_ColMap < nColumns; i_ColMap++) {

			// skip payloads
			if ( pOpSketch->m_pColMap->m_axCol[i_ColMap].m_bPayload )
				continue;

			// found the key column
			// (a string: only to merge these groups by all their keys behind the
			// cast, Card_Deck::bRepartMerge_gbyAgg: the hash of the whole key does)
			if (pOpSketch->m_pColMap->m_axCol[i_ColMap].m_i_EmittedCol - 1 == i_StreamCol) {
				switch (pColumn->eColumnType()) {

					case CT_VARCHAR:
					case CT_CHAR:
						vAppendCodeFragment(pOpSketch, "vPLWholeKeyToHash"_Stz, pColumn);
						break;

					default:
						vAppendCodeFragment(pOpSketch, "vPLGenIntKeyToHash"_Stz, pColumn);
						break;
				}
				break;
			}

			// skip the key column
			Column* pMapColumn = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColMap->m_axCol[i_ColMap].m_i_EmittedCol - 1);

			switch (pMapColumn->eColumnType()) {
				// skip the key column
				case CT_VARCHAR:
				case CT_CHAR:
					vAppendCodeFragment(pOpSketch, "vPLSkipVchKey"_Stz, pMapColumn);
					break;

				default:
					vAppendCodeFragment(pOpSketch, "vPLSkipIntKey"_Stz, pMapColumn);
			}
		}

	}

}

/*----------------------------------------------------------------------------*/
/* append code fragment for hash columns                                      */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeHashCols(OpSketch* pOpSketch)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	vAppendCodeFragment(pOpSketch, "vHashBegin"_Stz);

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColHsh->m_nCols; i_Col++) {

		m_pCommonCode->vSeekStart();

		i8 i_StreamCol = pOpSketch->m_pColHsh->m_axCols[i_Col].m_i_Col;

		Column *pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(i_StreamCol);

		switch (pColumn->eColumnType()) {

			case CT_VARCHAR:
				vAppendCodeFragment(pOpSketch, "vAssignVchHash"_Stz, pColumn);
				break;

			default:
				vAppendCodeFragment(pOpSketch, "vAssignHash"_Stz, pColumn);
				break;
		}
	}

}

/*----------------------------------------------------------------------------*/
/* append code fragment for hash columns                                      */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeHashCols2(OpSketch* pOpSketch)
{
	_precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

	vAppendCodeFragment(pOpSketch, "vHashBegin"_Stz);

	for (i8 i_Col = 0; i_Col < pOpSketch->m_pColHsh->m_nCols; i_Col++) {

		m_pCommonCode->vSeekStart();

		i8 i_StreamCol = pOpSketch->m_pColHsh->m_axCols[i_Col].m_i_Col;

		Column *pColumn = pOpSketch->m_pStreamDefLft->pGetColumn(i_StreamCol);

		switch (pColumn->eColumnType()) {

			case CT_VARCHAR:
				vAppendCodeFragment(pOpSketch, "vAssignVchHash"_Stz, pColumn);
				break;

			default:
				vAppendCodeFragment(pOpSketch, "vAssignHash"_Stz, pColumn);
				break;
		}
	}

}

/*----------------------------------------------------------------------------*/
/* append code fragment for copying columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodePixCols(OpSketch* pOpSketch, bool bLastStage)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s256 sCopy;
  i8 nColumns = pOpSketch->m_pStreamDefOut->nColumns();

  for (i8 i_Col = 0; i_Col < nColumns; i_Col++) {

    m_pCommonCode->vSeekStart();

    Column *pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(i_Col);

    if (bLastStage)
      StrLib::vRemovePrefix(pColumn->szColNm()->azChar(), pColumn->iColNmBufSize(), '_');

    if (i_Col == nColumns - 1)
      sCopy.vSprint("      {%lld, \"%s\", %lld, %lld, %lld, %s, %s, %s}\n };\n"_Stz,
                    pColumn->iColumnNo(),
                    pColumn->szColNm(),
                    pColumn->xColumnTypeId().iIdVal(),
                    pColumn->iColumnLength(),
                    pColumn->iColumnScale(),
                    pColumn->bIsNullable() ? "true" : "false",
                    pColumn->bIsPtnKey() ? "true" : "false",
                    pColumn->bIsAscending() ? "true" : "false");
    else
      sCopy.vSprint("      {%lld, \"%s\", %lld, %lld, %lld, %s, %s, %s},\n"_Stz,
                    pColumn->iColumnNo(),
                    pColumn->szColNm(),
										pColumn->xColumnTypeId().iIdVal(),
                    pColumn->iColumnLength(),
                    pColumn->iColumnScale(),
                    pColumn->bIsNullable() ? "true" : "false",
                    pColumn->bIsPtnKey() ? "true" : "false",
                    pColumn->bIsAscending() ? "true" : "false");
    StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCopy.azChar());
  }

}

/*----------------------------------------------------------------------------*/
/* append code fragment for copying columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeIndexCols(OpSketch* pOpSketch)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s256 sCopy;
  i8 nColumns = pOpSketch->m_pIndexDef->nColumns();

  for (i8 i_Col = 0; i_Col < nColumns; i_Col++) {

    m_pCommonCode->vSeekStart();

    Column *pColumn = pOpSketch->m_pIndexDef->pGetColumn(i_Col);

    if (i_Col == nColumns - 1)
      sCopy.vSprint("      {%lld, \"%s\", %lld, %lld, %lld, %s, %s, %s}\n   };\n"_Stz,
                    pColumn->iColumnNo(),
                    pColumn->szColNm(),
										pColumn->xColumnTypeId().iIdVal(),
                    pColumn->iColumnLength(),
                    pColumn->iColumnScale(),
                    pColumn->bIsNullable() ? "true" : "false",
                    pColumn->bIsPtnKey() ? "true" : "false",
                    pColumn->bIsAscending() ? "true" : "false");
    else
      sCopy.vSprint("      {%lld, \"%s\", %lld, %lld, %lld, %s, %s, %s},\n"_Stz,
                    pColumn->iColumnNo(),
                    pColumn->szColNm(),
										pColumn->xColumnTypeId().iIdVal(),
                    pColumn->iColumnLength(),
                    pColumn->iColumnScale(),
                    pColumn->bIsNullable() ? "true" : "false",
                    pColumn->bIsPtnKey() ? "true" : "false",
                    pColumn->bIsAscending() ? "true" : "false");
    StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCopy.azChar());
  }

}
/*----------------------------------------------------------------------------*/
/*----------------------------------------------------------------------------*/
/* append code fragment for copying columns                                   */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeNullRightCols(OpSketch* pOpSketch, Stz* szFunction)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  for (i8 i_Col = 0; i_Col < pOpSketch->m_pColInj->m_nCols; i_Col++) {
    m_pCommonCode->vSeekStart();
    Column *pColumn = pOpSketch->m_pStreamDefOut->pGetColumn(pOpSketch->m_pColInj->m_axCol[i_Col].m_i_StructCell);
    vAppendCodeFragment(pOpSketch, szFunction, pColumn);
  }

}

/*----------------------------------------------------------------------------*/
/* append code fragment for key, payload columns to tub                       */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vAppendCodeToTubCols(OpSketch* pOpSketch) {
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s16KB sCode;

  IndexDef* pIndexDef = pOpSketch->m_pIndexDef;
  StreamDef *pStreamDefOut = pOpSketch->m_pStreamDefOut;

  s256 sColNm;
  i8 nColumns = pStreamDefOut->nColumns();

  RASSERT(nColumns == pOpSketch->m_pColMap->m_nCols);

  for (i8 i_Col = 0; i_Col < nColumns; i_Col++) {

    i8 i_Cell = pOpSketch->m_pColMap->m_axCol[i_Col].m_i_Cell;
    i8 i_EmittedCol = pOpSketch->m_pColMap->m_axCol[i_Col].m_i_EmittedCol;
    Column *pColumn = pStreamDefOut->pGetColumn(i_EmittedCol-1);

    // - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
    // is column in the payload ?
    bool bIsPayload = pOpSketch->bIsPayload(i_Col);

    if (bIsPayload) {

			switch (pColumn->eColumnType()) {

				case CT_VARCHAR:
				case CT_CHAR:
					vAppendCodeFragmentPL(pOpSketch, "vPayLoadToTubVchCol"_Stz, pColumn, i_Cell-1);
					break;

				default:
					vAppendCodeFragmentPL(pOpSketch, "vPayLoadToTubCol"_Stz, pColumn, i_Cell-1);
					break;
			}
		}

    else {
      sCode = ""_Stz;
      m_pCommonCode->vSeekStart();

      if (pIndexDef->eKeyKind() == KE_GENERAL) {
        switch (pColumn->eColumnType()) {

          case CT_VARCHAR:
          case CT_CHAR:
            vAppendCodeFragmentPL(pOpSketch, "vPLVchKeyToTub"_Stz, pColumn, i_Cell-1);
            break;

          default:
            vAppendCodeFragment(pOpSketch, "vPLIntKeyToTub"_Stz, pColumn);
            break;
        }
      }
      else {
        vAppendCodeFragment(pOpSketch, "vPayLoadKeyToTub"_Stz, pColumn);
      }
    }
}

}

/*----------------------------------------------------------------------------*/
/* close the code fragment files                                             */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vCloseCodeFiles(void)
{
  _precondition_(_ADDRESS_,_MAGIC_,CN_COMBINEDSRC,_FOOTER_);

  // close the files
  m_pFileHeader->vClose();
  m_pFunctionHeader->vClose();
  m_pFunctionFooter->vClose();
  m_pCommonCode->vClose();

}

/*----------------------------------------------------------------------------*/
/* generate code for the expression                                           */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vGenerateExprCode(TypedStack* pTypedStack, Stz* sIndent)
{
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  s4K sCopy;

  i8 nExpr = pTypedStack ? pTypedStack->nValues() - 1 : C_UNKNOWN ;

  TypeValueArea* pTypedCell;
  while ( nExpr >= 0) {
    pTypedCell = pTypedStack->aPeekItem(nExpr--);
    Stz* sExpr = pTypedCell->szStz();
    sCopy.vSprint("\n%s%s"_Stz, sIndent, sExpr->azChar());
    StrLib::vAppendString(&m_azCodeCrs, azCodeLastChar(), sCopy.azChar());
  }
}


/*----------------------------------------------------------------------------*/
/* print the synthesized code                                                 */
/*----------------------------------------------------------------------------*/
bool CombinedSrc::bOpenCodeFiles(void) {
  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  bool  bOpened;

  // open the file header file
  m_pFileHeader = new File(this);
  bOpened = m_pFileHeader->bOpenRead("../src/store/Fragments/fileHeader.cpp"_Stz);
  if ( ! bOpened )
    return false;

  // open the function headers file
  m_pFunctionHeader = new File(this);
  bOpened = m_pFunctionHeader->bOpenRead("../src/store/Fragments/functionHeaders.cpp"_Stz);
  if ( ! bOpened )
    return false;

  // open the code fragments file
  m_pCommonCode = new File(this);
  bOpened = m_pCommonCode->bOpenRead("../src/store/Fragments/CommonCode.cpp"_Stz);
  if ( ! bOpened )
    return false;

  // open the function footer file
  m_pFunctionFooter = new File(this);
  bOpened = m_pFunctionFooter->bOpenRead("../src/store/Fragments/functionFooters.cpp"_Stz);
  if ( ! bOpened )
    return false;

  return true;
}

/*----------------------------------------------------------------------------*/
/* generate code for operator begin                                           */
/*----------------------------------------------------------------------------*/
void CombinedSrc::vOperatorBegin(OpSketch* pOpSketch) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  vAppendCodeFragment(pOpSketch, "vOperatorStub"_Stz);
  vAppendStencilTo(pOpSketch);
  vAppendCodeFragment(pOpSketch, "vOperatorBegin"_Stz);
}

/*----------------------------------------------------------------------------*/
/* Return a pointer to the last valid char in the m_caCode char array         */
/*----------------------------------------------------------------------------*/
const char* CombinedSrc::azCodeLastChar(void) {

  _precondition_(_ADDRESS_, _MAGIC_, CN_COMBINEDSRC, _FOOTER_);

  return m_caCode + sizeof(m_caCode) - 1;
}

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
