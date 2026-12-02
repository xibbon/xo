// Length-prefixed frames: a 4-byte little-endian length, then a UTF-8 JSON body.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "protocol.hpp"

namespace xo {

std::string encode_frame(std::string_view body);

/// Collects bytes from a stream and returns complete frame bodies.
class FrameReader {
public:
    explicit FrameReader(std::uint32_t max_size = kMaxFrameSize) : max_size_(max_size) {}

    void feed(const char *data, std::size_t size) { buffer_.append(data, size); }

    /// Returns the next complete body, or nothing when more bytes are needed.
    /// After a frame larger than the limit, failed() is true and no more
    /// frames are returned.
    std::optional<std::string> next();

    void set_max_size(std::uint32_t max_size) { max_size_ = max_size; }
    bool failed() const { return failed_; }
    std::size_t buffered() const { return buffer_.size(); }

private:
    std::uint32_t max_size_;
    std::string buffer_;
    bool failed_ = false;
};

} // namespace xo
