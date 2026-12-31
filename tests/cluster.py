"""只在测试自己创建的临时集群上运行，忽略外部数据库连接变量。"""

import contextlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


class Cluster:
    """持有仅供当前用户访问的 Unix 套接字和 PostgreSQL 数据目录。"""

    def __init__(self, directory):
        """隔离 libpq、psql 启动参数和数据位置，避免选中开发机数据库。"""
        self.path = Path(directory).resolve()
        self.data = self.path / "data"
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("PG")}
        if not shutil.which("pg_ctl"):
            tools = subprocess.check_output(["pg_config", "--bindir"], text=True).strip()
            self.env["PATH"] = tools + os.pathsep + self.env["PATH"]
        self.env.update(PGHOST=str(self.path), PGDATABASE="postgres", PGUSER="swarm_test",
                        PGCONNECT_TIMEOUT="5", PGAPPNAME="swarm-lab", PGCLIENTENCODING="UTF8")
        self.running = False

    def command(self, *args):
        """执行本集群命令，失败时保留工具自身的诊断。"""
        result = subprocess.run(args, env=self.env, text=True, capture_output=True, timeout=45)
        if result.returncode:
            raise RuntimeError(f"{args[0]} failed ({result.returncode}) {result.stderr}")
        return result.stdout.strip()

    def start(self):
        """每次按同一目录重开，保持 fsync 和同步提交开启。"""
        self.command("pg_ctl", "-D", self.data, "-l", self.path / "server.log",
                     "-w", "-t", "30", "start")
        self.running = True

    def stop(self, mode="fast"):
        """只停止本实例用 initdb 临时创建的进程。"""
        self.command("pg_ctl", "-D", self.data, "-w", "-t", "30", "-m", mode, "stop")
        self.running = False

    def sql(self, statement):
        """在临时库安装测试夹具或查询原始事务状态。"""
        return self.command("psql", "-X", "-v", "ON_ERROR_STOP=1", "-Atq", "-c", statement)

    def prepare(self):
        """使用私有目录、禁用 TCP，确保故障测试可以验证真实日志恢复。"""
        self.command("initdb", "-D", self.data, "-U", self.env["PGUSER"], "--locale=C",
                     "--encoding=UTF8", "--auth-local=trust", "--auth-host=reject")
        with (self.data / "postgresql.conf").open("a", encoding="utf-8") as config:
            socket = str(self.path).replace("'", "''")
            config.write(f"\nlisten_addresses = ''\nunix_socket_directories = '{socket}'\n"
                         "unix_socket_permissions = 0700\njit = off\nfsync = on\n"
                         "synchronous_commit = on\nfull_page_writes = on\n")
        self.start()
        check = self.sql("SELECT current_setting('listen_addresses') = '' AND "
                         "current_setting('fsync') = 'on' AND "
                         "current_setting('synchronous_commit') = 'on' AND "
                         "current_setting('server_version_num')::int >= 160000")
        if check != "t" or Path(self.sql("SHOW data_directory")).resolve() != self.data:
            raise RuntimeError("isolated PostgreSQL 16+ required")


@contextlib.contextmanager
def isolated():
    """建立并释放一次性 Unix 测试实例。无法停机时保留目录供排查。"""
    if os.name != "posix" or os.geteuid() == 0:
        raise RuntimeError("run the PostgreSQL fixture as a non-root Unix user, e.g. in WSL")
    folder = tempfile.mkdtemp(prefix="loom-pg-", dir="/tmp")
    cluster = Cluster(folder)
    try:
        cluster.prepare()
        yield cluster
    finally:
        if cluster.running or (cluster.data / "postmaster.pid").exists():
            cluster.stop()
        shutil.rmtree(folder)
