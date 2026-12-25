from __future__ import annotations

import re
from dataclasses import dataclass

from .errors import IdentityViolation

SAFE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_.-]{0,127}$")


@dataclass(frozen=True)
class IdentityChain:
    tenant_id: str
    user_id: str
    agent_id: str
    memory_id: str
    context_id: str | None = None

    def validate(self) -> "IdentityChain":
        for name, value in (
            ("tenant_id", self.tenant_id), ("user_id", self.user_id),
            ("agent_id", self.agent_id), ("memory_id", self.memory_id),
        ):
            if not SAFE.fullmatch(value):
                raise IdentityViolation(f"unsafe or empty {name}")
        if self.context_id is not None and not SAFE.fullmatch(self.context_id):
            raise IdentityViolation("unsafe context_id")
        return self

    def labels(self) -> dict[str, str]:
        self.validate()
        return {
            "ramf.rapidsagent.local/tenant": self.tenant_id.lower(),
            "ramf.rapidsagent.local/user": self.user_id.lower(),
            "ramf.rapidsagent.local/agent": self.agent_id.lower(),
        }

    def assert_same_principal(self, other: "IdentityChain") -> None:
        self.validate(); other.validate()
        if (self.tenant_id, self.user_id, self.memory_id) != (
            other.tenant_id, other.user_id, other.memory_id
        ):
            raise IdentityViolation("cross-principal identity chain is forbidden")
