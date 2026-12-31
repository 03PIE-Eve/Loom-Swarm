/** @file
 * @brief 用单条运行锁排序信箱变更。互不相关的运行不共享状态或进度游标。
 */
#include "store.hpp"

#include <stdexcept>

namespace loom::swarm {
namespace {

/** @brief 以六种 ASCII 空白划分非空片段，统计规则不受进程区域设置影响。 */
std::int64_t count_words(std::string_view text) {
    std::int64_t count = 0;
    bool inside = false;
    for (char c : text) {
        const bool word = std::string_view{" \t\r\n\v\f"}.find(c) == std::string_view::npos;
        if (word && !inside)
            ++count;
        inside = word;
    }
    return count;
}

/** @brief 只登记一次派生回复。地址对调且保留原代次，迟到回复无法路由给新实例。 */
void reply(pqxx::work& tx, const std::string& run, const std::string& id,
           std::string_view document) {
    tx.exec_params1(R"sql(
        INSERT INTO loom_swarm.messages(run_id, id, cause, sender, sender_generation,
                                       recipient, recipient_generation, words, bytes, due_ms, deadline_ms)
        SELECT run_id, id || ':reply', id, recipient, recipient_generation,
               sender, sender_generation, $3, octet_length(document),
               (SELECT clock_ms FROM loom_swarm.runs WHERE run_id=$1), deadline_ms
          FROM loom_swarm.messages WHERE run_id = $1 AND id = $2
        RETURNING id
    )sql", run, id, count_words(document));
}

} // namespace

void Runtime::create(const std::string& run, std::int64_t seed, std::int64_t budget) {
    check_text({run});
    pqxx::work tx{impl_->db};
    tx.exec_params0("INSERT INTO loom_swarm.runs(run_id, seed, budget) VALUES ($1,$2,$3)", run, seed, budget);
    record(tx, run, "created");
    tx.commit();
}

void Runtime::join(const std::string& run, const std::string& name, const std::string& role) {
    check_text({name, role});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    tx.exec_params0("INSERT INTO loom_swarm.members(run_id, name, role) VALUES ($1,$2,$3)",
                    run, name, role);
    record(tx, run, "joined", name);
    tx.commit();
}

std::int64_t Runtime::rebuild(const std::string& run, const Address& current) {
    check_text({current.name});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    const auto updated = tx.exec_params1(R"sql(
        UPDATE loom_swarm.members SET generation = generation + 1, revision = revision + 1
        WHERE run_id = $1 AND name = $2 AND generation = $3
          AND availability <> 'retired' RETURNING generation
    )sql", run, current.name, current.generation);
    tx.exec_params0("DELETE FROM loom_swarm.artifact_access WHERE run_id=$1 AND reader=$2",
                    run, current.name);
    cancel_pending(tx, run, current.name);
    record(tx, run, "rebuilt", current.name);
    tx.commit();
    return updated[0].as<std::int64_t>();
}

std::string Runtime::submit(const std::string& run, const std::string& id, const Address& from,
                            const Address& to, const std::string& document, Schedule schedule) {
    check_text({id, from.name, to.name, document});
    if (id.empty() || id.size() > 64 || document.size() > max_document_bytes)
        throw std::invalid_argument("request bounds");
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    // 未能写入信箱的尝试也要能复核。分开记录请求地址和实际在任成员，避免串联同号正文。
    const auto reject = [&](const std::string& why) {
        const auto attempt = tx.exec_params1(R"sql(
            SELECT jsonb_build_object('id', $1::text, 'sender_generation', $2::bigint,
                       'recipient', $3::text, 'recipient_generation', $4::bigint,
                       'digest', encode(sha256(convert_to($5, 'UTF8')), 'hex'))
        )sql", id, from.generation, to.name, to.generation, document);
        record(tx, run, why, from.name, {}, attempt[0].as<std::string>());
        tx.commit();
        return why;
    };
    const auto binding = tx.exec_params1(R"sql(
        SELECT a.generation = $3 AS sender_ok, b.generation = $5 AS recipient_ok,
               a.availability AS source, b.availability AS target, r.clock_ms
          FROM loom_swarm.members a JOIN loom_swarm.members b USING (run_id)
          JOIN loom_swarm.runs r USING (run_id)
         WHERE a.run_id = $1 AND a.name = $2 AND a.role IN ('coordinator','peer')
           AND b.name = $4 AND b.role IN ('counter','peer') AND a.name <> b.name
    )sql", run, from.name, from.generation, to.name, to.generation);
    if (!binding[0].as<bool>() || !binding[1].as<bool>())
        return reject(binding[0].as<bool>() ? "stale_recipient" : "stale_sender");

    const auto existing = tx.exec_params(R"sql(
        SELECT sender=$3 AND sender_generation=$4 AND recipient=$5 AND recipient_generation=$6
           AND document=$7 AND due_ms=$8 AND deadline_ms IS NOT DISTINCT FROM $9 AS identical
        FROM loom_swarm.messages WHERE run_id=$1 AND id=$2 AND cause IS NULL
    )sql", run, id, from.name, from.generation, to.name, to.generation, document,
        schedule.due_ms, schedule.deadline_ms);
    std::string outcome = "submitted";
    if (!existing.empty()) {
        if (!existing[0][0].as<bool>())
            return reject("conflict");
        outcome = "duplicate";
    } else {
        if (binding["source"].view() != "active" || binding["target"].view() == "retired")
            return reject("unavailable");
        if (schedule.deadline_ms && *schedule.deadline_ms <= binding["clock_ms"].as<std::int64_t>())
            return reject("expired");
        tx.exec_params0(R"sql(
            INSERT INTO loom_swarm.messages(run_id, id, sender, sender_generation,
                recipient, recipient_generation, document, due_ms, deadline_ms)
            VALUES ($1,$2,$3,$4,$5,$6,$7,$8,$9)
        )sql", run, id, from.name, from.generation, to.name, to.generation, document,
            schedule.due_ms, schedule.deadline_ms);
    }
    record(tx, run, outcome, from.name, id);
    tx.commit();
    return outcome;
}

