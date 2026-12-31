"""EXP-02。在没有运行数据库的只读目录重复回放，同时保留原始失败轮次。"""

import copy
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from study import MANIFEST, POLICIES, SPEC, canonical
from support import EVIDENCE, digest

REPLAY = Path(sys.argv[3]).resolve()


class Replay(unittest.TestCase):
    """回放进程只接受清单、算法名和已保存的记录。没有外部提供方配置。"""

    def play(self, source, *, manifest=SPEC, policy=None, reject=False):
        """以普通用户在只读目录运行，拒绝产生额外文件，检查输入不变和返回码。"""
        with tempfile.TemporaryDirectory(prefix="loom-offline-") as name:
            root = Path(name)
            inputs = {"manifest.json": canonical(manifest), "trace.json": canonical(source)}
            for filename, data in inputs.items():
                (root / filename).write_bytes(data)
                (root / filename).chmod(0o400)
            root.chmod(0o500)
            try:
                env = {k: v for k, v in os.environ.items() if not k.startswith("PG")}
                env.update(PGHOST=str(root / "no-server"), HOME=str(root), TMPDIR=str(root))
                proc = subprocess.run([REPLAY, "manifest.json", policy or source["strategy"], "trace.json"],
                                      cwd=root, capture_output=True, timeout=10, env=env)
                self.assertEqual({p.name: p.read_bytes() for p in root.iterdir()}, inputs)
            finally:
                root.chmod(0o700)
        self.assertEqual(proc.returncode, int(reject), proc.stderr)
        if reject:
            self.assertEqual(proc.stdout, b"")
            return None
        return json.loads(proc.stdout)

    def test_rounds(self):
        """八份实测样本各独立回放两次，比较决策、输出摘要与资源指标。"""
        results = []
        for case in SPEC["rounds"]:
            for policy in POLICIES:
                name = f"{policy}-{case['seed']}.json"
                record = json.loads((EVIDENCE / name).read_bytes())
                result = self.play(record)
                self.assertEqual(self.play(record), result)
                self.assertTrue(result["matched"])
                self.assertEqual(result["run"], record["run"])
                self.assertEqual(result["strategy"], policy)
                self.assertEqual(result["decision_digest"], digest(canonical(record["turns"])))
                self.assertEqual(result["output_digest"], digest(canonical(record["counts"])))
                self.assertEqual(result["original_metrics"], record["metrics"])
                self.assertEqual(result["replay"], {"external_writes": 0, "provider_calls": 0, "model_calls": 0})
                results.append(result)
        self.assertEqual(sum(r["original_metrics"]["completed"] for r in results), 6)
        self.assertEqual(len({r["output_digest"] for r in results}), 1)
        (EVIDENCE / "replay.json").write_text(json.dumps(results, sort_keys=True, indent=2) + "\n",
                                             encoding="utf-8")

    def test_drift(self):
        """即使同时重算表面的决策摘要，改变观测、动作、回复、拓扑或费用也不能蒙混过关。"""
        original = json.loads((EVIDENCE / "peers-v1-7303.json").read_bytes())
        changes = [
            (["turns", 0, "view", "self"], "B"),
            (["turns", 0, "view", "queue", 0, "digest"], "unexpected"),
            (["turns", 0, "decision", "recipient"], "A"),
            (["turns", 0, "decision", "reason"], "other"),
            (["turns", 0, "reply", "words"], 999),
            (["turns", 0, "reply"], {}),
            (["turns"], original["turns"][:-1]),
            (["topology", 0, "to"], "C"),
            (["metrics", "messages"], 13),
            (["metrics", "elapsed_ms"], 55),
            (["export", "spent"], 7),
            (["export", "recovered"], False),
            (["export", "receipt"], "wrong"),
            (["export", "call_id"], "another/export"),
            (["output_digest"], "other"),
            (["authorized"], False),
            (["manifest_digest"], "other"),
        ]
        for path, value in changes:
            with self.subTest(path=path):
                changed = copy.deepcopy(original)
                obj = changed
                for field in path[:-1]:
                    obj = obj[field]
                self.assertNotEqual(obj[path[-1]], value)
                obj[path[-1]] = value
                changed["decision_digest"] = digest(canonical(changed["turns"]))
                self.play(changed, reject=True)
        altered = copy.deepcopy(SPEC)
        altered["documents"][0]["text"] += " "
        self.play(original, manifest=altered, reject=True)
        self.play(original, policy="central-v1", reject=True)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
