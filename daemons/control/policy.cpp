#include "policy.hpp"
#include <microduck/ipc/unix_address.hpp>
#include <json-c/json.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <vector>

Policy policy;

namespace {
constexpr double pi = 3.14159265358979323846;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

double smoothstep(double t) {
    t = std::clamp(t, 0., 1.);
    return t*t*(3-2*t);
}

uint64_t read_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (unsigned i = 0; i < 8; ++i) v |= uint64_t(p[i]) << (8 * i);
    return v;
}

float read_f32(const uint8_t* p) {
    const uint32_t bits = uint32_t(p[0]) | (uint32_t(p[1]) << 8)
        | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

json_object* field(json_object* obj, const char* key) {
    return json_object_object_get(obj, key);
}

bool numeric(json_object* value) {
    return (json_object_is_type(value, json_type_double) || json_object_is_type(value, json_type_int))
        && std::isfinite(json_object_get_double(value));
}

bool array(json_object* value, size_t size) {
    return json_object_is_type(value, json_type_array) && json_object_array_length(value) == size;
}

bool matches(json_object* value, const char* expected) {
    return json_object_is_type(value, json_type_string) && expected == std::string_view(json_object_get_string(value));
}

double stick(double value) {
    return std::copysign(std::max(0.0, (std::abs(value) - .10) / .90), value);
}

bool valid_model_name(const std::string& name) {
    if (name.empty() || name.size() > 64) return false;
    for (unsigned char c : name) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    }
    return name != "." && name != "..";
}

std::string utc_timestamp_compact() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&now, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d_%H%M%S", &tm);
    return buf;
}

std::string utc_timestamp_iso() {
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&now, &tm);
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}
}

void Policy::load(const std::filesystem::path& directory) {
    try {
        Json doc(json_object_from_file((directory / "policy_manifest.json").c_str()), json_object_put);
        auto get = [&](const char* key) { return field(doc.get(), key); };
        const bool is_v2 = doc && matches(get("schema"), "microduck.real.v2");
        const bool is_s288 = doc && matches(get("schema"), "microduck.s288.v1");
        if (!is_v2 && !is_s288) throw std::runtime_error("unsupported policy schema");
        if (is_v2) {
            if (!matches(get("history"), "oldest_first")
                || json_object_get_int(get("policy_hz")) != 50 || json_object_get_int(get("frame_size")) != 41
                || json_object_get_int(get("history_length")) != 5 || !array(get("joint_order"), 10)
                || !array(get("stand_rad"), 10) || !array(get("joint_range_rad"), 10)
                || !numeric(get("action_scale")) || !numeric(get("alpha")) || !numeric(get("phase_hz")))
                throw std::runtime_error("invalid v2 manifest");
            single_frame_s288 = false;
            in_name = "history";
            out_name = "action";
            phase_step = 2*pi*json_object_get_double(get("phase_hz")) / 50;
        } else {
            if (!matches(get("history"), "single_frame")
                || json_object_get_int(get("policy_hz")) != 50 || json_object_get_int(get("frame_size")) != 39
                || json_object_get_int(get("history_length")) != 1 || !array(get("joint_order"), 10)
                || !array(get("stand_rad"), 10) || !array(get("joint_range_rad"), 10)
                || !numeric(get("action_scale")) || !numeric(get("alpha")))
                throw std::runtime_error("invalid s288.v1 manifest");
            single_frame_s288 = true;
            in_name = json_object_is_type(get("input_name"), json_type_string)
                ? json_object_get_string(get("input_name")) : "obs";
            out_name = json_object_is_type(get("output_name"), json_type_string)
                ? json_object_get_string(get("output_name")) : "actions";
            phase_step = 0;
        }
        scale = json_object_get_double(get("action_scale"));
        alpha = json_object_get_double(get("alpha"));
        kp = numeric(get("kp")) ? json_object_get_double(get("kp")) : 2.98828;
        kd = numeric(get("kd")) ? json_object_get_double(get("kd")) : .08443;
        schema_name = single_frame_s288 ? "microduck.s288.v1" : "microduck.real.v2";
        model_sha256 = json_object_is_type(get("sha256"), json_type_string)
            ? json_object_get_string(get("sha256")) : "";
        model_name = directory.parent_path() == models_root ? directory.filename().string() : "default";
        for (unsigned i = 0; i < stand.size(); ++i) {
            auto* range = json_object_array_get_idx(get("joint_range_rad"), i);
            auto* zero = json_object_array_get_idx(get("stand_rad"), i);
            if (!matches(json_object_array_get_idx(get("joint_order"), i), joint::default_names[i])
                || !numeric(zero) || !array(range, 2)) throw std::runtime_error("invalid manifest joint");
            stand[i] = json_object_get_double(zero);
            for (unsigned end = 0; end < 2; ++end) {
                auto* limit = json_object_array_get_idx(range, end);
                if (!numeric(limit)) throw std::runtime_error("invalid manifest joint range");
                ranges[i][end] = json_object_get_double(limit);
            }
        }
        const auto* base = OrtGetApiBase();
        std::fprintf(stderr, "policy: ONNX Runtime %s, API %d, model=%s schema=%s (%s) kp=%.4f kd=%.4f alpha=%.2f scale=%.2f sha=%.12s\n",
                     base->GetVersionString(), ORT_API_VERSION,
                     model_name.c_str(), schema_name.c_str(),
                     single_frame_s288 ? "39D single-frame" : "205D 5-frame",
                     kp, kd, alpha, scale, model_sha256.c_str());
        if (!base->GetApi(ORT_API_VERSION)) throw std::runtime_error("ONNX Runtime API version mismatch");
        if (!env) env = Ort::Env(ORT_LOGGING_LEVEL_WARNING, "robotd");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(1);
        options.SetInterOpNumThreads(1);
        session = Ort::Session(env, (directory / "best_policy.onnx").c_str(), options);
        const auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const int64_t in_dim = single_frame_s288 ? 39 : 205;
        const int64_t in_shape[]{1, in_dim}, out_shape[]{1, 10};
        history.fill(0);
        input = Ort::Value::CreateTensor<float>(mem, history.data(), size_t(in_dim), in_shape, 2);
        output = Ort::Value::CreateTensor<float>(mem, action.data(), action.size(), out_shape, 2);
        infer(); // 首次分配在总线循环启动前完成，也核对输入、输出契约。
        action.fill(0);
        reason.clear();
        ms = 0;
    } catch (const std::exception& e) {
        session = Ort::Session(nullptr);
        reason = "model";
        std::fprintf(stderr, "policy: %s\n", e.what());
    }
}

