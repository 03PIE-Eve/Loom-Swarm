"""真实控制端和外部写入分别提交，测试可以独立核对两本账。"""

import json
from pathlib import Path
import subprocess
import sys

from support import SEED, SwarmCase

CLIENT = Path(sys.argv[3]).resolve()
INPUT = "统计 4 个片段"


class ActionCase(SwarmCase):
    """同一私有集群中的第二个数据库不参与运行时事务。"""

    @classmethod
    def setUpClass(cls):
        """每次调用都记录一行，不设唯一键，避免由提供方掩盖重复执行。"""
        super().setUpClass()
        cls.pg.sql("CREATE DATABASE swarm_provider")
        cls.provider_sql("CREATE TABLE calls(call_id text, scope text, input text, "
                         "applied boolean, cost bigint)")

    @classmethod
    def provider_sql(cls, statement):
        """只查询夹具指定的提供方库。"""
        return cls.pg.command("psql", "-X", "-v", "ON_ERROR_STOP=1", "-Atq",
                              "-d", "swarm_provider", "-c", statement)

    def calls(self, run):
        """逐条读取提供方真实接收的编号、范围、输入摘要与费用。"""
        raw = self.provider_sql(
            "SELECT coalesce(json_agg(row_to_json(c) ORDER BY call_id), '[]') FROM "
            "(SELECT call_id,scope,encode(sha256(convert_to(input,'UTF8')),'hex') AS digest,"
            " applied,cost FROM calls) c")
        return [row for row in json.loads(raw) if row["call_id"].startswith(run + "/")]

    def act(self, *args, fails=False):
        """每次重开 C++ 客户端，确认状态来自已提交记录。"""
        result = subprocess.run([CLIENT, *map(str, args)], env=self.pg.env,
                                capture_output=True, timeout=15)
        self.assertEqual(result.returncode, int(fails), args[:3])
        return result.stdout.decode().strip()

    def prepare(self, run, budget=10):
        """创建预算上限已知的实验和两个可对照的成员。"""
        self.step("create", run, SEED, budget)
        self.step("join", run, "A", "coordinator")
        self.step("join", run, "B", "counter")

    def offer(self, op, run, key="doc", *, actor="A", gen=1, provider="synthetic",
              scope="document.export", data=INPUT, limit=6, fails=False):
        """按完整授权元组申请或答复。"""
        return self.act(op, run, key, actor, gen, provider, scope, data, limit, fails=fails)

    def reserve(self, run, key="doc", **kwargs):
        """完成一次匹配授权。"""
        self.assertEqual(self.offer("propose", run, key, **kwargs), "proposed")
        self.assertEqual(self.offer("approve", run, key, **kwargs), "reserved")

    def account(self, run, held, spent):
        """由用例给出预期预留和费用，分别核对余额、确认成本和输入保密性。"""
        raw = self.act("account", run)
        self.assertNotIn(INPUT, raw)
        ledger = json.loads(raw)
        self.assertEqual(ledger["run_id"], run)
        self.assertEqual((ledger["held"], ledger["spent"], ledger["available"]),
                         (held, spent, ledger["budget"] - held - spent))
        self.assertGreaterEqual(ledger["available"], 0)
        self.assertEqual(sum(a.get("cost", 0) for a in ledger["actions"]), spent)
        self.assertNotIn(INPUT, json.dumps(self.report(run), ensure_ascii=False))
        return ledger
