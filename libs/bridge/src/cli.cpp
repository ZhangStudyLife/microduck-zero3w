#include <microduck/bridge.hpp>
#include <charconv>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
using namespace microduck::bridge;
using std::cout;
using std::string_view;
constexpr char help[] =
    "bridgectl version | status | sample | motors | calibration | stop\n"
    "bridgectl baud BPS | rate 50|100 | tilt 0|1 | gap TENS_OF_US\n"
    "bridgectl calibrate gyro|accel|capture|solve|cancel | save-cal | recover-imu | reboot\n"
    "bridgectl scan --power   (zero torque, reads all three buses then turns power off)\n"
    "bridgectl upgrade FILE.ota.zip --apply [--recovery] [--allow-no-imu]\n";
unsigned number(string_view s) {
    unsigned i{};
    auto end = s.data() + s.size();
    auto r = std::from_chars(s.data(), end, i);
    if (r.ptr != end || r.ec != std::errc{})
        throw std::invalid_argument("expected unsigned integer");
    return i;
}
template <class T> void list(const T& values) {
    cout << '[';
    bool first = true;
    for (auto v : values) {
        if (!first)
            cout << ',';
        cout << v;
        first = false;
    }
    cout << ']';
}
void version(const Identity& id) {
    auto v = id.firmware;
    cout << "{\"board\":\"MDB1\",\"firmware\":\"" << (v >> 16) << '.' << ((v >> 8) & 255) << '.' << (v & 255)
         << "\",\"revision\":\"" << std::hex << std::setw(8) << std::setfill('0') << id.revision << std::dec
         << "\",\"protocol\":\"" << (id.protocol >> 16) << '.' << (id.protocol & 65535)
         << "\",\"baud\":" << id.baud << ",\"slot\":\""
         << (id.slot == 0x08003000   ? "A"
             : id.slot == 0x08011000 ? "B"
                                     : "?")
         << "\",\"generation\":" << id.generation << ",\"size\":" << id.size << ",\"crc32\":" << id.crc32
         << ",\"confirmed\":" << id.confirmed << ",\"power\":" << id.powered() << ",\"flags\":" << id.flags
         << ",\"time_us\":" << id.time_us << ",\"rates\":";
    list(id.supported);
    cout << "}\n";
}
void motors(const Group& g) {
    cout << "{\"cached\":true,\"power\":" << g.powered << ",\"joints\":[";
    for (unsigned i = 0; i < g.count; i++) {
        const auto& j = g.joints[i];
        if (i)
            cout << ',';
        cout << "{\"bus\":" << +j.axis.bus << ",\"id\":" << +j.axis.id << ",\"q\":" << j.q
             << ",\"output_deg\":" << j.output_deg << ",\"rad_s\":" << j.velocity
             << ",\"torque_nm\":" << j.torque_nm << ",\"shell_c\":" << +j.shell_c
             << ",\"winding_c\":" << +j.winding_c << ",\"voltage\":" << j.voltage
             << ",\"errors\":" << j.errors << ",\"warning\":" << +j.warning << ",\"mode\":" << +j.mode
             << ",\"replies\":" << j.replies << ",\"losses\":" << j.losses << '}';
    }
    cout << "]}\n";
}
void status(const Report& r) {
    const auto& s = r.status;
    const auto& d = r.diagnostics;
    const auto& c = r.counters;
    cout << "{\"stream_hz\":" << s.rate << ",\"samples\":" << s.samples << ",\"valid\":" << s.valid
         << ",\"calibrated\":" << s.gyro_calibrated << ",\"cal_state\":" << s.cal_state
         << ",\"poses\":" << s.poses << ",\"cal_error\":" << s.cal_error
         << ",\"tilt_adaptive\":" << s.tilt_adaptive << ",\"imu_error\":" << s.imu_error
         << ",\"fault\":" << s.fault << ",\"busy_permil\":" << s.busy_permil << ",\"clock_hz\":" << s.clock_hz
         << ",\"external\":" << s.external << ",\"uptime_us\":" << s.uptime_us << ",\"missed\":" << s.missed
         << ",\"overruns\":" << s.overruns << ",\"dma_errors\":" << s.dma_errors << ",\"stalls\":" << s.stalls
         << ",\"tx_dropped\":" << s.tx_dropped << ",\"uart_errors\":" << s.uart_errors
         << ",\"crc_errors\":" << s.crc_errors << ",\"uart_restarts\":" << s.uart_restarts
         << ",\"frames\":" << c.frames << ",\"gaps\":" << c.gaps << ",\"host_crc\":" << c.crc_errors
         << ",\"recovered\":" << c.recovered << ",\"host_overruns\":" << c.host_overruns
         << ",\"host_frame_errors\":" << c.host_frame_errors << ",\"buffer_overruns\":" << c.buffer_overruns
         << ",\"power\":" << d.powered << ",\"stop\":" << d.stop << ",\"late_rounds\":" << d.late_rounds
         << ",\"expired\":" << d.expired << ",\"rejected\":" << d.rejected << ",\"isolated\":" << d.isolated
         << ",\"buses\":[";
    for (unsigned i = 0; i < d.bus.size(); i++) {
        auto& b = d.bus[i];
        if (i)
            cout << ',';
        cout << "{\"bus\":" << i + 1 << ",\"detected\":" << b.detected << ",\"queried\":" << b.queried
             << ",\"good\":" << b.good << ",\"bad\":" << b.bad << ",\"skipped\":" << b.skipped
             << ",\"peak_us\":" << b.peak_us << ",\"timeouts\":" << b.timeouts << ",\"crc\":" << b.crc << '}';
    }
    cout << "]}\n";
}
int run(int argc, char** argv) {
    const string_view op = argc > 1 ? argv[1] : "--help", arg = argc > 2 ? argv[2] : "";
    if (op == "--help" || op == "help") {
        cout << help;
        return 0;
    }
    Client c;
    if (argc == 2) {
        if (op == "version")
            version(c.version());
        else if (op == "status")
            status(c.status());
        else if (op == "motors")
            motors(c.motors());
        else if (op == "sample") {
            const auto s = c.sample();
            cout << "{\"sample\":" << s.sample << ",\"time_us\":" << s.time_us << ",\"age_us\":" << s.age_us
                 << ",\"valid\":" << s.valid() << ",\"flags\":" << +s.flags << ",\"wxyz\":";
            list(s.quaternion);
            cout << ",\"gyro_rad_s\":";
            list(s.gyro_rad_s);
            cout << ",\"accel_g\":";
            list(s.accel_g);
            cout << ",\"projected_gravity\":";
            list(s.gravity);
            cout << "}\n";
            return s.valid() ? 0 : 1;
        } else if (op == "calibration") {
            auto p = c.calibration();
            cout << "{\"flags\":" << p.flags << ",\"gyro_bias_dps\":";
            list(p.gyro_dps);
            cout << ",\"accel_bias_g\":";
            list(p.accel_g);
            cout << ",\"matrix\":";
            list(p.matrix);
            cout << "}\n";
        } else if (op == "stop") {
            c.stop();
            version(c.version());
        } else if (op == "reboot" || op == "recover-imu" || op == "save-cal") {
            c.control(op == "reboot"     ? Setting::reboot
                      : op == "save-cal" ? Setting::save_cal
                                         : Setting::recover_imu);
            cout << "{\"accepted\":true}\n";
        } else
            return 2;
    } else if (argc == 3 && op == "scan" && arg == "--power") {
        c.begin(3);
        auto g = c.motors();
        c.stop();
        motors(g);
        version(c.version());
    } else if (argc == 3 && op == "baud")
        version(c.baud(number(arg)));
    else if (argc == 3 && (op == "rate" || op == "gap" || op == "tilt" || op == "calibrate")) {
        if (op == "calibrate") {
            const unsigned action = arg == "gyro"      ? 5
                                    : arg == "accel"   ? 1
                                    : arg == "capture" ? 2
                                    : arg == "solve"   ? 3
                                    : arg == "cancel"  ? 4
                                                       : 0;
            if (!action)
                return 2;
            c.control(Setting::calibrate, action);
        } else
            c.control(op == "rate" ? Setting::rate : op == "gap" ? Setting::gap : Setting::tilt, number(arg));
        status(c.status());
    } else if (argc >= 4 && op == "upgrade" && string_view(argv[3]) == "--apply") {
        bool recovery = false, allow = false;
        for (int i = 4; i < argc; i++) {
            if (string_view(argv[i]) == "--recovery")
                recovery = true;
            else if (string_view(argv[i]) == "--allow-no-imu")
                allow = true;
            else
                return 2;
        }
        version(c.upgrade(argv[2], recovery, allow,
                          [](uint32_t n, uint32_t total) { std::cerr << n << '/' << total << " bytes\n"; }));
    } else
        return 2;
    return 0;
}
} // namespace
int main(int argc, char** argv) {
    try {
        cout << std::boolalpha << std::setprecision(10);
        auto rc = run(argc, argv);
        if (rc == 2)
            std::cerr << help;
        return rc;
    } catch (const std::exception& e) {
        std::cerr << "bridgectl: " << e.what() << '\n';
        return 1;
    }
}