void Policy::scan_models() {
    available_models.clear();
    std::error_code ec;
    if (!std::filesystem::is_directory(models_root, ec)) return;
    for (const auto& entry : std::filesystem::directory_iterator(models_root, ec)) {
        if (!entry.is_directory(ec)) continue;
        const auto name = entry.path().filename().string();
        if (!valid_model_name(name)) continue;
        if (std::filesystem::is_regular_file(entry.path() / "best_policy.onnx", ec)
            && std::filesystem::is_regular_file(entry.path() / "policy_manifest.json", ec)) {
            available_models.push_back(name);
        }
    }
    std::sort(available_models.begin(), available_models.end());
}

void Policy::restore_model() {
    scan_models();
    std::ifstream active(models_root / "active_model.txt");
    std::string name;
    if (active >> name && std::binary_search(available_models.begin(), available_models.end(), name)) {
        load(models_root / name);
        if (session) return;
    }
    load("policy");
}

std::string Policy::select_model(const std::string& name) {
    if (state != IDLE) return "ERR policy_active";
    if (!valid_model_name(name)) return "ERR invalid model";
    scan_models();
    if (!std::binary_search(available_models.begin(), available_models.end(), name)) return "ERR unknown model";
    load(models_root / name);
    if (!session) {
        restore_model();
        return "ERR model";
    }
    const auto temporary = models_root / "active_model.tmp";
    const auto active = models_root / "active_model.txt";
    std::ofstream out(temporary);
    out << name << '\n';
    out.close();
    if (!out || std::rename(temporary.c_str(), active.c_str()) != 0) {
        restore_model();
        return "ERR save_failed";
    }
    return "OK " + model_name;
}

