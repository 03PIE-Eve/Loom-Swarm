# P3-01 至 03 · 首批复验

本页保留 [0.1.0 研究预览](https://github.com/03PIE-Eve/Loom-Swarm/releases/tag/v0.1.0) 的轨迹格式和摘要。后续版本增加虚拟时钟等字段时按本版实际制品对账。

2026-12-31，使用本仓 0.1.0 源码，WSL2 Ubuntu 24.04、GCC 13.3、CMake 3.28.3、Ninja 1.11.1、Python 3.12、libpqxx 7.8.1 和 PostgreSQL 16.16。源码提交以 [PR](https://github.com/03PIE-Eve/Loom-Swarm/pulls?q=is%3Apr+head%3A03pie%2Fpostgres-roundtrip) 和对应 CI 的检出版本为准。

使用 [原版 README 中的命令](https://github.com/03PIE-Eve/Loom-Swarm/blob/v0.1.0/README.md#重跑首批实验) 分别构建 Debug 与 Release。配置、编译和测试退出码均为 0。Release 从干净目录重建。确认连接的数据库启用了 fsync、同步提交和完整页写入。运行时直接链接 libpqxx，不加载 Loom 或 Qt。

| 验证 | 操作和判据 |
| --- | --- |
| 运行隔离 | 种子 7301，两个运行都使用 A、B、m。完成左侧后右侧快照完全不变。分别完成后只有运行号不同。 |
| 写入互不阻塞 | 持有一个运行的行锁，该运行的投递触发锁超时，另一个运行照常完成。释放后可继续。 |
| 成员代次 | 重建 B，分别拒收旧代未消费请求和旧代发出的在途回复。A 与新代 B 继续往返。重放重建请求不递增代次。 |
| 重投 | 相同编号和内容返回重复，改内容返回冲突。请求和回复各由 8 个独立进程投递，各只有一次生效。 |
| 崩溃恢复 | 测试模式的延迟约束使消费事务停在 COMMIT。确认等待点再立即停库，重开后所有变更回退。重试成功后再次立即停库，重开只需消费待发回复。 |
| 输入边界 | 反向角色、冲突键、伪造回复、未知消息、错误编码、内嵌零和超长正文被拒绝，空文档及恰好 1 MiB 通过。 |

每次命令都启动新进程。测试检查的是 PostgreSQL 恢复后的可观察状态。回复未被 A 接收前，报告不显示已生效结果。统计按 ASCII 空白分隔 UTF-8 片段，字节数按原文计算，与语言模型令牌无关。请求摘要取 UTF-8 字节，回复摘要取十进制片段数、斜杠和十进制字节数。

## 轨迹对照

两个预设的五份 JSON 逐字节一致。输出保留在构建目录和 CI 的 `swarm-postgresql-evidence` 附件。故障样本包含中断前、回退后、提交后重启及最终结果。

| 文件 | SHA-256 |
| --- | --- |
| `duplicate.json` | `857b5f16ec597ce51a3246bfd5ec90ac76ca86eb0af635d77e924de038fd8b26` |
| `isolation.json` | `1535d3647cc119ee78c69497a3a39fa47547ef9815c84ca04c824c09ac136336` |
| `normal.json` | `6dfb72f4202c752f6eb68190db09fe7c1a555c0da29f77de93a5079c6845b621` |
| `restart.json` | `edea089c85f7d3be8e1f1a8afd9d815d932409f151b7df8511a0e27c58e34a3b` |
| `stale.json` | `ffd0f74ae0e8c7167a57c57f1d8d34d13957c602532285018a24d7daa2b7b8c2` |

本批测试覆盖受信操作员和两个固定角色的合成统计。尚未据此认定成员访问控制、调度、预算、真实提供方写入或桌面适配通过。
