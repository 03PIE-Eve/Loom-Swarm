/** @file
 * @brief 研究运行器内部契约。相同的实验规则可以使用真实信箱，也可以消费已记录的响应。
 */
#pragma once

#include <loom/swarm/study.hpp>
#include <nlohmann/json.hpp>

namespace loom::swarm::study {

using Json = nlohmann::json;

/// 合成导出工具的版本、调用范围和成功费用，执行和复算使用同一份定义。
inline constexpr auto provider_name = "synthetic-file-1";
inline constexpr auto export_scope = "statistics.export";
inline constexpr std::int64_t export_fee = 3;

/** @brief 交给执行端的固定配置，不包含文档或正确答案。 */
struct Round {
    std::string run;
    std::int64_t seed;
    std::vector<std::string> members;
    std::int64_t budget;
    std::int64_t ceiling;
    std::string fault;
};

/** @brief 控制端执行端口。策略拿不到这个对象或文档正文。 */
class Environment {
public:
    /** @brief 回收本轮的短期资源。 */
    virtual ~Environment() = default;
    /** @brief 确认实验配置并建立成员。 */
    virtual void start(const Round& round) = 0;
    /** @brief 处理成员出勤变化并核对本轮可见状态。 */
    virtual void observe(const Observation& view) = 0;
    /** @brief 仅对经过检查的委派返回原发方接受的统计响应。 */
    virtual Json exchange(const Observation& view, const Decision& choice, const std::string& input) = 0;
    /** @brief 核对消息数，按控制端许可导出，返回实际回执和账目。 */
    virtual Json finish(const Round& round, const std::string& result,
                        bool permitted, std::size_t messages) = 0;
};

/** @brief 使用系统摘要库计算规范 UTF-8 字节串的 SHA-256。 */
std::string digest(const std::string& bytes);

/** @brief 一个种子生成一份稳定记录，真实和离线环境共用策略调度与汇总逻辑。 */
Json evaluate(Environment& environment, const Strategy& strategy, const std::string& manifest,
              std::int64_t seed, const std::string& run, bool authorized);

} // namespace loom::swarm::study