void Policy::inputs(const std::filesystem::path& runtime_root) {
    const auto root = std::filesystem::path(CONTROL_SOCK).parent_path().parent_path();
    for (auto& path : paths) path = runtime_root / std::filesystem::path(path).lexically_relative(root);
}

Policy::Vector Policy::project_gravity(const std::array<double, 4>& q) {
    const auto [w,x,y,z] = q;
    return {2*(w*y-x*z), -2*(y*z+w*x), 2*(x*x+y*y)-1};
}

void Policy::imu_packet(const uint8_t* data, size_t size, Clock::time_point now) {
    imu_time = {};
    if (size < 24) return;
    const uint8_t* wire = data + 8;
    const size_t wire_size = size - 8;
    if (wire[0] != 0xa5 || wire[1] != 0x5a || wire[2] != 0x01) return;
    const size_t len = wire[3];
    if (len < 6 || wire_size != len + 10) return;
    const uint8_t flags = wire[12];
    const uint8_t mask = wire[13];
    if (!(flags & 1) || (mask & 0x0a) != 0x0a) return; // 必须同时有效且含四元数与滤波角速度。
    constexpr size_t counts[4]{3, 4, 6, 6};
    const uint8_t* cursor = wire + 14;
    const uint8_t* end = wire + 8 + len;
    std::array<double, 4> quat{};
    Vector g_dps{};
    for (int group = 0; group < 4; ++group) {
        if (!(mask & (1 << group))) continue;
        if (size_t(end - cursor) < counts[group] * 4) return;
        if (group == 1) {
            for (size_t i = 0; i < quat.size(); ++i) quat[i] = read_f32(cursor + 4 * i);
        } else if (group == 3) {
            for (size_t i = 0; i < g_dps.size(); ++i) g_dps[i] = read_f32(cursor + 4 * i);
        }
        cursor += counts[group] * 4;
    }
    if (cursor != end) return;
    double norm = 0;
    for (double v : quat) {
        if (!std::isfinite(v)) return;
        norm += v * v;
    }
    if (std::abs(norm - 1.0) > .01) return;
    for (double v : g_dps) if (!std::isfinite(v)) return;
    const auto ts = Clock::time_point(std::chrono::nanoseconds(read_u64(data)));
    if (ts > now + 50ms || now - ts > 200ms) return;
    for (unsigned i = 0; i < gyro.size(); ++i) gyro[i] = g_dps[i] * joint::rad;
    gravity = project_gravity(quat);
    imu_time = ts;
}

void Policy::pad_packet(const char* data, Clock::time_point now) {
    const char* axes = std::strstr(data, " lx=");
    const char* buttons = std::strstr(data, " buttons=");
    double lx, ly, rx;
    unsigned bits;
    if (!std::strstr(data, " online=1 ") || !axes || !buttons
        || std::sscanf(axes, " lx=%lf ly=%lf rx=%lf", &lx, &ly, &rx) != 3
        || std::sscanf(buttons, " buttons=%u", &bits) != 1) {
        pad_time = {};
        b_down = false;
        return;
    }
    pad_time = now;
    if (single_frame_s288) {
        pad = {-stick(ly) * (ly < 0 ? .25 : .20), -stick(lx)*.15, -stick(rx)*.70};
    } else {
        pad = {-stick(ly) * (ly < 0 ? .15 : .10), -stick(lx)*.08, -stick(rx)*.60};
    }
    if ((bits & 2) && !b_down) stop("gamepad_b");
    b_down = (bits & 2) != 0;
}

void Policy::poll_inputs(Clock::time_point now) {
    uint8_t data[4096];
    for (unsigned i = 0; i < sockets.size(); ++i) {
        int& fd = sockets[i];
        if (fd < 0 && now >= retry) {
            sockaddr_un address{};
            fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            if (fd >= 0 && (!unix_address(address, paths[i])
                || connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0)) {
                close(fd);
                fd = -1;
            }
        }
        if (fd < 0) continue;
        while (true) {
            const ssize_t n = recv(fd, data, sizeof(data)-1, MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                close(fd);
                fd = -1;
                if (i == 0) imu_time = {};
                else { pad_time = {}; b_down = false; }
                break;
            }
            if (i == 0) {
                imu_packet(data, size_t(n), now);
            } else {
                data[n] = 0;
                pad_packet(reinterpret_cast<const char*>(data), now);
            }
        }
    }
    if (now >= retry) retry = now + 500ms;
}

