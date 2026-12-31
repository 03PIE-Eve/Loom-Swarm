/** @file
 * @brief 从已提交事实生成单成员投影。正文取回独立核对当次授权，不对通知保存正文。
 */
#include "store.hpp"

#include <stdexcept>

namespace loom::swarm {

std::int64_t Runtime::grant(const std::string& run, const Address& member,
                            const std::string& request) {
    check_text({member.name, request});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    const auto row = tx.exec_params1(R"sql(
        SELECT a.reference
        FROM loom_swarm.messages x
        JOIN loom_swarm.members m ON x.run_id = m.run_id AND m.name = $2 AND m.generation = $3
        LEFT JOIN loom_swarm.artifact_access a
          ON a.run_id = x.run_id AND a.request = x.id AND a.reader = m.name
        WHERE x.run_id = $1 AND x.id = $4 AND x.cause IS NULL AND m.availability <> 'retired'
          AND ((x.sender = m.name AND x.sender_generation = m.generation)
            OR (x.recipient = m.name AND x.recipient_generation = m.generation))
    )sql", run, member.name, member.generation, request);
    if (!row[0].is_null())
        return row[0].as<std::int64_t>();

    const auto reference = record(tx, run, "granted", member.name, request);
    tx.exec_params0(R"sql(
        INSERT INTO loom_swarm.artifact_access(run_id, request, reader, generation, reference)
        VALUES ($1,$2,$3,$4,$5)
    )sql", run, request, member.name, member.generation, reference);
    tx.commit();
    return reference;
}

bool Runtime::revoke(const std::string& run, const Address& member, const std::string& request,
                     std::int64_t reference) {
    check_text({member.name, request});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    const auto removed = tx.exec_params(R"sql(
        DELETE FROM loom_swarm.artifact_access
        WHERE run_id=$1 AND reader=$2 AND generation=$3 AND request=$4 AND reference=$5
        RETURNING reference
    )sql", run, member.name, member.generation, request, reference);
    if (removed.empty())
        return false;
    record(tx, run, "revoked", member.name, request);
    tx.commit();
    return true;
}

std::string Runtime::read(const std::string& run, const Address& member, const std::string& request,
                          std::int64_t reference) {
    check_text({run, member.name, request});
    pqxx::read_transaction tx{impl_->db};
    const auto row = tx.exec_params1(R"sql(
        SELECT x.document
        FROM loom_swarm.artifact_access a
        JOIN loom_swarm.messages x ON x.run_id=a.run_id AND x.id=a.request
        JOIN loom_swarm.members m ON m.run_id=a.run_id AND m.name=a.reader
                                   AND m.generation=a.generation
        WHERE a.run_id=$1 AND a.reader=$2 AND a.generation=$3 AND a.request=$4 AND a.reference=$5
    )sql", run, member.name, member.generation, request, reference);
    return row[0].as<std::string>();
}

std::string Runtime::observe(const std::string& run, const Address& member, std::int64_t after,
                             std::int64_t limit) {
    check_text({run, member.name});
    if (after < 0 || limit <= 0 || limit > 64)
        throw std::invalid_argument("invalid page");
    pqxx::read_transaction tx{impl_->db};
    // 在一次查询内取得快照、可见事件和仍然有效的引用。对外逐字段列举，禁止直接输出 events 行。
    const auto page = tx.exec_params1(R"sql(
        WITH viewer AS (
            SELECT m.run_id, m.name, m.role, m.generation, m.revision, m.handled,
                   m.actions, m.phase, r.clock_ms
            FROM loom_swarm.snapshots m JOIN loom_swarm.runs r USING (run_id)
            WHERE m.run_id = $1 AND m.name = $2 AND m.generation = $3 AND $4 <= r.cursor
        ), visible AS (
            SELECT e.seq, e.outcome, e.message, e.clock_ms, a.reference,
                   CASE WHEN e.outcome='accepted' AND e.actor=v.name AND e.generation=v.generation
                        THEN x.result END AS result
            FROM viewer v JOIN loom_swarm.events e USING (run_id)
            LEFT JOIN loom_swarm.envelopes x ON x.run_id=e.run_id AND x.id=e.message
            LEFT JOIN loom_swarm.artifact_access a ON a.run_id=e.run_id AND a.reference=e.seq
                  AND a.reader=v.name AND a.generation=v.generation
            WHERE e.seq > $4 AND (
                (e.message IS NULL AND e.attempt IS NULL
                 AND e.actor=v.name AND e.generation=v.generation)
                OR (
                    ((x.sender=v.name AND x.sender_generation=v.generation) OR
                     (x.recipient=v.name AND x.recipient_generation=v.generation))
                    AND ((e.actor=v.name AND e.generation=v.generation)
                         OR e.outcome IN ('submitted','counted','accepted',
                                          'cancelled','timed_out','retired'))
                )
            )
            ORDER BY e.seq LIMIT $5
        )
        SELECT jsonb_build_object('member', to_jsonb(v) - 'run_id',
                   'cursor', coalesce((SELECT max(seq) FROM visible), $4),
                   'events', coalesce((SELECT jsonb_agg(jsonb_strip_nulls(to_jsonb(e)) ORDER BY seq)
                                       FROM visible e), '[]'))
        FROM viewer v
    )sql", run, member.name, member.generation, after, limit);
    return page[0].as<std::string>();
}

} // namespace loom::swarm
