#include "backscroll/crc32.hpp"

#include <array>

namespace backscroll {

uint32_t crc32(std::string_view data) {
  static const auto table = [] {
    std::array<uint32_t, 256> built{};
    for (uint32_t i = 0; i < built.size(); ++i) {
      uint32_t crc = i;
      for (int bit = 0; bit < 8; ++bit) {
        if ((crc & 1u) != 0) {
          crc = 0xEDB88320u ^ (crc >> 1);
        } else {
          crc >>= 1;
        }
      }
      built[i] = crc;
    }
    return built;
  }();

  uint32_t crc = 0xFFFFFFFFu;
  for (unsigned char byte : data) {
    crc = table[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
  }
  return crc ^ 0xFFFFFFFFu;
}

}  // namespace backscroll
