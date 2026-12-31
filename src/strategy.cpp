/** @file
 * @brief 两套基线复用相同的队列与出勤约定，差异只在分工方法。
 */
#include <loom/swarm/strategy.hpp>

#include <algorithm>
#include <stdexcept>

namespace loom::swarm {
namespace {

/** @brief 首位成员保持协调者身份，按种子和队列长度轮换可用执行者。 */
class Central final : public Strategy {
public:
    /** @brief 固定集中分派版本。 */
    std::string id() const override { return "central-v1"; }

    /** @brief 只有协调者选择执行者，并由它接收所有统计回复。 */
    Decision decide(const Observation& view) const override {
        if (view.team.empty() || view.queue.empty() || view.team.front().name != view.self)
            return {{}, {}, "await-coordinator"};
        if (!view.team.front().active)
            return {{}, {}, "paused"};
        std::vector<std::string> available;
        for (const auto& member : view.team) {
            if (member.active && member.name != view.self)
                available.push_back(member.name);
        }
        if (available.empty())
            return {{}, {}, "no-worker"};
        const auto slot = (static_cast<std::uint64_t>(view.seed) + view.queue.size()) % available.size();
        return {view.queue.front().id, available[slot], "coordinator-rotation"};
    }
};

/** @brief 当班成员取可见队首，沿团队顺序交给下一位在岗成员。 */
class Peers final : public Strategy {
public:
    /** @brief 固定对等分派版本。 */
    std::string id() const override { return "peers-v1"; }

    /** @brief 不依赖协调者。缺席者和本人都不能成为委派目标。 */
    Decision decide(const Observation& view) const override {
        const auto self = std::find_if(view.team.begin(), view.team.end(),
                                       [&](const Presence& p) { return p.name == view.self; });
        if (self == view.team.end() || !self->active || view.queue.empty())
            return {{}, {}, "paused"};
        const auto start = static_cast<std::size_t>(self - view.team.begin());
        for (std::size_t i = 1; i < view.team.size(); ++i) {
            const auto& next = view.team[(start + i) % view.team.size()];
            if (next.active)
                return {view.queue.front().id, next.name, "next-active-peer"};
        }
        return {{}, {}, "no-peer"};
    }
};

} // namespace

std::unique_ptr<Strategy> baseline(const std::string& id) {
    if (id == "central-v1")
        return std::make_unique<Central>();
    if (id == "peers-v1")
        return std::make_unique<Peers>();
    throw std::invalid_argument("unknown strategy");
}

} // namespace loom::swarm
