# Loom-Swarm

Loom 的可复现多成员实验运行时，使用 C++17、PostgreSQL 16 与 libpqxx 7.8。核心可独立运行，不依赖 Qt、Loom Host、模型服务或聊天数据。

[专项计划](https://github.com/03PIE-Eve/Loom/blob/main/docs/swarm-implementation.md) · [事务边界](docs/adr/0001-postgresql-runtime.md) · [首批复验](docs/roundtrip.md) · [C++ 接口](include/loom/swarm/runtime.hpp)

## 重跑首批实验

在 Ubuntu 24.04 或 WSL2 Ubuntu 24.04 中以普通用户运行。需要 CMake 3.21+、Ninja、C++17 编译器、Python 3.10+、pkg-config、libpqxx 7.x（至少 7.8）与 PostgreSQL 16 的服务端和客户端工具。Ubuntu 对应软件包为 `cmake ninja-build g++ python3 pkg-config libpqxx-dev postgresql-16 postgresql-client-16`。

```sh
export PATH="/usr/lib/postgresql/16/bin:$PATH"
cmake --preset release
cmake --build --preset release
ctest --preset release --verbose
ls build/release/evidence
```

测试会在私有临时目录中初始化集群，通过 Unix 套接字连接，结束时关闭并删除该集群。不会访问现有服务。故障用例会强制中断这个临时集群。两个预设均可从空构建目录运行，`debug` 用于逐步调试。

## 手动操作

仅在自己准备的空白实验数据库中使用。按 libpq 约定配置连接，使用受保护的凭据文件或已有连接服务。命令行不接受连接密钥。首次 `init` 需要建模式权限，仅建 `loom_swarm` 模式。以下命令使用独立运行号，每次重跑要更换运行号。

```sh
export PGDATABASE=swarm_experiment
lab=build/release/swarm-lab
"$lab" init
"$lab" create trial-1 7301
"$lab" join trial-1 A coordinator
"$lab" join trial-1 B counter
printf 'one two 三 文档' | "$lab" submit trial-1 m A 1 B 1
"$lab" deliver trial-1 m
"$lab" deliver trial-1 m:reply
"$lab" deliver trial-1 m
"$lab" report trial-1
```

B 只计数一次。A 最终接受 4 个空白分隔的片段。最后一次投递返回 `duplicate`。用 `rebuild trial-1 B 1` 重建后 B 的代次为 2，旧地址不再接受新投递。运行号、成员名和请求号限 1–64 位 ASCII 字母、数字、点、横线或下划线。正文限 1 MiB，无内嵌零字节。数据库保存原文，实验只用合成资料。

命令成功时输出一行判定名、代次或 JSON。退出码 0 表示得到有效判定，仍需检查 `conflict`、`duplicate`、`stale_sender` 和 `stale_recipient`。参数格式错误返回 2，连接、事务或约束失败返回 1。遇到不确定提交结果时先读取报告，再以原编号复投。

## 仓库边界

本仓维护研究运行时、实验运行器、研究 SDK 和基准策略。拟在 P3-08 通过独立的 Loom-Swarm-Adapter 插件接入业务服务。运行状态归研究侧所有，常规会话与历史仍由 Loom AI Session 管理。现阶段不提供桌面插件。
