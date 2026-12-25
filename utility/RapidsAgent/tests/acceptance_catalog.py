from __future__ import annotations

from typing import Any


def _case(case_id: str, priority: str, objective: str, preconditions: str, steps: str,
          expected: str, metric: str, threshold: str, check: str) -> dict[str, str]:
    return {"case_id": case_id, "priority": priority, "objective": objective,
            "preconditions": preconditions, "steps": steps, "expected": expected,
            "metric": metric, "threshold": threshold, "check": check}


def catalog() -> list[dict[str, Any]]:
    return [
        {"code": "01", "name": "SQL isolation", "goal": "The four-level identity of the SQL control plane must use the same isolation key as the other layers.", "cases": [
            _case("SQL-001", "P0", "Isolation by four-level composite key", "Initialise memory instances of two different user_ids.", "Write semantic objects with the same memory_id and query with the full scope.", "Each query returns only data of its own tenant/user/agent/space.", "Rows returned across scopes", "0", "sql_scope"),
            _case("SQL-002", "P0", "Cross-user memory read refused", "Alice and Bob both have instances and Alice has a memory.", "Read Alice's MemoryID with Bob's scope.", "Returns NotFound; no fallback to a query by MemoryID alone.", "Successful violations", "0", "memory_isolation"),
            _case("SQL-003", "P0", "Context and receipt queried by scope", "Alice has a context and a consumption receipt.", "Read the same ContextID and JobID receipt with Bob's scope.", "Both refused in SQL, without leaking a path or ObjectID.", "Context/receipt leaks across scopes", "0", "receipt_isolation"),
            _case("SQL-004", "P1", "Parameterised SQL resists injected identity values", "JDBC bridge and SQLite provider available.", "Create and query an instance with a user_id that holds quotes and an OR expression.", "The string is only a parameter value and does not change the WHERE condition.", "Unexpected rows outside the scope", "0", "sql_parameterized"),
            _case("SQL-005", "P1", "Idempotent creation of a memory instance", "An instance of the scope exists or not.", "Call create_instance twice in a row.", "Returns the same logical instance and adds no duplicate row.", "Duplicate instance rows", "0", "api_idempotent"),
            _case("SQL-006", "P1", "No collisions among 100 users' SQL instances", "Empty simulation database.", "Create an independent instance for 100 users and count them.", "Each of the 100 target users has exactly one instance.", "Instances of target users", ">=100", "users_100"),
        ]},
        {"code": "02", "name": "Vector isolation", "goal": "1536-dimension vector objects must be searched after identity filtering; a VectorID cannot be reused across scopes.", "cases": [
            _case("VEC-001", "P0", "Fixed 1536-dimension vector contract", "Phase1+2 configuration loaded.", "Write a 1536-dimension vector, then try a wrong dimension.", "1536 dimensions succeed; any other is refused before the write.", "Accepted vector dimensions", "1536", "vector_dimension"),
            _case("VEC-002", "P0", "Filter by scope before computing similarity", "100 users each have a private vector in the same direction.", "Build a Top-k context pack for each user.", "Candidates come only from the current scope.", "Cross-user vector hits", "0", "vector_isolation"),
            _case("VEC-003", "P0", "VectorID mapping protected against replacement", "SQL holds the VectorID and the object exists.", "Overwrite the vector object at the same path, then build a context again.", "The mismatch of the current ObjectID with the VectorID in SQL is detected and refused.", "Undetected VectorID replacements", "0", "vector_tamper"),
            _case("VEC-004", "P1", "Correct cosine order", "Matching and non-matching vectors exist in one scope.", "Search with the matching vector and check the first result.", "The matching object ranks first.", "Wrong Top-1 results", "0", "vector_rank"),
            _case("VEC-005", "P1", "Top-k=32 and token budget enforced", "More candidates than the limit allows.", "Build a context and check the number selected and the token total.", "selected_count≤32 and selected_tokens≤budget.", "Limit violations", "0", "context_budget"),
            _case("VEC-006", "P1", "No dependency on Rapids VectorDB", "Phase1+2 runtime environment.", "Check the health state and the context search provider.", "Clearly RAGSSD_PYTHON_COSINE_SCAN, with VectorDB off.", "Rapids VectorDB enabled", "false", "no_vectordb"),
        ]},
        {"code": "03", "name": "ObjectFS isolation", "goal": "Content, vector, prompt, KV and context objects must be partitioned in RAGSSD by the same scope.", "cases": [
            _case("OBJ-001", "P0", "Hashed identity paths", "Create a scope with recognisable tenant/user names.", "Write an object and check its logical path in RAGSSD.", "No tenant/user/agent/space in clear text in the path.", "Paths with clear-text identity", "0", "paths_hashed"),
            _case("OBJ-002", "P0", "ObjectIDs unique and traceable", "100 users have written memories and contexts.", "Collect the content/vector/KV/prompt/pack ObjectIDs.", "All collected ObjectIDs are non-empty and unique.", "ObjectID collisions", "0", "object_ids_unique"),
            _case("OBJ-003", "P0", "Content checksum matches SQL", "Memory is COMMITTED.", "Read the object again and compute its SHA-256.", "Same as the checksum in SQL; tampering is refused.", "Checksum mismatches", "0", "checksums"),
            _case("OBJ-004", "P0", "The API cannot resolve objects of another scope", "Alice's objects exist.", "Bob uses the same MemoryID/KVID/ContextID.", "Refused while locating in SQL; no object path is returned.", "Unauthorised object reads", "0", "objectfs_isolation"),
            _case("OBJ-005", "P1", "Tombstone applies to object visibility", "The memory object is committed.", "Call delete_memory, then read again.", "TOMBSTONED in SQL and invisible in the API; object deletion is idempotent.", "Reads that succeed after deletion", "0", "tombstone"),
            _case("OBJ-006", "P1", "Two-SSD replica configuration in effect", "The simulated RAGSSD configuration has two volumes and replicas=2.", "Check the configuration snapshot and read and write objects.", "Replicas is 2 and every object read succeeds.", "Configured replicas", "2", "ssd_replicas"),
        ]},
        {"code": "04", "name": "KV isolation", "goal": "Prefix KV must use the namespace of four-level scope + context + model + prefix hash.", "cases": [
            _case("KV-001", "P0", "Composite KV namespace", "Memory instance created.", "Write a prefix KV by scope/context/model/PrefixHash.", "A stable KVID is generated and the KV ObjectID saved.", "Missing KVID/ObjectID", "0", "kv_created"),
            _case("KV-002", "P0", "Cross-user KV read refused", "Alice and Bob both exist.", "Bob reads Alice's KVID.", "Returns NotFound without reading ObjectFS.", "Unauthorised KV reads", "0", "kv_isolation"),
            _case("KV-003", "P0", "Context mismatch refused", "The KV belongs to ctx-a.", "Build ctx-b with a reference to that KVID.", "Raises IsolationViolation.", "Wrong contexts accepted", "0", "kv_context_binding"),
            _case("KV-004", "P0", "Model mismatch refused", "The KV was produced by model-a.", "Build a context with model-b that references it.", "Refused before the context is materialised.", "Wrong models accepted", "0", "kv_model_binding"),
            _case("KV-005", "P1", "KV ObjectID and checksum verified", "KV metadata and object both exist.", "Read the KV and compare ObjectID, bytes and SHA-256.", "All three match; a replaced object is refused.", "KV integrity failures", "0", "kv_integrity"),
            _case("KV-006", "P1", "KV persists over a restart", "Close the service normally after writing the KV.", "Read with the same scope and KVID after the restart.", "KVID, KV ObjectID and payload unchanged.", "Mismatches after a restart", "0", "kv_persistence"),
        ]},
        {"code": "05", "name": "Crash recovery", "goal": "MemoryID/ObjectID/VectorID must be unchanged after crash recovery, and job recovery must be idempotent.", "cases": [
            _case("CR-001", "P0", "Commit recovered after a crash with both objects written", "Inject the after_vector_write fault.", "Note the PREPARING MemoryID and both object IDs, restart and recover.", "Recovered as COMMITTED with all three IDs unchanged.", "ID mismatches", "0", "recovery_ids"),
            _case("CR-002", "P0", "Half transaction with content only is isolated", "Inject the after_content_write fault.", "Run recover_preparing.", "Recorded as ABORTED and cleaned up; no false COMMITTED.", "Wrong commits", "0", "partial_abort"),
            _case("CR-003", "P0", "Context pack recoverable after a restart", "Context materialised and its path saved in SQL.", "Close and restart the service, then load_context_pack.", "ContextID, PromptID, PackID and selection unchanged.", "Context recovery failures", "0", "context_persistence"),
            _case("CR-004", "P0", "Prefix KV recoverable after a restart", "KV is READY.", "Read after a restart and compare the three IDs.", "KVID/KV ObjectID/ContextID unchanged.", "KV recovery failures", "0", "kv_persistence"),
            _case("CR-005", "P1", "FILLING/IN_FLIGHT jobs requeued automatically", "Simulate a process crash after a job was claimed.", "Restart, run recover_preparing and go on consuming.", "Jobs within the retry budget return to READY and end CONSUMED.", "Jobs not requeued", "0", "delivery_recovery"),
            _case("CR-006", "P1", "Damaged or exhausted jobs isolated while the queue goes on", "The provider keeps failing for the first job; later jobs are healthy.", "Run until the first job exhausts its budget, then process the next.", "First job ISOLATED, later jobs still CONSUMED.", "Queue stopped as a whole", "0", "retry_continuity"),
        ]},
        {"code": "06", "name": "Memory_API", "goal": "The memory instance API must cover creation, read/write, deletion, quota, TTL and input limits.", "cases": [
            _case("API-001", "P0", "Create a memory instance", "Valid four-level scope.", "Call create_instance and read the health state.", "State ACTIVE and the scope saved unchanged.", "Failed creations", "0", "api_create"),
            _case("API-002", "P0", "Write and read a memory", "Instance ACTIVE.", "put_memory, then get_memory with the returned MemoryID.", "Content, type, ObjectID and VectorID match.", "Failed round trips", "0", "api_roundtrip"),
            _case("API-003", "P0", "Delete a memory", "Memory is COMMITTED.", "Verify delete_memory twice: state and a later read.", "State TOMBSTONED, then NotFound.", "Readable after deletion", "0", "tombstone"),
            _case("API-004", "P1", "Instance quota", "A very small quota is configured.", "Write a memory above the quota.", "Refused before the write; used_bytes does not grow.", "Writes above the quota", "0", "api_quota"),
            _case("API-005", "P1", "Clean-up at TTL expiry", "The memory has ttl_seconds.", "Advance now_ns and run purge_expired.", "The record is tombstoned and the object unreadable.", "Readable after expiry", "0", "api_ttl"),
            _case("API-006", "P1", "Invalid identity and empty content refused", "None.", "Pass an empty user, control characters, empty content and an invalid priority.", "All refused before the write.", "Invalid inputs accepted", "0", "api_validation"),
        ]},
        {"code": "07", "name": "Five memory types", "goal": "All five memory types must use one API, one isolation key and one object lifecycle.", "cases": [
            _case("MEM-001", "P0", "Episodic memory", "Instance ACTIVE.", "Write an episodic memory, then read and search it.", "The type stays episodic and it can enter a context.", "Failures", "0", "five_types"),
            _case("MEM-002", "P0", "Semantic memory", "Instance ACTIVE.", "Write a semantic memory, then read and search it.", "The type stays semantic and its vector can be ranked.", "Failures", "0", "five_types"),
            _case("MEM-003", "P0", "Procedural memory", "Instance ACTIVE.", "Write a procedural memory, then read and search it.", "The type stays procedural and the object is recoverable.", "Failures", "0", "five_types"),
            _case("MEM-004", "P0", "Preference memory", "Instance ACTIVE.", "Write a preference memory with P0.", "The type stays preference and it enters the context first.", "Failures", "0", "five_types"),
            _case("MEM-005", "P0", "Tool-state memory", "Instance ACTIVE.", "Write a tool_state memory, then read and search it.", "The type stays tool_state and the scope does not leak.", "Failures", "0", "five_types"),
            _case("MEM-006", "P1", "Type allow-list", "Instance ACTIVE.", "Try to write an undefined memory_type.", "Refused before the object is written.", "Invalid types accepted", "0", "memory_type_validation"),
        ]},
        {"code": "08", "name": "ObjectID mapping", "goal": "Every logical ID must map to a verifiable ObjectID and enter one evidence chain.", "cases": [
            _case("MAP-001", "P0", "MemoryID→Content ObjectID", "Memory is COMMITTED.", "Compare the SQL field with the ObjectFS stat.", "IDs identical.", "Mismatches", "0", "mapping_memory"),
            _case("MAP-002", "P0", "MemoryID→VectorID", "Memory is COMMITTED.", "Compare vector_object_id with the ObjectFS stat.", "IDs identical.", "Mismatches", "0", "mapping_vector"),
            _case("MAP-003", "P0", "ContextID→Prompt/Pack ObjectID", "Context materialised.", "Compare SQL, pack content and the ObjectFS stat.", "PromptID and PackID both match.", "Mismatches", "0", "mapping_context"),
            _case("MAP-004", "P0", "KVID→KV ObjectID", "KV is READY.", "Compare SQL with the ObjectFS stat and verify the checksum.", "ID and checksum match.", "Mismatches", "0", "kv_integrity"),
            _case("MAP-005", "P1", "IDs of the whole evidence chain", "The context holds at least one memory and KV.", "Check ObjectID→DecisionID→ActionID→MetricWindowID→ProfileVersion.", "All five are non-empty and enter the consumption event.", "Missing links", "0", "identity_chain"),
            _case("MAP-006", "P1", "No ID collisions over 100 users", "100 users have completed one chain each.", "Collect the five kinds of object ID and remove duplicates.", "No duplicate ObjectID.", "Collisions", "0", "object_ids_unique"),
        ]},
        {"code": "09", "name": "ContextPack", "goal": "One context must hold vector results, prompt, history memory, prefix KV and inference request in one chain.", "cases": [
            _case("CTX-001", "P0", "Five-part data chain", "Memory, KV, prompt and request are ready.", "Build a context pack and check its five references.", "All five parts are present under one ContextID.", "Missing parts", "0", "context_chain"),
            _case("CTX-002", "P0", "Context identity", "Different users have the same query.", "Build a context for each and load them crosswise.", "Only contexts of the own scope can be loaded.", "Context violations", "0", "context_isolation"),
            _case("CTX-003", "P0", "P0/token budget degradation is explained", "A P0 memory is larger than the budget.", "Build a context with a small budget.", "State DEGRADED_REQUIRED_MEMORY_MISSED with the reason recorded.", "Wrong states", "0", "context_degrade"),
            _case("CTX-004", "P1", "Prompt object persisted", "Build a context with a prompt.", "Read the prompt object and compare scope/context/request.", "All match and the prompt ObjectID is fixed.", "Mismatches", "0", "prompt_persistence"),
            _case("CTX-005", "P1", "Context pack loads after a restart", "The pack is READY.", "Close the service and load it again.", "PackID and the five references unchanged.", "Recovery failures", "0", "context_persistence"),
            _case("CTX-006", "P1", "No contamination of 100 users' contexts", "100 users each have one private history entry.", "Build 100 contexts and scan selected_memories.", "Each pack holds only its own user's index.", "Contaminated packs", "0", "vector_isolation"),
        ]},
        {"code": "10", "name": "Deadline queue", "goal": "The deadline queue must schedule by deadline and priority; a failing node must not stop the whole queue.", "cases": [
            _case("DLQ-001", "P0", "Earlier deadline first", "Two READY jobs have different deadlines.", "A job queued later but with an earlier deadline competes with another.", "The earlier deadline enters FILLING first.", "Order errors", "0", "deadline_order"),
            _case("DLQ-002", "P0", "P0→P3 at the same deadline", "Two jobs have the same deadline and different priorities.", "Claim the next job.", "P0 is claimed first.", "Priority errors", "0", "priority_order"),
            _case("DLQ-003", "P0", "A missed deadline does not end the flow", "A job passes its deadline in the queue.", "Go on consuming and record deadline_met=false.", "A receipt is written and later jobs go on.", "Hard exits", "0", "late_continue"),
            _case("DLQ-004", "P0", "Transient failures retried within the budget", "The provider fails once, then recovers.", "Run the queue until success or until the budget is used up.", "attempts grows and no context is generated twice.", "Retries above the budget", "0", "retry_budget"),
            _case("DLQ-005", "P1", "A failed job is isolated and the queue goes on", "The first job keeps failing, the second is healthy.", "Go on draining after the first job used up its budget.", "First job isolated, second CONSUMED.", "Queue stopped as a whole", "0", "retry_continuity"),
            _case("DLQ-006", "P1", "Capacity/watermark backpressure", "queue_capacity and high_watermark are configured.", "Queue jobs and watch queue_depth/backpressure.", "Backpressure at the watermark; above capacity a single enqueue is refused, without a crash.", "Unprotected overruns", "0", "backpressure"),
        ]},
        {"code": "11", "name": "Consumption closure", "goal": "SSD→DRAM→HBM→GPU must leave receipts with order, bytes, checksums and vLLM counters.", "cases": [
            _case("E2E-001", "P0", "Time order of the four stages", "Context and KV are READY.", "Run a delivery and read its receipt.", "ssd_read≤dram_ready≤hbm_commit≤consumed.", "Time order errors", "0", "receipt_order"),
            _case("E2E-002", "P0", "Consumed bytes and checksum", "Pack and KV objects exist.", "Join the delivery payload and compare it with the receipt.", "bytes>0 and the SHA-256 matches the receipt.", "Byte/checksum errors", "0", "receipt_integrity"),
            _case("E2E-003", "P0", "HBM/GPU identity receipt", "The target GPU is given.", "Run a delivery and check dram_buffer_id/hbm_allocation_id/gpu_uuid.", "All three are non-empty and the GPU matches.", "Missing identity fields", "0", "receipt_hardware_ids"),
            _case("E2E-004", "P0", "vLLM counter really advances", "The consumer provider supplies the counter.", "Compare start and end.", "end>start; real mode also needs the raw counter evidence.", "Counters that did not advance", "0", "receipt_counter"),
            _case("E2E-005", "P0", "Chain closed under one context ID", "The pack holds memory/vector/prompt/KV/request.", "Call verify_consumption_closure.", "closed_loop=true and all IDs match.", "Closure failures", "0", "closure_verified"),
            _case("E2E-006", "P0", "Simulated and real evidence cannot be mixed", "simulation configuration.", "Check the provider attestation, the directory and the acceptance report.", "Marked SIMULATION_ONLY only; the real results stay NOT_RUN.", "Simulation passed off as real", "0", "mode_separation"),
        ]},
        {"code": "12", "name": "100-user isolation", "goal": "At least 100 users hold independent agent memory chains at once, consumed without a leak.", "cases": [
            _case("USR-001", "P0", "100 users' memory instances", "Empty simulation run directory.", "Create the scopes of 100 users.", "At least 100 target users with unique scopes.", "Users", ">=100", "users_100"),
            _case("USR-002", "P0", "Memory/vector isolation of 100 users", "Each user writes a private memory and vector.", "Build a context per user and check the selection.", "0 cross-user memory/vector leaks.", "Leaks", "0", "vector_isolation"),
            _case("USR-003", "P0", "ObjectFS isolation of 100 users", "Each user's objects are written.", "Check path hashes, unique ObjectIDs and cross-scope reads.", "0 unauthorised reads, 0 ID collisions.", "Leaks/collisions", "0", "objectfs_isolation"),
            _case("USR-004", "P0", "Prefix KV isolation of 100 users", "Each user has an independent KVID.", "Read KVIDs with a neighbouring user's scope.", "All NotFound.", "KV leaks", "0", "kv_isolation"),
            _case("USR-005", "P0", "Context and receipt isolation of 100 users", "Each user has completed a delivery.", "Read ContextIDs, JobIDs and receipts crosswise.", "All refused.", "Context/receipt leaks", "0", "receipt_isolation"),
            _case("USR-006", "P0", "Complete closure of 100 users", "Each user's memory/KV/prompt/request are ready.", "Verify every consumption receipt and identity_chain.", "All 100 closures PASS.", "Closure pass rate", "100%", "users_closure"),
        ]},
    ]
