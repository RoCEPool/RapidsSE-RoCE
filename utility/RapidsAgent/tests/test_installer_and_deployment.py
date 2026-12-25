from __future__ import annotations

import ast
import json
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from agent_memory.service import AgentMemoryService, IdentityScope
from tools.install import write_runtime_env, wrapper_text
from tools.one_click_install import (
    PromptBudget,
    decoded_key_length,
    read_json,
    safe_storage_candidates,
)

from tests.helpers import ROOT, unit_vector


class InstallerAndDeploymentTests(unittest.TestCase):
    def test_simulation_installer_is_idempotent_and_preserves_memory(self) -> None:
        with tempfile.TemporaryDirectory(prefix="agent-install-") as name:
            root = Path(name); host = root / "host"; ssd0 = root / "ssd0"; ssd1 = root / "ssd1"
            ssd0.mkdir(); ssd1.mkdir()
            command = [sys.executable, "tools/install.py", "--simulation", "--install-root", str(host),
                       "--ssd", str(ssd0), "--ssd", str(ssd1), "--replicas", "2"]
            first = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
            config = host / "etc/rapids-agent-memory/config.json"
            scope = IdentityScope("tenant", "persistent-user", "assistant")
            with AgentMemoryService(str(config)) as service:
                service.create_instance(scope)
                row = service.put_memory(scope, "preserved", unit_vector(0))
            second = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
            with AgentMemoryService(str(config)) as service:
                self.assertEqual(service.get_memory(scope, str(row["memory_id"]))["content"], "preserved")

    def test_installer_contains_no_destructive_storage_commands(self) -> None:
        invoked = set()
        for source in ("tools/install.py", "tools/one_click_install.py"):
            tree = ast.parse((ROOT / source).read_text(encoding="utf-8"))
            for node in ast.walk(tree):
                if isinstance(node, ast.Call) and node.args and isinstance(node.args[0], ast.List):
                    elements = node.args[0].elts
                    if elements and isinstance(elements[0], ast.Constant) and isinstance(elements[0].value, str):
                        invoked.add(elements[0].value)
        self.assertTrue({"mkfs", "wipefs", "fdisk", "sfdisk", "parted", "dd"}.isdisjoint(invoked), invoked)

    def test_jdbc_bridge_uses_prepared_statements(self) -> None:
        source = (ROOT / "java/src/com/rapidsagent/jdbc/JdbcBridge.java").read_text()
        self.assertIn("PreparedStatement", source)
        self.assertNotIn("createStatement(", source)

    def test_real_credentials_are_environment_only(self) -> None:
        template = json.loads((ROOT / "configs/agent-memory.real.jdbc.template.json").read_text())
        encoded = json.dumps(template).lower()
        self.assertNotIn('"password"', encoded)
        self.assertEqual(template["metadata"]["jdbc"]["password_env"], "RAPIDS_JDBC_PASSWORD")

    def test_actual_acceptance_is_not_populated_by_simulation(self) -> None:
        actual = json.loads((ROOT / "results/actual/actual_acceptance_NOT_RUN.json").read_text())
        self.assertEqual(actual["status"], "NOT_RUN")
        self.assertFalse(actual["ready_for_real_acceptance"])
        self.assertFalse(actual["rapids_vectordb_enabled"])

    def test_one_click_simulation_needs_zero_human_selections(self) -> None:
        with tempfile.TemporaryDirectory(prefix="one-click-") as name:
            root = Path(name); host = root / "host"; report = root / "report.json"
            actual = ROOT / "results/actual/actual_acceptance_NOT_RUN.json"
            actual_before = actual.read_bytes()
            command = [sys.executable, "tools/one_click_install.py", "--mode", "simulation",
                       "--yes", "--install-root", str(host), "--report", str(report)]
            completed = subprocess.run(command, cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
            result = json.loads(report.read_text())
            self.assertEqual(result["status"], "INSTALLED")
            self.assertEqual(result["human_selection_count"], 0)
            self.assertEqual(result["plan"]["mode"], "simulation")
            self.assertEqual(actual.read_bytes(), actual_before)
            config = json.loads((host / "etc/rapids-agent-memory/config.json").read_text())
            self.assertEqual(config["execution"]["mode"], "simulation")
            self.assertEqual(config["metadata"]["provider"], "sqlite_simulation")

    def test_auto_mode_never_silently_falls_back_to_simulation(self) -> None:
        with tempfile.TemporaryDirectory(prefix="one-click-blocked-") as name:
            report = Path(name) / "report.json"
            environment = dict(os.environ)
            for key in ("RAPIDS_JDBC_URL", "RAPIDS_JDBC_USER", "RAPIDS_JDBC_PASSWORD",
                        "AGENT_MEMORY_GPU_CONSUMER", "AGENT_MEMORY_SITE_PROFILE",
                        "AGENT_MEMORY_SSD_PATHS"):
                environment.pop(key, None)
            completed = subprocess.run(
                [sys.executable, "tools/one_click_install.py", "--mode", "auto", "--yes",
                 "--report", str(report)], cwd=ROOT, capture_output=True, text=True, env=environment)
            self.assertEqual(completed.returncode, 3, completed.stdout + completed.stderr)
            result = json.loads(report.read_text())
            self.assertEqual(result["status"], "BLOCKED")
            self.assertEqual(result["plan"]["mode"], "real")
            self.assertFalse(result["security"]["silent_real_to_simulation_fallback"])

    def test_one_click_dry_run_does_not_create_install_tree(self) -> None:
        with tempfile.TemporaryDirectory(prefix="one-click-dry-") as name:
            host = Path(name) / "host"; report = Path(name) / "report.json"
            completed = subprocess.run(
                [sys.executable, "tools/one_click_install.py", "--mode", "simulation", "--yes",
                 "--dry-run", "--install-root", str(host), "--report", str(report)],
                cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
            self.assertFalse(host.exists())
            self.assertEqual(json.loads(report.read_text())["status"], "DRY_RUN_READY")

    def test_storage_scan_rejects_root_virtual_readonly_and_duplicate_sources(self) -> None:
        with tempfile.TemporaryDirectory(prefix="scan-storage-") as name:
            base = Path(name); a = base / "nvme0"; b = base / "nvme1"
            a.mkdir(); b.mkdir()
            items = [
                {"target": "/", "source": "/dev/nvme0n1p1", "fstype": "ext4", "options": "rw"},
                {"target": str(a), "source": "/dev/nvme1n1", "fstype": "ext4", "options": "rw"},
                {"target": str(b), "source": "/dev/nvme1n1", "fstype": "xfs", "options": "rw"},
                {"target": str(base / "tmp"), "source": "tmpfs", "fstype": "tmpfs", "options": "rw"},
                {"target": str(base / "ro"), "source": "/dev/nvme2n1", "fstype": "xfs", "options": "ro"},
            ]
            found = safe_storage_candidates(items)
            self.assertEqual(len(found), 1)
            self.assertEqual(found[0].source, "/dev/nvme1n1")

    def test_site_profile_refuses_embedded_password(self) -> None:
        with tempfile.TemporaryDirectory(prefix="one-click-profile-") as name:
            profile = Path(name) / "profile.json"
            profile.write_text(json.dumps({"jdbc": {"password": "do-not-store"}}))
            with self.assertRaisesRegex(Exception, "must not contain secrets"):
                read_json(profile)

    def test_prompt_budget_is_hard_limited_to_three(self) -> None:
        budget = PromptBudget(3)
        with mock.patch("builtins.input", side_effect=["Y", "Y", "Y", "Y"]):
            for _ in range(3):
                self.assertEqual(budget.ask("?", {"Y"}), "Y")
            with self.assertRaisesRegex(Exception, "maximum is three"):
                budget.ask("?", {"Y"})

    def test_runtime_env_is_owner_only_and_wrapper_does_not_source_shell(self) -> None:
        with tempfile.TemporaryDirectory(prefix="runtime-env-") as name:
            target = Path(name) / "runtime.env"
            values = {"RAPIDS_JDBC_USER": "u", "RAPIDS_JDBC_PASSWORD": "p=a#b",
                      "RMDP_HMAC_KEY": "a" * 64, "RMDP_PROVIDER_HMAC_KEY": "b" * 64}
            with mock.patch.dict(os.environ, values, clear=False):
                write_runtime_env(target)
            self.assertEqual(target.stat().st_mode & 0o777, 0o600)
            self.assertIn("RAPIDS_JDBC_PASSWORD=p=a#b", target.read_text())
            wrapper = wrapper_text(Path("/opt/runtime"), Path("/etc/runtime/config.json"), target)
            self.assertNotIn("source ", wrapper)
            self.assertNotIn("eval ", wrapper)
            self.assertIn("Refusing unsupported key", wrapper)

    def test_rmdp_key_length_matches_runtime_hex_and_text_rules(self) -> None:
        self.assertEqual(decoded_key_length("ab" * 32), 32)
        self.assertEqual(decoded_key_length("z" * 32), 32)
        self.assertLess(decoded_key_length("ab" * 31), 32)


if __name__ == "__main__":
    unittest.main()
