"""多进程入口、隔离集群、可复算报告和首批固定实验输入。"""

import hashlib
import json
from pathlib import Path
import subprocess
import sys
import unittest

from cluster import isolated

APP = Path(sys.argv[1]).resolve()
EVIDENCE = Path(sys.argv[2]).resolve()
SEED = 7301
TEXT = "one  two\t三\n文档".encode()


def digest(data):
    """独立复算 UTF-8 输入或结果的公开摘要。"""
    return hashlib.sha256(data).hexdigest()


class SwarmCase(unittest.TestCase):
    """每个测试模块持有自己的临时集群，调用间不缓存运行时对象。"""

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
        return result.stdout.decode() if args[0] == "read" else result.stdout.decode().strip()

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