bool Policy::imu_ok(Clock::time_point now) const {
    return imu_time != Clock::time_point{} && now - imu_time <= 200ms;
}

bool Policy::pad_ok(Clock::time_point now) const {
    return pad_time != Clock::time_point{} && now - pad_time <= 200ms;
}

std::string Policy::axis_fault(unsigned id, Clock::time_point now) const {
    const auto& j = motors[id].joint;
    const auto& f = j.feedback;
    if (motors[id].offline || !j.fresh(now)) return "offline";
    if (f.error) return "motor_error_" + std::to_string(f.error);
    if (f.case_temp >= 95) return "case_temp";
    if (f.winding_temp >= 90) return "winding_temp";
    if (f.timeout) return "timeout";
    return {};
}

std::string Policy::start(bool dry, Clock::time_point now) {
    if (state != IDLE) return "ERR policy_active";
    reason.clear();
    if (!session) reason = "model";
    else if (!config_ok) reason = "invalid joints.conf";
    else if (!imu_ok(now)) reason = "imu";
    else if (gravity[2] >= -std::cos(45*joint::rad)) reason = "tilt";
    else if (pad_ok(now) && b_down) reason = "gamepad_b";
    for (unsigned i = 0; i < goal.size() && reason.empty(); ++i) {
        const auto& j = motors[i].joint;
        const auto& c = configs[i];
        if (!c.calibrated || c.name != joint::default_names[i]) reason = "uncalibrated";
        else if (j.stage) reason = "calibrating";
        else if (dry && j.enabled) reason = "enabled";
        else reason = axis_fault(i, now);
    }
    if (!reason.empty()) return "ERR " + reason;
    for (unsigned i = 0; i < goal.size(); ++i) {
        auto& j = motors[i].joint;
        const auto& c = configs[i];
        low[i] = std::max(c.low * joint::rad, ranges[i][0]);
        high[i] = std::min(c.high * joint::rad, ranges[i][1]);
        if (low[i] >= high[i]) {
            low[i] = c.low * joint::rad;
            high[i] = c.high * joint::rad;
            std::fprintf(stderr, "policy: %s empty range intersection, using calibration\n", c.name.c_str());
        }
        j.anchor_joint = j.q(c);
        j.anchor_rotor = j.feedback.rotor_position;
        prep[i] = j.anchor_joint * joint::rad;
        if (!dry) {
            j.target = j.cmd_target = j.anchor_joint;
            j.enabled = true;
            j.last_reason.clear();
        }
    }
    applied = prep;
    goal = stand;
    action.fill(0);
    steps = 0;
    trace_first = trace_count;
    ++session_id;
    phase = ms = 0;
    cmd = web = {};
    web_time = {};
    started = now;
    dry_run = dry;
    state = PREP;
    std::fprintf(stderr, "policy start session=%lu mode=%s model=%s sha=%.12s kp=%.4f kd=%.4f alpha=%.2f scale=%.2f\n",
                 session_id, dry ? "dry" : "live", model_name.c_str(), model_sha256.c_str(), kp, kd, alpha, scale);
    return "OK";
}

void Policy::stop(const std::string& why) {
    for (auto& m : motors) m.joint.stop();
    if (state == IDLE) return;
    state = IDLE;
    dry_run = false;
    reason = why;
    cmd = web = {};
    web_time = {};
    ms = 0;
    std::fprintf(stderr, "policy stop session=%lu model=%s reason=%s step=%lu gz=%.4f\n",
                 session_id, model_name.c_str(), why.empty() ? "operator" : why.c_str(), steps, gravity[2]);
}

void Policy::check_axis(unsigned id, Clock::time_point now) {
    if (state == IDLE || id >= goal.size()) return;
    const auto fault = axis_fault(id, now);
    if (!fault.empty()) {
        std::fprintf(stderr, "policy axis=%u fault=%s\n", id, fault.c_str());
        stop(fault);
    }
}

