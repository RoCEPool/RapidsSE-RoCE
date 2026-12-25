CREATE TABLE am_outbox_event (
 event_id VARCHAR(64) NOT NULL,
 tenant_id VARCHAR(128) NOT NULL,
 user_id VARCHAR(128) NOT NULL,
 agent_id VARCHAR(128) NOT NULL,
 memory_space_id VARCHAR(128) NOT NULL,
 aggregate_type VARCHAR(32) NOT NULL,
 aggregate_id VARCHAR(128) NOT NULL,
 event_type VARCHAR(64) NOT NULL,
 payload_json VARCHAR(4000) NOT NULL,
 status VARCHAR(32) NOT NULL,
 created_at_ns INTEGER NOT NULL,
 processed_at_ns INTEGER
);
