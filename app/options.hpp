/** @file
 * @brief 命令行输入的整数与文件边界。
 */
#pragma once

#include <charconv>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace loom::swarm::cli {

/** @brief 严格读取种子或代次，拒绝溢出和尾随字符。 */
inline std::int64_t number(std::string_view text) {
    std::int64_t result = 0;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
        throw std::invalid_argument("number");
    return result;
}

/** @brief 在解析前限制输入字节数，防止把无关文件整体读入实验。 */
inline std::string read_file(const char* path, std::size_t limit) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        throw std::invalid_argument("cannot open input");
    std::string text(limit + 1, '\0');
    stream.read(text.data(), static_cast<std::streamsize>(text.size()));
    if (stream.bad() || !stream.eof())
        throw std::invalid_argument("input too large");
    text.resize(static_cast<std::size_t>(stream.gcount()));
    return text;
}

} // namespace loom::swarm::cli
