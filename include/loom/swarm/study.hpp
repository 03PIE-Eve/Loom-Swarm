/** @file
 * @brief 合成资料对照实验入口。控制端负责提供已审查的策略实例。
 */
#pragma once

#include <loom/swarm/strategy.hpp>
#include <filesystem>

namespace loom::swarm {
class Runtime;

/**
 * @brief 从同一清单选取一个种子执行。返回用于复验的 JSON 记录，不含原文。
 *
 * @param runtime 已初始化的实验库连接。
 * @param strategy 只接收局部输入的决策对象。
 * @param manifest UTF-8 格式的实验清单内容。
 * @param seed 清单中唯一的轮次种子。
 * @param run 空白实验编号，每次执行须另取编号。
 * @param approved_directory 非空时仅批准在这个新目录中写一份统计结果，仍须通过实验策略。
 */
std::string run_study(Runtime& runtime, const Strategy& strategy, const std::string& manifest,
                      std::int64_t seed, const std::string& run,
                      const std::filesystem::path& approved_directory = {});

/**
 * @brief 根据同一清单和策略重放一轮，原始响应和回执来自记录。
 *
 * @return 复算报告。记录漂移或缺失抛出异常，不返回部分成功。内置策略回放只读内存。
 */
std::string replay_study(const Strategy& strategy, const std::string& manifest,
                         const std::string& record);

} // namespace loom::swarm
