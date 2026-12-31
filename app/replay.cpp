/** @file
 * @brief 离线核对固定清单、策略与实验记录，标准输出只包含复算报告。
 */
#include "options.hpp"
#include <loom/swarm/study.hpp>
#include <iostream>

/** @brief 输入漂移或记录不完整时拒绝生成成功报告。 */
int main(int argc, char** argv) {
    using namespace loom::swarm;
    if (argc != 4) {
        std::cerr << "Usage: swarm-replay MANIFEST STRATEGY RECORD\n";
        return 2;
    }
    try {
        const auto policy = baseline(argv[2]);
        const auto report = replay_study(*policy, cli::read_file(argv[1], 1024 * 1024),
                                          cli::read_file(argv[3], 4 * 1024 * 1024));
        std::cout << report << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::exception&) {
        std::cerr << "Replay rejected. Check the manifest, strategy, responses and receipts.\n";
        return 1;
    }
}
