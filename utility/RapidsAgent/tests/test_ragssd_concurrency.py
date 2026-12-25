from __future__ import annotations

import tempfile
import unittest
import sqlite3
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from ragssd.config import load_config
from ragssd.filesystem import ObjectFileSystem
from tests.helpers import make_config


class RagssdConcurrencyTests(unittest.TestCase):
    def test_pack_tail_is_restored_even_when_sql_rollback_also_fails(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            agent_config = make_config(root)
            import json
            payload = json.loads(agent_config.read_text(encoding="utf-8"))
            ragssd_config = load_config(payload["object_store"]["ragssd_config"])
            with ObjectFileSystem(ragssd_config) as filesystem:
                volume = next(iter(filesystem.array.volumes.values()))
                delegate = volume.state

                class FailedCommitAndRollback:
                    def execute(self, statement, parameters=()):
                        if statement in {"COMMIT", "ROLLBACK"}:
                            raise sqlite3.OperationalError("injected transaction finalization failure")
                        return delegate.execute(statement, parameters)

                volume.state = FailedCommitAndRollback()
                with self.assertRaises(sqlite3.OperationalError):
                    volume.append(b"uncommitted-tail")
                pack_path = volume._pack_path(1)
                self.assertEqual(pack_path.stat().st_size, 0)
                delegate.execute("ROLLBACK")
                volume.state = delegate
                self.assertEqual(int(delegate.execute(
                    "SELECT logical_size FROM packs WHERE pack_id=1").fetchone()[0]), 0)
    def test_concurrent_mkdir_parents_is_idempotent(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            agent_config = make_config(root)
            import json
            payload = json.loads(agent_config.read_text(encoding="utf-8"))
            ragssd_config = load_config(payload["object_store"]["ragssd_config"])
            with ObjectFileSystem(ragssd_config) as filesystem:
                paths = [f"/shared/tenant/user-{index}/agent/memories/content" for index in range(80)]
                with ThreadPoolExecutor(max_workers=40) as pool:
                    records = list(pool.map(lambda path: filesystem.mkdir(path, parents=True), paths))
                self.assertEqual(len(records), 80)
                self.assertEqual(filesystem.stat("/shared")["kind"], "directory")

    def test_concurrent_large_write_then_read_has_no_pack_tail_escape(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            agent_config = make_config(root)
            import json
            payload = json.loads(agent_config.read_text(encoding="utf-8"))
            ragssd_config = load_config(payload["object_store"]["ragssd_config"])
            with ObjectFileSystem(ragssd_config) as filesystem:
                expected: dict[str, bytes] = {}
                def roundtrip(index: int) -> bool:
                    sizes = (128 << 10, 256 << 10, 512 << 10, 1 << 20)
                    data = bytes([index % 251]) * sizes[index % len(sizes)]
                    path = f"/concurrent/user-{index}/object.bin"
                    expected[path] = data
                    filesystem.mkdir(str(Path(path).parent), parents=True)
                    filesystem.write(path, data)
                    sidecar = f"/concurrent/user-{index}/vector.bin"
                    sidecar_data = bytes([255 - (index % 251)]) * 6156
                    expected[sidecar] = sidecar_data
                    filesystem.write(sidecar, sidecar_data)
                    return filesystem.read(path) == data

                with ThreadPoolExecutor(max_workers=40) as pool:
                    results = list(pool.map(roundtrip, range(40)))
                self.assertTrue(all(results))
                self.assertTrue(all(filesystem.read(path) == data for path, data in expected.items()))

    def test_two_filesystem_instances_share_pack_publication_lock(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            agent_config = make_config(root)
            import json
            payload = json.loads(agent_config.read_text(encoding="utf-8"))
            ragssd_config = load_config(payload["object_store"]["ragssd_config"])
            first = ObjectFileSystem(ragssd_config)
            second = ObjectFileSystem(ragssd_config)
            try:
                def roundtrip(index: int) -> bool:
                    filesystem = first if index % 2 == 0 else second
                    data = bytes([index % 251]) * (256 << 10)
                    path = f"/multi-instance/user-{index}/object.bin"
                    filesystem.mkdir(str(Path(path).parent), parents=True)
                    filesystem.write(path, data)
                    return filesystem.read(path) == data

                with ThreadPoolExecutor(max_workers=20) as pool:
                    results = list(pool.map(roundtrip, range(20)))
                self.assertTrue(all(results))
            finally:
                first.close()
                second.close()


if __name__ == "__main__":
    unittest.main()
