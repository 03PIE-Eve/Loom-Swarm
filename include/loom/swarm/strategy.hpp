/** @file
 * @brief 可独立编译的研究策略接口。成员只拿到当前观测，不能从中取得正文或服务句柄。
 */
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace loom::swarm {

/** @brief 团队选择公开的出勤信息。 */
struct Presence {
    std::string name;
    bool active;
};

/** @brief 合成文档的有界队列条目。 */
struct QueueEntry {
    std::string id;
    std::string digest;
};

/** @brief 本轮交给策略的完整输入。只有 self 可以在本轮提议。 */
struct Observation {
    std::string self;
    std::int64_t seed;
    std::int64_t tick_ms;
    std::vector<Presence> team;
    std::vector<QueueEntry> queue;
};

/** @brief 文档和接收者同时留空表示跳过。reason 是有界的公开决策依据。 */
struct Decision {
    std::string document;
    std::string recipient;
    std::string reason;
};

/** @brief 同样的观测应得到同样的决策。算法不负责执行动作或持有授权。 */
class Strategy {
public:
    /** @brief 释放策略自有资源。 */
    virtual ~Strategy() = default;
    /** @brief 一并标识算法版本及影响行为的配置。 */
    virtual std::string id() const = 0;
    /** @brief 在可见队列中提议一次委派，或说明本轮跳过的原因。 */
    virtual Decision decide(const Observation& view) const = 0;
};

/** @brief 构造已编译的 central-v1 或 peers-v1 基线，拒绝未知策略。 */
std::unique_ptr<Strategy> baseline(const std::string& id);

} // namespace loom::swarm