void Policy::web_command(double vx, double vy, double wz, Clock::time_point now) {
    if (single_frame_s288) {
        web = {std::clamp(vx, -.25, .30), std::clamp(vy, -.20, .20), std::clamp(wz, -.80, .80)};
    } else {
        web = {std::clamp(vx,-.10,.15), std::clamp(vy,-.08,.08), std::clamp(wz,-.60,.60)};
    }
    web_time = now;
}

void Policy::infer() {
    const char* in = in_name.c_str();
    const char* out = out_name.c_str();
    const auto begin = Clock::now();
    session.Run(Ort::RunOptions{nullptr}, &in, &input, 1, &out, &output, 1);
    ms = std::chrono::duration<double, std::milli>(Clock::now() - begin).count();
    for (auto& value : action) {
        if (!std::isfinite(value)) throw std::runtime_error("non-finite policy action");
        if (!single_frame_s288) value = std::clamp(value, -1.f, 1.f);
    }
}

void Policy::tick(Clock::time_point now, Sample& rec) {
    if (state == IDLE) return;
    rec.session = session_id;
    rec.phase = state;
    rec.dry = dry_run;
    rec.t_ms = std::chrono::duration<double, std::milli>(now-started).count();
    rec.gravity = gravity;
    rec.gyro = gyro;
    rec.step = steps;
    rec.action = action;
    for (unsigned i = 0; i < goal.size(); ++i) {
        const auto& j = motors[i].joint;
        rec.q[i] = float(j.anchor_joint * joint::rad
            + configs[i].direction * (j.feedback.rotor_position - j.anchor_rotor) / joint::ratio);
        rec.dq[i] = float(configs[i].direction * j.feedback.rotor_speed / joint::ratio);
        rec.output_q[i] = float(j.q(configs[i]) * joint::rad);
        rec.torque[i] = float(configs[i].direction * j.feedback.rotor_torque * joint::ratio);
        rec.goal[i] = float(applied[i]);
    }
    if (!imu_ok(now)) return stop("imu");
    if (gravity[2] > -std::cos(45*joint::rad)) return stop("tilt");
    for (unsigned i = 0; i < goal.size(); ++i) {
        check_axis(i, now);
        if (state == IDLE) return;
    }
    if (state == PREP) {
        // 对齐官方 microduck robotd/src/control.rs：1 秒开环平滑回站姿，到位后 seed_from_pose 直接切入纯 RL。
        const double rise = smoothstep(std::chrono::duration<double>(now-started).count());
        for (unsigned i = 0; i < goal.size(); ++i) {
            const double base = prep[i] + rise*(stand[i]-prep[i]);
            applied[i] = std::clamp(base, std::min(prep[i], low[i]), std::max(prep[i], high[i]));
            rec.goal[i] = float(applied[i]);
        }
        if (now-started >= 1s) {
            goal = applied;
            state = RUN;
            std::fprintf(stderr, "policy run session=%lu prep_ms=%.1f\n", session_id, rec.t_ms);
        }
        return;
    }
    cmd = pad_ok(now) && pad != Vector{} ? pad : now - web_time < 500ms ? web : Vector{};
    if (single_frame_s288) {
        // 对齐 zj281136/microduck-s288 单帧 39D 契约：
        // [gyro_body(3), projected_gravity(3), q_rotor - HOME(10), qdot_rotor(10), last_action(10), cmd(3)]
        for (unsigned i = 0; i < 3; ++i) history[i] = float(gyro[i]);
        for (unsigned i = 0; i < 3; ++i) history[3 + i] = float(gravity[i]);
        for (unsigned i = 0; i < 10; ++i) history[6 + i] = float(rec.q[i] - stand[i]);
        for (unsigned i = 0; i < 10; ++i) history[16 + i] = rec.dq[i];
        for (unsigned i = 0; i < 10; ++i) history[26 + i] = action[i];
        for (unsigned i = 0; i < 3; ++i) history[36 + i] = float(cmd[i]);
    } else {
        std::array<float, 41> frame;
        std::copy(cmd.begin(), cmd.end(), frame.begin());
        std::copy(gravity.begin(), gravity.end(), frame.begin()+3);
        std::copy(gyro.begin(), gyro.end(), frame.begin()+6);
        std::copy(rec.q.begin(), rec.q.end(), frame.begin()+9);
        std::copy(rec.dq.begin(), rec.dq.end(), frame.begin()+19);
        std::copy(action.begin(), action.end(), frame.begin()+29);
        frame[39] = std::sin(phase);
        frame[40] = std::cos(phase);
        if (steps) std::move(history.begin()+41, history.end(), history.begin());
        for (size_t offset = steps ? 164 : 0; offset < history.size(); offset += 41)
            std::copy(frame.begin(), frame.end(), history.begin()+offset);
    }
    try {
        infer();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "policy: %s\n", e.what());
        return stop("inference");
    }
    // 对齐官方 microduck robotd/src/control.rs：一阶低通后直接下发关节目标，不做额外混入或截断。
    for (unsigned i = 0; i < goal.size(); ++i) {
        const double desired = std::clamp(stand[i] + scale*action[i], low[i], high[i]);
        goal[i] += alpha*(desired-goal[i]);
        applied[i] = goal[i];
        rec.goal[i] = float(applied[i]);
    }
    phase = cmd == Vector{} ? 0 : std::fmod(phase + phase_step, 2*pi);
    ++steps;
    rec.step = steps;
    rec.infer_ms = ms;
    rec.cmd = cmd;
    rec.action = action;
}

