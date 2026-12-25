from __future__ import annotations

import base64
import os
import zipfile
import subprocess
import threading
from contextlib import contextmanager
from pathlib import Path
from typing import Any

from .config import JdbcConfig
from .errors import RealProviderRequired


def _b64(value: str) -> str:
    return base64.b64encode(value.encode("utf-8")).decode("ascii")


def _unb64(value: str) -> str:
    return base64.b64decode(value.encode("ascii")).decode("utf-8")


def _parameter(value: Any) -> str:
    if value is None:
        return "N:"
    if isinstance(value, bool):
        return "I:" + _b64("1" if value else "0")
    if isinstance(value, int):
        return "I:" + _b64(str(value))
    if isinstance(value, float):
        return "F:" + _b64(repr(value))
    return "S:" + _b64(str(value))


class JdbcBridgeClient:
    """Sequential, prepared-statement JDBC bridge using a small line protocol."""

    def __init__(self, config: JdbcConfig):
        user = os.environ.get(config.user_env)
        password = os.environ.get(config.password_env)
        if user is None or password is None:
            raise RealProviderRequired(
                f"set {config.user_env} and {config.password_env}; credentials are never stored in Config")
        if not zipfile.is_zipfile(config.driver_jar):
            raise RealProviderRequired("Missing/invalid JDBC JAR (check Git LFS)")
        main = "com.rapidsagent.jdbc.JdbcBridge"
        relative = Path(*main.split("."))
        source = Path(__file__).resolve().parents[1] / "java/src" / relative.with_suffix(".java")
        compiled = config.bridge_classpath / relative.with_suffix(".class")
        entry = main if compiled.exists() else str(source)
        classpath = os.pathsep.join((str(config.bridge_classpath), str(config.driver_jar),
                                     str(config.driver_jar.parent / "*")))
        command = [config.java_command, "-cp", classpath, entry, config.url, config.driver_class]
        environment = os.environ.copy()
        environment["AM_JDBC_USER"] = user; environment["AM_JDBC_PASSWORD"] = password
        self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE, text=True, bufsize=1, env=environment)
        self.lock = threading.RLock()
        self.close_hooks: list[Any] = []
        self._stderr: list[str] = []

        def drain(stream: Any) -> None:
            for text in stream:           # keep the last lines only; never the credentials (they are not in the URL)
                self._stderr.append(text.rstrip())
                del self._stderr[:-40]
        threading.Thread(target=drain, args=(self.process.stderr,), daemon=True).start()
        if self.process.stdin is None or self.process.stdout is None:
            raise RealProviderRequired("failed to open JDBC bridge pipes")
        with self._timeout():
            ready = self.process.stdout.readline().rstrip("\n")
        if ready != "READY":
            try:
                self.process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                pass
            reasons = [text for text in self._stderr if "Exception" in text or "Caused by" in text]
            self.close()
            raise RealProviderRequired("JDBC not ready: verify driver, endpoint, port and credentials"
                                       + (" (" + reasons[-1].strip()[:300] + ")" if reasons else ""))

    @contextmanager
    def _timeout(self):
        timer = threading.Timer(20, self.process.kill)
        timer.daemon = True
        timer.start()
        try:
            yield
        finally:
            timer.cancel()

    def _send(self, operation: str, sql: str, params: tuple[Any, ...]) -> list[list[str | None]] | int:
        line = "\t".join([operation, _b64(sql), *(_parameter(item) for item in params)]) + "\n"
        with self.lock, self._timeout():
            if self.process.poll() is not None:
                raise RealProviderRequired("JDBC bridge exited unexpectedly")
            assert self.process.stdin is not None and self.process.stdout is not None
            self.process.stdin.write(line); self.process.stdin.flush()
            rows: list[list[str | None]] = []
            while True:
                response = self.process.stdout.readline()
                if not response:
                    raise RealProviderRequired("JDBC bridge closed its output or timed out")
                parts = response.rstrip("\n").split("\t")
                if parts[0] == "ERR":
                    raise RealProviderRequired(_unb64(parts[1]))
                if parts[0] == "OK":
                    return int(parts[1])
                if parts[0] == "ROW":
                    rows.append([None if item == "N:" else _unb64(item[2:]) for item in parts[1:]])
                elif parts[0] == "END":
                    return rows

    def execute(self, sql: str, params: tuple[Any, ...] = ()) -> int:
        result = self._send("E", sql, params)
        if isinstance(result, list):
            raise RealProviderRequired("JDBC bridge returned rows for execute")
        return result

    def query(self, sql: str, params: tuple[Any, ...] = ()) -> list[list[str | None]]:
        result = self._send("Q", sql, params)
        if isinstance(result, int):
            raise RealProviderRequired("JDBC bridge returned update count for query")
        return result

    def _control(self, operation: str) -> None:
        with self.lock, self._timeout():
            if self.process.poll() is not None:
                raise RealProviderRequired("JDBC bridge exited unexpectedly")
            assert self.process.stdin is not None and self.process.stdout is not None
            self.process.stdin.write(operation + "\n"); self.process.stdin.flush()
            response = self.process.stdout.readline().rstrip("\n").split("\t")
            if response[0] == "ERR":
                raise RealProviderRequired(_unb64(response[1]))
            if response[0] != "OK":
                raise RealProviderRequired(f"unexpected JDBC bridge transaction response: {response}")

    @contextmanager
    def transaction(self):
        with self.lock:
            self._control("B")
            try:
                yield
                self._control("C")
            except Exception:
                self._control("R")
                raise

    def close(self) -> None:
        hooks, self.close_hooks = getattr(self, "close_hooks", []), []
        for hook in hooks:                # e.g. the event writer flushing what it still holds
            hook()
        with self.lock:
            if self.process.poll() is None and self.process.stdin is not None:
                try:
                    self.process.stdin.write("X\n"); self.process.stdin.flush()
                    self.process.wait(timeout=5)
                except Exception:
                    self.process.kill()
                    self.process.wait()
            for stream in (self.process.stdin, self.process.stdout):
                if stream:
                    try:
                        stream.close()
                    except OSError:
                        pass              # the process is already gone

    def __enter__(self) -> "JdbcBridgeClient":
        return self

    def __exit__(self, exc_type: object, exc: object, traceback: object) -> None:
        self.close()
