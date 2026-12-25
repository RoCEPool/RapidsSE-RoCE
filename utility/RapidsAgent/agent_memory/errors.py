class AgentMemoryError(RuntimeError):
    pass


class ConfigurationError(AgentMemoryError):
    pass


class IsolationViolation(AgentMemoryError):
    pass


class DeadlineExceeded(AgentMemoryError):
    pass


class NotFound(AgentMemoryError):
    pass


class RealProviderRequired(AgentMemoryError):
    pass


class DependencyUnavailable(AgentMemoryError):
    """The mandatory metadata database + RAGSSD runtime contract is not currently healthy."""

    pass


class ProtocolViolation(AgentMemoryError):
    """RMDP identity, ordering, integrity or attestation validation failed."""

    pass


class ReplayDetected(ProtocolViolation):
    """An RMDP ticket, job or stage receipt was reused outside its allowed state."""

    pass


class ProtocolExpired(ProtocolViolation):
    """An unfinished RMDP closure ticket exceeded its security lifetime."""

    pass
