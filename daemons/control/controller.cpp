#include "controller.hpp"
#include "policy.hpp"
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <sstream>

std::array<Motor, 15> motors;
std::mutex mutex;
unsigned long rounds = 0, overruns = 0;
bool bus_fault = false, config_ok = false, fast_mode = false;
std::array<joint::Config, 15> configs = joint::defaults();
const std::string config_path = "joints.conf";

namespace {
bool number(const std::string& text, double& value) {
    char* end = nullptr;
    errno = 0;
    value = std::strtod(text.c_str(), &end);
    return !text.empty() && end == text.c_str() + text.size() && errno != ERANGE && std::isfinite(value);
}

// 只有一个 IPC 线程修改配置。写盘时释放锁，不阻塞 50 Hz 总线循环；原子保存成功后再替换内存。
bool persist(const std::array<joint::Config, 15>& candidate, std::unique_lock<std::mutex>& guard) {
    guard.unlock();
    const bool ok = joint::save(config_path, candidate);
    guard.lock();
    if (ok) configs = candidate;
    return ok;
}

unsigned find_joint(const std::string& name) {
    for (unsigned i = 0; i < joint::active_axes; ++i)
        if (name == configs[i].name || name == std::to_string(i)) return i;
    return 15;
}

std::string joint_request(std::istringstream& in, std::unique_lock<std::mutex>& guard) {
    std::string op, name, step, extra;
    in >> op >> name;
    const unsigned id = find_joint(name);
    if (id == 15) return "ERR unknown joint";
    auto& j = motors[id].joint;
    auto& c = configs[id];
    const auto now = Clock::now();
    if (op == "stop") {
        if (in >> extra) return "ERR unexpected arguments";
        if (policy.state != Policy::IDLE) policy.stop();
        j.stop();
        return "OK";
    }
    if (policy.state != Policy::IDLE && !(op == "params" && (in >> std::ws).eof())) return "ERR policy_active";
    if (!config_ok) return "ERR invalid joints.conf";
    if (op == "arm") {
        if (in >> extra) return "ERR unexpected arguments";
        return j.arm(c, now);
    }
    if (op == "home" || op == "move") {
        double value = 0;
        if ((op == "move" && (!(in >> extra) || !number(extra, value))) || (in >> extra))
            return "ERR invalid angle";
        return j.move(c, value);
    }
    if (op == "params") {
        if (!(in >> step)) {
            std::ostringstream out;
            out << "OK kp=" << c.kp << " kd=" << c.kd << " kp_unit=Nm/rad kd_unit=Nm/(rad/s)";
            return out.str();
        }
        auto candidate = configs;
        if (!number(step, candidate[id].kp) || !(in >> step) || !number(step, candidate[id].kd) || (in >> extra))
            return "ERR gains";
        if (!joint::valid(candidate[id])) return "ERR gains";
        if (!persist(candidate, guard)) return "ERR save_failed";
        if (j.stage) {
            j.draft.kp = c.kp;
            j.draft.kd = c.kd;
        }
        return "OK parameters saved and applied";
    }
    if (op != "calibrate" || !(in >> step)) return "ERR unknown joint operation or invalid arguments";
    if (step == "cancel") {
        if (in >> extra) return "ERR unexpected arguments";
        j.stop();
        return "OK calibration cancelled";
    }
    if (step == "begin") {
        if (in >> extra) return "ERR unexpected arguments";
        j.stop();
        j.draft = c;
        j.draft.low = -1;
        j.draft.high = 1;
        j.stage = 1;
        return "OK";
    }
    if (step == "center") {
        if (in >> extra) return "ERR unexpected arguments";
        if (j.stage != 4) return "ERR calibration_order";
        auto candidate = configs;
        auto& saved = candidate[id];
        const double off = joint::cal_offset_deg[id];
        saved = j.draft;
        saved.zero = joint::wrap360(saved.zero - saved.direction * off);
        saved.low = std::min(-1.0, saved.low + off + 3.0);
        saved.high = std::max(1.0, saved.high + off - 3.0);
        if (!joint::valid(saved)) return "ERR endpoint";
        saved.calibrated = true;
        if (!persist(candidate, guard)) return "ERR save_failed";
        j.stop();
        return "OK";
    }
    if (in >> extra) return "ERR unexpected arguments";
    if (!j.fresh(now) && step != "reuse-zero") return "ERR offline";
    if ((step == "zero" || step == "reuse-zero") && j.stage == 1) {
        j.draft.zero = step == "zero" ? j.feedback.output_degrees : c.zero;
        j.stage = 2;
    } else if ((step == "upper" && j.stage == 2) || (step == "lower" && j.stage == 3)) {
        const double delta = joint::wrap(j.feedback.output_degrees - j.draft.zero);
        if (std::abs(delta) < 1.0) return "ERR endpoint";
        auto candidate = j.draft;
        if (step == "upper") {
            candidate.direction = delta > 0 ? 1 : -1;
            candidate.high = std::abs(delta);
        } else {
            candidate.low = candidate.direction * delta;
        }
        if ((step == "upper" && candidate.high >= 180.0) || (step == "lower" && !joint::valid(candidate)))
            return "ERR endpoint";
        j.draft = candidate;
        ++j.stage;
    } else {
        return "ERR calibration_order";
    }
    return "OK";
}

} // namespace

