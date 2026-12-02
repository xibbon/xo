#include "framing.hpp"

namespace xo {

std::string encode_frame(std::string_view body) {
    const auto size = static_cast<std::uint32_t>(body.size());
    std::string out;
    out.reserve(body.size() + 4);
    out.push_back(static_cast<char>(size & 0xff));
    out.push_back(static_cast<char>((size >> 8) & 0xff));
    out.push_back(static_cast<char>((size >> 16) & 0xff));
    out.push_back(static_cast<char>((size >> 24) & 0xff));
    out.append(body);
    return out;
}

std::optional<std::string> FrameReader::next() {
    if (failed_ || buffer_.size() < 4)
        return std::nullopt;
    const auto *p = reinterpret_cast<const unsigned char *>(buffer_.data());
    const std::uint32_t size = static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
                               (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
    if (size > max_size_) {
        failed_ = true;
        return std::nullopt;
    }
    if (buffer_.size() < 4u + size)
        return std::nullopt;
    std::string body = buffer_.substr(4, size);
    buffer_.erase(0, 4u + size);
    return body;
}

} // namespace xo
