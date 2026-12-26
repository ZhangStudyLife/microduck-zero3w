#pragma once
#include "wire.hpp"
#include <type_traits>
namespace microduck::bridge::wire {
constexpr uint32_t abi = 0x3143424d; // MBC1, local little-endian ARM64 / amd64
enum Operation : uint32_t {
    Version = 1,
    Baud,
    Read,
    Control,
    Latest,
    Parameters,
    Motors,
    Begin,
    First,
    Drive,
    Stop,
    Upgrade
};
struct Request {
    uint32_t magic = abi, serial = 0, op = 0, value = 0;
    int64_t deadline_ns = 0;
    uint32_t count = 0, reserved = 0;
    std::array<Target, max_axes> targets{};
};
struct Response {
    uint32_t magic = abi, serial = 0, error = 0, progress = 0, written = 0, total = 0;
    int64_t received_ns = 0, sent_ns = 0;
    Group group{};
    char explanation[144]{};
    Identity identity{};
    Report report{};
    Calibration parameters{};
};
// Hot messages carry only the actual endpoints. The fixed metadata lives
// after Group in cold replies. Length is checked independently on both ends.
inline std::size_t request_size(const Request& q) {
    return offsetof(Request, targets) + sizeof(Target) * q.count;
}
inline std::size_t response_size(uint32_t op, const Response& r) {
    if (!r.error && (op == Latest || op == Drive || op == First || op == Motors))
        return offsetof(Response, group) + offsetof(Group, joints) + sizeof(Joint) * r.group.count;
    return sizeof(Response);
}
static_assert(std::is_standard_layout_v<Request> && std::is_standard_layout_v<Response>);
static_assert(std::is_trivially_copyable_v<Request> && std::is_trivially_copyable_v<Response>);
bool wait_fd(int fd, short events, Time end);
void send_request(int fd, const Request&, int image);
int receive_request(int fd, Request&);
} // namespace microduck::bridge::wire
