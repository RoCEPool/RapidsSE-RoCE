class WorkspaceIntegrationError(RuntimeError):
    """Base error for the independently deployable workspace module."""


class ConfigurationError(WorkspaceIntegrationError):
    pass


class IdentityViolation(WorkspaceIntegrationError):
    pass


class ProviderUnavailable(WorkspaceIntegrationError):
    pass


class AdmissionDenied(WorkspaceIntegrationError):
    pass
