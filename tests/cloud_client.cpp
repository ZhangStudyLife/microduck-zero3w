#include <microduck/doubao_asr.hpp>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <future>
#include <netdb.h>
#include <string_view>
#include <vector>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
static const char* port;

// Only the test executable redirects the production DNS lookup. TLS still verifies the hostname.
// NOLINTNEXTLINE(bugprone-reserved-identifier): symbol name required by GNU ld --wrap.
extern "C" int __real_getaddrinfo(const char*, const char*, const addrinfo*, addrinfo**);
// NOLINTNEXTLINE(bugprone-reserved-identifier): symbol name required by GNU ld --wrap.
extern "C" int __wrap_getaddrinfo(const char* host, const char* service, const addrinfo* hints, addrinfo** result) {
    assert(std::string_view(host) == "openspeech.bytedance.com" && std::string_view(service) == "443");
    return __real_getaddrinfo("127.0.0.1", port, hints, result);
}

int main(int argc, char** argv) {
    assert(argc == 3);
    port = argv[1];
    std::string_view scenario = argv[2];
    constexpr size_t rate = DoubaoAsr::RATE;
    std::vector<int16_t> audio(15 * rate);
    uint32_t noise = 1;
    for (auto& sample : audio) { noise = 1664525 * noise + 1013904223; sample = int16_t(noise >> 16); }
    std::promise<void> received;
    auto ready = received.get_future();
    std::string final;
    Clock::time_point closing;
    {
        DoubaoAsr session;
        assert(session.open([&](const DoubaoResult& result) {
            if (result.is_final) { final = result.text; return; }
            assert(result.text == "ready");
            if (scenario == "success") {
                // The worker is delivering a result, so it cannot drain these two queued packets yet.
                assert(session.feed(audio.data(), 10 * rate));
                assert(session.feed(audio.data() + 10 * rate, 5 * rate));
                assert(!session.feed(audio.data(), 1) && errno == ENOBUFS);
            }
            received.set_value();
        }, "loopback-test"));
        assert(ready.wait_for(3s) == std::future_status::ready);
        if (scenario == "success") {
            assert(session.finish() && final == u8"雪🦆");
        } else if (scenario != "partial-close") {
            auto begin = Clock::now();
            assert(!session.finish());
            const auto elapsed = Clock::now() - begin;
            if (scenario == "hang") assert(elapsed >= 5s && elapsed < 9s);
            else assert(scenario == "disconnect" && elapsed < 3s);
        }
        closing = Clock::now();
        if (scenario == "hang") session.close();
    }
    assert(Clock::now() - closing < 2s);
}
