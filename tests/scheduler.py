"""以虚拟时钟和相互独立的进程检查请求、回复、控制操作和退出。"""

from concurrent.futures import ThreadPoolExecutor
import sys
import unittest

from support import TEXT, SwarmCase


class Scheduler(SwarmCase):
    """运行内的绝对毫秒时刻不依赖机器时钟或执行速度。"""

    def schedule(self, run, key="m", due=10, deadline=20, target="B"):
        """通过命令行向指定成员安排一次合成统计。"""
        return self.step("submit", run, key, "A", 1, target, 1, due, deadline, data=TEXT)

    def states(self, run):
        """按消息编号查看信箱的真实终态。"""
        return {m["id"]: m["state"] for m in self.report(run)["messages"]}

    def test_timer(self):
        """两个运行时钟分开。到期之前不领取，排空受上限约束。"""
        self.start("clock")
        self.start("other-clock")
        self.assertEqual(self.schedule("clock"), "submitted")
        self.assertEqual(self.schedule("clock"), "duplicate")
        self.assertEqual(self.schedule("clock", deadline=21), "conflict")
        self.schedule("other-clock")
        self.assertEqual(self.step("deliver", "clock", "m"), "scheduled")
        self.assertEqual(self.step("advance", "clock", 9), "0")
        self.assertEqual(self.step("drain", "clock", 10), "0")
        self.step("advance", "clock", 8, fails=True)
        self.step("advance", "clock", 10)
        self.assertEqual(self.step("drain", "clock", 1), "1")
        self.assertEqual(self.states("clock"), {"m": "consumed", "m:reply": "ready"})
        self.assertEqual(self.step("drain", "clock", 1), "1")
        self.assertEqual(self.step("drain", "clock", 1), "0")
        self.assertEqual(self.report("other-clock")["clock_ms"], 0)
        self.assertEqual(self.step("drain", "other-clock", 1), "0")
        self.step("drain", "clock", 0, fails=True)
        self.step("drain", "clock", 1025, fails=True)
        self.step("submit", "clock", "bad", "A", 1, "B", 1, 25, 20, fails=True)
        self.assertEqual(self.schedule("clock", "previous", 1, 9), "expired")
        self.assertNotIn("previous", self.states("clock"))

    def test_reply_or_timeout(self):
        """对换超时和回复的提交顺序。已形成的终态不能由迟到操作改写。"""
        samples = {}
        for name in ("reply-first", "timeout-first"):
            self.start(name)
            self.schedule(name)
            self.step("advance", name, 10)
            self.step("deliver", name, "m")
            reply_wins = name == "reply-first"
            if reply_wins:
                self.assertEqual(self.step("deliver", name, "m:reply"), "accepted")
            self.assertEqual(self.step("advance", name, 20), "0" if reply_wins else "1")
            self.assertEqual(self.step("deliver", name, "m:reply"), "duplicate")
            self.assertEqual(self.step("cancel", name, "m"), "unchanged")
            r = self.report(name)
            self.assertEqual([x["handled"] for x in r["members"]], [int(reply_wins), 1])
            terminal = [e["outcome"] for e in r["events"]
                        if e["outcome"] in ("accepted", "timed_out", "cancelled")]
            self.assertEqual(terminal, ["accepted" if reply_wins else "timed_out"])
            self.assertEqual("result" in r["messages"][1], reply_wins)
            samples[name] = r
        self.save("deadlines", samples)

    def test_pause_and_retire(self):
        """暂停或退役 B 不能阻塞 A 与 C。定时器在暂停期间仍然生效。"""
        run = "members"
        self.start(run)
        self.step("join", run, "C", "counter")
        self.step("availability", run, "B", 1, "paused")
        self.schedule(run, "paused", 0, 15)
        self.assertEqual(self.step("deliver", run, "paused"), "paused")
        self.schedule(run, "fast", 0, 40, "C")
        self.assertEqual(self.step("drain", run, 12), "2")
        self.assertEqual(self.states(run)["paused"], "ready")
        self.assertEqual(self.step("advance", run, 15), "1")
        self.assertEqual(self.states(run)["paused"], "timed_out")
        self.send(run, "resume")
        self.step("availability", run, "B", 1, "active")
        self.assertEqual(self.step("drain", run, 8), "2")
        self.send(run, "last")
        ref = self.step("grant", run, "B", 1, "last")
        self.step("deliver", run, "last")
        self.step("availability", run, "B", 1, "retired")
        self.assertEqual(self.states(run)["last:reply"], "retired")
        self.assertEqual(self.send(run, "late"), "unavailable")
        self.step("read", run, "B", 1, "last", ref, fails=True)
        self.step("grant", run, "B", 1, "last", fails=True)
        self.step("availability", run, "B", 1, "active", fails=True)
        self.step("rebuild", run, "B", 1, fails=True)
        self.schedule(run, "unrelated", 0, 40, "C")
        self.assertEqual(self.step("drain", run, 10), "2")
        r = self.report(run)
        self.assertEqual([m["handled"] for m in r["members"]], [3, 2, 2])
        self.assertEqual(r["members"][1]["actions"], [])
        self.save("availability", r)

    def test_cancel_close(self):
        """取消和关闭要覆盖未开始、等待回复及尚未到时三种位置。"""
        run = "shutdown"
        self.start(run)
        self.send(run)
        self.assertEqual(self.step("cancel", run, "m"), "cancelled")
        self.assertEqual(self.step("cancel", run, "m"), "unchanged")
        self.send(run, "reply")
        self.step("deliver", run, "reply")
        self.assertEqual(self.step("cancel", run, "reply"), "cancelled")
        self.assertEqual(self.step("deliver", run, "reply:reply"), "duplicate")
        self.schedule(run, "timer")
        self.send(run, "now")
        ref = self.step("grant", run, "A", 1, "now")
        self.assertEqual(self.step("close", run), "closed")
        before = self.report(run)
        self.assertTrue(before["closed"])
        self.assertEqual([m["handled"] for m in before["members"]], [0, 1])
        self.assertTrue(all(m["phase"] == "closed" for m in before["members"]))
        self.assertNotIn("ready", self.states(run).values())
        self.assertEqual(self.step("close", run), "unchanged")
        for op in [("advance", run, 50), ("drain", run, 1), ("deliver", run, "now"),
                   ("grant", run, "A", 1, "now"), ("read", run, "A", 1, "now", ref),
                   ("submit", run, "x", "A", 1, "B", 1)]:
            self.step(*op, fails=True)
        self.assertEqual(self.report(run), before)
        self.save("shutdown", before)

    def test_terminal_race(self):
        """并发提交取消、超时和回复。允许赢家变化，终态与计数必须匹配。"""
        with ThreadPoolExecutor(max_workers=3) as pool:
            for index in range(8):
                run = f"race-{index}"
                self.start(run)
                self.schedule(run, due=0)
                self.step("deliver", run, "m")
                operations = [("deliver", run, "m:reply"), ("cancel", run, "m"),
                              ("advance", run, 20)]
                futures = {op[0]: pool.submit(self.step, *op)
                           for op in operations[index % 3:] + operations[:index % 3]}
                answers = {op: future.result() for op, future in futures.items()}
                state = self.report(run)
                reply = state["messages"][1]
                decisions = [e["outcome"] for e in state["events"]
                             if e["outcome"] in ("accepted", "cancelled", "timed_out")]
                self.assertEqual(len(decisions), 1)
                winner = decisions[0]
                self.assertEqual(answers["deliver"], "accepted" if winner == "accepted" else "duplicate")
                self.assertEqual(answers["cancel"], "cancelled" if winner == "cancelled" else "unchanged")
                self.assertEqual(answers["advance"], "1" if winner == "timed_out" else "0")
                self.assertEqual(reply["state"], "consumed" if winner == "accepted" else winner)
                self.assertEqual("result" in reply, winner == "accepted")
                self.assertEqual([m["handled"] for m in state["members"]],
                                 [int(winner == "accepted"), 1])

    def test_competing_workers(self):
        """多个进程同时排空同一运行，私有计数和终态数要与输入数相等。"""
        run = "workers"
        self.start(run)
        for i in range(12):
            self.send(run, f"job-{i}")
        with ThreadPoolExecutor(max_workers=4) as pool:
            counts = list(pool.map(lambda _: int(self.step("drain", run, 24)), range(4)))
        self.assertEqual(sum(counts), 24)
        state = self.report(run)
        self.assertEqual([m["handled"] for m in state["members"]], [12, 12])
        self.assertEqual(sum("result" in m for m in state["messages"]), 12)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
