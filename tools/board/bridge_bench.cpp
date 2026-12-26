// Standalone acceptance tool. Build against the installed MicroDuck C++ SDK.
// Nothing powers up unless both the profile and its acknowledgement are supplied.
#include <microduck/bridge.hpp>
#include <array>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace microduck::bridge;
using namespace std::chrono;
using Clock = steady_clock;
using Time = Clock::time_point;
using std::string_view;
volatile std::sig_atomic_t interrupted = 0;
void request_stop(int) {
    interrupted = 1;
}
void check(bool ok, const char* what) {
    if (!ok)
        throw std::runtime_error(what);
}
auto delta(Time end, Time begin) {
    return duration_cast<nanoseconds>(end - begin).count();
}
struct Pace {
    nanoseconds interval;
    Time start = Clock::now(), due = start;
    unsigned skipped = 0;
    explicit Pace(int hz) : interval(1000000000 / hz) {}
    Time wait() {
        std::this_thread::sleep_until(due);
        check(!interrupted, "interrupted");
        auto now = Clock::now();
        if (now >= due + interval) {
            auto missed = (now - due) / interval;
            skipped += missed;
            due += missed * interval;
        }
        due += interval;
        return now;
    }
};
void summary(Client& c, const Report& before, unsigned skipped) {
    auto after = c.status();
    auto& a = after.counters;
    auto& b = before.counters;
    const auto& s = after.status;
    auto& r = before.status;
    std::fprintf(stderr,
                 "skipped=%u frames=%u gaps=%u crc=%u recovered=%u rx_overruns=%u frame_errors=%u "
                 "buffer_overruns=%u samples=%u missed=%u dma_errors=%u drops=%u power=%u fault=%u\n",
                 skipped, a.frames - b.frames, a.gaps - b.gaps, a.crc_errors - b.crc_errors,
                 a.recovered - b.recovered, a.host_overruns - b.host_overruns,
                 a.host_frame_errors - b.host_frame_errors, a.buffer_overruns - b.buffer_overruns,
                 s.samples - r.samples, s.missed - r.missed, s.dma_errors - r.dma_errors,
                 s.tx_dropped - r.tx_dropped, after.diagnostics.powered, s.fault);
}
int stream_test(Client& c, unsigned seconds) {
    check(seconds && seconds <= 300, "use 1..300 s");
    auto before = c.status();
    Stream feed;
    std::vector<Observation> frames;
    frames.reserve(101 * seconds);
    Observation value;
    const auto end = Clock::now() + std::chrono::seconds(seconds);
    while (Clock::now() < end && !interrupted) {
        check(feed.read(value, 100ms) && value.imu.valid(), "no valid stream frame");
        frames.push_back(value);
    }
    std::puts("sequence,board_us,host_rx_ns,delivery_us");
    unsigned gaps = 0;
    uint32_t prev = 0;
    for (const auto& v : frames) {
        if (prev && v.imu.sample != prev + 1)
            ++gaps;
        prev = v.imu.sample;
        std::printf("%u,%u,%lld,%u\n", v.imu.sample, v.imu.time_us, static_cast<long long>(v.received_ns),
                    v.delivery_us);
    }
    summary(c, before, 0);
    std::fprintf(stderr, "received=%zu seq_gaps=%u\n", frames.size(), gaps);
    return gaps != 0;
}
int imu_test(Client& c, unsigned hz, unsigned seconds) {
    check((hz == 50 || hz == 100) && seconds <= 300 && seconds, "use 50 or 100 Hz and 1..300 s");
    auto original = c.status();
    check(!original.diagnostics.powered, "motor power enabled");
    struct Row {
        long long tx, rx;
        uint32_t sample, age, flags, valid;
        Client::Timing latency;
    };
    std::vector<Row> rows;
    rows.reserve(hz * seconds);
    unsigned lost = 0, stale = 0, invalid = 0;
    auto prev = original.status.rate;
    c.control(Setting::rate, hz);
    try {
        for (unsigned n = 0; n < 12; ++n)
            c.sample();
        auto before = c.status();
        Pace pace(hz);
        while (pace.due < pace.start + std::chrono::seconds(seconds)) {
            auto tx = pace.wait();
            try {
                auto s = c.sample();
                auto rx = Clock::now();
                if (!rows.empty() && int32_t(s.sample - rows.back().sample) <= 0)
                    ++stale;
                if (!s.valid() || !(s.flags & 2))
                    ++invalid;
                rows.push_back({delta(tx, pace.start), delta(rx, pace.start), s.sample, s.age_us, s.flags,
                                s.valid(), c.timing()});
            } catch (const std::exception& e) {
                if (++lost > 4)
                    throw;
                std::fprintf(stderr, "IMU request failed: %s\n", e.what());
            }
        }
        summary(c, before, pace.skipped);
    } catch (...) {
        if (hz != prev)
            c.control(Setting::rate, prev);
        throw;
    }
    if (hz != prev)
        c.control(Setting::rate, prev);
    std::puts("host_tx_ns,host_rx_ns,sample,age_us,flags,valid,dispatch_us,service_us,return_us");
    for (auto& r : rows)
        std::printf("%lld,%lld,%u,%u,%u,%u,%u,%u,%u\n", r.tx, r.rx, r.sample, r.age, r.flags, r.valid,
                    r.latency.dispatch_us, r.latency.service_us, r.latency.return_us);
    std::fprintf(stderr, "received=%zu lost=%u stale=%u invalid=%u\n", rows.size(), lost, stale, invalid);
    return lost || stale || invalid;
}

