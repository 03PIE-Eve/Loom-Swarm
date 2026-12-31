"""EXP-01。只替换策略，其余输入、可见范围、权限和控制命令固定。"""

import json
from pathlib import Path
import subprocess
import sys
import unittest

from support import SwarmCase, digest

RUNNER = Path(sys.argv[3]).resolve()
MANIFEST = Path(sys.argv[4]).resolve()
SPEC = json.loads(MANIFEST.read_bytes())
POLICIES = ("central-v1", "peers-v1")


def canonical(value):
    """复算运行器采用的无空白、键排序 UTF-8 表达。"""
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":")).encode()


class Study(SwarmCase):
    """每次启动独立运行进程，用 PostgreSQL 运维报告和导出文件交叉核验。"""

    def run_once(self, run, strategy, seed, target=None, manifest=MANIFEST, fails=False):
        """执行真实命令行入口，未给目录时不授予写入权限。"""
        cmd = [RUNNER, manifest, str(seed), strategy, run]
        if target is not None:
            cmd.extend(["--approve-export", target])
        proc = subprocess.run(cmd, env=self.pg.env, capture_output=True, timeout=20)
        self.assertEqual(proc.returncode, int(fails), (run, proc.stderr))
        if fails:
            self.assertEqual(proc.stdout, b"")
            return None
        self.assertNotIn(b"one two three", proc.stdout)
        return json.loads(proc.stdout)

    def check_protocol(self, record, policy, case):
        """从原始合成资料独立分词，验证每个观测、拓扑边和实际响应。"""
        texts = {d["id"]: d["text"].encode() for d in SPEC["documents"]}
        counts = {k: {"words": len(v.split()), "bytes": len(v)} for k, v in texts.items()}
        self.assertEqual(record["counts"], counts)
        self.assertEqual(record["output_digest"], digest(canonical(counts)))
        self.assertEqual(record["manifest_digest"], digest(canonical(SPEC)))
        self.assertEqual(record["decision_digest"], digest(canonical(record["turns"])))
        self.assertEqual(record["scenario"], case)
        self.assertEqual(record["strategy"], policy)
        self.assertEqual(record["tools"], SPEC["tools"])
        self.assertEqual(record["visibility"], SPEC["visibility"])
        self.assertEqual(record["metrics"]["model_calls"], 0)
        self.assertTrue(record["metrics"]["correct"])
        self.assertEqual(record["metrics"]["elapsed_ms"], len(record["turns"]))
        self.assertEqual(record["metrics"]["messages"], len(counts) * 2)
        edges = []
        for tick, event in enumerate(record["turns"]):
            view = event["view"]
            self.assertEqual(set(view), {"self", "team", "tick_ms", "seed", "queue"})
            self.assertEqual(view["self"], SPEC["members"][tick % 3])
            self.assertEqual((view["tick_ms"], view["seed"]), (tick, case["seed"]))
            self.assertCountEqual(view["queue"], [{"id": k, "digest": digest(v)}
                                                  for k, v in texts.items()])
            active = set(SPEC["members"])
            if case["fault"] == "pause" and case["from_ms"] <= tick < case["until_ms"]:
                active.remove(case["member"])
            self.assertEqual(view["team"], [{"name": m, "active": m in active} for m in SPEC["members"]])
            choice = event["decision"]
            if choice["document"]:
                doc = choice["document"]
                self.assertEqual(doc, view["queue"][0]["id"])
                texts.pop(doc)
                self.assertIn(choice["recipient"], active - {view["self"]})
                self.assertIn(view["self"], active)
                self.assertEqual(event["reply"], counts[doc])
                edges.append({"tick_ms": tick, "from": view["self"],
                              "to": choice["recipient"], "document": doc})
            else:
                self.assertNotIn("reply", event)
        self.assertFalse(texts)
        self.assertEqual(record["topology"], edges)
        senders = {e["from"] for e in edges}
        self.assertEqual(senders, {"A"} if policy == "central-v1" else {"A", "B", "C"})
        report = json.loads(self.step("report", record["run"]))
        self.assertTrue(report["closed"])
        self.assertEqual(report["clock_ms"], len(record["turns"]))
        self.assertEqual(len(report["messages"]), 2 * len(counts))
        self.assertTrue(all(m["state"] == "consumed" for m in report["messages"]))
        self.assertEqual(sum(m["handled"] for m in report["members"]), 2 * len(counts))

    def test_baselines(self):
        """两个策略都执行四个种子，保留拒绝导出样本和对账结果。"""
        for case in SPEC["rounds"]:
            outputs = []
            for policy in POLICIES:
                run = f"{policy}-{case['seed']}"
                target = self.pg.path / run
                record = self.run_once(run, policy, case["seed"], target)
                self.check_protocol(record, policy, case)
                account, metrics = record["export"], record["metrics"]
                allowed = case["fault"] != "deny-export"
                self.assertEqual(record["permitted"], allowed)
                self.assertEqual(metrics["completed"], allowed)
                self.assertEqual(account["call_id"], run + "/export")
                self.assertEqual((account["held"], account["spent"], account["available"]),
                                 (0, 3, 7) if allowed else (0, 0, 10))
                self.assertEqual(account["recovered"], case["fault"] == "lost-receipt")
                self.assertEqual(account["state"], "settled" if allowed else "revoked")
                self.assertEqual(account["calls"], int(allowed))
                self.assertEqual(metrics["provider_calls"], int(allowed))
                if allowed:
                    self.assertEqual([p.name for p in target.iterdir()], ["result.json"])
                    content = (target / "result.json").read_bytes()
                    self.assertEqual(content, canonical(record["counts"]))
                    self.assertEqual("file-" + digest(content), account["receipt"])
                else:
                    self.assertFalse(target.exists())
                # 另取运行号重跑，只允许运行编号和其派生的逻辑调用号发生变化。
                again = "repeat-" + run
                repeated = self.run_once(again, policy, case["seed"], self.pg.path / again)
                self.assertEqual(repeated["run"], again)
                self.assertEqual(repeated["export"]["call_id"], again + "/export")
                repeated["run"] = run
                repeated["export"]["call_id"] = account["call_id"]
                self.assertEqual(record, repeated)
                self.save(run, record)
                outputs.append(record)
            self.assertEqual(outputs[0]["output_digest"], outputs[1]["output_digest"])
            self.assertNotEqual(outputs[0]["topology"], outputs[1]["topology"])

    def test_export_boundary(self):
        """省略批准、复用旧运行或给出已存在的目录，都不能修改旧文件。"""
        deny = self.run_once("no-consent", POLICIES[0], 7301)
        self.assertFalse(deny["authorized"])
        self.assertEqual(deny["export"]["calls"], 0)
        folder = self.pg.path / "existing"
        folder.mkdir()
        original = folder / "result.json"
        original.write_bytes(b"keep")
        occupied = self.run_once("occupied", POLICIES[1], 7301, folder)
        self.assertEqual(occupied["export"]["state"], "failed")
        self.assertEqual(occupied["export"]["spent"], 0)
        self.assertFalse(occupied["metrics"]["completed"])
        self.run_once("occupied", POLICIES[1], 7301, folder, fails=True)
        self.assertEqual(original.read_bytes(), b"keep")

    def test_invalid(self):
        """未知算法、种子、工具及错型输入须在创建运行和接触外部目标前失败。"""
        folder = self.pg.path / "untouched"
        self.run_once("bad", "unknown", 7301, folder, fails=True)
        self.run_once("bad", POLICIES[1], 42, folder, fails=True)
        manifest = self.pg.path / "bad-study.json"
        for change in (dict(tools={"export": "unknown"}), dict(export_ceiling=12),
                       dict(members=["A", "A", "C"]), dict(rounds=SPEC["rounds"] * 2),
                       dict(documents=SPEC["documents"] * 2), dict(budget=1.0)):
            manifest.write_bytes(canonical(dict(SPEC, **change)))
            self.run_once("bad", POLICIES[1], 7301, folder, manifest, fails=True)
        self.step("report", "bad", fails=True)
        self.assertFalse(folder.exists())


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
