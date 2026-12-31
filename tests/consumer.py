"""使用移动后的安装前缀构建外部工程，不引用运行时源码或测试提供方。"""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import unittest

from support import SwarmCase


class Consumer(SwarmCase):
    """用真实静态库回归第三方策略的输入边界。"""

    def test_installed_strategy(self):
        """外部策略改变分工。选择本人或未显示的输入时，运行时不得接收任何消息。"""
        cmake, tree, generator, flags, linker, compiler = sys.argv[3:]
        root = self.pg.path
        prefix, source, build = root / "installed sdk", root / "consumer", root / "build"
        self.pg.command(cmake, "--install", tree, "--prefix", root / "stage")
        (root / "stage").rename(prefix)
        self.assertFalse(any(prefix.rglob("*fixture*")))
        shutil.copytree(Path(__file__).with_name("consumer"), source)
        self.pg.command(cmake, "-S", source, "-B", build, "-G", generator,
                        f"-DCMAKE_PREFIX_PATH={prefix}", f"-DCMAKE_CXX_COMPILER={compiler}",
                        f"-DCMAKE_CXX_FLAGS={flags}", f"-DCMAKE_EXE_LINKER_FLAGS={linker}")
        self.pg.command(cmake, "--build", build, "--parallel", "2")
        manifest = prefix / "share/LoomSwarm/documents.json"
        runner = build / "consumer"
        sample = json.loads(self.pg.command(runner, manifest, "tail-v1"))
        first = sample["turns"][0]
        self.assertEqual(first["view"]["queue"][-1]["id"], first["decision"]["document"])
        self.assertTrue(sample["metrics"]["correct"])
        self.assertEqual(sample["export"]["calls"], 0)
        for invalid in ("self", "unseen"):
            bad = subprocess.run([runner, manifest, invalid], env=self.pg.env,
                                 capture_output=True, timeout=10)
            self.assertEqual((bad.returncode, bad.stdout), (3, b""))
            self.assertEqual(self.report(invalid)["messages"], [])


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
