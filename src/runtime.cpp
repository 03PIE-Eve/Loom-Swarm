/** @file
 * @brief 用单条运行锁排序信箱变更。互不相关的运行不共享状态或进度游标。
 */
#include <loom/swarm/runtime.hpp>

#include "schema.hpp"

#include <pqxx/pqxx>
#include <initializer_list>
#include <stdexcept>
#include <string_view>

namespace loom::swarm {
namespace {

/** @brief 在交给 libpq 的文本参数前拒绝内嵌零字节，防止身份或正文被截断。 */
void check_text(std::initializer_list<std::string_view> values) {
    for (auto value : values) {
        if (value.find('\0') != std::string_view::npos)
            throw std::invalid_argument("NUL in text");
    }
}

/** @brief 同一运行先锁运行行，再读取相关成员和消息，避免在过期快照上判断。 */
void lock_run(pqxx::work& tx, const std::string& run) {
    check_text({run});
    tx.exec_params1("SELECT run_id FROM loom_swarm.runs WHERE run_id = $1 FOR UPDATE", run);
}

/** @brief 在本次状态事务内分配顺序号并保存判定。空成员和消息仅用于生命周期事件。 */
void record(pqxx::work& tx, const std::string& run, const std::string& outcome,
            const std::string& actor = {}, const std::string& message = {},
            const std::string& attempt = {}) {
    tx.exec_params1(R"sql(
        WITH step AS (
            UPDATE loom_swarm.runs SET cursor = cursor + 1 WHERE run_id = $1
            RETURNING run_id, cursor
        )
        INSERT INTO loom_swarm.events(run_id, seq, outcome, actor, generation, revision, message, attempt)
        SELECT s.run_id, s.cursor, $2, nullif($3,''), m.generation, m.revision, nullif($4,''),
               nullif($5,'')::jsonb
          FROM step s LEFT JOIN loom_swarm.members m ON m.run_id = s.run_id AND m.name = $3
        RETURNING seq
    )sql", run, outcome, actor, message, attempt);
}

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
                                       recipient, recipient_generation, words, bytes)
        SELECT run_id, id || ':reply', id, recipient, recipient_generation,
               sender, sender_generation, $3, octet_length(document)
          FROM loom_swarm.messages WHERE run_id = $1 AND id = $2
        RETURNING id
    )sql", run, id, count_words(document));
}

} // namespace

/** @brief 隐藏驱动类型，连接在最后一次事务对象销毁后随所属实例释放。 */
struct Runtime::Impl {
    pqxx::connection db;

    /** @brief 固定客户端编码和受信的名称解析顺序。 */
    explicit Impl(const std::string& connection) : db(connection) {
        db.set_client_encoding("UTF8");
        pqxx::nontransaction tx{db};
        tx.exec0("SET search_path = pg_catalog, loom_swarm, pg_temp");
    }
};

Runtime::Runtime(const std::string& connection) {
    check_text({connection});
    impl_ = std::make_unique<Impl>(connection);
}

Runtime::~Runtime() = default;

void Runtime::initialize() {
    pqxx::work tx{impl_->db};
    // 只有建表需要跨运行互斥。未知同名模式直接报错，绝不删除重建。
    tx.exec1("SELECT pg_advisory_xact_lock(843920, 1)");
    if (!tx.exec1("SELECT to_regnamespace('loom_swarm') IS NOT NULL")[0].as<bool>())
        tx.exec(detail::schema);
    if (tx.exec1("SELECT version FROM loom_swarm.schema_version")[0].as<int>() != 1)
        throw std::runtime_error("unexpected schema");
    tx.commit();
}

void Runtime::create(const std::string& run, std::int64_t seed) {
    check_text({run});
    pqxx::work tx{impl_->db};
    tx.exec_params0("INSERT INTO loom_swarm.runs(run_id, seed) VALUES ($1, $2)", run, seed);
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
        WHERE run_id = $1 AND name = $2 AND generation = $3 RETURNING generation
    )sql", run, current.name, current.generation);
    record(tx, run, "rebuilt", current.name);
    tx.commit();
    return updated[0].as<std::int64_t>();
}

