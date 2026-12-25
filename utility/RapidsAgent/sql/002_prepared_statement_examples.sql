-- Execute these as prepared statements. Never concatenate tenant or user IDs.

-- 1. Create one logical memory instance per tenant/user/agent/space.
INSERT INTO am_memory_instance
  (tenant_id,user_id,agent_id,memory_space_id,isolation_level,quota_bytes,
   retention_seconds,used_bytes,status,created_at_ns,updated_at_ns)
VALUES (?,?,?,?,?,?,?,?,?,?,?);

-- 2. Resolve committed memories only inside all four isolation keys.
SELECT memory_id,memory_type,priority,content_path,content_object_id,
       vector_path,vector_object_id,token_count,importance_score,expires_at_ns
FROM am_memory_item
WHERE tenant_id=? AND user_id=? AND agent_id=? AND memory_space_id=?
  AND status='COMMITTED'
ORDER BY priority ASC,created_at_ns DESC;

-- 3. Resolve one Context Pack without permitting a cross-user lookup.
SELECT context_id,request_id,pack_path,pack_object_id,selected_count,
       selected_tokens,selected_bytes,deadline_ns,status
FROM am_context_pack
WHERE tenant_id=? AND user_id=? AND agent_id=? AND memory_space_id=?
  AND context_id=?;

-- 4. Recovery scan. In production this should run under an operator role.
SELECT tenant_id,user_id,agent_id,memory_space_id,memory_id,
       content_path,vector_path,created_at_ns
FROM am_memory_item
WHERE status='PREPARING'
ORDER BY created_at_ns ASC;
