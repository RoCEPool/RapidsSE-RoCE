from __future__ import annotations

import math
from typing import Any


def capacity_model(objects: int, metadata_shards: int, average_object_bytes: int,
                   replicas: int, stripe_size_bytes: int) -> dict[str, Any]:
    if objects <= 0 or metadata_shards <= 0 or average_object_bytes < 0 or replicas <= 0:
        raise ValueError("invalid capacity input")
    # Conservative MVP planning numbers, including SQLite indexes and WAL headroom.
    inode_and_dentry_bytes = 320
    object_map_bytes = 80
    extent_row_bytes = 112
    stripes_per_object = max(1, math.ceil(average_object_bytes / max(1, stripe_size_bytes)))
    extent_metadata_bytes = objects * stripes_per_object * replicas * extent_row_bytes
    raw_metadata_bytes = objects * (inode_and_dentry_bytes + object_map_bytes) + extent_metadata_bytes
    metadata_with_headroom = int(raw_metadata_bytes * 1.5)
    payload_bytes = objects * average_object_bytes * replicas
    alignment_worst_case = objects * 4095 * replicas
    return {
        "schema_version": "ragssd.capacity-model/1.0",
        "claim": "DESIGN_CAPACITY_MODEL_NOT_A_100M_OBJECT_LOAD_TEST",
        "objects": objects,
        "metadata_shards": metadata_shards,
        "average_objects_per_shard": math.ceil(objects / metadata_shards),
        "max_inode_capacity": (1 << 63) - 1,
        "estimated_metadata_bytes_with_50pct_headroom": metadata_with_headroom,
        "estimated_payload_bytes_with_replication": payload_bytes,
        "worst_case_alignment_padding_bytes": alignment_worst_case,
        "assumptions": {
            "inode_dentry_bytes": inode_and_dentry_bytes,
            "object_map_bytes": object_map_bytes,
            "extent_row_bytes": extent_row_bytes,
            "stripes_per_object": stripes_per_object,
            "replicas": replicas,
        },
        "production_requirements": [
            "Run a staged 1M/10M/100M metadata load test on the target SSD array.",
            "Move metadata to dedicated mirrored NVMe volumes or a production KV engine if write concurrency exceeds SQLite limits.",
            "Enable online pack compaction, scrub, rebalance, snapshot and quota before production use.",
        ],
    }
