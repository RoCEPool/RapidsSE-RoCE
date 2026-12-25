-- SQL control/state-plane schema for Agent Memory Fabric Phase 1+2.
-- Large content, 1536-D vectors and Context Packs are stored in RAGSSD;
-- The metadata database stores identities, state, paths, ObjectIDs, lifecycle and audit.

CREATE TABLE IF NOT EXISTS am_memory_instance (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  isolation_level VARCHAR(32) NOT NULL,
  quota_bytes BIGINT NOT NULL,
  retention_seconds BIGINT NOT NULL,
  used_bytes BIGINT NOT NULL,
  status VARCHAR(32) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  updated_at_ns BIGINT NOT NULL,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id)
);

CREATE TABLE IF NOT EXISTS am_memory_item (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  memory_id VARCHAR(64) NOT NULL,
  session_id VARCHAR(128),
  context_id VARCHAR(128),
  memory_type VARCHAR(32) NOT NULL,
  priority INTEGER NOT NULL,
  content_path VARCHAR(2048) NOT NULL,
  content_object_id VARCHAR(128),
  vector_path VARCHAR(2048) NOT NULL,
  vector_object_id VARCHAR(128),
  vector_dimensions INTEGER NOT NULL,
  token_count INTEGER NOT NULL,
  byte_count BIGINT NOT NULL,
  importance_score DOUBLE PRECISION NOT NULL,
  permission_scope VARCHAR(64) NOT NULL,
  checksum VARCHAR(128),
  status VARCHAR(32) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  updated_at_ns BIGINT NOT NULL,
  expires_at_ns BIGINT,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id, memory_id)
);

CREATE INDEX IF NOT EXISTS am_memory_scope_status_idx ON am_memory_item
  (tenant_id, user_id, agent_id, memory_space_id, status, priority);

CREATE TABLE IF NOT EXISTS am_context_pack (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  context_id VARCHAR(128) NOT NULL,
  request_id VARCHAR(128) NOT NULL,
  prompt_path VARCHAR(2048) NOT NULL,
  prompt_object_id VARCHAR(128) NOT NULL,
  kv_id VARCHAR(64),
  kv_object_id VARCHAR(128),
  pack_path VARCHAR(2048) NOT NULL,
  pack_object_id VARCHAR(128) NOT NULL,
  selected_count INTEGER NOT NULL,
  selected_tokens INTEGER NOT NULL,
  selected_bytes BIGINT NOT NULL,
  deadline_ns BIGINT NOT NULL,
  status VARCHAR(32) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id, context_id)
);

CREATE TABLE IF NOT EXISTS am_kv_entry (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  kv_id VARCHAR(64) NOT NULL,
  context_id VARCHAR(128) NOT NULL,
  model_id VARCHAR(256) NOT NULL,
  prefix_hash VARCHAR(128) NOT NULL,
  kv_path VARCHAR(2048) NOT NULL,
  kv_object_id VARCHAR(128) NOT NULL,
  byte_count BIGINT NOT NULL,
  checksum VARCHAR(128) NOT NULL,
  status VARCHAR(32) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  expires_at_ns BIGINT,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id, kv_id)
);

CREATE UNIQUE INDEX IF NOT EXISTS am_kv_scope_key_idx ON am_kv_entry
  (tenant_id, user_id, agent_id, memory_space_id, context_id, model_id, prefix_hash);

CREATE TABLE IF NOT EXISTS am_delivery_job (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  job_id VARCHAR(64) NOT NULL,
  context_id VARCHAR(128) NOT NULL,
  request_id VARCHAR(128) NOT NULL,
  target_gpu VARCHAR(256) NOT NULL,
  priority INTEGER NOT NULL,
  deadline_ns BIGINT NOT NULL,
  queue_sequence BIGINT NOT NULL,
  state VARCHAR(32) NOT NULL,
  attempts INTEGER NOT NULL,
  last_error VARCHAR(2048),
  created_at_ns BIGINT NOT NULL,
  updated_at_ns BIGINT NOT NULL,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id, job_id)
);

CREATE INDEX IF NOT EXISTS am_delivery_ready_idx ON am_delivery_job
  (state, deadline_ns, priority, queue_sequence);

CREATE TABLE IF NOT EXISTS am_consumption_receipt (
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  receipt_id VARCHAR(64) NOT NULL,
  job_id VARCHAR(64) NOT NULL,
  context_id VARCHAR(128) NOT NULL,
  request_id VARCHAR(128) NOT NULL,
  pack_object_id VARCHAR(128) NOT NULL,
  kv_id VARCHAR(64),
  kv_object_id VARCHAR(128),
  dram_buffer_id VARCHAR(128) NOT NULL,
  hbm_allocation_id VARCHAR(256) NOT NULL,
  gpu_uuid VARCHAR(256) NOT NULL,
  byte_count BIGINT NOT NULL,
  checksum VARCHAR(128) NOT NULL,
  ssd_read_at_ns BIGINT NOT NULL,
  dram_ready_at_ns BIGINT NOT NULL,
  hbm_commit_at_ns BIGINT NOT NULL,
  consumed_at_ns BIGINT NOT NULL,
  vllm_counter_start BIGINT NOT NULL,
  vllm_counter_end BIGINT NOT NULL,
  execution_mode VARCHAR(32) NOT NULL,
  provider_attestation VARCHAR(128) NOT NULL,
  raw_evidence_path VARCHAR(2048) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  PRIMARY KEY (tenant_id, user_id, agent_id, memory_space_id, receipt_id)
);

CREATE UNIQUE INDEX IF NOT EXISTS am_receipt_job_idx ON am_consumption_receipt
  (tenant_id, user_id, agent_id, memory_space_id, job_id);

CREATE TABLE IF NOT EXISTS am_outbox_event (
  event_id VARCHAR(64) NOT NULL PRIMARY KEY,
  tenant_id VARCHAR(128) NOT NULL,
  user_id VARCHAR(128) NOT NULL,
  agent_id VARCHAR(128) NOT NULL,
  memory_space_id VARCHAR(128) NOT NULL,
  aggregate_type VARCHAR(32) NOT NULL,
  aggregate_id VARCHAR(128) NOT NULL,
  event_type VARCHAR(64) NOT NULL,
  payload_json VARCHAR(16384) NOT NULL,
  status VARCHAR(32) NOT NULL,
  created_at_ns BIGINT NOT NULL,
  processed_at_ns BIGINT
);
