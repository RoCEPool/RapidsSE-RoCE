from __future__ import annotations

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

from agent_memory.config import load_config
from agent_memory.errors import ConfigurationError
from agent_memory.object_store import decode_vector, encode_vector
from agent_memory.service import IdentityScope

from tests.helpers import ROOT, make_config, unit_vector


class ConfigAndContractTests(unittest.TestCase):
    def test_vector_binary_roundtrip_is_exactly_1536_dimensions(self) -> None:
        values = unit_vector(17)
        self.assertEqual(decode_vector(encode_vector(values, 1536), 1536), values)

    def test_vector_wrong_dimension_is_rejected(self) -> None:
        with self.assertRaises(ValueError):
            encode_vector([0.0] * 8, 1536)

    def test_phase_contract_freezes_top_k_and_dimensions(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            path = make_config(Path(name))
            payload = json.loads(path.read_text())
            payload["context_pack"]["top_k"] = 16
            path.write_text(json.dumps(payload))
            with self.assertRaises(ConfigurationError):
                load_config(path)

    def test_real_mode_cannot_use_sqlite_simulation(self) -> None:
        with tempfile.TemporaryDirectory() as name:
            path = make_config(Path(name))
            payload = json.loads(path.read_text())
            payload["execution"]["mode"] = "real"
            path.write_text(json.dumps(payload))
            with self.assertRaises(ConfigurationError):
                load_config(path)

    def test_identity_rejects_empty_and_control_characters(self) -> None:
        with self.assertRaises(Exception):
            IdentityScope("tenant", "", "agent")
        with self.assertRaises(Exception):
            IdentityScope("tenant", "user\n2", "agent")

    def test_schema_contains_all_four_isolation_keys(self) -> None:
        schema = (ROOT / "sql/001_agent_memory_schema.sql").read_text(encoding="utf-8")
        for field in ("tenant_id", "user_id", "agent_id", "memory_space_id"):
            self.assertIn(field, schema)
        self.assertNotIn("content BLOB", schema)

    def test_java_jdbc_bridge_source_compiles_in_source_launcher(self) -> None:
        source = ROOT / "java/src/com/rapidsagent/jdbc/JdbcBridge.java"
        completed = subprocess.run(["java", str(source)], capture_output=True, text=True)
        self.assertEqual(completed.returncode, 2)
        self.assertIn("Usage: JdbcBridge", completed.stderr)

    def test_real_template_uses_jdbc_and_no_vectordb(self) -> None:
        payload = json.loads((ROOT / "configs/agent-memory.real.jdbc.template.json").read_text())
        self.assertEqual(payload["execution"]["mode"], "real")
        self.assertEqual(payload["metadata"]["provider"], "jdbc")
        self.assertNotIn("vectordb", json.dumps(payload).lower())


if __name__ == "__main__":
    unittest.main()
