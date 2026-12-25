from __future__ import annotations

import threading
import time
from typing import Any

from .errors import DependencyUnavailable


class RuntimeDependencyContract:
    """Fail-closed, recoverable metadata database + RAGSSD dual-provider contract.

    SEFS intentionally shares the future object-store interface boundary, but is
    not accepted until a separately certified provider is implemented.
    """

    RESERVED_OBJECT_STORE_PROVIDERS = ("sefs",)

    def __init__(self, config: Any, metadata: Any, objects: Any, evidence: Any):
        self.config, self.metadata, self.objects, self.evidence = config, metadata, objects, evidence
        self._lock = threading.RLock()
        self._state = "INITIALIZING"
        self._last_error: str | None = None
        self._last_checked_ns = 0

    def assert_ready(self, node: str) -> dict[str, Any]:
        with self._lock:
            try:
                metadata = self.metadata.assert_available()
                objects = self.objects.assert_available()
                expected_metadata = "jdbc" if self.config.execution_mode == "real" else "sqlite_simulation"
                expected_objects = "ragssd" if self.config.execution_mode == "real" else "ragssd_simulation"
                if metadata["provider"] != expected_metadata or objects["provider"] != expected_objects:
                    raise DependencyUnavailable("provider identity attestation mismatch")
                recovered = self._state == "DEPENDENCY_BLOCKED"
                self._state, self._last_error, self._last_checked_ns = "READY", None, time.time_ns()
                if recovered:
                    self.evidence.append("DEPENDENCY_RECOVERED", node=node,
                                         metadata_provider=expected_metadata,
                                         object_store_provider=expected_objects)
                return {"status": "READY", "node": node, "metadata": metadata, "object_store": objects}
            except Exception as error:
                first = self._state != "DEPENDENCY_BLOCKED"
                self._state, self._last_error, self._last_checked_ns = (
                    "DEPENDENCY_BLOCKED", f"{type(error).__name__}: {error}", time.time_ns())
                if first:
                    self.evidence.append("DEPENDENCY_BLOCKED", node=node, error=self._last_error,
                                         continued=False)
                raise DependencyUnavailable(
                    f"{node} blocked: mandatory metadata database + RAGSSD contract failed: {error}") from error

    def status(self) -> dict[str, Any]:
        with self._lock:
            return {"status": self._state, "last_error": self._last_error,
                    "last_checked_ns": self._last_checked_ns,
                    "required_real_providers": ["jdbc", "ragssd"],
                    "reserved_future_object_store_providers": list(self.RESERVED_OBJECT_STORE_PROVIDERS)}
