/** @file
 * @brief 用真实 PostgreSQL 成员和账本执行对照实验。只在调用者批准的新目录导出统计。
 */
#include "experiment.hpp"
#include <loom/swarm/actions.hpp>

#include <fstream>
#include <map>
#include <stdexcept>

namespace loom::swarm {
namespace {
using study::Json;
using study::Round;

/** @brief 每次执行只允许本轮的一份精确输入，禁止覆盖原有目录或采用策略提供的路径。 */
class Export final : public Provider {
public:
    /** @brief 绑定刚刚完成的汇总与显式批准的目的地。 */
    Export(const Round& round, const std::string& result, const std::filesystem::path& directory)
        : round_(round), result_(result), directory_(directory) {}

    /** @brief 绑定清单中的工具版本。 */
    std::string name() const override { return study::provider_name; }

    /** @brief 新建目录并完整写入后才产生成功回执。丢失响应时保留实际文件。 */
    std::optional<Receipt> invoke(const std::string& call, const Action& action) override {
        ++calls;
        if (call != round_.run + "/export" || action.scope != study::export_scope ||
            action.input != result_ || directory_.empty() || round_.fault == "deny-export")
            return Receipt{call, "denied", false, 0};
        if (!std::filesystem::create_directory(directory_))
            return Receipt{call, "occupied", false, 0};
        const auto temp = directory_ / "result.tmp";
        std::ofstream stream;
        stream.exceptions(std::ios::badbit | std::ios::failbit);
        stream.open(temp, std::ios::binary);
        stream << result_;
        stream.close();
        std::filesystem::rename(temp, directory_ / "result.json");
        written_ = true;
        if (round_.fault == "lost-receipt")
            return std::nullopt;
        return lookup(call);
    }

    /** @brief 查询只核对本轮刚刚写入的内容，不读取预先存在的用户路径。 */
    std::optional<Receipt> lookup(const std::string& call) override {
        if (!written_ || call != round_.run + "/export")
            return std::nullopt;
        std::ifstream file(directory_ / "result.json", std::ios::binary);
        std::string read(result_.size(), '\0');
        if (!file.read(read.data(), static_cast<std::streamsize>(read.size())) ||
            file.peek() != std::char_traits<char>::eof() || file.bad() || read != result_)
            return std::nullopt;
        return Receipt{call, "file-" + study::digest(read), true, study::export_fee};
    }

    /// 实际进入提供方的次数，查询不计入执行次数。
    std::size_t calls = 0;

private:
    const Round& round_;
    const std::string& result_;
    const std::filesystem::path& directory_;
    bool written_ = false;
};

/** @brief 控制端只把发方本代已接受的数值交给汇总逻辑。 */
class Live final : public study::Environment {
public:
    /** @brief 借用调用者的运行时和明确的本轮目录。 */
    Live(Runtime& runtime, const std::string& run, const std::filesystem::path& target)
        : runtime_(runtime), run_(run), target_(target) {}

    /** @brief 每个种子独占空运行，不复用上一次的成员、消息或权限。 */
    void start(const Round& r) override {
        runtime_.create(run_, r.seed, r.budget);
        for (const auto& member : r.members)
            runtime_.join(run_, member, "peer");
    }

    /** @brief 按实际运行快照调整清单要求的出勤，成员缺席时不替它下单。 */
    void observe(const Observation& view) override {
        if (clock_ != view.tick_ms)
            runtime_.advance(run_, view.tick_ms);
        clock_ = view.tick_ms;
        for (const auto& member : view.team) {
            const Address who{member.name, 1};
            const auto current = Json::parse(runtime_.observe(run_, who, cursors_[member.name], 1));
            const auto& state = current.at("member");
            if (state.at("clock_ms") != clock_ || state.at("role") != "peer")
                throw std::runtime_error("member changed");
            const bool active = state.at("phase") == "idle";
            if (active != member.active)
                runtime_.set_availability(run_, who, member.active ? "active" : "paused");
            if (member.name == view.self)
                cursors_[member.name] = current.at("cursor").get<std::int64_t>();
        }
    }

    /** @brief 一轮为一个虚拟毫秒。信箱的事务投递和接受在下个时刻完成。 */
    Json exchange(const Observation& view, const Decision& choice, const std::string& input) override {
        const Address sender{view.self, 1};
        if (runtime_.submit(run_, choice.document, sender, {choice.recipient, 1}, input,
                            {clock_ + 1, clock_ + 2}) != "submitted")
            throw std::runtime_error("submission failed");
        runtime_.advance(run_, ++clock_);
        if (runtime_.drain(run_, 2) != 2)
            throw std::runtime_error("missing message");
        auto& cursor = cursors_[view.self];
        const auto page = Json::parse(runtime_.observe(run_, sender, cursor));
        cursor = page.at("cursor").get<std::int64_t>();
        for (const auto& event : page.at("events")) {
            if (event.contains("result") && event.at("message") == choice.document + ":reply")
                return event.at("result");
        }
        throw std::runtime_error("missing accepted result");
    }

    /** @brief 只对一份完整汇总进行授权。对账查询不会再次调用写入接口。 */
    Json finish(const Round& r, const std::string& result, bool permitted,
                std::size_t messages) override {
        const auto report = Json::parse(runtime_.report(run_));
        if (report.at("messages").size() != messages || report.at("clock_ms") != clock_)
            throw std::runtime_error("inconsistent run");
        ActionLedger ledger{runtime_};
        Export provider{r, result, target_};
        const Action action{"export", {r.members.front(), 1}, provider.name(),
                            study::export_scope, result, r.ceiling};
        if (ledger.propose(run_, action) != "proposed")
            throw std::runtime_error("export unavailable");
        bool recovered = false;
        if (!permitted) {
            ledger.revoke(run_, action.id);
        } else {
            if (ledger.approve(run_, action) != "reserved")
                throw std::runtime_error("export not reserved");
            const auto version = ledger.claim(run_, action.id);
            const auto state = ledger.execute(run_, action.id, version, provider);
            if (state == "uncertain")
                recovered = ledger.reconcile(run_, action.id, provider) == "settled";
        }
        const auto account = Json::parse(ledger.account(run_));
        const auto& row = account.at("actions").at(0);
        if (row.at("state") != "uncertain")
            runtime_.close(run_);
        return {{"call_id", row.at("call_id")}, {"scope", row.at("scope")},
                {"state", row.at("state")}, {"calls", provider.calls}, {"recovered", recovered},
                {"receipt", row.value("receipt", "")}, {"reason", row.value("reason", "")},
                {"budget", r.budget}, {"ceiling", r.ceiling}, {"spent", account.at("spent")},
                {"held", account.at("held")}, {"available", account.at("available")}};
    }

private:
    Runtime& runtime_;
    const std::string& run_;
    const std::filesystem::path& target_;
    std::int64_t clock_ = 0;
    std::map<std::string, std::int64_t> cursors_;
};

} // namespace

std::string run_study(Runtime& runtime, const Strategy& strategy, const std::string& manifest,
                      std::int64_t seed, const std::string& run,
                      const std::filesystem::path& approved_directory) {
    Live live{runtime, run, approved_directory};
    return study::evaluate(live, strategy, manifest, seed, run, !approved_directory.empty()).dump();
}

} // namespace loom::swarm
