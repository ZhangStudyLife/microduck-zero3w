#include "joints.hpp"
#include <iostream>
#include <stdexcept>
#include <sys/file.h>
#ifdef MICRODUCK_CAL_BRIDGE
#include <microduck/bridge.hpp>
#endif

namespace {
constexpr char path[] = "/var/lib/microduck/control/joints.conf";

double sample(unsigned id, const char* pose) {
    std::cout << pose << "，确认关节静止后按回车采样，输入其他内容取消。" << std::flush;
    std::string line;
    if (!std::getline(std::cin, line) || !line.empty())
        throw std::runtime_error("标定已取消");
#ifdef MICRODUCK_CAL_BRIDGE
    microduck::bridge::Client client;
    const auto group = client.begin(3);
    client.stop();
    const microduck::bridge::Joint* found = nullptr;
    for (unsigned i = 0; i < group.count; ++i) {
        const auto& joint = group.joints[i];
        if (joint.axis.id != id) continue;
        if (found) throw std::runtime_error("不同总线存在相同 ID");
        found = &joint;
    }
    if (!group.powered || !found || !found->healthy())
        throw std::runtime_error("未获得有效关节反馈");
    return found->output_deg;
#else
    S288Bus bus;
    S288State state{};
    if (!bus.open() || !bus.exchange(id, {}, true, state, std::chrono::milliseconds(10))
        || state.error || state.warning || state.timeout)
        throw std::runtime_error("未获得有效关节反馈");
    return state.output_degrees;
#endif
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string(argv[1]) == "--help") {
        std::cout << "robotctl joints | joint calibrate NAME_OR_ID\n";
        return 0;
    }
    const bool list = argc == 2 && std::string(argv[1]) == "joints";
    if (!list && (argc != 4 || std::string(argv[1]) != "joint" || std::string(argv[2]) != "calibrate"))
        return 2;
    const int lock = open("/var/lib/microduck/control", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    auto configs = joint::defaults();
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) || !joint::load(path, configs)) {
        std::cerr << "无法锁定标定目录或读取关节配置\n";
        return 1;
    }
    for (unsigned id = 0; id < configs.size(); ++id) {
        auto& c = configs[id];
        if (list) {
            std::cout << id << ' ' << c.name << " calibrated=" << c.calibrated
                      << " zero=" << c.zero << " limits=" << c.low << ',' << c.high << '\n';
            continue;
        }
        if (c.name != argv[3] && std::to_string(id) != argv[3]) continue;
        try {
            std::cout << c.name << "，请先支撑机身，确认总线空闲。\n";
#ifdef MICRODUCK_CAL_BRIDGE
            std::cout << "每次采样会短暂开启桥接板零力矩扫描并断电。\n";
#else
            std::cout << "采样使用模式 0 锁定，请勿在采样时移动关节。\n";
#endif
            c.zero = sample(id, "机械零点");
            const auto upper = joint::wrap(sample(id, "远端（正方向）") - c.zero);
            c.direction = upper > 0 ? 1 : -1;
            c.high = std::abs(upper);
            c.low = c.direction * joint::wrap(sample(id, "近端") - c.zero);
            if (!joint::valid(c)) throw std::runtime_error("关节范围无效");
            const auto delta = joint::wrap(sample(id, "回中") - c.zero);
            if (!std::isfinite(delta) || std::abs(delta) > 5)
                throw std::runtime_error("回中偏差超过 5 度");
            c.calibrated = true;
            if (!joint::save(path, configs)) throw std::runtime_error("标定保存失败");
            return 0;
        } catch (const std::exception& e) {
            std::cerr << e.what() << '\n';
            return 1;
        }
    }
    return list ? 0 : 2;
}