namespace {

/** @brief 调度和显式投递共用同一事务路径。暂停与未到时不消耗输入。 */
std::string dispatch(pqxx::work& tx, const std::string& run, const std::string& id) {
    const auto msg = tx.exec_params1(R"sql(
        SELECT x.recipient, coalesce(p.disposition,'duplicate') AS disposition,
               x.cause IS NULL AS request, x.document
        FROM loom_swarm.messages x LEFT JOIN loom_swarm.pending p USING (run_id,id)
        WHERE x.run_id=$1 AND x.id=$2
    )sql", run, id);
    const auto actor = msg["recipient"].as<std::string>();
    auto outcome = msg["disposition"].as<std::string>();
    if (outcome == "stale_recipient" || outcome == "stale_sender") {
        tx.exec_params0("UPDATE loom_swarm.messages SET state='rejected' WHERE run_id=$1 AND id=$2",
                        run, id);
    } else if (outcome == "ready") {
        const bool request = msg["request"].as<bool>();
        tx.exec_params0("UPDATE loom_swarm.messages SET state='consumed' WHERE run_id=$1 AND id=$2",
                        run, id);
        tx.exec_params1(R"sql(
            UPDATE loom_swarm.members SET revision=revision+1, handled=handled+1
             WHERE run_id=$1 AND name=$2 RETURNING revision
        )sql", run, actor);
        if (request)
            reply(tx, run, id, msg["document"].view());
        outcome = request ? "counted" : "accepted";
    }
    record(tx, run, outcome, actor, id);
    return outcome;
}

} // namespace

std::string Runtime::deliver(const std::string& run, const std::string& id) {
    check_text({id});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    auto decision = dispatch(tx, run, id);
    tx.commit();
    return decision;
}

std::size_t Runtime::drain(const std::string& run, std::int64_t limit) {
    if (limit < 1 || limit > 1024)
        throw std::invalid_argument("invalid drain limit");
    std::size_t processed = 0;
    for (std::int64_t i = 0; i < limit; ++i) {
        pqxx::work tx{impl_->db};
        lock_run(tx, run);
        const auto tasks = tx.exec_params(R"sql(
            SELECT id FROM loom_swarm.pending WHERE run_id=$1
             AND disposition NOT IN ('paused','scheduled')
            ORDER BY due_ms, id COLLATE "C" LIMIT 1
        )sql", run);
        if (tasks.empty())
            break;
        dispatch(tx, run, tasks[0][0].as<std::string>());
        tx.commit();
        ++processed;
    }
    return processed;
}

std::string Runtime::report(const std::string& run) {
    check_text({run});
    pqxx::read_transaction tx{impl_->db};
    const auto row = tx.exec_params1(R"sql(
        SELECT jsonb_build_object(
            'run', r.run_id, 'seed', r.seed, 'cursor', r.cursor,
            'clock_ms', r.clock_ms, 'closed', r.closed,
            'members', coalesce((
                SELECT jsonb_agg(to_jsonb(m) - 'run_id' ORDER BY m.name COLLATE "C")
                FROM loom_swarm.snapshots m WHERE m.run_id = r.run_id
            ), '[]'),
            'messages', coalesce((
                SELECT jsonb_agg(jsonb_strip_nulls(to_jsonb(x) - 'run_id') ORDER BY x.id COLLATE "C")
                FROM loom_swarm.envelopes x WHERE x.run_id = r.run_id
            ), '[]'),
            'events', coalesce((
                SELECT jsonb_agg(jsonb_strip_nulls(to_jsonb(e) - 'run_id') ORDER BY e.seq)
                FROM loom_swarm.events e WHERE e.run_id = r.run_id
            ), '[]')
        ) FROM loom_swarm.runs r WHERE r.run_id = $1
    )sql", run);
    return row[0].as<std::string>();
}

} // namespace loom::swarm