std::string status_json_locked() {
    const auto now = Clock::now();
    unsigned online_count = 0;
    std::ostringstream out;
    out << std::fixed << std::setprecision(3) << "{\"online\":true,\"joints\":[";
    for (unsigned id = 0; id < joint::active_axes; ++id) {
        const auto& j = motors[id].joint;
        const auto& f = j.feedback;
        const auto& c = configs[id];
        const bool online = j.fresh(now);
        online_count += online;
        if (id) out << ',';
        out << "{\"id\":" << id << ",\"name\":\"" << c.name << "\",\"on\":" << online
            << ",\"cal\":" << c.calibrated << ",\"en\":" << j.enabled << ",\"stg\":" << j.stage
            << ",\"out\":" << f.output_degrees << ",\"q\":" << (c.calibrated ? j.q(c) : 0)
            << ",\"tgt\":" << j.target << ",\"cmd\":" << j.cmd_target
            << ",\"lo\":" << c.low << ",\"hi\":" << c.high << ",\"kp\":" << c.kp << ",\"kd\":" << c.kd
            << ",\"tau\":" << j.torque_out_nm(c) << ",\"ct\":" << f.case_temp << ",\"wt\":" << f.winding_temp
            << ",\"v\":" << f.voltage << ",\"err\":" << f.error << ",\"to\":" << f.timeout
            << ",\"last_reason\":\"" << j.last_reason << "\"}";
    }
    out << "],\"online_count\":" << online_count << ",\"fast\":" << (fast_mode ? "true" : "false") << ",\"policy\":";
    policy.status(out, now);
    out << '}';
    return out.str();
}

