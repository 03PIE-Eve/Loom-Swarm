"""P3-06。授权、预算和对账都从实际的控制接口进入。"""

from concurrent.futures import ThreadPoolExecutor
import subprocess
import sys
import time
import unittest

from action_support import ActionCase, INPUT
from support import digest, SEED


class Actions(ActionCase):
    """检查是否有外部执行必须查询提供方，不能用控制端状态替代。"""

    def test_exact_permission(self):
        """审批绑定每个字段。缺少许可、冒用权限或预算不足时执行次数为零。"""
        run = "permission"
        self.prepare(run)
        self.assertEqual(self.offer("approve", run), "missing")
        self.assertEqual(self.offer("propose", run), "proposed")
        for change in (dict(actor="B"), dict(gen=2), dict(provider="other"),
                       dict(scope="document.erase"), dict(data=INPUT + "!"), dict(limit=7)):
            for op in ("approve", "propose"):
                self.assertEqual(self.offer(op, run, **change), "conflict")
        self.assertEqual(self.act("claim", run, "doc", 0), "0")
        self.assertEqual(self.act("execute", run, "doc", 0, "ok"), "not_dispatched")
        self.reserve(run, "held")
        self.assertEqual(self.offer("approve", run, "held"), "duplicate")
        self.assertEqual(self.offer("approve", run), "insufficient")
        self.assertEqual(self.act("claim", run, "doc", 0), "0")
        self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "not_dispatched")
        self.account(run, 6, 0)
        self.assertEqual(self.calls(run), [])
        self.assertEqual(self.act("revoke", run, "held"), "revoked")
        self.assertEqual(self.offer("approve", run, "held"), "duplicate")
        self.assertEqual(self.offer("approve", run), "reserved")
        self.assertEqual(self.act("claim", run, "doc", 0), "1")
        self.assertEqual(self.act("execute", run, "doc", 1, "other"), "not_dispatched")
        self.assertEqual(self.act("cancel", run, "doc"), "cancelled")
        self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "not_dispatched")
        self.assertEqual(self.calls(run), [])
        self.save(run, {"account": self.account(run, 0, 0), "runtime": self.report(run),
                        "provider": self.calls(run)})

    def test_once(self):
        """重放、跨运行同号和迟到交接都不能重复占款或覆盖原结果。"""
        trace = []
        for run in ("budget", "other-budget"):
            self.prepare(run)
            self.reserve(run)
            self.assertEqual(self.offer("propose", run), "duplicate")
            self.assertEqual(self.act("claim", run, "doc", 0), "1")
            self.assertEqual(self.act("claim", run, "doc", 1), "2")
            for old in (0, 1):
                self.assertEqual(self.act("claim", run, "doc", old), "0")
                self.assertEqual(self.act("execute", run, "doc", old, "ok"), "not_dispatched")
            self.assertEqual(self.calls(run), [])
            self.assertEqual(self.act("execute", run, "doc", 2, "ok"), "settled")
            self.assertEqual(self.act("execute", run, "doc", 2, "ok"), "not_dispatched")
            self.assertEqual(self.act("reconcile", run, "doc", "ok"), "unchanged")
            self.assertEqual(self.offer("approve", run), "duplicate")
            self.assertEqual(self.act("cancel", run, "doc"), "unchanged")
            acct = self.account(run, 0, 3)
            row = acct["actions"][0]
            self.assertEqual((row["state"], row["version"], row["receipt"]), ("settled", 2, "stub-01"))
            self.assertEqual(row["digest"], digest(INPUT.encode()))
            expected = {"call_id": run + "/doc", "scope": "document.export",
                        "digest": row["digest"], "cost": 3, "applied": True}
            self.assertEqual(self.calls(run), [expected])
            self.assertNotIn("action_", self.step("observe", run, "A", 1, 0, 64))
            trace.append({"account": acct, "runtime": self.report(run), "provider": self.calls(run)})
        self.save("budget", trace)

    def test_uncertain(self):
        """费用和效果不明时保留预留，拒绝矛盾回执，后续查询可补齐证据。"""
        cases = {"silent": "effect_unknown", "error": "provider_error",
                 "mismatch": "invalid_receipt", "invalid": "invalid_receipt",
                 "over": "cost_outside_limit", "negative": "cost_outside_limit",
                 "unpriced": "cost_unknown"}
        sample = {}
        for mode, reason in cases.items():
            with self.subTest(mode=mode):
                self.prepare(mode)
                self.reserve(mode)
                self.assertEqual(self.act("claim", mode, "doc", 0), "1")
                self.assertEqual(self.act("execute", mode, "doc", 1, mode), "uncertain")
                initial = self.account(mode, 6, 0)
                entry = initial["actions"][0]
                self.assertEqual(entry["reason"], reason)
                self.assertNotIn("cost", entry)
                if mode == "unpriced":
                    for wrong in ("changed", "opposite"):
                        self.assertEqual(self.act("reconcile", mode, "doc", wrong), "uncertain")
                        observed = self.account(mode, 6, 0)["actions"][0]
                        self.assertEqual(observed["reason"], "receipt_conflict")
                        self.assertTrue(observed["applied"])
                        self.assertEqual(observed["receipt"], "stub-01")
                self.assertEqual(self.act("revoke", mode, "doc"), "unchanged")
                self.assertEqual(self.act("claim", mode, "doc", 1), "0")
                self.assertEqual(self.act("execute", mode, "doc", 1, "ok"), "not_dispatched")
                self.assertEqual(self.act("reconcile", mode, "doc", "other"), "unchanged")
                self.step("close", mode, fails=True)
                self.assertFalse(self.report(mode)["closed"])
                self.step("rebuild", mode, "A", 1)
                self.assertEqual(self.act("reconcile", mode, "doc", "ok"), "settled")
                final = self.account(mode, 0, 3)
                self.assertEqual(final["actions"][0]["generation"], 1)
                self.assertEqual(len(self.calls(mode)), 1)
                self.assertEqual(self.step("close", mode), "closed")
                sample[mode] = {"before": initial, "after": final, "provider": self.calls(mode)}
        self.save("uncertain", sample)

    def test_lifecycle(self):
        """暂停阻止派发。退役、重建、取消、撤权和关闭均释放尚未使用的预留。"""
        run = "lifecycle"
        self.prepare(run)
        self.reserve(run)
        self.assertEqual(self.act("claim", run, "doc", 0), "1")
        self.step("availability", run, "A", 1, "paused")
        self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "not_dispatched")
        self.assertEqual(self.act("claim", run, "doc", 1), "0")
        self.step("availability", run, "A", 1, "active")
        self.step("rebuild", run, "A", 1)
        self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "not_dispatched")
        self.assertEqual(self.offer("propose", run, "late"), "unavailable")
        self.account(run, 0, 0)
        self.reserve(run, "r", actor="B")
        self.assertEqual(self.act("claim", run, "r", 0), "1")
        self.assertEqual(self.act("revoke", run, "r"), "revoked")
        self.assertEqual(self.act("execute", run, "r", 1, "ok"), "not_dispatched")
        self.reserve(run, "s", actor="B")
        self.step("availability", run, "B", 1, "retired")
        self.reserve(run, "t", gen=2)
        self.assertEqual(self.act("claim", run, "t", 0), "1")
        self.assertEqual(self.step("close", run), "closed")
        self.act("execute", run, "t", 1, "ok", fails=True)
        self.account(run, 0, 0)
        self.assertEqual(self.calls(run), [])

    def test_contention(self):
        """多个进程争用一份预算，再竞争领取与派发。"""
        run = "concurrent"
        self.prepare(run, 6)
        keys = [f"input-{i}" for i in range(8)]
        for key in keys:
            self.assertEqual(self.offer("propose", run, key), "proposed")
        with ThreadPoolExecutor(max_workers=8) as pool:
            grants = list(pool.map(lambda k: self.offer("approve", run, k), keys))
            self.assertCountEqual(grants, ["reserved"] + ["insufficient"] * 7)
            key = keys[grants.index("reserved")]
            claims = pool.map(lambda _: self.act("claim", run, key, 0), keys)
            self.assertCountEqual(list(claims), ["1"] + ["0"] * 7)
            replies = pool.map(lambda _: self.act("execute", run, key, 1, "ok"), keys)
            self.assertCountEqual(list(replies), ["settled"] + ["not_dispatched"] * 7)
        self.account(run, 0, 3)
        self.assertEqual(len(self.calls(run)), 1)

    def test_revocation_race(self):
        """竞争派发和撤权时，只能是撤回后无执行，或派发后按原账目结算。"""
        with ThreadPoolExecutor(max_workers=2) as pool:
            for index in range(8):
                run = f"race-{index}"
                self.prepare(run)
                self.reserve(run)
                self.assertEqual(self.act("claim", run, "doc", 0), "1")
                actions = [("revoke", run, "doc"), ("execute", run, "doc", 1, "ok")]
                if index % 2:
                    actions.reverse()
                outcome = set(pool.map(lambda args: self.act(*args), actions))
                sent = "settled" in outcome
                self.assertEqual(outcome, {"settled", "unchanged"} if sent
                                 else {"not_dispatched", "revoked"})
                self.assertEqual(len(self.calls(run)), int(sent))
                self.account(run, 0, 3 if sent else 0)

    def test_provider_wait(self):
        """阻塞外部数据库写入时，同一运行仍可推进。不可撤回的动作阻止提前关闭。"""
        run = "busy"
        self.prepare(run)
        self.reserve(run)
        self.assertEqual(self.act("claim", run, "doc", 0), "1")
        with ThreadPoolExecutor(max_workers=1) as pool, subprocess.Popen(
            ["psql", "-X", "-qAt", "-d", "swarm_provider", "-v", "ON_ERROR_STOP=1"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=self.pg.env, text=True
        ) as blocker:
            blocker.stdin.write("BEGIN; LOCK calls IN ACCESS EXCLUSIVE MODE; SELECT 1;\n")
            blocker.stdin.flush()
            try:
                self.assertEqual(blocker.stdout.readline().strip(), "1")
                worker = pool.submit(self.act, "execute", run, "doc", 1, "ok")
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    if self.pg.sql("SELECT count(*) FROM pg_stat_activity "
                                   "WHERE datname='swarm_provider' AND wait_event_type='Lock'") == "1":
                        break
                    time.sleep(0.02)
                else:
                    self.fail("没有观察到独立的提供方写入")
                ledger = self.account(run, 6, 0)
                self.assertEqual(ledger["actions"][0]["state"], "dispatched")
                self.assertEqual(self.act("cancel", run, "doc"), "unchanged")
                self.assertEqual(self.step("advance", run, 42), "0")
                self.step("close", run, fails=True)
                self.assertEqual(self.step("rebuild", run, "A", 1), "2")
            finally:
                blocker.communicate("ROLLBACK;\n", timeout=5)
            self.assertEqual(worker.result(timeout=10), "settled")
        self.assertEqual(self.account(run, 0, 3)["actions"][0]["generation"], 1)
        self.assertEqual(self.step("close", run), "closed")

    def test_bounds(self):
        """不接收负数、越界载荷或带分隔符的标识。确认未生效时按回执释放预留。"""
        run = "bounds"
        self.step("create", run, SEED, -1, fails=True)
        self.prepare(run, 0)
        for fields in (dict(limit=-1), dict(key="doc/1"), dict(data="z" * 65537)):
            self.offer("propose", run, fails=True, **fields)
        self.reserve(run, limit=0)
        self.assertEqual(self.act("claim", run, "doc", 0), "1")
        self.assertEqual(self.act("execute", run, "doc", 1, "declined"), "failed")
        final = self.account(run, 0, 0)
        self.assertFalse(final["actions"][0]["applied"])
        self.assertEqual(len(self.calls(run)), 1)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
