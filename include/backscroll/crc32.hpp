#pragma once

#include <cstdint>
#include <string_view>

namespace backscroll {

// IEEE CRC-32. Used on the write-ahead log and on every on-disk block.
uint32_t crc32(std::string_view data);

}  // namespace backscroll
