"""通过独立进程和真实 PostgreSQL 重跑首批轨迹，不使用生产库或外部模型。"""

from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import time
import unittest

from cluster import isolated

APP = Path(sys.argv[1]).resolve()
EVIDENCE = Path(sys.argv[2]).resolve()
SEED = 7301
TEXT = "one  two\t三\n文档".encode()


def digest(data):
    """独立复算 UTF-8 输入或结果的公开摘要。"""
    return hashlib.sha256(data).hexdigest()


class Roundtrip(unittest.TestCase):
    """每次操作新开进程，持久状态只能来自当前测试的临时集群。"""

    @classmethod
    def setUpClass(cls):
        """建立一次性数据库，先核对模式初始化的幂等性。"""
        fixture = isolated()
        cls.pg = fixture.__enter__()
        cls.addClassCleanup(fixture.__exit__, None, None, None)
        EVIDENCE.mkdir(parents=True, exist_ok=True)
        for _ in range(2):
            cls.pg.command(APP, "init")

    def step(self, *args, data=b"", fails=False):
        """记录入口的退出状态。输入经标准输入传递，检查拒绝时不回显正文。"""
        result = subprocess.run([APP, *map(str, args)], input=data, env=self.pg.env,
                                capture_output=True, timeout=15)
        if fails:
            self.assertNotEqual(result.returncode, 0, args)
            self.assertEqual(result.stdout, b"")
            self.assertNotIn(TEXT, result.stderr)
        else:
            self.assertEqual(result.returncode, 0, (args, result.stderr))
        return result.stdout.decode().strip()

    def start(self, run):
        """所有样本复用同一成员名、角色和种子。"""
        self.step("create", run, SEED)
        self.step("join", run, "A", "coordinator")
        self.step("join", run, "B", "counter")

    def send(self, run, key="m", *, data=TEXT, target=1, source=1):
        """以显式代次提交可重放请求。"""
        return self.step("submit", run, key, "A", source, "B", target, data=data)

    def report(self, run):
        """核对事件连续性和导出边界。"""
        raw = self.step("report", run)
        self.assertNotIn(TEXT.decode().split()[0] + "  two", raw)
        snapshot = json.loads(raw)
        self.assertEqual((snapshot["run"], snapshot["seed"]), (run, SEED))
        self.assertEqual([e["seq"] for e in snapshot["events"]],
                         list(range(1, snapshot["cursor"] + 1)))
        for envelope in snapshot["messages"]:
            self.assertNotIn("document", envelope)
        return snapshot

    def save(self, name, value):
        """在构建目录写入可由独立运行复算的轨迹，排除临时路径和时钟。"""
        (EVIDENCE / (name + ".json")).write_text(
            json.dumps(value, indent=2, ensure_ascii=False, sort_keys=True) + "\n", encoding="utf-8")

    def complete(self, run):
        """从尚未生效的请求开始往返，核对唯一结果及因果来源。"""
        self.assertEqual(self.step("deliver", run, "m"), "counted")
        self.assertEqual(self.step("deliver", run, "m:reply"), "accepted")
        return self.check_once(run)

    def check_once(self, run):
        """检查生效次数而非投递次数，防止只验证输出文字。"""
        snapshot = self.report(run)
        self.assertEqual([(m["name"], m["handled"], m["phase"]) for m in snapshot["members"]],
                         [("A", 1, "idle"), ("B", 1, "idle")])
        request, reply = snapshot["messages"]
        self.assertEqual((request["id"], request["state"], request["digest"]),
                         ("m", "consumed", digest(TEXT)))
        self.assertEqual((reply["id"], reply["cause"], reply["state"]),
                         ("m:reply", "m", "consumed"))
        self.assertEqual(reply["result"], {"words": 4, "bytes": len(TEXT)})
        self.assertEqual(reply["digest"], digest(f"4/{len(TEXT)}".encode()))
        for decision in ("counted", "accepted"):
            self.assertEqual(sum(e["outcome"] == decision for e in snapshot["events"]), 1)
        return snapshot

    def test_isolation(self):
        """相同种子、成员、消息编号在两个运行完全隔离，两份历史不互相推进。"""
        for run in ("left", "right"):
            self.start(run)
            self.assertEqual(self.send(run), "submitted")
        before = self.report("right")
        self.assertEqual([m["phase"] for m in before["members"]], ["waiting", "ready"])
        self.assertEqual(before["members"][1]["actions"], ["count", "reply"])
        left = self.complete("left")
        self.assertEqual(before, self.report("right"))
        right = self.complete("right")
        self.assertEqual(left, self.report("left"))
        self.assertEqual({**left, "run": "right"}, right)
        self.save("normal", left)
        self.save("isolation", [before, right])

    def test_duplicate(self):
        """竞争重投请求和回复，拒绝用另一份正文覆盖旧编号。"""
        run = "duplicate"
        self.start(run)
        self.assertEqual(self.send(run), "submitted")
        self.assertEqual(self.send(run), "duplicate")
        self.assertEqual(self.send(run, data=b"replace"), "conflict")
        for item, wanted in [("m", "counted"), ("m:reply", "accepted")]:
            with ThreadPoolExecutor(max_workers=8) as pool:
                receipts = list(pool.map(lambda _: self.step("deliver", run, item), range(8)))
            self.assertCountEqual(receipts, [wanted] + ["duplicate"] * 7)
        final = self.check_once(run)
        conflict = next(e for e in final["events"] if e["outcome"] == "conflict")
        self.assertEqual(conflict["attempt"]["digest"], digest(b"replace"))
        self.assertNotIn("message", conflict)
        self.save(run, final)

    def test_rebuild(self):
        """旧发方的回复、旧收方的请求均失效。其他成员继续工作。"""
        run = "stale"
        self.start(run)
        self.send(run, "waiting")
        self.send(run, "counted")
        self.step("deliver", run, "counted")
        self.assertEqual(self.step("rebuild", run, "B", 1), "2")
        self.step("rebuild", run, "B", 1, fails=True)
        self.assertEqual(self.step("deliver", run, "waiting"), "stale_recipient")
        self.assertEqual(self.step("deliver", run, "counted:reply"), "stale_sender")
        self.assertEqual(self.send(run, "late"), "stale_recipient")
        self.assertEqual(self.send(run, "new", target=2), "submitted")
        self.step("deliver", run, "new")
        self.step("deliver", run, "new:reply")
        after = self.report(run)
        self.assertEqual([(m["generation"], m["revision"], m["handled"]) for m in after["members"]],
                         [(1, 1, 1), (2, 3, 2)])
        self.assertEqual([m["id"] for m in after["messages"] if "result" in m], ["new:reply"])
        self.assertCountEqual([m["id"] for m in after["messages"] if m["state"] == "rejected"],
                              ["counted:reply", "waiting"])
        late = next(e for e in after["events"] if "attempt" in e)
        self.assertEqual(late["attempt"], {"id": "late", "recipient": "B", "sender_generation": 1,
                                           "recipient_generation": 1, "digest": digest(TEXT)})
        self.save(run, after)

    def test_restart(self):
        """在延迟约束和提交成功两处强制中断临时集群，重开后逐项比对。"""
        run = "restart"
        self.start(run)
        self.send(run)
        initial = self.report(run)
        self.pg.sql("""
            CREATE FUNCTION public.test_cut() RETURNS trigger LANGUAGE plpgsql AS $$
            BEGIN PERFORM pg_sleep(60); RETURN NEW; END $$;
            CREATE CONSTRAINT TRIGGER before_commit AFTER INSERT ON loom_swarm.events
            DEFERRABLE INITIALLY DEFERRED FOR EACH ROW
            WHEN (NEW.run_id = 'restart' AND NEW.outcome = 'counted')
            EXECUTE FUNCTION public.test_cut()
        """)
        with subprocess.Popen([APP, "deliver", run, "m"], env=self.pg.env,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE) as worker:
            deadline = time.monotonic() + 10
            while worker.poll() is None and time.monotonic() < deadline:
                waiting = self.pg.sql("""
                    SELECT count(*) FROM pg_stat_activity
                    WHERE application_name='swarm-lab' AND wait_event='PgSleep'
                    AND query LIKE 'COMMIT%'
                """)
                if waiting == "1":
                    break
                time.sleep(0.02)
            else:
                worker.kill()
                self.fail("未到达提交前的延迟约束")
            self.pg.stop("immediate")
            stdout, _ = worker.communicate(timeout=12)
            self.assertNotEqual(worker.returncode, 0)
            self.assertEqual(stdout, b"")
        self.pg.start()
        rollback = self.report(run)
        self.assertEqual(rollback, initial)
        self.pg.sql("DROP TRIGGER before_commit ON loom_swarm.events")
        self.assertEqual(self.step("deliver", run, "m"), "counted")
        self.pg.stop("immediate")
        self.pg.start()
        committed = self.report(run)
        self.assertEqual([m["handled"] for m in committed["members"]], [0, 1])
        self.assertEqual([m["state"] for m in committed["messages"]], ["consumed", "ready"])
        self.assertNotIn("result", committed["messages"][1])
        self.assertEqual(self.step("deliver", run, "m"), "duplicate")
        self.assertEqual(self.step("deliver", run, "m:reply"), "accepted")
        self.assertEqual(self.step("deliver", run, "m:reply"), "duplicate")
        self.save(run, {"submitted": initial, "rolled_back": rollback,
                        "recovered": committed, "final": self.check_once(run)})

    def test_independent_writers(self):
        """占用一个运行的行锁时，另一运行的执行者仍可独立提交。"""
        self.start("locked")
        self.start("free")
        self.send("locked")
        self.send("free")
        with subprocess.Popen(["psql", "-X", "-qAt", "-v", "ON_ERROR_STOP=1"],
                              env=self.pg.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              text=True) as locker:
            locker.stdin.write("BEGIN; SELECT run_id FROM loom_swarm.runs "
                               "WHERE run_id='locked' FOR UPDATE;\n")
            locker.stdin.flush()
            try:
                self.assertEqual(locker.stdout.readline().strip(), "locked")
                limited = dict(self.pg.env, PGOPTIONS="-c lock_timeout=200ms")
                for run, expected in [("locked", 1), ("free", 0)]:
                    result = subprocess.run([APP, "deliver", run, "m"], capture_output=True,
                                            env=limited, timeout=5)
                    self.assertEqual(result.returncode, expected)
            finally:
                locker.communicate("ROLLBACK;\n", timeout=5)
        self.assertEqual(self.step("deliver", "free", "m:reply"), "accepted")
        self.check_once("free")
        self.complete("locked")

    def test_invalid(self):
        """拒绝未知地址、键冲突、伪造回复、失效数据和超限输入，不产生半条记录。"""
        run = "invalid"
        self.start(run)
        before = self.report(run)
        self.step("create", run, SEED, fails=True)
        self.step("join", run, "A", "counter", fails=True)
        self.step("create", "bad id", 1, fails=True)
        self.step("join", run, "X", "operator", fails=True)
        self.step("submit", run, "m", "B", 1, "A", 1, data=TEXT, fails=True)
        self.step("submit", run, "m:reply", "A", 1, "B", 1, data=TEXT, fails=True)
        self.step("deliver", run, "unknown", fails=True)
        for bad in [b"x" * 1048577, b"doc\0tail", b"\xff"]:
            self.step("submit", run, "m", "A", 1, "B", 1, data=bad, fails=True)
        self.assertEqual(self.report(run), before)
        for key, data, words in [("empty", b"", 0), ("max", b"x" * 1048576, 1)]:
            self.send(run, key, data=data)
            self.step("deliver", run, key)
            self.step("deliver", run, key + ":reply")
            msg = next(x for x in self.report(run)["messages"] if x.get("cause") == key)
            self.assertEqual(msg["result"], {"words": words, "bytes": len(data)})


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
