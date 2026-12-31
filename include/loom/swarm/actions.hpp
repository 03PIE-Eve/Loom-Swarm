/** @file
 * @brief 可信控制端的动作接口。策略只能提出建议，提供方只接收已获批准的调用。
 */
#pragma once

#include <loom/swarm/runtime.hpp>

namespace loom::swarm {

/** @brief 运行内不可变的授权对象。单位和提供方版本由实验固定。 */
struct Action {
    std::string id;
    Address actor;
    std::string provider;
    std::string scope;
    std::string input;
    std::int64_t limit;
};

/** @brief 提供方已确认的终态。引用是公开的短编号，不得包含凭据或正文。 */
struct Receipt {
    std::string call_id;
    std::string reference;
    bool applied;
    std::optional<std::int64_t> cost;
};

/**
 * @brief 按逻辑调用号接受或查询动作。没有确定结果时返回空值。
 *
 * 提供方执行自己的权限检查。查询不能产生外部写入。执行期间不持有运行锁，
 * 实现须自行限制时长。相同提供方标识在一个实验中指向同一账簿。
 */
class Provider {
public:
    /** @brief 由具体提供方释放其连接和外部资源。 */
    virtual ~Provider() = default;
    /** @brief 返回与申请绑定的稳定提供方标识。 */
    virtual std::string name() const = 0;
    /** @brief 依据已固定的授权对象执行，不能切换调用编号或扩大作用域。 */
    virtual std::optional<Receipt> invoke(const std::string& call_id, const Action& action) = 0;
    /** @brief 只查询已知事实。未命中不能作为重发依据。 */
    virtual std::optional<Receipt> lookup(const std::string& call_id) = 0;
};

/** @brief 借用同线程 Runtime 的连接。控制端负责保证运行时比账本存活更久。 */
class ActionLedger final {
public:
    /** @brief 绑定到一个已打开的实验库。 */
    explicit ActionLedger(Runtime& runtime) : runtime_(runtime) {}

    /** @brief 原样申请可重复，替换同一编号的任何授权字段返回 conflict。 */
    std::string propose(const std::string& run, const Action& action);
    /** @brief 按完整申请核对授权和可用预算，仅成功时占用一次上限。 */
    std::string approve(const std::string& run, const Action& action);
    /** @brief 取消尚未派发的动作并释放预留。派发后返回 false。 */
    bool cancel(const std::string& run, const std::string& id);
    /** @brief 撤回尚未执行的许可，已领取的版本一并失效。 */
    bool revoke(const std::string& run, const std::string& id);

    /**
     * @brief 领取已批准动作。指定上次领取版本时只允许交接仍未派发的同一版本。
     * @return 新的正版本号，零表示没有领取。
     */
    std::int64_t claim(const std::string& run, const std::string& id, std::int64_t previous = 0);
    /** @brief 复核领取版本及提供方，提交派发标记后在事务外调用，按回执结算。 */
    std::string execute(const std::string& run, const std::string& id,
                        std::int64_t version, Provider& provider);
    /** @brief 只按原调用号查询并补记确定的回执，绝不重发。 */
    std::string reconcile(const std::string& run, const std::string& id, Provider& provider);

    /** @brief 返回同一快照下的操作员 JSON 账目，不返回动作输入。 */
    std::string account(const std::string& run);

private:
    Runtime& runtime_;
};

} // namespace loom::swarm
