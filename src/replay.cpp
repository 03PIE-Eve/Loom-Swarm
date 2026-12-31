/** @file
 * @brief 从保存的数值响应复算实验全过程。实现中没有数据库连接、提供方或文件写入入口。
 */
#include "experiment.hpp"

#include <stdexcept>

namespace loom::swarm {
namespace {
using study::Json;
using study::Round;

/** @brief 将记录作为只读环境。只提供每次委派后的响应，以及原来的外部回执。 */
class Recorded final : public study::Environment {
public:
    /** @brief 数据由调用方持有，整个回放期间不可修改。 */
    explicit Recorded(const Json& source) : source_(source) {}

    /** @brief 种子来自记录，其余实验输入必须由同一份清单重新生成。 */
    void start(const Round& round) override {
        if (source_.at("scenario").at("seed") != round.seed || !source_.at("turns").is_array())
            throw std::invalid_argument("invalid replay input");
    }

    /** @brief 检查本轮确有记录。完整观测和派发顺序在最终按值复核。 */
    void observe(const Observation& view) override {
        if (source_.at("turns").at(view.tick_ms).at("view").at("self") != view.self)
            throw std::invalid_argument("order mismatch");
    }

    /** @brief 不执行统计或其他工具，直接消费该时刻保存的成员响应。 */
    Json exchange(const Observation& view, const Decision&, const std::string&) override {
        return source_.at("turns").at(view.tick_ms).at("reply");
    }

    /** @brief 根据已知提供方契约核对状态、回执归属、费用及预留。只使用内存中的数据。 */
    Json finish(const Round& round, const std::string& result, bool permitted,
                std::size_t) override {
        const auto& entry = source_.at("export");
        const auto state = entry.at("state").get<std::string>();
        const bool settled = state == "settled", pending = state == "uncertain";
        if ((!permitted && state != "revoked") ||
            (permitted && !settled && !pending && state != "failed"))
            throw std::invalid_argument("permission mismatch");
        const auto spent = settled ? study::export_fee : 0;
        const auto held = pending ? round.ceiling : 0;
        const auto reference = settled ? "file-" + study::digest(result)
                                      : state == "failed" ? "occupied" : "";
        const Json expected{
            {"call_id", round.run + "/export"}, {"scope", study::export_scope},
            {"state", state}, {"calls", permitted ? 1 : 0},
            {"recovered", settled && round.fault == "lost-receipt"},
            {"receipt", reference}, {"reason", pending ? "effect_unknown" : ""},
            {"budget", round.budget}, {"ceiling", round.ceiling}, {"spent", spent},
            {"held", held}, {"available", round.budget - spent - held}};
        if (entry != expected)
            throw std::invalid_argument("receipt mismatch");
        return entry;
    }

private:
    const Json& source_;
};

} // namespace

std::string replay_study(const Strategy& strategy, const std::string& manifest,
                         const std::string& record) {
    if (record.size() > 4 * 1024 * 1024)
        throw std::invalid_argument("record too large");
    const auto source = Json::parse(record);
    if (source.at("format") != "loom-trace-1" || source.at("strategy") != strategy.id())
        throw std::invalid_argument("study version mismatch");
    Recorded environment(source);
    const auto trace = study::evaluate(environment, strategy, manifest,
        source.at("scenario").at("seed").get<std::int64_t>(), source.at("run").get<std::string>(),
        source.at("authorized").get<bool>());
    if (trace.dump() != source.dump())
        throw std::invalid_argument("record drift");
    return Json{{"format", "loom-replay-1"}, {"run", trace.at("run")}, {"matched", true},
                {"decision_digest", trace.at("decision_digest")},
                {"output_digest", trace.at("output_digest")},
                {"original_metrics", trace.at("metrics")}, {"strategy", trace.at("strategy")},
                {"replay", {{"external_writes", 0}, {"provider_calls", 0}, {"model_calls", 0}}}}.dump();
}

} // namespace loom::swarm
