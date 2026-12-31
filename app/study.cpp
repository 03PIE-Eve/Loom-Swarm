/** @file
 * @brief 每次执行一轮真实的合成实验。输出 JSON 到标准输出，导出另需显式批准。
 */
#include "options.hpp"
#include <loom/swarm/runtime.hpp>
#include <loom/swarm/study.hpp>
#include <iostream>

/** @brief 固定调用格式，错误时不回显实验内容和驱动参数。 */
int main(int argc, char** argv) {
    using namespace loom::swarm;
    if (argc != 5 && !(argc == 7 && std::string_view(argv[5]) == "--approve-export" && *argv[6])) {
        std::cerr << "Usage: swarm-study MANIFEST SEED STRATEGY RUN [--approve-export NEW_DIR]\n";
        return 2;
    }
    try {
        const auto input = cli::read_file(argv[1], 1024 * 1024);
        const auto policy = baseline(argv[3]);
        Runtime runtime;
        const auto result = run_study(runtime, *policy, input, cli::number(argv[2]), argv[4],
                                      argc == 7 ? argv[6] : "");
        std::cout << result << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::exception&) {
        std::cerr << "Study failed. Check the manifest, strategy, run ID and database. "
                     "Inspect any partial run before starting another.\n";
        return 1;
    }
}
