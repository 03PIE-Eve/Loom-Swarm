/** @file
 * @brief 分离派发提交、外部调用及回执写入。查询只能补充原动作，不能触发再次执行。
 */
#include "store.hpp"
#include <loom/swarm/actions.hpp>

#include <utility>

namespace loom::swarm {
namespace {

/** @brief 为控制端保留可公开的短引用。格式不符或超长的提供方返回值不得写入轨迹。 */
bool valid_reference(const std::string& ref) {
    constexpr auto allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    return !ref.empty() && ref.size() <= 128 && ref.find_first_not_of(allowed) == ref.npos;
}

/** @brief 重新取得运行锁并读取当前账目，多个查询和原调用返回之间只有一次结算。 */
std::string settle(pqxx::connection& db, const std::string& run, const std::string& id,
                   const std::optional<Receipt>& answer, std::string reason) {
    pqxx::work tx{db};
    lock_run(tx, run);
    const auto rows = tx.exec_params(R"sql(
        SELECT call_id,ceiling,receipt,applied FROM loom_swarm.actions
        WHERE run_id=$1 AND id=$2 AND state IN ('dispatched','uncertain')
    )sql", run, id);
    if (rows.empty())
        return "unchanged";
    const auto row = rows[0];
    std::optional<std::string> reference;
    std::optional<bool> applied;
    std::optional<std::int64_t> cost;
    std::string state = "uncertain";
    if (answer) {
        const auto& r = *answer;
        if (r.call_id != row["call_id"].view() || !valid_reference(r.reference)) {
            reason = "invalid_receipt";
        } else if (!row["receipt"].is_null() &&
                   (r.reference != row["receipt"].view() || r.applied != row["applied"].as<bool>())) {
            reason = "receipt_conflict";
        } else {
            reference = r.reference;
            applied = r.applied;
            if (!r.cost)
                reason = "cost_unknown";
            else if (*r.cost < 0 || *r.cost > row["ceiling"].as<std::int64_t>())
                reason = "cost_outside_limit";
            else {
                cost = r.cost;
                state = r.applied ? "settled" : "failed";
                reason.clear();
            }
        }
    }
    tx.exec_params1(R"sql(
        UPDATE loom_swarm.actions SET state=$3, reason=nullif($4,''),
            receipt=coalesce(receipt,$5), applied=coalesce(applied,$6), cost=$7
        WHERE run_id=$1 AND id=$2 RETURNING id
    )sql", run, id, state, reason, reference, applied, cost);
    action_event(tx, run, id, state);
    tx.commit();
    return state;
}

/** @brief 只有调用路径携带申请对象。外部异常不代表未生效，不能据此释放预留。 */
std::string contact(pqxx::connection& db, const std::string& run, const std::string& id,
                    Provider& provider, const std::string& call_id, const Action* action) {
    std::optional<Receipt> answer;
    std::string reason = "effect_unknown";
    try {
        answer = action ? provider.invoke(call_id, *action) : provider.lookup(call_id);
    } catch (...) {
        reason = "provider_error";
    }
    return settle(db, run, id, answer, std::move(reason));
}

} // namespace

std::string ActionLedger::execute(const std::string& run, const std::string& id,
                                  std::int64_t version, Provider& provider) {
    const auto name = provider.name();
    check_text({id, name});
    auto& db = runtime_.impl_->db;
    pqxx::work tx{db};
    lock_run(tx, run);
    const auto rows = tx.exec_params(R"sql(
        UPDATE loom_swarm.actions a SET state='dispatched', reason='awaiting_receipt'
        FROM loom_swarm.members m
        WHERE a.run_id=$1 AND a.id=$2 AND a.version=$3 AND a.provider=$4
          AND a.state='claimed' AND m.run_id=a.run_id AND m.name=a.actor
          AND m.generation=a.generation AND m.availability='active'
        RETURNING a.call_id,a.actor,a.generation,a.scope,a.input,a.ceiling
    )sql", run, id, version, name);
    if (rows.empty())
        return "not_dispatched";
    const auto row = rows[0];
    const Action action{id, {row["actor"].as<std::string>(), row["generation"].as<std::int64_t>()},
                        name, row["scope"].as<std::string>(), row["input"].as<std::string>(),
                        row["ceiling"].as<std::int64_t>()};
    action_event(tx, run, id, "dispatched");
    tx.commit();
    return contact(db, run, id, provider, row["call_id"].as<std::string>(), &action);
}

std::string ActionLedger::reconcile(const std::string& run, const std::string& id,
                                    Provider& provider) {
    const auto name = provider.name();
    check_text({run, id, name});
    auto& db = runtime_.impl_->db;
    pqxx::read_transaction tx{db};
    const auto rows = tx.exec_params(R"sql(
        SELECT call_id FROM loom_swarm.actions
        WHERE run_id=$1 AND id=$2 AND provider=$3 AND state IN ('dispatched','uncertain')
    )sql", run, id, name);
    if (rows.empty())
        return "unchanged";
    tx.commit();
    return contact(db, run, id, provider, rows[0][0].as<std::string>(), nullptr);
}

} // namespace loom::swarm
