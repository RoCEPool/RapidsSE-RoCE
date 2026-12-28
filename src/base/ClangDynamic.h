/*============================================================================*/
/* ClangDynamic.h -- CLANG dynamic                                            */
/*============================================================================*/
#pragma once

#define C_MAX_DUP_OPS 4

struct ColumnInfo {
  i8    m_iColumnNo;      // this columns subscript
  char  m_cColumnNm[256]; // name of the column
  i8    m_iColumnTypeId;  // column typeId (CT_INTEGER etc) // ALKA COME BACK TO THIS
  i8    m_iColumnLength;  // logical length of the column
  i8    m_iColumnScale;   // logical scale of the column
  bool  m_bIsNullable;    // is column nullable?
  bool  m_bPtnKey;        // is partition key
  bool  m_bIsAscending;   // is ascending
};

struct RowInfo {
  bool m_bInitialize;
  i8   m_iCell[256];
  char m_cStringArea[16384]; // _C_16KB;
	i8   m_nStringAreaSize;
	void* m_aPdsRowBuffer;
  void* m_aRowCellArray;
  char* m_acStrArea;
  char* m_acStrAreaSav;
};

struct IndexInfo {
  bool  m_bInitialize;
  char  m_cTableName[256];
  char  m_cIndexName[256];
  void* m_aTable;
  void* m_aIndex;
  void* m_aIndexTree;
  void* m_aIndexDef;
  void* m_aEntWrk;
  void* m_aEntKey;
  void* m_aEntBottom;
  void* m_aEntUpper;
  void* m_aEntBuffer;
  struct Ent_int* m_aEntInt;
  // group by on one integer column: the entry of the previous row and its
  // key (Fragments/GbyAgg.cpp). Valid until the next insert into the tree.
  void* m_aEntLast;
  i8    m_iKeyLast;
  i8    m_bNoLeShortcut;  // job tag /optimiser_off_le_shortcut (read when made)
  // group by on one integer column: the groups in a hash table instead of
  // the tree (IndexTree.cpp, GbyHash); null when the tree is used
  void* m_aGbyHash;
  // hash join (IndexTree.cpp, HashJoin): the rows of the stage input by key;
  // null for an index join
  void* m_aHashJoin;
  u8*   m_auHjBloom;     // hash join walk: Bloom filter of the stored keys
  u8    m_uHjBloomMask;  // its words - 1
  i8    m_iHjEntries;    // entries of the joined index (0: not looked up yet)
  i8    m_iHjSeen;       // rows joined straight through the index so far
  // node join (IndexTree.cpp, NodeJoin): the rows of a broadcast to this
  // stage are stored once a node, where the node hands the buffers out, and
  // every partition of the node probes that one table. Null: each partition
  // stores the rows it is sent.
  void* m_aHjNode;
  i8    m_bHjNodeDone;   // the stage's end-of-rows code took the node's rows (vExtern_HashJoinNodeAttach)
  // join hash (IndexTree.cpp, JoinHash): the row references of the joined
  // index by key, kept between queries; PositionGE_int hands out the range of
  // the key from it instead of descending the index. Null: the index.
  void* m_aJoinHash;
  void* m_aJoinHashPin;
  // (when it is a list of parts of the table: the references of the key asked
  // for last, room for so many, and the part they were in)
  u8*   m_auJoinRef;
  i8    m_nJoinRef;
  i8    m_iJoinPart;
  i8    m_nPartSeen;     // keys asked for so far, and those near the one before
  i8    m_nPartNear;
  i8    m_bJoinHashSmall; // it fits the cache: a hash join stores no rows, each is joined as it arrives
  // the keys of this partition of the joined index (IndexTree.cpp,
  // iExtern_IndexKeyHere): an arriving row whose key is not in it is dropped
  // before the lookup. 0 not decided yet, 1 tested, -1 not tested.
  i8    m_iKeysHere;
  const u8* m_auKeysHere;
  void* m_aKeysHerePin;   // holds it as long as this state may read it
  u8    m_uKeysHereMask;
  i8    m_nKhSeen;
  i8    m_nKhPass;
  // EXISTS / NOT EXISTS whose condition reads the joined table only: the
  // answer of each key met so far (IndexTree.cpp, KeyMemo)
  void* m_aKeyMemo;
  i8    m_bKeyMemoOff;
  // a sort with a limit behind it: the best keys so far (IndexTree.cpp, SortKeep)
  void* m_aSortKeep;
  i8    m_iRedist;        // the stage only stores its rows, for a join of a later stage (vExtern_RedistDonate)
};

// - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - -
// CODE SYNTH V2
struct Dynamic_T
{

  i8 m_bTrace;
  i8 m_iErrorCode;
  i8 m_iOpLglPtn;     // logical partition of the running operator (Steps_Dynamic.cpp)
  i8 m_iRowsProcessed;
  i8 m_iLimitRows;

	bool m_bProcessRow;
	bool m_bHasAggRow;
	bool m_bHasRowToAgg;
  bool m_bIndexScan;

	// pdsRowBuffer T
	void* m_aPdsRowBuffer;

  // expression stack
  i8 m_aW[256];

  // inflate T (SR_IT)
  i8 m_nRows;
  i8 m_nCols;
  i8 m_iHeadSize;
  enum eSI           m_eStrInflateRule;
  struct HeadLine_T* m_aHeadLine0;

  struct RowInfo     m_xRowInfoIT[C_MAX_DUP_OPS];

  // inflate J (SR_IJ)
  struct RowInfo m_xRowInfoIJ[C_MAX_DUP_OPS];

