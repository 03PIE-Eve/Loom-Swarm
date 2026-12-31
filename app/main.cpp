/** @file
 * @brief 一次进程执行一个事务操作。连接信息来自 libpq 环境，文档只从标准输入读取。
 */
#include <loom/swarm/runtime.hpp>

#include <charconv>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

/** @brief 严格读取种子或代次，拒绝溢出和尾随字符。 */
std::int64_t number(std::string_view text) {
    std::int64_t result = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw std::invalid_argument("number");
    return result;
}

/** @brief 读取受限的合成文本，多读一字节用于区分恰好到达上限和溢出。 */
std::string document() {
    std::string text(loom::swarm::Runtime::max_document_bytes + 1, '\0');
    std::cin.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (std::cin.bad() || !std::cin.eof())
        throw std::invalid_argument("document");
    text.resize(static_cast<std::size_t>(std::cin.gcount()));
    return text;
}

/** @brief 以参数数量确定完整的命令格式，不在入口复写运行时规则。 */
std::string execute(int argc, char** argv) {
    const std::string_view op = argc > 1 ? argv[1] : "";
    using loom::swarm::Runtime;
    if (op == "init" && argc == 2) {
        Runtime::initialize();
        return "initialized";
    }
    if (op == "create" && (argc == 4 || argc == 5)) {
        Runtime{}.create(argv[2], number(argv[3]), argc == 5 ? number(argv[4]) : 0);
        return "created";
    }
    if (op == "join" && argc == 5) {
        Runtime{}.join(argv[2], argv[3], argv[4]);
        return "joined";
    }
    if (op == "rebuild" && argc == 5)
        return std::to_string(Runtime{}.rebuild(argv[2], {argv[3], number(argv[4])}));
    if (op == "submit" && argc >= 8 && argc <= 10) {
        loom::swarm::Schedule schedule;
        if (argc >= 9)
            schedule.due_ms = number(argv[8]);
        if (argc == 10)
            schedule.deadline_ms = number(argv[9]);
        return Runtime{}.submit(argv[2], argv[3], {argv[4], number(argv[5])},
                                {argv[6], number(argv[7])}, document(), schedule);
    }
    if (op == "drain" && argc == 4)
        return std::to_string(Runtime{}.drain(argv[2], number(argv[3])));
    if (op == "advance" && argc == 4)
        return std::to_string(Runtime{}.advance(argv[2], number(argv[3])));
    if (op == "cancel" && argc == 4)
        return Runtime{}.cancel(argv[2], argv[3]) ? "cancelled" : "unchanged";
    if (op == "availability" && argc == 6) {
        Runtime{}.set_availability(argv[2], {argv[3], number(argv[4])}, argv[5]);
        return argv[5];
    }
    if (op == "close" && argc == 3)
        return Runtime{}.close(argv[2]) ? "closed" : "unchanged";
    if (op == "deliver" && argc == 4)
        return Runtime{}.deliver(argv[2], argv[3]);
    if (op == "observe" && argc == 7)
        return Runtime{}.observe(argv[2], {argv[3], number(argv[4])}, number(argv[5]),
                                 number(argv[6]));
    if (op == "grant" && argc == 6)
        return std::to_string(Runtime{}.grant(argv[2], {argv[3], number(argv[4])}, argv[5]));
    if (op == "revoke" && argc == 7)
        return Runtime{}.revoke(argv[2], {argv[3], number(argv[4])}, argv[5], number(argv[6]))
                   ? "revoked" : "unchanged";
    if (op == "read" && argc == 7)
        return Runtime{}.read(argv[2], {argv[3], number(argv[4])}, argv[5], number(argv[6]));
    if (op == "report" && argc == 3)
        return Runtime{}.report(argv[2]);
    throw std::invalid_argument("command");
}

} // namespace

/** @brief 读取原文保留原始边界，其他操作输出一行判定或报告，失败时不打印可能带原文和连接参数的驱动异常。 */
int main(int argc, char** argv) {
    try {
        std::cout << execute(argc, argv);
        if (std::string_view{argv[1]} != "read")
            std::cout << '\n';
        return std::cout ? 0 : 1;
    } catch (const std::invalid_argument&) {
        std::cerr << "Usage: swarm-lab init | create RUN SEED [BUDGET] | join RUN NAME ROLE | "
                     "rebuild RUN NAME GEN | submit RUN ID FROM GEN TO GEN [DUE_MS [DEADLINE_MS]] < file | "
                     "drain RUN LIMIT | advance RUN MS | cancel RUN ID | availability RUN NAME GEN STATE | close RUN | "
                     "deliver RUN ID | observe RUN NAME GEN AFTER LIMIT | grant RUN NAME GEN ID | "
                     "read/revoke RUN NAME GEN ID REF | report RUN\n";
        return 2;
    } catch (const std::exception&) {
        std::cerr << "Operation failed. Check PostgreSQL, schema and identifiers. "
                     "Inspect the run before retrying the original message ID.\n";
        return 1;
    }
}