S288Command Policy::command(unsigned id) const {
    auto& j = motors[id].joint;
    if (dry_run || !j.enabled) return joint::relax_command();
    j.target = j.cmd_target = applied[id] / joint::rad;
    S288Command out;
    out.mode = 1;
    out.position = j.anchor_rotor + configs[id].direction * (applied[id] - j.anchor_joint*joint::rad) * joint::ratio;
    out.kp = kp / (joint::ratio * joint::ratio);
    out.kd = kd / (joint::ratio * joint::ratio);
    return out;
}

void Policy::status(std::ostream& out, Clock::time_point now) const {
    const char* label = state == IDLE ? "idle" : dry_run ? "dry" : state == PREP ? "prep" : "run";
    out << "{\"state\":\"" << label << "\",\"vx\":" << cmd[0] << ",\"vy\":" << cmd[1]
        << ",\"wz\":" << cmd[2] << ",\"ms\":" << ms << ",\"imu_ok\":" << (imu_ok(now) ? "true" : "false")
        << ",\"pad_ok\":" << (pad_ok(now) ? "true" : "false") << ",\"reason\":\"" << reason
        << "\",\"model\":\"" << model_name << "\",\"sha\":\"" << model_sha256.substr(0, 12)
        << "\",\"kp\":" << kp << ",\"kd\":" << kd << ",\"alpha\":" << alpha << ",\"scale\":" << scale
        << ",\"models\":[";
    for (size_t i = 0; i < available_models.size(); ++i) {
        if (i) out << ',';
        out << '"' << available_models[i] << '"';
    }
    out << "]}";
}

void Policy::diagnostics(std::ostream& out) const {
    if (state != RUN) return;
    out << " policy_step=" << steps << " policy_ms=" << ms;
    auto values = [&](const char* name, const auto& v) {
        out << ' ' << name << '=';
        for (size_t i = 0; i < v.size(); ++i) out << (i ? "," : "") << v[i];
    };
    values("gravity_body", gravity);
    values("gyro_body", gyro);
    values("action", action);
}

namespace {
std::string trace_header() {
    std::ostringstream out;
    out << "step,t_ms,ms,gx,gy,gz,wx,wy,wz";
    for (const char* prefix : {"q","dq","a","g","out","tau"})
        for (unsigned i = 0; i < joint::active_axes; ++i) out << ',' << prefix << i;
    out << ",vx,vy,wz_cmd,phase,dry,read_mask,tx_mask,ack_mask,cycle_ms,session";
    return out.str();
}

void write_sample(std::ostream& out, const Policy::Sample& s) {
    out << s.step << ',' << std::fixed << std::setprecision(1) << s.t_ms << ','
        << std::setprecision(3) << s.infer_ms << std::setprecision(4);
    auto values = [&](const auto& v) { for (auto x : v) out << ',' << x; };
    values(s.gravity); values(s.gyro); values(s.q); values(s.dq);
    values(s.action); values(s.goal); values(s.output_q); values(s.torque); values(s.cmd);
    out << ',' << (s.phase == Policy::PREP ? "prep" : "run") << ',' << s.dry << ','
        << s.read_mask << ',' << s.tx_mask << ',' << s.ack_mask << ',' << s.cycle_ms << ',' << s.session << '\n';
}
}

