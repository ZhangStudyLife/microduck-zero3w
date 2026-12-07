#pragma once
#include "controller.hpp"
#include <microduck/ipc/paths.hpp>
#include <onnxruntime_cxx_api.h>
#include <filesystem>
#include <fstream>
#include <vector>

struct Policy {
    using Axes = std::array<double, joint::active_axes>;
    using Vector = std::array<double, 3>;
    enum State { IDLE, PREP, RUN } state = IDLE;
    bool dry_run = false;
    std::string reason;
    Vector gravity{}, gyro{}, cmd{};
    std::array<float, 205> history{};
    std::array<float, 10> action{};
    Axes goal{};
    Axes applied{};
    unsigned long steps = 0;
    double ms = 0;

    struct Sample {
        unsigned long session = 0, step = 0;
        State phase = IDLE;
        bool dry = false;
        unsigned read_mask = 0, tx_mask = 0, ack_mask = 0;
        double t_ms = 0, infer_ms = 0, cycle_ms = 0;
        Vector gravity{}, gyro{}, cmd{};
        std::array<float, 10> q{}, dq{}, action{}, goal{}, output_q{}, torque{};
    };
    void load(const std::filesystem::path& directory);
    void restore_model();
    std::string select_model(const std::string& name);
    void inputs(const std::filesystem::path& runtime_root);
    void poll_inputs(Clock::time_point now);
    std::string start(bool dry, Clock::time_point now);
    void stop(const std::string& why = {});
    void web_command(double vx, double vy, double wz, Clock::time_point now);
    void tick(Clock::time_point now, Sample& sample);
    void record(const Sample& sample);
    void journal(size_t& cursor) const;
    bool executing(const Sample& sample) const { return state != IDLE && sample.session == session_id; }
    void check_axis(unsigned id, Clock::time_point now);
    S288Command command(unsigned id) const;
    void status(std::ostream& out, Clock::time_point now) const;
    void diagnostics(std::ostream& out) const;
    std::string trace() const;

    static Vector project_gravity(const std::array<double, 4>& q);
    void infer();

private:
    static constexpr size_t trace_cap = 150;

    Ort::Env env{nullptr};
    Ort::Session session{nullptr};
    Ort::Value input{nullptr}, output{nullptr};
    bool single_frame_s288 = false;
    std::string in_name = "history", out_name = "action";
    std::string model_name = "default", model_sha256, schema_name = "microduck.real.v2";
    std::filesystem::path models_root = "policies", log_root = "policy_logs";
    std::vector<std::string> available_models;
    mutable std::ofstream log_file;
    mutable unsigned long log_session = 0;
    mutable std::string last_log_path;
    double scale = 0, alpha = 0, phase_step = 0, phase = 0, kp = 2.98828, kd = .08443;
    Axes stand{}, low{}, high{}, prep{};
    std::array<std::array<double, 2>, joint::active_axes> ranges{};
    std::array<std::string, 2> paths{IMU_FAST_SOCK, GAMEPAD_STATE_SOCK};
    std::array<int, 2> sockets{-1, -1};
    Clock::time_point retry{}, imu_time{}, pad_time{}, web_time{}, started{};
    Vector pad{}, web{};
    bool b_down = false;
    std::array<Sample, trace_cap> trace_buf{};
    size_t trace_count = 0, trace_first = 0;
    unsigned long session_id = 0;

    void scan_models();
    bool imu_ok(Clock::time_point now) const;
    bool pad_ok(Clock::time_point now) const;
    void imu_packet(const uint8_t* data, size_t size, Clock::time_point now);
    void pad_packet(const char* data, Clock::time_point now);
    std::string axis_fault(unsigned id, Clock::time_point now) const;
};

extern Policy policy;
