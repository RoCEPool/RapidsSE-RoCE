"""Optional Coder/Kubernetes integration kit.

This package is deliberately separated from ``agent_memory``.  It consumes the
public Runtime Gateway contract and can be omitted when the Core is
installed on its own.
"""

from .config import WorkspaceConfig, load_workspace_config
from .orchestrator import WorkspaceOrchestrator

__all__ = ["WorkspaceConfig", "WorkspaceOrchestrator", "load_workspace_config"]
__version__ = "0.8.0"
