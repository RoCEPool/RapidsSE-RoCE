# The last merge of the groups in the partitions; less work per row in Q16

From a comparison of TPC-H Q15 and Q16 with DuckDB stage by stage (SF100, two
nodes, 48 partitions, 2026-12-25).

## Groups that one thread merged at the end

- **HAVING against an aggregate of the groups** (Q15: the suppliers whose
  revenue is the maximum). The million groups were final in the partitions,
  and all of them went to the origin, where one thread looked for the maximum.
  Now each partition keeps only its groups that can still pass against its
  own maximum, and the origin decides among those (`Stencil::eSynthesise`,
  `CombinedSrc::vHavingGroupsHere`). Local SF1: 20,000 rows to the origin
  become 8. Only for MAX with `=`, `>=` or `>`.
  Job tag `/optimiser_off_having_groups_ptn`.
- **A GROUP BY whose groups go straight into a join in the partitions** (Q20).
  The merges and the broadcast are replaced by a hash cast of the groups to
  the partitions of the join (`Card_Deck::bRepartition_gbyAgg`).
  Job tag `/optimiser_off_repart_before_join`.
- **Any other GROUP BY merged on the nodes and at the origin** (Q16, Q21): the
  partial groups are hash cast on one of their keys and merged in the
  partitions (`Card_Deck::bRepartMerge_gbyAgg`). The key is an integer or
  string key with the most distinct values; the merge moves only when there
  are enough groups (two values of the key and 64 groups a partition). Job tag
  `/optimiser_off_repart_merge`; `/repart_merge_any` moves it for any number.

The hash of a key of the groups (`vPLGenIntKeyToHash`, `vPLWholeKeyToHash` in
CommonCode.cpp) is new for string keys, and for an integer among several keys
it now reads the key itself (it read eight bytes in front of it).

## Work per row

- **`NOT LIKE` moves to its table** (`Card_Predicate::vMark_rlnConj_Wrt_table`).
  `p_type NOT LIKE 'MEDIUM POLISHED%'` was tested behind the joins, on 12.3
  million rows. It is tested on `part` like every comparison. EXISTS with a
  `NOT LIKE` inside, refused as not implemented before, runs now.
  Job tag `/optimiser_off_early_not_like`.
- **EXISTS / NOT EXISTS once a key** (`CombinedSrc::vKeyMemo`, IndexTree.cpp
  `KeyMemo`). When the condition reads the joined table only, the answer
  depends on the key alone. Q16 looked the supplier up, decoded the row and
  matched `s_comment` for each of 12.3 million rows (11.8 s of handlers);
  there are 21 thousand suppliers a partition. The answer is kept by key. Only
  for one integer key and a joined table of at most a million rows a
  partition, and dropped when hardly a key comes twice.
  Job tag `/optimiser_off_key_memo`.

## Tests

`Regression/notLikeEarly.test`, `keyMemo.test` and `repartMerge.test`:
expected rows from SQLite. The gain at SF100 is not measured yet.
