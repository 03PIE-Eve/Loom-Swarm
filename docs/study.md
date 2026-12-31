# EXP-01 / EXP-02 · 在同一组文档上对照两套策略

使用 [documents.json](../experiments/documents.json) 固定三名成员、六份 UTF-8 合成文档、统计与导出工具的版本、四个种子、授权、整数预算和故障时点。正确答案来自清单标注，测试另以 Python 原始字节分词复算。统计按 ASCII 空白划分非空片段，不等同于自然语言分词。完整的 [实验边界](adr/0005-strategies.md) 和 [策略接口](../include/loom/swarm/strategy.hpp) 均随本仓发布。

## 从空白实验库运行

按 [README](../README.md) 构建并为自己准备的空白库设置 libpq 连接参数。使用测试预设时无需另准备数据库。只有下列手动运行步骤使用当前连接。命令行不接受连接密钥。

```sh
build/release/swarm-lab init
out=$(mktemp -d)
for seed in 7301 7302 7303 7304; do
  for strategy in central-v1 peers-v1; do
    run="$strategy-$seed"
    build/release/swarm-study experiments/documents.json "$seed" "$strategy" "$run" \
      --approve-export "$out/$run" > "$out/$run.json" || exit 1
  done
done
printf 'Records in %s\n' "$out"
```

- 每次运行使用新编号。再次运行这组命令时改变运行编号前缀或另用空白实验库。记录含运行号，逐字节复核时保持相同的编号。
- 默认不给外部写入权限。仅对已知的合成输入使用 `--approve-export`。该选项允许在给定的新目录内创建一份 `result.json`。目录已存在将产生失败回执，不覆盖原文件。清单中的拒绝场景仍会撤销申请。每轮预算 10，预留上限 6，实际成功费用 3，模拟费用不涉及真实扣款。
- 一轮正常生成记录返回 0。是否完成全部目标请看 `metrics.completed`，统计是否正确看 `metrics.correct`。错误参数数量返回 2。清单、数据库或策略错误返回 1。若运行已经建立，先用原编号检查报告和账本。

## 如何比较

每个虚拟毫秒依次轮到 A、B、C 中的一位。每轮最多提议一次，没人提议也推进一毫秒。每次委派产生一份请求和一份回复，在下一时刻交付。最后一次回复到达时结束统计计时。导出和对账单列次数和费用。种子决定初始队列旋转量，队列始终只公开待处理的编号和摘要。成员缺席时仍轮到它，不能替它发起任务。

| 策略 | 谁选择文档 | 谁接收原始统计回复 |
| --- | --- | --- |
| central-v1 | A 取队首，按种子与剩余数量在在岗伙伴中轮换 | A |
| peers-v1 | 每位在岗成员都可取队首，沿环委派给下一位在岗成员 | 本轮提议者 |

控制端收集已接收的数值，按文档号汇总。统一由 A 提出导出。每条 `turns` 包含交给策略的输入、决策、依据和本轮收到的回复，`topology` 按发生顺序列出委派边。拒绝和丢回执样本一并保留。两种策略仅替换策略对象，均不调用模型。

| 种子 | 故障与触发位置 | 集中 / 对等耗时（虚拟毫秒） | 两者每轮的外部执行 / 费用 |
| --- | --- | --- | --- |
| 7301 | 无 | 16 / 6 | 1 / 3 |
| 7302 | B 自第 1 毫秒暂停，第 4 毫秒恢复 | 16 / 7 | 1 / 3 |
| 7303 | 外部文件完整写入后丢失响应，按原号补查 | 16 / 6 | 1 / 3 |
| 7304 | 批准导出前撤回 | 16 / 6 | 0 / 0 |

每轮均产生 12 条统计消息。8 轮的统计结果相同，6 轮完成导出。集中策略只在轮到 A 时发起委派，这个规则直接影响耗时。不能据此推断真实部署中两种算法的性能或成功率。

## 使用外部策略

```sh
sdk=$(mktemp -d)
cmake --install build/release --prefix "$sdk"
cmake -S tests/consumer -B "$sdk/example" -G Ninja -DCMAKE_PREFIX_PATH="$sdk"
cmake --build "$sdk/example"
"$sdk/example/consumer" "$sdk/share/LoomSwarm/documents.json" tail-v1
```

外部项目使用 `find_package(LoomSwarm 0.4 CONFIG REQUIRED COMPONENTS Study)` 并链接 `LoomSwarm::Study`。示例从队尾取件，不申请导出。外部策略只需实现 `Strategy::id` 与 `decide`。标识和公开决策依据使用 1 至 64 个 ASCII 字母、数字、点、横线或下划线。策略版本须涵盖配置变更。禁止选择自己、不可见的输入或不在岗的成员。策略属于受信原生代码，需要独立审阅。测试安装后移动 SDK，在新目录构建示例并核对越界请求没有产生消息。

## EXP-02 · 重复与离线回放

将同一份清单、相同策略版本和记录文件交给 `swarm-replay`。下面的例子可直接复核本仓预览的证据包。先把该版本的 evidence.zip 解压到项目根目录以外的 `$evidence` 目录。手动实验则把记录路径换成上一节的 `$out`。回放本身不需要正在运行的数据库、桌面、模型或提供方。

```sh
for seed in 7301 7302 7303 7304; do
  for strategy in central-v1 peers-v1; do
    build/release/swarm-replay experiments/documents.json "$strategy" \
      "$evidence/evidence/$strategy-$seed.json" || exit 1
  done
done
```

程序重建每轮输入和分工，按时刻消费保存的数值响应，核对拓扑、授权、回执归属、费用及输出摘要。命令行只选用内置策略。输入漂移、响应缺失或决定不符会返回 1，标准输出为空。成功返回 0 和一份 JSON。比较的是解析后的记录，不校验 JSON 排版。复算能检查与给定清单的内部一致性，不能证明未经信任的文件来源。发布附件另有 SHA256SUMS。

- `matched` 表示回放与原记录相符。原来的执行指标在 `original_metrics` 内。原本被拒的导出仍为 `completed=false`。耗时单位是虚拟毫秒。
- `replay` 单列本次回放开销。没有向模型或工具发起调用，也不重写原始结果。汇总报告为 `evidence/replay.json`。
- 测试用新的运行编号再次执行所有种子，除了运行号及其派生调用号，全部字段必须一致。随后在没有数据库服务的只读目录内把每份记录回放两次。17 个记录修改样本和 2 个清单或策略不匹配样本都应拒绝。
- Linux Release 另用 `strace` 核对实际系统调用。安装该工具后执行 `python3 -B tests/trace_replay.py build/release/swarm-replay experiments/documents.json build/release/evidence`。该步骤检查 CLI 仅写标准输出，未打开可写文件、改动文件或调用网络接口。测试不追踪正在运行的其他程序。
