from __future__ import annotations

import hashlib
import json
import threading
import time
from pathlib import Path
from typing import Any


class EvidenceLog:
    def __init__(self, root: Path):
        root.mkdir(parents=True, exist_ok=True)
        self.path = root / "workspace-events.ndjson"
        self._lock = threading.Lock()

    def append(self, event: str, **fields: Any) -> dict[str, Any]:
        record = {"event": event, "time_ns": time.time_ns(), **fields}
        canonical = json.dumps(record, sort_keys=True, ensure_ascii=False, separators=(",", ":"))
        record["sha256"] = hashlib.sha256(canonical.encode()).hexdigest()
        with self._lock, self.path.open("a", encoding="utf-8") as stream:
            stream.write(json.dumps(record, ensure_ascii=False, sort_keys=True) + "\n")
        return record
