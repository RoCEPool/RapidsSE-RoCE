from __future__ import annotations

import json
import os
import secrets
import time
from pathlib import Path
from typing import Any

from .config import AgentMemoryConfig


class EvidenceLog:
    def __init__(self, config: AgentMemoryConfig):
        self.mode = config.execution_mode
        self.root = config.evidence_root / ("actual" if self.mode == "real" else "simulation")
        self.root.mkdir(parents=True, exist_ok=True)
        self.path = self.root / "agent_memory_events.jsonl"

    def append(self, event_type: str, **fields: Any) -> dict[str, Any]:
        event = {"schema_version": "rapids.agent-memory-event/1.0", "event_id": secrets.token_hex(16),
                 "execution_mode": self.mode, "event_type": event_type,
                 "timestamp_ns": int(fields.pop("timestamp_ns", time.time_ns())), **fields}
        descriptor = os.open(self.path, os.O_WRONLY | os.O_CREAT | os.O_APPEND, 0o600)
        try:
            os.write(descriptor, (json.dumps(event, ensure_ascii=False, separators=(",", ":")) + "\n").encode())
            os.fsync(descriptor)
        finally:
            os.close(descriptor)
        return event