void Policy::record(const Sample& sample) {
    if (!sample.session) return;
    if (sample.session != session_id) ++trace_first;
    trace_buf[trace_count++ % trace_cap] = sample;
}

std::string Policy::trace() const {
    std::vector<Sample> rows;
    std::ostringstream out;
    {
        std::lock_guard<std::mutex> guard(mutex);
        const size_t count = trace_count - trace_first;
        out << "# reason=" << reason << " total=" << count << '\n';
        for (size_t i = trace_count-std::min(count,trace_cap); i < trace_count; ++i)
            rows.push_back(trace_buf[i % trace_cap]);
    }
    out << trace_header() << '\n';
    for (const auto& row : rows) write_sample(out, row);
    return out.str();
}

void Policy::journal(size_t& cursor) const {
    std::vector<Sample> rows;
    std::string cur_model, cur_sha, cur_schema, cur_reason;
    double cur_kp = 0, cur_kd = 0, cur_alpha = 0, cur_scale = 0;
    State cur_state = IDLE;
    {
        std::lock_guard<std::mutex> guard(mutex);
        cur_state = state;
        cur_model = model_name;
        cur_sha = model_sha256;
        cur_schema = schema_name;
        cur_reason = reason;
        cur_kp = kp;
        cur_kd = kd;
        cur_alpha = alpha;
        cur_scale = scale;
        if (cursor < trace_count) {
            cursor = std::max(cursor, trace_count - std::min(trace_count, trace_cap));
            for (; cursor < trace_count; ++cursor) rows.push_back(trace_buf[cursor % trace_cap]);
        }
    }
    // IPC 线程写持久 journal 与本地 CSV 日志文件（/var/lib/microduck/control/policy_logs/），控制循环只拷贝定长采样。
    static const std::string header = trace_header();
    static unsigned long last_session = 0;
    for (const auto& row : rows) {
        if (last_session != row.session) {
            std::fprintf(stderr, "policy_columns %s\n", header.c_str());
            last_session = row.session;
        }
        if (log_session != row.session) {
            if (log_file.is_open()) {
                log_file.flush();
                log_file.close();
            }
            std::error_code ec;
            std::filesystem::create_directories(log_root, ec);
            const auto ts = utc_timestamp_compact();
            const std::string mode_tag = row.dry ? "dry" : "live";
            const std::string fname = ts + "_s" + std::to_string(row.session) + "_" + mode_tag + "_" + cur_model + ".csv";
            const auto fpath = log_root / fname;
            log_file.open(fpath, std::ios::out | std::ios::trunc);
            if (log_file.is_open()) {
                last_log_path = fpath.string();
                log_file << "# utc=" << utc_timestamp_iso()
                         << " session=" << row.session
                         << " mode=" << mode_tag
                         << " model=" << cur_model
                         << " sha256=" << cur_sha
                         << " schema=" << cur_schema
                         << " kp=" << cur_kp
                         << " kd=" << cur_kd
                         << " alpha=" << cur_alpha
                         << " action_scale=" << cur_scale << '\n';
                log_file << header << '\n';
                std::fprintf(stderr, "policy_log open file=%s model=%s\n", last_log_path.c_str(), cur_model.c_str());
            }
            log_session = row.session;
        }
        std::ostringstream line;
        write_sample(line, row);
        const auto s = line.str();
        std::fprintf(stderr, "policy_frame %s", s.c_str());
        if (log_file.is_open()) log_file << s;
    }
    if (log_file.is_open()) {
        log_file.flush();
        if (cur_state == IDLE && rows.empty()) {
            log_file << "# stop_utc=" << utc_timestamp_iso()
                     << " reason=" << (cur_reason.empty() ? "operator" : cur_reason) << '\n';
            log_file.flush();
            log_file.close();
            std::fprintf(stderr, "policy_log closed file=%s reason=%s\n",
                         last_log_path.c_str(), cur_reason.empty() ? "operator" : cur_reason.c_str());
        }
    }
}
