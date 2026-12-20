# TOP 1 and TOP 2 experiments

Use a dedicated, otherwise idle Linux checkout with the project build prerequisites, LFS objects, Java, Python and DuckDB. The existing suite stops RapidsSE processes and clears SE shared memory on the node. Never use a shared or production account. Do not run tests concurrently.

    bash tests/top12/build.sh
    python3 tests/top12/run.py 1 /data/sf1 /results/first
    python3 tests/top12/audit.py /results/first
    python3 tests/top12/sweep.py 1 /data/sf1 /results/screen --physical 6
    bash tests/top12/server.sh 100 /data/sf100 /results/server100

Each output directory must be fresh. The server command requires native Linux, checks capacity, and generates data only in an empty directory. Check disk and memory limits separately for containers. SF1 uses the pinned data checksums. Keep the DBGEN files unchanged for every run. For reverse order pass --groups DuckDB,R3,R2,R1,R0 to run.py. The first execution follows data loading and can hit page cache. It is not a cold OS run. DuckDB includes result fetching. RapidsSE uses phaseTimes from SQL start to pipeline end and excludes the separate JVM startup. RSS is the process high-water mark, I/O and faults are process deltas. Timings in ms.

The comparison uses the existing ORDER BY and multiset checker with tolerance zero, with the suite tolerance separately recorded on failure. audit.py rechecks normalized result multisets with no numeric rounding against DuckDB and R0. A failing strict comparison blocks promotion. Do not compare only the best trial.

SE_TOP1 and SE_TOP2 default to zero. The cost model uses row-equivalent units, estimated sizes and a pressure penalty. It does not measure spill. SE_BUDGET_MB is the estimated hash working set allowance. SE_LLC_MB defaults to 12 for this ThinkPad. SE_WORKERS and SE_PARTITIONS describe scheduler concurrency. Explicit replay and walk flags precede budget checks.

SE_BATCH controls hash range selection compaction only. SE_FILTER 0 selects the existing scalar probe, 1 the byte-mask path, 2 permits AVX2 mask extraction with SE_SIMD=1 on supported x86 CPUs. SE_HASH_LOAD sizes the fixed open-addressed table. SE_PREFETCH controls slot lookahead and zero disables integer group prefetch. None of these flags promises a whole-query SIMD mode.

Screening uses standard Q03/Q09/Q18, one factor at a time. Engine partition count also changes data placement and must not be interpreted as hash-only partitioning. Join hints are not swept as the current SQL hint entry point does not dispatch them. No AVX-512 path is introduced. Selection requires repeated full-suite wins on native Linux and remains disabled otherwise. The policy file is an offline recommendation. Confirmation on an independent run is still required.
