#pragma once

#include <microduck/bridge.hpp>
#include <microduck/s288.hpp>
#include <array>
#include <cmath>
#include <stdexcept>

namespace astra {
// The policy has 14 fixed IDs. The general bridge API addresses up to 15
// endpoints by (bus, id), and also supports repeated IDs on separate buses.
class BridgeAxes {
    using Axis = microduck::bridge::Axis;
    using Group = microduck::bridge::Group;
    using Target = microduck::bridge::Target;
    static constexpr double ratio = microduck::bridge::gear_ratio;
    std::array<Axis, 14> mapping_{};
    Group diagnostics_{};

  public:
    void discover(const Group& g) {
        mapping_ = {};
        diagnostics_ = {};
        for (unsigned k = 0; k < g.count; k++) {
            auto a = g.joints[k].axis;
            if (a.id >= mapping_.size())
                continue;
            if (mapping_[a.id].bus)
                throw std::runtime_error("duplicate policy ID on different buses");
            mapping_[a.id] = a;
        }
    }
    void update_diagnostics(const Group& page) { diagnostics_ = page; }
    Target target(unsigned i, const S288Command& c) const {
        const auto a = mapping_.at(i);
        if (!a.bus || c.mode != 1)
            throw std::runtime_error("missing policy axis or non-FOC command");
        // Preserve the exact S288 integer gain even during gain ramps.
        const double kk = ratio * ratio / 1280000.;
        return {a,
                c.position / ratio,
                std::round(c.kp * 1280000.) * kk,
                std::round(c.kd * 128000000.) * kk / 100.,
                c.speed / ratio,
                c.torque * ratio};
    }
    bool feedback(unsigned i, const Group& g, S288State& state) const {
        auto a = mapping_.at(i);
        auto* j = g.find(a);
        auto* info = diagnostics_.find(a);
        if (!a.bus || !j || !j->fresh() || !info || !g.powered)
            return false;
        state = {};
        state.id = a.id;
        state.mode = info->mode;
        state.timeout = (j->flags >> 1) & 1;
        state.error = j->errors | info->errors;
        state.warning = j->warning | info->warning;
        state.voltage = j->voltage;
        // Sign extension is required for S288 temperatures below zero.
        state.case_temp = info->shell_c; // NOLINT(bugprone-signed-char-misuse)
        state.winding_temp = info->winding_c;
        state.rotor_torque = info->torque_nm / ratio;
        state.rotor_position = j->q * ratio;
        state.rotor_speed = j->velocity * ratio;
        state.output_degrees = j->output_deg;
        return true;
    }
};
} // namespace astra
