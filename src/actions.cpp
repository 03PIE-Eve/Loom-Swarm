/** @file
 * @brief 按运行锁串行化授权、占款与领取。控制端只持有每个动作的一份可核对账目。
 */
#include "store.hpp"
#include <loom/swarm/actions.hpp>

namespace loom::swarm {

void action_event(pqxx::work& tx, const std::string& run, const std::string& id,
                  const std::string& decision) {
    const auto row = tx.exec_params1(R"sql(
        SELECT jsonb_strip_nulls(jsonb_build_object('action',id,'version',version,
            'reason',reason,'receipt',receipt,'cost',cost))
        FROM loom_swarm.actions WHERE run_id=$1 AND id=$2
    )sql", run, id);
    record(tx, run, "action_" + decision, {}, {}, row[0].as<std::string>());
}

namespace {

/** @brief 用同一组不可变字段匹配重复申请和逐项审批，防止批准被替换的输入。 */
std::string register_action(pqxx::connection& db, const std::string& run, const Action& a,
                            bool approval) {
    check_text({a.id, a.actor.name, a.provider, a.scope, a.input});
    pqxx::work tx{db};
    lock_run(tx, run);
    const auto rows = tx.exec_params(R"sql(
        SELECT x.state, x.actor=$3 AND x.generation=$4 AND x.provider=$5 AND x.scope=$6
               AND x.input=$7 AND x.ceiling=$8 AS identical,
               m.generation=x.generation AND m.availability='active' AS active
        FROM loom_swarm.actions x JOIN loom_swarm.members m
          ON x.run_id=m.run_id AND x.actor=m.name
        WHERE x.run_id=$1 AND x.id=$2
    )sql", run, a.id, a.actor.name, a.actor.generation, a.provider, a.scope, a.input, a.limit);
    if (rows.empty()) {
        if (approval)
            return "missing";
        const auto inserted = tx.exec_params(R"sql(
            INSERT INTO loom_swarm.actions(run_id,id,actor,generation,provider,scope,input,ceiling)
            SELECT run_id,$2,name,generation,$5,$6,$7,$8 FROM loom_swarm.members
            WHERE run_id=$1 AND name=$3 AND generation=$4 AND availability='active'
            RETURNING id
        )sql", run, a.id, a.actor.name, a.actor.generation, a.provider, a.scope, a.input, a.limit);
        if (inserted.empty())
            return "unavailable";
        action_event(tx, run, a.id, "proposed");
        tx.commit();
        return "proposed";
    }
    if (!rows[0]["identical"].as<bool>())
        return "conflict";
    if (!approval || rows[0]["state"].view() != "proposed")
        return "duplicate";
    if (!rows[0]["active"].as<bool>())
        return "unavailable";
    const auto held = tx.exec_params(R"sql(
        UPDATE loom_swarm.actions a SET state='reserved'
        FROM loom_swarm.accounts b
        WHERE a.run_id=$1 AND a.id=$2 AND b.run_id=a.run_id AND b.available >= a.ceiling
        RETURNING a.id
    )sql", run, a.id);
    const std::string outcome = held.empty() ? "insufficient" : "reserved";
    action_event(tx, run, a.id, outcome);
    tx.commit();
    return outcome;
}

/** @brief 按动作或成员终止可撤回的工作。空编号不是通配符，派发后的动作只能对账。 */
bool stop(pqxx::work& tx, const std::string& run, const std::string& state,
          const std::optional<std::string>& id, const std::string& member = {}) {
    const auto changes = tx.exec_params(R"sql(
        WITH stopped AS (
            UPDATE loom_swarm.actions SET state=$2 WHERE run_id=$1
              AND ($3::text IS NULL OR id=$3) AND ($4='' OR actor=$4)
              AND state IN ('proposed','reserved','claimed') RETURNING id
        )
        SELECT id FROM stopped ORDER BY id COLLATE "C"
    )sql", run, state, id, member);
    for (const auto& row : changes)
        action_event(tx, run, row[0].as<std::string>(), state);
    return !changes.empty();
}

/** @brief 单动作取消或撤回需要在运行锁内判断派发状态。 */
bool stop_one(pqxx::connection& db, const std::string& run, const std::string& id,
              const std::string& state) {
    check_text({id});
    pqxx::work tx{db};
    lock_run(tx, run);
    const auto changed = stop(tx, run, state, id);
    tx.commit();
    return changed;
}

} // namespace

void cancel_pending(pqxx::work& tx, const std::string& run, const std::string& member) {
    stop(tx, run, "cancelled", std::nullopt, member);
}

std::string ActionLedger::propose(const std::string& run, const Action& action) {
    return register_action(runtime_.impl_->db, run, action, false);
}

std::string ActionLedger::approve(const std::string& run, const Action& action) {
    return register_action(runtime_.impl_->db, run, action, true);
}

bool ActionLedger::cancel(const std::string& run, const std::string& id) {
    return stop_one(runtime_.impl_->db, run, id, "cancelled");
}

bool ActionLedger::revoke(const std::string& run, const std::string& id) {
    return stop_one(runtime_.impl_->db, run, id, "revoked");
}

std::int64_t ActionLedger::claim(const std::string& run, const std::string& id,
                                std::int64_t previous) {
    check_text({id});
    pqxx::work tx{runtime_.impl_->db};
    lock_run(tx, run);
    const auto rows = tx.exec_params(R"sql(
        UPDATE loom_swarm.actions a SET state='claimed', version=a.version+1
        FROM loom_swarm.members m WHERE a.run_id=$1 AND a.id=$2 AND a.version=$3
          AND a.state IN ('reserved','claimed') AND m.run_id=a.run_id AND m.name=a.actor
          AND m.generation=a.generation AND m.availability='active'
        RETURNING a.version
    )sql", run, id, previous);
    if (rows.empty())
        return 0;
    action_event(tx, run, id, "claimed");
    tx.commit();
    return rows[0][0].as<std::int64_t>();
}

std::string ActionLedger::account(const std::string& run) {
    check_text({run});
    pqxx::read_transaction tx{runtime_.impl_->db};
    const auto result = tx.exec_params1(R"sql(
        SELECT to_jsonb(b) || jsonb_build_object('actions',coalesce((
            SELECT jsonb_agg(jsonb_strip_nulls(jsonb_build_object(
                'id',id,'call_id',call_id,'actor',actor,'generation',generation,
                'provider',provider,'scope',scope,'ceiling',ceiling,'state',state,
                'version',version,'reason',reason,'receipt',receipt,'applied',applied,
                'cost',cost,'digest',encode(sha256(convert_to(input,'UTF8')), 'hex')
            )) ORDER BY id COLLATE "C") FROM loom_swarm.actions WHERE run_id=b.run_id
        ),'[]')) FROM loom_swarm.accounts b WHERE b.run_id=$1
    )sql", run);
    return result[0].as<std::string>();
}

} // namespace loom::swarm