constexpr double pi = 3.14159265358979323846, rad = pi / 180;
constexpr Axis axes[] = {{1, 10}, {1, 11}};
const Joint& checked(const Group& g, int i) {
    auto j = g.find(axes[i]);
    check(g.powered && g.count == 2 && j && j->healthy() && j->voltage >= 9 && j->voltage <= 13,
          "need fresh healthy bus 1 IDs 10 and 11 only");
    return *j;
}
struct Row {
    unsigned k, id, sequence, board_rx, board_tx, board_end, rtt, age, sample, retry;
    long long tx, rx;
    double ref, rotor, out, absolute, velocity, voltage;
};
int joint_test(Client& c, string_view mode) {
    const bool step = mode == "step", sine = mode == "sine";
    const int hz = step ? 400 : 100, count = step ? 3360 : sine ? 850 : 180;
    std::vector<Row> rows;
    rows.reserve(2 * count);
    auto group = c.begin(18);
    unsigned skips = 0;
    try {
        for (int i = 0; i < 2; i++)
            checked(group, i);
        auto raw = c.motors();
        for (int i = 0; i < 2; i++) {
            auto j = raw.find(axes[i]);
            check(j && j->shell_c < 43 && j->winding_c < 48 && !j->warning && !j->errors,
                  "temperature or motor warning");
            std::fprintf(stderr, "ID %u start=%g deg T=%d/%u C\n", +j->axis.id, j->output_deg, +j->shell_c,
                         +j->winding_c);
        }
        for (int n = 0; n < 40; ++n) {
            group = c.drive(nullptr, 0, false);
            std::this_thread::sleep_for(2ms);
        }
        std::array<double, 2> origin{}, last{}, unwrapped{};
        for (int i = 0; i < 2; ++i) {
            auto j = checked(group, i);
            check(std::abs(j.velocity) < .12, "motion at startup");
            origin[i] = j.q;
            last[i] = j.output_deg;
        }
        auto before = c.status();
        Pace pace(hz);
        for (int n = 0; n < count; ++n) {
            auto now = pace.wait();
            const double t = duration<double>(now - pace.start).count();
            double deg = 0, speed = 0;
            if (step && n >= 160) {
                constexpr int levels[] = {8, 0, -8, 0};
                deg = levels[((n - 160) / 200) % 4];
            }
            if (sine && t > 0 && t < 8) {
                deg = 8 * std::sin(2 * pi * t);
                speed = 16 * pi * std::cos(2 * pi * t);
            }
            Target goals[2]{};
            for (int i = 0; i < 2; ++i) {
                const auto sign = i ? -1. : 1.;
                goals[i] = {axes[i],
                            origin[i] + sign * deg * rad,
                            45 * gear_ratio * gear_ratio / 1280000,
                            132 * gear_ratio * gear_ratio / 128000000,
                            sign * speed * rad,
                            0.};
            }
            auto tx = Clock::now();
            auto g = c.drive(goals, (step || sine) ? 2 : 0, !step);
            auto rx = Clock::now();
            if (!step)
                check(g.imu.valid(), "no valid combined IMU");
            for (int i = 0; i < 2; i++) {
                auto j = checked(g, i);
                const auto diff = std::remainder(j.output_deg - last[i], 360.);
                unwrapped[i] += diff;
                last[i] = j.output_deg;
                const double rotor = (j.q - origin[i]) / rad, ref = i ? -deg : deg;
                check(std::abs(diff) < 25 && std::abs(rotor - ref) < 20 &&
                          std::abs(unwrapped[i] - rotor) < 18 && std::abs(j.velocity) < 7.5,
                      "unexpected excursion");
                rows.push_back({unsigned(n), j.axis.id, g.sequence, g.accepted_us, g.sent_us, g.time_us,
                                g.roundtrip_us, g.imu.age_us, g.imu.sample, g.retried, delta(tx, pace.start),
                                delta(rx, pace.start), ref, rotor, unwrapped[i], j.output_deg, j.velocity,
                                j.voltage});
            }
        }
        skips = pace.skipped;
        c.stop();
        summary(c, before, skips);
    } catch (...) {
        try {
            c.stop();
        } catch (...) {
        }
        throw;
    }
    check(!c.version().powered(), "motor power still on");
    std::puts(
        "k,id,sequence,board_rx_us,board_tx_us,board_end_us,rtt_us,imu_age_us,imu_sample,receipt_retried,"
        "host_tx_ns,host_rx_ns,ref_deg,rotor_deg,output_deg,absolute_deg,velocity_rad_s,voltage");
    for (auto& r : rows)
        std::printf("%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%lld,%lld,%.8f,%.8f,%.8f,%.8f,%.6f,%.3f\n", r.k, r.id,
                    r.sequence, r.board_rx, r.board_tx, r.board_end, r.rtt, r.age, r.sample, r.retry, r.tx,
                    r.rx, r.ref, r.rotor, r.out, r.absolute, r.velocity, r.voltage);
    std::fprintf(stderr, "groups=%zu skipped=%u\n", rows.size() / 2, skips);
    return 0;
}
} // namespace
int main(int argc, char** argv) {
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    try {
        string_view op = argc > 1 ? argv[1] : "";
        Client c;
        auto v = c.version();
        check(v.confirmed && !v.powered() && (v.flags & 5) == 1 && v.baud == 3000000,
              "require a confirmed, healthy idle MDB1 at 3 Mbps");
        std::fprintf(stderr, "revision=%08x generation=%u\n", v.revision, v.generation);
        if (argc == 3 && op == "stream")
            return stream_test(c, std::stoul(argv[2]));
        if (argc == 4 && op == "imu")
            return imu_test(c, std::stoul(argv[2]), std::stoul(argv[3]));
        if (argc == 3 && op == "zero" && string_view(argv[2]) == "--power")
            return joint_test(c, op);
        if (argc == 3 && (op == "step" || op == "sine") && string_view(argv[2]) == "--unloaded-10-11")
            return joint_test(c, op);
        std::fprintf(stderr, "usage: bridge-bench stream SECONDS | imu 50|100 SECONDS | zero --power | "
                             "step|sine --unloaded-10-11\n");
        return 2;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
