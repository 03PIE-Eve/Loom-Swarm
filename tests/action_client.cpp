/** @file
 * @brief 用独立进程驱动真实账本。合成提供方在同一临时集群的另一数据库单独提交。
 */
#include <loom/swarm/actions.hpp>
#include <pqxx/pqxx>

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace loom::swarm;

/** @brief 暴露可数的外部事实，不对重复调用去重，便于发现运行时多次派发。 */
class Synthetic final : public Provider {
public:
    /** @brief 由用例控制响应可见程度，实际调用记录始终可从提供方库复查。 */
    explicit Synthetic(std::string mode) : mode_(std::move(mode)) {}

    /** @brief 模拟注册了同一接口但实际身份不符的执行者。 */
    std::string name() const override { return mode_ == "other" ? "other" : "synthetic"; }

    /** @brief 真实写入提供方库，再选择是否丢弃响应。 */
    std::optional<Receipt> invoke(const std::string& call, const Action& action) override {
        // 中断只发生在测试进程内。两处均在控制端标记派发之后、回执提交之前。
        if (mode_ == "before_effect")
            std::_Exit(85);
        pqxx::connection db{"dbname=swarm_provider"};
        pqxx::work tx{db};
        const bool applied = mode_ != "declined";
        tx.exec_params0(R"sql(
            INSERT INTO calls(call_id,scope,input,applied,cost)
            VALUES ($1,$2,$3,$4,$5)
        )sql", call, action.scope, action.input, applied, applied ? 3 : 0);
        tx.commit();
        if (mode_ == "after_effect")
            std::_Exit(86);
        return lookup(call);
    }

    /** @brief 仅查询本次调用，错误关联、部分回执和超额费用都不能导致误结算。 */
    std::optional<Receipt> lookup(const std::string& call) override {
        if (mode_ == "silent")
            return std::nullopt;
        if (mode_ == "error")
            throw std::runtime_error("provider unavailable");
        pqxx::connection db{"dbname=swarm_provider"};
        pqxx::read_transaction tx{db};
        const auto rows = tx.exec_params("SELECT applied,cost FROM calls WHERE call_id=$1", call);
        if (rows.size() != 1)
            return std::nullopt;
        Receipt result{call, "stub-01", rows[0][0].as<bool>(), rows[0][1].as<std::int64_t>()};
        if (mode_ == "unpriced")
            result.cost.reset();
        if (mode_ == "over")
            result.cost = 1000;
        if (mode_ == "negative")
            result.cost = -1;
        if (mode_ == "mismatch")
            result.call_id += "-other";
        if (mode_ == "invalid")
            result.reference = "private data";
        if (mode_ == "changed")
            result.reference = "stub-02";
        if (mode_ == "opposite")
            result.applied = !result.applied;
        return result;
    }

private:
    std::string mode_;
};

/** @brief 调用公开 C++ 接口。仅允许使用测试夹具提供的模式与参数。 */
std::string request(int argc, char** argv) {
    if (argc < 3)
        throw std::invalid_argument("operation and run required");
    Runtime runtime;
    ActionLedger ledger(runtime);
    const std::string op = argv[1], run = argv[2];
    if (op == "account" && argc == 3)
        return ledger.account(run);
    if ((op == "propose" || op == "approve") && argc == 10) {
        const Action action{argv[3], {argv[4], std::stoll(argv[5])}, argv[6],
                            argv[7], argv[8], std::stoll(argv[9])};
        return op == "propose" ? ledger.propose(run, action) : ledger.approve(run, action);
    }
    if (op == "claim" && argc == 5)
        return std::to_string(ledger.claim(run, argv[3], std::stoll(argv[4])));
    if (op == "cancel" && argc == 4)
        return ledger.cancel(run, argv[3]) ? "cancelled" : "unchanged";
    if (op == "revoke" && argc == 4)
        return ledger.revoke(run, argv[3]) ? "revoked" : "unchanged";
    if (op == "execute" && argc == 6) {
        Synthetic provider(argv[5]);
        return ledger.execute(run, argv[3], std::stoll(argv[4]), provider);
    }
    if (op == "reconcile" && argc == 5) {
        Synthetic provider(argv[4]);
        return ledger.reconcile(run, argv[3], provider);
    }
    throw std::invalid_argument("unknown test operation");
}

} // namespace

/** @brief 拒绝时只输出固定失败码，杜绝把可能含原文的驱动异常抄入测试日志。 */
int main(int argc, char** argv) {
    try {
        std::cout << request(argc, argv) << '\n';
        return 0;
    } catch (const std::exception&) {
        return 1;
    }
}
