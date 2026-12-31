"""验证成员可见事件、权限撤销和重建后的旧引用。"""

import json
import sys
import unittest

from support import SwarmCase, TEXT


class Observation(SwarmCase):
    """以同一命令行入口模拟可信控制端向三个成员投递不同的观察结果。"""

    def page(self, run, name, after=0, size=64, generation=1):
        """检查投影的显式字段边界，防止将操作员表的新增字段意外透出。"""
        out = json.loads(self.step("observe", run, name, generation, after, size))
        self.assertEqual(set(out), {"member", "cursor", "events"})
        self.assertEqual(out["member"]["name"], name)
        self.assertEqual(out["member"]["generation"], generation)
        self.assertLessEqual(len(out["events"]), size)
        previous = after
        for event in out["events"]:
            self.assertLess(previous, event["seq"])
            previous = event["seq"]
            self.assertFalse(set(event) - {"seq", "message", "outcome", "reference", "clock_ms", "result"})
        self.assertEqual(previous, out["cursor"])
        return out

    def test_catchup(self):
        """跳过中间通知，用同一游标补读。与直接读取对照，检查第三人不可见。"""
        run = "catchup"
        self.start(run)
        self.step("join", run, "C", "counter")
        first = self.page(run, "B")
        self.send(run, "visible")
        self.step("submit", run, "hidden", "A", 1, "C", 1, data=b"other private input")
        self.step("deliver", run, "visible")
        self.step("deliver", run, "visible:reply")
        self.send(run, "later")
        before = self.report(run)
        a, b = self.page(run, "A"), self.page(run, "B")
        self.assertNotEqual(a["member"]["actions"], b["member"]["actions"])
        self.assertEqual([e["result"] for e in a["events"] if "result" in e],
                         [{"words": 4, "bytes": len(TEXT)}])
        self.assertFalse(any("result" in e for e in b["events"]))
        self.assertIn("hidden", json.dumps(a))
        self.assertNotIn("hidden", json.dumps(b))
        self.assertNotIn("visible", json.dumps(self.page(run, "C")))
        cursor, seen = first["cursor"], list(first["events"])
        for _ in range(8):
            page = self.page(run, "B", cursor, 2)
            self.assertEqual(page, self.page(run, "B", cursor, 2))
            if not page["events"]:
                break
            cursor = page["cursor"]
            seen.extend(page["events"])
        self.assertEqual(seen, b["events"])
        self.assertEqual(before, self.report(run))
        for after, size in [(-1, 1), (9999, 1), (0, 0), (0, 65)]:
            self.step("observe", run, "B", 1, after, size, fails=True)
        self.save("observation", {"a": a, "b": b, "recovered": seen})
        self.step("rebuild", run, "A", 1)
        self.assertNotIn("result", json.dumps(self.page(run, "A", generation=2)))

    def test_revoke(self):
        """正文仅随有效授权交付。重新授权不能使旧引用、旧撤权再次生效。"""
        run = "scope"
        self.start(run)
        self.start("other")
        self.send("other")
        self.step("join", run, "C", "counter")
        text = "  private-文档\n\n"
        self.send(run, data=text.encode())
        self.send(run, "other")
        self.step("grant", run, "C", 1, "m", fails=True)
        first = self.step("grant", run, "A", 1, "m")
        self.assertEqual(first, self.step("grant", run, "A", 1, "m"))
        self.assertEqual(text, self.step("read", run, "A", 1, "m", first))
        self.step("read", run, "B", 1, "m", first, fails=True)
        self.step("read", run, "A", 1, "other", first, fails=True)
        self.step("read", "other", "A", 1, "m", first, fails=True)
        self.assertNotIn("reference", json.dumps(self.page(run, "B")))
        ref = self.step("grant", run, "B", 1, "m")
        granted = self.page(run, "B")
        self.assertEqual(granted["events"][-1]["reference"], int(ref))
        self.assertEqual(self.step("read", run, "B", 1, "m", ref), text)
        self.assertEqual(self.step("revoke", run, "B", 1, "m", ref), "revoked")
        revoked = self.page(run, "B")
        self.assertNotIn("reference", json.dumps(revoked))
        self.step("read", run, "B", 1, "m", ref, fails=True)
        newer = self.step("grant", run, "B", 1, "m")
        self.assertNotEqual(newer, ref)
        self.assertEqual(self.step("revoke", run, "B", 1, "m", ref), "unchanged")
        self.step("read", run, "B", 1, "m", ref, fails=True)
        self.assertEqual(self.step("read", run, "B", 1, "m", newer), text)
        self.step("rebuild", run, "B", 1)
        self.step("read", run, "B", 1, "m", newer, fails=True)
        self.step("read", run, "B", 2, "m", newer, fails=True)
        self.step("observe", run, "B", 1, 0, 64, fails=True)
        self.step("grant", run, "B", 2, "m", fails=True)
        self.assertEqual(self.step("deliver", run, "m"), "stale_recipient")
        latest = self.page(run, "B", generation=2)
        self.assertEqual([e["outcome"] for e in latest["events"]], ["rebuilt"])
        self.assertEqual(self.step("read", run, "A", 1, "m", first), text)
        evidence = {"granted": granted, "revoked": revoked, "rebuilt": latest}
        self.assertNotIn("private-", json.dumps([self.report(run), evidence]))
        self.save("revocation", evidence)

    def test_wrong_schema(self):
        """未知版本必须拒绝复用和就地覆盖，恢复测试视图后原始记录不变。"""
        self.start("retained")
        before = self.report("retained")
        version = int(self.pg.sql("SELECT version FROM loom_swarm.schema_version"))
        self.pg.sql("CREATE OR REPLACE VIEW loom_swarm.schema_version AS SELECT -1 AS version")
        try:
            self.step("init", fails=True)
            self.step("rebuild", "retained", "A", 1, fails=True)
        finally:
            self.pg.sql(f"CREATE OR REPLACE VIEW loom_swarm.schema_version AS SELECT {version} AS version")
        self.assertEqual(self.report("retained"), before)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