std::string Runtime::submit(const std::string& run, const std::string& id, const Address& from,
                            const Address& to, const std::string& document) {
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
        SELECT a.generation = $3 AS sender_ok, b.generation = $5 AS recipient_ok
          FROM loom_swarm.members a JOIN loom_swarm.members b USING (run_id)
         WHERE a.run_id = $1 AND a.name = $2 AND a.role = 'coordinator'
           AND b.name = $4 AND b.role = 'counter'
    )sql", run, from.name, from.generation, to.name, to.generation);
    if (!binding[0].as<bool>() || !binding[1].as<bool>())
        return reject(binding[0].as<bool>() ? "stale_recipient" : "stale_sender");
    const auto inserted = tx.exec_params(R"sql(
        INSERT INTO loom_swarm.messages(run_id, id, sender, sender_generation,
                                       recipient, recipient_generation, document)
        VALUES ($1,$2,$3,$4,$5,$6,$7)
        ON CONFLICT (run_id, id) DO NOTHING RETURNING id
    )sql", run, id, from.name, from.generation, to.name, to.generation, document);
    std::string outcome = "submitted";
    if (inserted.empty()) {
        const auto same = tx.exec_params1(R"sql(
            SELECT sender = $3 AND sender_generation = $4 AND recipient = $5
                   AND recipient_generation = $6 AND document = $7
             FROM loom_swarm.messages WHERE run_id = $1 AND id = $2
        )sql", run, id, from.name, from.generation, to.name, to.generation, document);
        if (!same[0].as<bool>())
            return reject("conflict");
        outcome = "duplicate";
    }
    record(tx, run, outcome, from.name, id);
    tx.commit();
    return outcome;
}

std::string Runtime::deliver(const std::string& run, const std::string& id) {
    check_text({id});
    pqxx::work tx{impl_->db};
    lock_run(tx, run);
    const auto msg = tx.exec_params1(R"sql(
        SELECT x.recipient, x.state, x.cause IS NULL AS request, x.document,
               x.recipient_generation = b.generation AS recipient_ok,
               x.sender_generation = a.generation AS sender_ok
        FROM loom_swarm.messages x
        JOIN loom_swarm.members a ON x.run_id = a.run_id AND x.sender = a.name
        JOIN loom_swarm.members b ON x.run_id = b.run_id AND x.recipient = b.name
        WHERE x.run_id = $1 AND x.id = $2
    )sql", run, id);
    const auto actor = msg["recipient"].as<std::string>();
    std::string outcome;
    if (msg["state"].view() != "ready") {
        outcome = "duplicate";
    } else if (!msg["recipient_ok"].as<bool>() || !msg["sender_ok"].as<bool>()) {
        outcome = msg["recipient_ok"].as<bool>() ? "stale_sender" : "stale_recipient";
        tx.exec_params0("UPDATE loom_swarm.messages SET state='rejected' WHERE run_id=$1 AND id=$2",
                        run, id);
    } else {
        const bool request = msg["request"].as<bool>();
        tx.exec_params0("UPDATE loom_swarm.messages SET state='consumed' WHERE run_id=$1 AND id=$2",
                        run, id);
        tx.exec_params1(R"sql(
            UPDATE loom_swarm.members SET revision = revision + 1, handled = handled + 1
             WHERE run_id = $1 AND name = $2 RETURNING revision
        )sql", run, actor);
        if (request)
            reply(tx, run, id, msg["document"].view());
        outcome = request ? "counted" : "accepted";
    }
    record(tx, run, outcome, actor, id);
    tx.commit();
    return outcome;
}

std::string Runtime::report(const std::string& run) {
    check_text({run});
    pqxx::read_transaction tx{impl_->db};
    const auto row = tx.exec_params1(R"sql(
        SELECT jsonb_build_object(
            'run', r.run_id, 'seed', r.seed, 'cursor', r.cursor,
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
