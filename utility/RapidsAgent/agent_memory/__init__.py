"""Rapids Agent Memory Fabric Phase 1+2 foundation."""

from .config import AgentMemoryConfig, load_config
from .service import AgentMemoryService, IdentityScope

__all__ = ["AgentMemoryConfig", "AgentMemoryService", "IdentityScope", "load_config"]
__version__ = "0.9.4"
