/** @file
 * @brief 运行仓储的私有驱动、事务排序及事件操作。此头文件不对消费者安装。
 */
#pragma once

#include <loom/swarm/runtime.hpp>
#include <pqxx/pqxx>
#include <initializer_list>
#include <string_view>

namespace loom::swarm {

/** @brief 隐藏驱动类型，连接随所属实例释放。 */
struct Runtime::Impl {
    pqxx::connection db;

    /** @brief 固定编码和名称解析顺序，仅在显式初始化时允许首次建表。 */
    explicit Impl(const std::string& connection, bool install);
};

/** @brief 在交给 libpq 的文本参数前拒绝内嵌零字节，防止身份或正文被截断。 */
void check_text(std::initializer_list<std::string_view> values);

/** @brief 同一运行先锁运行行，再读取相关成员和消息，避免在过期快照上判断。 */
void lock_run(pqxx::work& tx, const std::string& run);

/** @brief 将动作号和当次领取版本写入运行轨迹，事件不含动作输入。 */
void action_event(pqxx::work& tx, const std::string& run, const std::string& id,
                  const std::string& decision);

/** @brief 在成员换代、退役或关闭时终止未派发的动作。空成员表示整个运行。 */
void cancel_pending(pqxx::work& tx, const std::string& run, const std::string& member = {});

/** @brief 按同一事务内的实际成员版本记录判定，返回本运行内的顺序号。 */
std::int64_t record(pqxx::work& tx, const std::string& run, const std::string& outcome,
                    const std::string& actor = {}, const std::string& message = {},
                    const std::string& attempt = {});

} // namespace loom::swarm
