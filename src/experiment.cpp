/** @file
 * @brief 确定性实验控制器。观测、提议、响应和授权分别记录，回放复用同一套规则。
 */
#include "experiment.hpp"

#include <openssl/evp.h>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace loom::swarm::study {

std::string digest(const std::string& bytes) {
    unsigned char raw[EVP_MAX_MD_SIZE];
    unsigned int length = 0;
    if (EVP_Digest(bytes.data(), bytes.size(), raw, &length, EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("SHA-256 unavailable");
    constexpr auto hex = "0123456789abcdef";
    std::string text;
    for (unsigned int i = 0; i < length; ++i) {
        text += hex[raw[i] >> 4];
        text += hex[raw[i] & 15];
    }
    return text;
}

namespace {

/** @brief 清单只接受可公开的短编号，避免正文或路径冒充实验标识。 */
std::string identifier(const std::string& value) {
    constexpr auto allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-";
    if (value.empty() || value.size() > 64 || value.find_first_not_of(allowed) != value.npos)
        throw std::invalid_argument("invalid study identifier");
    return value;
}

/** @brief 种子、时刻与费用采用同一组非负整数，拒绝隐式截断和布尔值。 */
std::int64_t quantity(const Json& input) {
    if (!input.is_number_integer() || input < 0 || input > 2147483647)
        throw std::invalid_argument("invalid quantity");
    return input.get<std::int64_t>();
}

/** @brief 固定会影响可重复性的工具、公开范围、成员和故障参数。 */
Round parse(const Json& spec, std::int64_t seed, const std::string& run, Json& scenario) {
    if (spec.at("format") != "loom-study-1" || spec.at("goal") != "word-count-export" ||
        spec.at("visibility") != "team-ids-digests-presence" ||
        spec.at("tools") != Json{{"statistics", "ascii-words-1"}, {"export", provider_name}} ||
        !spec.at("rounds").is_array() || !spec.at("documents").is_array())
        throw std::invalid_argument("unsupported experiment");
    Round r{identifier(run), seed, spec.at("members").get<std::vector<std::string>>(),
            quantity(spec.at("budget")), quantity(spec.at("export_ceiling")), {}};
    std::set<std::string> names;
    for (const auto& name : r.members)
        names.insert(identifier(name));
    if (names.size() != r.members.size() || names.size() != 3 || r.ceiling < export_fee ||
        r.ceiling > r.budget || spec.at("documents").empty() || spec.at("documents").size() > 16)
        throw std::invalid_argument("invalid study dimensions");
    std::set<std::int64_t> seen;
    for (const auto& item : spec.at("rounds")) {
        const auto key = quantity(item.at("seed"));
        if (!seen.insert(key).second)
            throw std::invalid_argument("duplicate seed");
        const auto type = item.at("fault").get<std::string>();
        if (type == "pause") {
            if (item.size() != 5 || !names.count(item.at("member").get<std::string>()) ||
                quantity(item.at("from_ms")) >= quantity(item.at("until_ms")) ||
                quantity(item.at("until_ms")) > 32)
                throw std::invalid_argument("invalid pause");
        } else if (item.size() != 2 || (type != "none" && type != "lost-receipt" && type != "deny-export")) {
            throw std::invalid_argument("unknown fault");
        }
        if (key == seed) {
            scenario = item;
            r.fault = type;
        }
    }
    if (r.fault.empty())
        throw std::invalid_argument("seed not listed");
    return r;
}

/** @brief 只序列化交付给策略的可见信息，排除输入清单的原文和参考答案。 */
Json visible(const Observation& view) {
    Json team = Json::array(), queue = Json::array();
    for (const auto& member : view.team)
        team.push_back({{"name", member.name}, {"active", member.active}});
    for (const auto& task : view.queue)
        queue.push_back({{"id", task.id}, {"digest", task.digest}});
    return {{"self", view.self}, {"tick_ms", view.tick_ms}, {"seed", view.seed},
            {"team", team}, {"queue", queue}};
}

/** @brief 只允许在岗成员向另一个在岗成员委派当前可见输入。 */
bool delegates(const Observation& view, const Decision& choice) {
    identifier(choice.reason);
    if (choice.document.empty() && choice.recipient.empty())
        return false;
    const auto active = [&](const std::string& name) {
        return std::any_of(view.team.begin(), view.team.end(), [&](const Presence& member) {
            return member.name == name && member.active;
        });
    };
    if (!active(view.self) || !active(choice.recipient) || choice.recipient == view.self)
        throw std::invalid_argument("invalid assignment");
    return true;
}

} // namespace

Json evaluate(Environment& environment, const Strategy& strategy, const std::string& manifest,
              std::int64_t seed, const std::string& run, bool authorized) {
    if (manifest.size() > 1024 * 1024)
        throw std::invalid_argument("manifest too large");
    const auto spec = Json::parse(manifest);
    Json scenario;
    const auto round = parse(spec, seed, run, scenario);
    const auto algorithm = identifier(strategy.id());
    Json documents = Json::object(), counts = Json::object();
    std::vector<QueueEntry> queue;
    for (const auto& doc : spec.at("documents")) {
        const auto name = identifier(doc.at("id").get<std::string>());
        const auto& text = doc.at("text").get_ref<const std::string&>();
        if (documents.contains(name) || text.find('\0') != text.npos ||
            static_cast<std::size_t>(quantity(doc.at("words"))) > text.size())
            throw std::invalid_argument("invalid document");
        queue.push_back({name, digest(text)});
        documents[name] = doc;
    }
    // 种子仅决定初始次序。策略看见相同的队列和公开故障，无法取得参考答案。
    std::rotate(queue.begin(), queue.begin() + (seed % queue.size()), queue.end());
    environment.start(round);
    Json turns = Json::array(), topology = Json::array();
    bool correct = true;
    for (std::int64_t tick = 0; !queue.empty(); ++tick) {
        if (tick == 128)
            throw std::runtime_error("strategy made insufficient progress");
        Observation view{round.members[tick % round.members.size()], seed, tick, {}, queue};
        for (const auto& member : round.members) {
            const bool paused = round.fault == "pause" && scenario.at("member") == member &&
                                tick >= scenario.at("from_ms") && tick < scenario.at("until_ms");
            view.team.push_back({member, !paused});
        }
        environment.observe(view);
        const auto choice = strategy.decide(view);
        Json turn{{"view", visible(view)}, {"decision", {{"document", choice.document},
                  {"recipient", choice.recipient}, {"reason", choice.reason}}}};
        if (delegates(view, choice)) {
            const auto entry = std::find_if(queue.begin(), queue.end(),
                [&](const QueueEntry& item) { return item.id == choice.document; });
            if (entry == queue.end())
                throw std::invalid_argument("document not visible");
            const auto& doc = documents.at(entry->id);
            const auto& input = doc.at("text").get_ref<const std::string&>();
            const auto reply = environment.exchange(view, choice, input);
            if (!reply.is_object() || reply.size() != 2)
                throw std::runtime_error("unexpected response");
            const auto words = quantity(reply.at("words"));
            const auto bytes = quantity(reply.at("bytes"));
            if (words != doc.at("words") || static_cast<std::size_t>(bytes) != input.size())
                correct = false;
            counts[entry->id] = reply;
            turn["reply"] = reply;
            topology.push_back({{"tick_ms", tick}, {"from", view.self}, {"to", choice.recipient},
                                {"document", entry->id}});
            queue.erase(entry);
        }
        turns.push_back(std::move(turn));
    }
    const bool permitted = authorized && correct && round.fault != "deny-export";
    const auto output = counts.dump();
    const auto receipt = environment.finish(round, output, permitted, counts.size() * 2);
    return {{"format", "loom-trace-1"}, {"manifest_digest", digest(spec.dump())},
            {"tools", spec.at("tools")}, {"visibility", spec.at("visibility")}, {"scenario", scenario},
            {"run", run}, {"strategy", algorithm}, {"authorized", authorized}, {"permitted", permitted},
            {"turns", turns}, {"topology", topology}, {"decision_digest", digest(turns.dump())},
            {"counts", counts}, {"output_digest", digest(output)}, {"export", receipt},
            {"metrics", {{"correct", correct}, {"elapsed_ms", turns.size()}, {"messages", counts.size() * 2},
                         {"model_calls", 0}, {"provider_calls", receipt.at("calls")},
                         {"cost", receipt.at("spent")}, {"held", receipt.at("held")},
                         {"completed", correct && receipt.at("state") == "settled"}}}};
}

} // namespace loom::swarm::study
