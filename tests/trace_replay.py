"""可选的 Linux Release 复验。仅观察自己启动的回放进程，验证其没有文件改写或网络访问。"""

import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def audit(binary, manifest, directory):
    """逐份复查八轮记录，标准输出是唯一允许的写目标。"""
    spec = json.loads(manifest.read_bytes())
    cases = []
    for case in spec["rounds"]:
        for strategy in ("central-v1", "peers-v1"):
            record = directory / f"{strategy}-{case['seed']}.json"
            with tempfile.TemporaryDirectory(prefix="loom-trace-") as tmp:
                path = Path(tmp) / "trace.log"
                result = subprocess.run(
                    ["strace", "-f", "-qq", "-e", "trace=%file,%network,write,writev,pwrite64",
                     "-o", path, binary, manifest, strategy, record],
                    capture_output=True, timeout=20, check=True)
                report = json.loads(result.stdout)
                log = path.read_text(encoding="utf-8", errors="replace")
            network = r"\b(socket|socketpair|connect|bind|listen|accept4?|send\w+|recv\w+)\("
            mutation = (r"\b(O_WRONLY|O_RDWR|O_CREAT|O_TRUNC|O_TMPFILE|O_APPEND)\b"
                        r"|\b(rename\w*|unlink\w*|link\w*|symlink\w*|mkdir\w*|rmdir|truncate|creat|"
                        r"chmod|chown|utime\w*)\(|\b(writev?|pwrite64)\((?!1,)")
            if not report["matched"] or "write(1," not in log or re.search(network + "|" + mutation, log):
                raise RuntimeError("unexpected replay activity for " + record.name)
            cases.append(record.name)
    print(json.dumps({"verified": cases, "write_targets": ["stdout"], "network_calls": 0}))


if __name__ == "__main__":
    audit(*(Path(arg).resolve() for arg in sys.argv[1:]))
