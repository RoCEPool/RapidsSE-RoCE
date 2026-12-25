from __future__ import annotations

import hashlib
import json
import os
import secrets
import time
from pathlib import Path, PurePosixPath

from .errors import ConfigError


def now_ns() -> int:
    return time.time_ns()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def stable_u64(value: str) -> int:
    return int.from_bytes(hashlib.blake2b(value.encode("utf-8"), digest_size=8).digest(), "big")


def new_object_id(inode: int, version: int) -> str:
    entropy = secrets.token_bytes(16)
    raw = inode.to_bytes(8, "big") + version.to_bytes(8, "big") + now_ns().to_bytes(8, "big") + entropy
    return hashlib.blake2b(raw, digest_size=16).hexdigest()


def normalize_path(value: str) -> str:
    if not isinstance(value, str) or not value:
        raise ValueError("path must be a non-empty string")
    if "\x00" in value:
        raise ValueError("path contains NUL")
    if not value.startswith("/"):
        value = "/" + value
    parts: list[str] = []
    for part in PurePosixPath(value).parts:
        if part in ("/", "", "."):
            continue
        if part == "..":
            if not parts:
                raise ValueError("path escapes root")
            parts.pop()
        else:
            if len(part.encode("utf-8")) > 255:
                raise ValueError("path component exceeds 255 bytes")
            parts.append(part)
    result = "/" + "/".join(parts)
    if len(result.encode("utf-8")) > 4096:
        raise ValueError("path exceeds 4096 bytes")
    return result


def split_parent(path: str) -> tuple[str, str]:
    path = normalize_path(path)
    if path == "/":
        return "/", ""
    parent, _, name = path.rpartition("/")
    return parent or "/", name


def align_up(value: int, alignment: int) -> int:
    return ((value + alignment - 1) // alignment) * alignment


def atomic_json(path: Path, payload: object) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(f".{path.name}.{os.getpid()}.{secrets.token_hex(4)}.tmp")
    with temporary.open("w", encoding="utf-8") as stream:
        json.dump(payload, stream, ensure_ascii=False, indent=2)
        stream.write("\n")
        stream.flush()
        os.fsync(stream.fileno())
    os.replace(temporary, path)


def ensure_absolute_directory(path: str, label: str) -> Path:
    target = Path(path).expanduser()
    if not target.is_absolute():
        raise ConfigError(f"{label} must be an absolute path: {path}")
    return target
