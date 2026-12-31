/** @file
 * @brief 独立研究运行时的事务信箱与操作员观察接口。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace loom::swarm {

/** @brief 运行内的成员地址，重建后必须重新获取代次。 */
struct Address {
    std::string name;
    std::int64_t generation;
};

/**
 * @brief 每个实例独占一个 PostgreSQL 连接，同一实例仅供单线程使用。
 *
 * 并发执行者各持一个实例。每个写操作是一次短事务。异常中断且提交结果
 * 不明时使用原运行和原消息号核对、重投，不可换号。身份和原文均为 UTF-8。
 */
class Runtime final {
public:
    /// 单个统计请求的最大 UTF-8 字节数。
    static constexpr std::size_t max_document_bytes = 1024 * 1024;

    /** @brief 采用 libpq 连接参数，留空时读取标准 PG 环境变量。 */
    explicit Runtime(const std::string& connection = {});
    /** @brief 释放本实例连接，保留服务器上已提交的运行。 */
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    /** @brief 显式安装或核对本仓模式，绝不清空或接管外部模式。 */
    static void initialize(const std::string& connection = {});
    /** @brief 建立独立运行。运行号不能重用，种子仅作为实验输入。 */
    void create(const std::string& run, std::int64_t seed);
    /** @brief 注册 coordinator 或 counter，初代为 1。 */
    void join(const std::string& run, const std::string& name, const std::string& role);
    /** @brief 只重建指定的当前代，保留已经提交的私有计数。 */
    std::int64_t rebuild(const std::string& run, const Address& current);

    /**
     * @brief 登记一份统计请求。运行内重用编号时仅接受完全相同的投递。
     * @return 轨迹中的判定名。相同编号配不同内容为 conflict，不覆盖原件。
     */
    std::string submit(const std::string& run, const std::string& id, const Address& from,
                       const Address& to, const std::string& document);

    /**
     * @brief 从信箱领取指定输入，消费、改状态与登记回复一次提交。
     * @return 本次判定。请求成功时回复号为原编号加上 :reply。
     */
    std::string deliver(const std::string& run, const std::string& id);

    /** @brief 由可信控制端为请求的当前参与者授权。重复授权返回仍有效的引用号。 */
    std::int64_t grant(const std::string& run, const Address& member, const std::string& request);
    /** @brief 仅撤销匹配的旧引用，迟到撤销不影响重新授予的权限。 */
    bool revoke(const std::string& run, const Address& member, const std::string& request,
                std::int64_t reference);
    /** @brief 以授权号和完整地址取回原文。越权、重建或撤权后查询失败。 */
    std::string read(const std::string& run, const Address& member, const std::string& request,
                     std::int64_t reference);
    /** @brief 只读本代成员快照和游标之后最多 64 条获准事件，重复查询不确认或消费事件。 */
    std::string observe(const std::string& run, const Address& member, std::int64_t after,
                        std::int64_t limit = 64);

    /** @brief 返回同一快照下的操作员 JSON 报告，含因果轨迹和已接收结果，不含原文。 */
    std::string report(const std::string& run);

private:
    /** @brief 仅实现单元持有数据库驱动和连接。 */
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace loom::swarm
