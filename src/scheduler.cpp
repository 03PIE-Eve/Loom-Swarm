/** @file
 * @brief 运行的虚拟时钟和生命周期。只终止仍可投递的消息，保留先前已经生效的输入。
 */
#include "store.hpp"

#include <stdexcept>

namespace loom::swarm {
namespace {

/** @brief 从时钟或生命周期变更中取得要结束的消息，按稳定顺序写入判定。 */
std::size_t finish(pqxx::work& tx, const std::string& run, const std::string& reason,
                   const std::string& scope = {}) {
    const auto rows = tx.exec_params(R"sql(
        WITH changes AS (
            UPDATE loom_swarm.messages x SET state=$2
            FROM loom_swarm.runs r
            WHERE x.run_id=$1 AND x.run_id=r.run_id AND x.state='ready'
              AND (r.closed
                OR ($2='cancelled' AND coalesce(x.cause,x.id)=$3)
                OR ($2='timed_out' AND x.deadline_ms <= r.clock_ms)
                OR ($2='retired' AND (x.sender=$3 OR x.recipient=$3)))
            RETURNING x.id
        )
        SELECT id FROM changes ORDER BY id COLLATE "C"
    )sql", run, reason, scope);
    for (const auto& row : rows)
        record(tx, run, reason, {}, row[0].as<std::string>());
    return rows.size();
}

} // namespace

std::size_t Runtime::advance(const std::string& run, std::int64_t clock_ms) {
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    tx.exec_params1(R"sql(
        UPDATE loom_swarm.runs SET clock_ms=$2
        WHERE run_id=$1 AND clock_ms <= $2 RETURNING clock_ms
    )sql", run, clock_ms);
    record(tx, run, "advanced");
    const auto expired = finish(tx, run, "timed_out");
    tx.commit();
    return expired;
}

bool Runtime::cancel(const std::string& run, const std::string& request) {
    check_text({request});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    const auto cancelled = finish(tx, run, "cancelled", request);
    tx.commit();
    return cancelled != 0;
}

void Runtime::set_availability(const std::string& run, const Address& member,
                               const std::string& state) {
    check_text({member.name, state});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    tx.exec_params1(R"sql(
        UPDATE loom_swarm.members SET availability=$4, revision=revision+1
         WHERE run_id=$1 AND name=$2 AND generation=$3
               AND availability <> 'retired' AND availability <> $4 RETURNING name
    )sql", run, member.name, member.generation, state);
    record(tx, run, state, member.name);
    if (state == "retired") {
        finish(tx, run, "retired", member.name);
        cancel_pending(tx, run, member.name);
        tx.exec_params0("DELETE FROM loom_swarm.artifact_access WHERE run_id=$1 AND reader=$2",
                        run, member.name);
    }
    tx.commit();
}

bool Runtime::close(const std::string& run) {
    check_text({run});
    pqxx::work tx{impl_->db};
    const auto closed = tx.exec_params(R"sql(
        UPDATE loom_swarm.runs SET closed=true WHERE run_id=$1 AND NOT closed RETURNING run_id
    )sql", run);
    if (closed.empty())
        return false;
    // 上面的更新取得运行锁。用下一条语句的新快照检查外部派发，避免漏掉并发提交。
    if (!tx.exec_params(R"sql(
        SELECT FROM loom_swarm.actions
        WHERE run_id=$1 AND state IN ('dispatched','uncertain') LIMIT 1
    )sql", run).empty())
        throw std::runtime_error("external action requires reconciliation");
    cancel_pending(tx, run);
    finish(tx, run, "cancelled");
    tx.exec_params0("DELETE FROM loom_swarm.artifact_access WHERE run_id=$1", run);
    record(tx, run, "closed");
    tx.commit();
    return true;
}

} // namespace loom::swarm
