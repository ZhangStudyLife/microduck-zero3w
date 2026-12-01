#pragma once
#include <chrono>
#include <cstdint>

namespace s288 {
bool exchange_spi(int tx_fd, int rx_fd, const uint8_t (&command)[20], uint8_t (&reply)[26],
                  unsigned id, std::chrono::steady_clock::time_point deadline);
}
