class RagssdError(Exception):
    """Base error."""


class ConfigError(RagssdError):
    pass


class AlreadyExists(RagssdError):
    pass


class NotFound(RagssdError):
    pass


class NotDirectory(RagssdError):
    pass


class IsDirectory(RagssdError):
    pass


class DirectoryNotEmpty(RagssdError):
    pass


class CorruptObject(RagssdError):
    pass


class InsufficientVolumes(RagssdError):
    pass


class RealEvidenceRequired(RagssdError):
    pass