std::string request(const std::string& text) {
    std::istringstream in(text);
    std::string op, extra;
    in >> op;
    std::unique_lock<std::mutex> guard(mutex);
    if (op == "joint") return joint_request(in, guard);
    if (op == "policy") {
        std::string action;
        in >> action;
        if (action == "cmd") {
            double vx, vy, wz;
            if (!(in >> vx >> vy >> wz) || (in >> extra) || !std::isfinite(vx) || !std::isfinite(vy) || !std::isfinite(wz))
                return "ERR expected VX VY WZ";
            if (policy.state == Policy::IDLE) return "ERR policy_idle";
            policy.web_command(vx, vy, wz, Clock::now());
            return "OK";
        }
        if (action == "select") {
            std::string name;
            if (!(in >> name) || (in >> extra)) return "ERR expected MODEL";
            return policy.select_model(name);
        }
        if (in >> extra) return "ERR unexpected arguments";
        if (action == "stop") { policy.stop(); return "OK"; }
        if (action == "trace") { guard.unlock(); return policy.trace(); }
        if (action == "start" || action == "dry-run") return policy.start(action == "dry-run", Clock::now());
        return "ERR unknown policy operation";
    }
    if (op == "fast-mode") {
        int on = -1;
        if (!(in >> on) || (on != 0 && on != 1) || (in >> extra)) return "ERR expected 0 or 1";
        fast_mode = (on == 1);
        return "OK";
    }
    if (op == "clear-timeout") {
        unsigned id;
        if (!(in >> id) || id >= motors.size() || (in >> extra)) return "ERR expected ID 0..14";
        auto& j = motors[id].joint;
        j.clear_pending = j.fresh(Clock::now()) && j.feedback.timeout;
        return "OK";
    }
    if (in >> extra) return "ERR unexpected arguments";
    if (op == "relax-all") {
        policy.stop();
        return "OK";
    }
    if (op == "home-all") {
        if (policy.state != Policy::IDLE) return "ERR policy_active";
        for (auto& m : motors) if (m.joint.enabled) m.joint.target = 0;
        return "OK";
    }
    if (op == "calibrate-zero-all") {
        if (policy.state != Policy::IDLE) return "ERR policy_active";
        if (!config_ok) return "ERR invalid joints.conf";
        const auto now = Clock::now();
        auto candidate = configs;
        unsigned online = 0, count = 0;
        for (unsigned id = 0; id < joint::active_axes; ++id) {
            if (!motors[id].joint.fresh(now)) continue;
            ++online;
            if (candidate[id].calibrated) continue;
            candidate[id].zero = motors[id].joint.feedback.output_degrees;
            ++count;
        }
        if (!online) return "ERR offline";
        if (!count) return "ERR already_calibrated";
        for (unsigned id = 0; id < joint::active_axes; ++id)
            if (!candidate[id].calibrated) motors[id].joint.stop();
        if (!persist(candidate, guard)) return "ERR save_failed";
        return "OK captured " + std::to_string(count);
    }
    if (op == "status-json") return status_json_locked();
    if (op == "status") {
        const auto now = Clock::now();
        std::ostringstream out;
        out << "rounds=" << rounds << " overruns=" << overruns
            << " config_ok=" << config_ok << " bus_fault=" << bus_fault;
        policy.diagnostics(out);
        out << '\n';
        for (unsigned id = 0; id < motors.size(); ++id) {
            const auto& m = motors[id];
            const auto& j = m.joint;
            const auto& f = j.feedback;
            const auto& c = configs[id];
            out << "id=" << id << " name=" << c.name << " online=" << j.fresh(now)
                << " enabled=" << j.enabled << " calibrating=" << j.stage << " calibrated=" << c.calibrated
                << " joint_deg=" << (c.calibrated ? j.q(c) : 0) << " output_degrees=" << f.output_degrees
                << " target_deg=" << j.target << " cmd_target_deg=" << j.cmd_target
                << " min_deg=" << c.low << " max_deg=" << c.high << " zero_sensor_deg=" << c.zero
                << " direction=" << c.direction << " kp=" << c.kp << " kd=" << c.kd
                << " rx_mode=" << f.mode << " tx_mode=" << m.last_mode << " timeout_flag=" << f.timeout
                << " error=" << f.error << " warning=" << f.warning << " case_temp=" << f.case_temp
                << " winding_temp=" << f.winding_temp << " torque_out=" << j.torque_out_nm(c)
                << " voltage=" << f.voltage << " ok=" << m.successes << " failures=" << m.failures
                << " max_us=" << m.max_us << " foc_sent=" << m.foc_sent << " last_reason=" << j.last_reason << '\n';
        }
        return out.str();
    }
    return "ERR unknown command";
}
