"""P3-07 中断矩阵。在控制端与独立提供方之间逐个核对有无副作用。"""

from concurrent.futures import ThreadPoolExecutor
import subprocess
import sys
import unittest

from action_support import ActionCase, CLIENT
from support import APP


class Recovery(ActionCase):
    """每份记录都含运行、消息、动作和外部执行事实。重开时不复用客户端。"""

    def begin(self, run, *, counted=True, claimed=True):
        """保留一份统计输入和同号动作，覆盖无关账目不能被中断回滚的情况。"""
        self.prepare(run)
        self.reserve(run)
        self.assertEqual(self.send(run, "doc"), "submitted")
        if counted:
            self.assertEqual(self.step("deliver", run, "doc"), "counted")
        if claimed:
            self.assertEqual(self.act("claim", run, "doc", 0), "1")

    def snapshot(self, run, state, calls, *, counted=True, replied=False):
        """同时核对成员计数、待发消息、已确认结果、费用余额与提供方调用次数。"""
        report = self.report(run)
        external = self.calls(run)
        charged = state == "settled"
        ledger = self.account(run, 0 if charged else 6, 3 if charged else 0)
        self.assertEqual(len(ledger["actions"]), 1)
        action = ledger["actions"][0]
        self.assertEqual(action["state"], state)
        self.assertEqual(action["call_id"], run + "/doc")
        self.assertEqual(len(external), calls)
        if calls:
            self.assertEqual(external[0]["call_id"], action["call_id"])
            self.assertEqual(external[0]["digest"], action["digest"])
        self.assertEqual([m["handled"] for m in report["members"]], [int(replied), int(counted)])
        messages = report["messages"]
        expected = ["consumed", "consumed" if replied else "ready"] if counted else ["ready"]
        self.assertEqual([m["state"] for m in messages], expected)
        if counted:
            self.assertEqual(messages[1]["cause"], "doc")
        self.assertEqual(sum("result" in m for m in messages), int(replied))
        self.assertEqual(sum(e["outcome"] == "action_settled" for e in report["events"]), int(charged))
        return {"runtime": report, "account": ledger, "provider": external}

    def finish(self, run, before, decision, version=0, *, unknown=False):
        """复送信箱输入。只有仍未派发的领取版本可执行，已派发的一律不重发。"""
        if version:
            self.assertEqual(self.act("execute", run, "doc", version, "ok"), "settled")
        self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "not_dispatched")
        self.assertEqual(self.step("deliver", run, "doc"), "duplicate")
        self.assertEqual(self.step("deliver", run, "doc:reply"), "accepted")
        self.assertEqual(self.step("deliver", run, "doc:reply"), "duplicate")
        final = self.snapshot(run, "uncertain" if unknown else "settled",
                              0 if unknown else 1, replied=True)
        self.save(run, {"reopened": before, "decision": decision, "final": final})

    def test_state(self):
        """提交前中断不遗留计数和待发消息，提交后重投只承认一次。"""
        for side in ("before", "after"):
            run = "state-" + side
            self.begin(run, counted=False, claimed=False)
            if side == "before":
                self.cut_before_commit(run, "counted", [APP, "deliver", run, "doc"])
            else:
                self.assertEqual(self.step("deliver", run, "doc"), "counted")
                self.restart_server()
            before = self.snapshot(run, "reserved", 0, counted=side == "after")
            expected = "counted" if side == "before" else "duplicate"
            self.assertEqual(self.step("deliver", run, "doc"), expected)
            self.assertEqual(self.act("claim", run, "doc", 0), "1")
            self.finish(run, before, expected, 1)

    def test_claim(self):
        """领取未提交则从零领取，已提交则限定旧版本交接。旧执行者迟到无效。"""
        for side in ("before", "after"):
            run = "claim-" + side
            self.begin(run, claimed=False)
            if side == "before":
                self.cut_before_commit(run, "action_claimed", [CLIENT, "claim", run, "doc", "0"])
            else:
                self.assertEqual(self.act("claim", run, "doc", 0), "1")
                self.restart_server()
            state = "reserved" if side == "before" else "claimed"
            before = self.snapshot(run, state, 0)
            original = before["account"]["actions"][0]["version"]
            self.assertEqual(original, int(side == "after"))
            renewed = int(self.act("claim", run, "doc", original))
            self.assertEqual(renewed, original + 1)
            self.assertEqual(self.act("execute", run, "doc", original, "ok"), "not_dispatched")
            self.assertEqual(self.calls(run), [])
            self.finish(run, before, "claim" if not original else "handoff", renewed)

    def test_dispatch(self):
        """派发标记的事务未提交时，提供方没有收到任何调用，仍可安全交接。"""
        run = "dispatch-before"
        self.begin(run)
        self.cut_before_commit(run, "action_dispatched", [CLIENT, "execute", run, "doc", "1", "ok"])
        before = self.snapshot(run, "claimed", 0)
        self.assertEqual(self.act("claim", run, "doc", 1), "2")
        self.finish(run, before, "handoff", 2)

    def test_external(self):
        """分别在提供方执行前和独立提交后退出。运行时只能通过查询区分这两种情况。"""
        for side in ("before", "after"):
            run = "external-" + side
            self.begin(run)
            result = subprocess.run([CLIENT, "execute", run, "doc", "1", side + "_effect"],
                                    env=self.pg.env, capture_output=True, timeout=12)
            self.assertEqual(result.returncode, 85 if side == "before" else 86)
            self.assertEqual(result.stdout, b"")
            self.restart_server()
            unknown = side == "before"
            before = self.snapshot(run, "dispatched", int(not unknown))
            self.assertEqual(self.act("claim", run, "doc", 1), "0")
            resolution = self.act("reconcile", run, "doc", "ok")
            self.assertEqual(resolution, "uncertain" if unknown else "settled")
            if unknown:
                self.step("close", run, fails=True)
                self.restart_server()
                pending = self.snapshot(run, "uncertain", 0)
                self.assertEqual(pending["account"]["actions"][0]["reason"], "effect_unknown")
            self.finish(run, before, "hold" if unknown else "lookup", unknown=unknown)

    def test_receipt(self):
        """写回前中断由查询补回，写回后中断直接复用结果。结算事件唯一。"""
        for side in ("before", "after"):
            run = "receipt-" + side
            self.begin(run)
            if side == "before":
                self.cut_before_commit(run, "action_settled", [CLIENT, "execute", run, "doc", "1", "ok"])
            else:
                self.assertEqual(self.act("execute", run, "doc", 1, "ok"), "settled")
                self.restart_server()
            before = self.snapshot(run, "dispatched" if side == "before" else "settled", 1)
            with ThreadPoolExecutor(max_workers=6) as pool:
                decisions = list(pool.map(lambda _: self.act("reconcile", run, "doc", "ok"), range(6)))
            expected = ["settled"] + ["unchanged"] * 5 if side == "before" else ["unchanged"] * 6
            self.assertCountEqual(decisions, expected)
            self.finish(run, before, "lookup" if side == "before" else "reuse")

    def test_unpriced(self):
        """效果已知但费用缺失时，重开、重复查询和再次中断均不丢失预留。"""
        run = "fee-pending"
        self.begin(run)
        self.assertEqual(self.act("execute", run, "doc", 1, "unpriced"), "uncertain")
        self.restart_server()
        before = self.snapshot(run, "uncertain", 1)
        self.assertEqual(before["account"]["actions"][0]["reason"], "cost_unknown")
        self.assertEqual(self.act("reconcile", run, "doc", "unpriced"), "uncertain")
        self.cut_before_commit(run, "action_settled", [CLIENT, "reconcile", run, "doc", "ok"])
        again = self.snapshot(run, "uncertain", 1)
        self.assertEqual(again["account"], before["account"])
        self.assertEqual(self.act("reconcile", run, "doc", "ok"), "settled")
        self.finish(run, before, "verify_cost")


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
