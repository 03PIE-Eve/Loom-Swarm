/** @file
 * @brief 实验库的连接、显式初始化及运行级串行化。
 */
#include "store.hpp"
#include "schema.hpp"

#include <stdexcept>

namespace loom::swarm {

void check_text(std::initializer_list<std::string_view> values) {
    for (auto value : values) {
        if (value.find('\0') != std::string_view::npos)
            throw std::invalid_argument("NUL in text");
    }
}

void lock_run(pqxx::work& tx, const std::string& run) {
    check_text({run});
    tx.exec_params1("SELECT run_id FROM loom_swarm.runs WHERE run_id = $1 AND NOT closed FOR UPDATE", run);
}

std::int64_t record(pqxx::work& tx, const std::string& run, const std::string& outcome,
                    const std::string& actor, const std::string& message,
                    const std::string& attempt) {
    const auto row = tx.exec_params1(R"sql(
        WITH step AS (
            UPDATE loom_swarm.runs SET cursor = cursor + 1 WHERE run_id = $1
            RETURNING run_id, cursor, clock_ms
        )
        INSERT INTO loom_swarm.events(run_id, seq, outcome, actor, generation, revision, message, attempt, clock_ms)
        SELECT s.run_id, s.cursor, $2, nullif($3,''), m.generation, m.revision, nullif($4,''),
               nullif($5,'')::jsonb, s.clock_ms
          FROM step s LEFT JOIN loom_swarm.members m ON m.run_id = s.run_id AND m.name = $3
        RETURNING seq
    )sql", run, outcome, actor, message, attempt);
    return row[0].as<std::int64_t>();
}

Runtime::Impl::Impl(const std::string& connection, bool install) : db(connection) {
    db.set_client_encoding("UTF8");
    pqxx::work tx{db};
    tx.exec0("SET search_path = pg_catalog, loom_swarm, pg_temp");
    if (install) {
        tx.exec1("SELECT pg_advisory_xact_lock(843920, 1)");
        if (!tx.exec1("SELECT to_regnamespace('loom_swarm') IS NOT NULL")[0].as<bool>())
            tx.exec(detail::schema);
    }
    if (tx.exec1("SELECT version FROM loom_swarm.schema_version")[0].as<int>() != 4)
        throw std::runtime_error("unexpected schema");
    tx.commit();
}

Runtime::Runtime(const std::string& connection) {
    check_text({connection});
    impl_ = std::make_unique<Impl>(connection, false);
}

Runtime::~Runtime() = default;

void Runtime::initialize(const std::string& connection) {
    check_text({connection});
    Impl{connection, true};
}

} // namespace loom::swarm
