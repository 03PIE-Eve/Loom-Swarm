/** @file
 * @brief 独立工程使用安装目录中的 SDK 实现一个从队尾取件的研究策略。
 */
#include <loom/swarm/runtime.hpp>
#include <loom/swarm/study.hpp>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace {
using namespace loom::swarm;

/** @brief 外部策略只接触公开观测。负例尝试指派给自己或领取不可见条目。 */
class Tail final : public Strategy {
public:
    /** @brief 按测试场景固定策略行为。 */
    explicit Tail(std::string version) : version_(std::move(version)) {}
    /** @brief 记录可重放的策略标识。 */
    std::string id() const override { return version_; }
    /** @brief 正常时从可见队尾取一项交给在岗伙伴。 */
    Decision decide(const Observation& view) const override {
        if (version_ == "self")
            return {view.queue.back().id, view.self, "self"};
        for (const auto& member : view.team) {
            if (member.active && member.name != view.self)
                return {version_ == "unseen" ? "private" : view.queue.back().id,
                        member.name, "tail-first"};
        }
        return {{}, {}, "pass"};
    }
private:
    std::string version_;
};
} // namespace

/** @brief 只提交策略，不提供导出许可。 */
int main(int argc, char** argv) {
    if (argc != 3)
        return 2;
    try {
        std::ifstream input(argv[1], std::ios::binary);
        const std::string manifest{std::istreambuf_iterator<char>{input}, {}};
        Runtime runtime;
        const Tail strategy(argv[2]);
        std::cout << run_study(runtime, strategy, manifest, 7301, strategy.id()) << '\n';
        return 0;
    } catch (const std::invalid_argument&) {
        return 3;
    } catch (const std::exception&) {
        return 1;
    }
}