  // Project payload (SR_PL)
  struct RowInfo m_xRowInfoPL[C_MAX_DUP_OPS];

  // project T (SR_PT)
  struct RowInfo m_xRowInfoPT[C_MAX_DUP_OPS];

  // join T & J (SR_TJ)
  struct RowInfo m_xRowInfoTJ[C_MAX_DUP_OPS];

  // aggregate T (SR_AT)
  struct RowInfo m_xRowInfoAT[C_MAX_DUP_OPS];

  // Tub Output (SR_TO)
  void*  m_pTub;
  struct RowInfo m_xRowInfoTO[C_MAX_DUP_OPS];

  // Pot Ouput (SR_PO)
  bool  m_bGeneratePot;
  void* m_pPot;
  struct RowInfo m_xRowInfoPO[C_MAX_DUP_OPS];

  // index scan T
  struct IndexInfo m_xIndexInfoT[C_MAX_DUP_OPS];

  // index join with J
  i8 m_iJoinedRows;
  // hash join: the row handler is called by the EOS handler to probe
  i8 m_bHashProbe;
  struct IndexInfo m_xIndexInfoJ[C_MAX_DUP_OPS];

  // payload (gby/srt/top)
  i8* m_aiPayload;
  struct IndexInfo m_xIndexInfoPL[C_MAX_DUP_OPS];

  void* m_aStreamDefOut;

  i8    m_iaPow10[16];

	//
	// Extern Function Pointers
	//

	// EntryBuffer
	void  (*m_fp_vExtern_EntWrkAppendElementStz)(void*,char*);
	void* (*m_fp_aExtern_EntBufferNextEntry)(void**,void*);
	void  (*m_fp_vExtern_EntPayloadCreate)(void*,i8);
	void  (*m_fp_vExtern_EntWrkReset)(void*);

	// Index
	void* (*m_fp_vExtern_IndexFind)(void*,char*,char*);
	void* (*m_fp_vExtern_IndexNew)(void*,i8,void*,bool);

	// IndexTree
	void* (*m_fp_aExtern_IndexTreeAllotPayStr)(void*,char*);
	void* (*m_fp_aExtern_IndexTreeBegin)(void*,void**);
	void* (*m_fp_aExtern_IndexTreeFindEntryAsc)(void*,void*);
	void* (*m_fp_aExtern_IndexTreeFindEntryAscDsc)(void*,void*);
	void* (*m_fp_aExtern_IndexTreeFindInsertGenAsc)(void*,i8,bool*);
	void* (*m_fp_aExtern_IndexTreeInsertEnt)(void*,void*,i8*);
	void* (*m_fp_aExtern_IndexTreeInsertEntTop)(void*,void*,void**,i8,i8*);
  void  (*m_fp_vExtern_IndexTreeTop)(void*,i8,i8);

	void  (*m_fp_vExtern_IndexTreePositionGE_gen)(void*);
	void  (*m_fp_vExtern_IndexTreePositionGT_gen)(void*);
	void  (*m_fp_vExtern_IndexTreePositionLE_gen)(void*);
	void  (*m_fp_vExtern_IndexTreePositionLT_gen)(void*);

	void  (*m_fp_vExtern_IndexTreePositionGE_int)(void*);
	void  (*m_fp_vExtern_IndexTreePositionGT_int)(void*);
	void  (*m_fp_vExtern_IndexTreePositionLE_int)(void*);
	void  (*m_fp_vExtern_IndexTreePositionLT_int)(void*);

  // Pds
	void* (*m_fp_aExtern_PdsFirstRowCellArray)(void*,void**);
	void* (*m_fp_aExtern_PdsNextRowCellArray)(void*,void**);
	void  (*m_fp_vExtern_PotAllotRowPds)(void*,byte*,i8,char**,i8*);
	void  (*m_fp_vExtern_PotRowStrSize)(void*,i8);

	// StreamDef
	void* (*m_fp_aExtern_StreamDefNew)(i8,void*);

	// Tub
	void  (*m_fp_vExtern_TubAllotRowPds)(void*,char**,i8*);
	void  (*m_fp_vExtern_TubRowStrSize)(void*,i8);

	// column cache of the CRW buffer being scanned (store/ColCache.cpp)
	void* m_pCrwBuffer;
	bool  m_bColCache;
	i8*   m_aaColCache[64];
	i8    (*m_fp_iExtern_ColCache)(void*,u8);
	void* (*m_fp_aExtern_ColCacheJoin)(i8,i8,u8);   // index join: cached cells of a row (ColCache.cpp)

  // idle threads may run the handler too, each with a Dynamic_T of its own
  // (StageHelp.cpp): set by the handler when its operators allow it. The
  // function that merges a group into another, and the one that saves and
  // restores this thread's rests of DECIMAL sums; null when the stage has none.
  i8    m_iStageHelp;
  i8    m_iAggHelp;      // what is merged is the one row of an aggregate (m_xRowInfoAT[0]), not groups
  void* m_afGbyMerge;
  void* m_afSumRest;
  i8    m_iGbyKeyCol;    // the groups are by one integer column of the table scanned: its number + 1 (iExtern_GbyEarly)
  i8    m_iGbyDistinct;  // the groups have no aggregates and may leave in any order: each leaves behind the buffer that made it (iExtern_GbyNew)
  i8    m_iHelpKey;      // names the stage's code: STAGEHELP::bLabelled (it takes no help)
};

/*============================================================================*/
/* end                                                                        */
/*============================================================================*/
