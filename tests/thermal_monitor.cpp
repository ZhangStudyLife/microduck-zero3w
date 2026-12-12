#include "thermal_monitor.hpp"

#include <cassert>
#include <cstdlib>

using namespace std::chrono_literals;

int main() {
    ThermalStateMachine state;
    assert(state.update(64999) == ThermalState::Normal);
    assert(state.update(65000) == ThermalState::Warm);
    assert(state.update(75000) == ThermalState::Hot);
    assert(state.update(80000) == ThermalState::Protect);
    assert(state.update(75000) == ThermalState::Protect);
    assert(state.update(74999) == ThermalState::Hot);
    assert(state.update(70000) == ThermalState::Hot);
    assert(state.update(69999) == ThermalState::Warm);
    assert(state.update(60000) == ThermalState::Warm);
    assert(!state.update(std::nullopt));
    assert(state.update(62500) == ThermalState::Warm);
    assert(state.update(59999) == ThermalState::Normal);
    assert(state.update(82000) == ThermalState::Protect);
    assert(state.update(58000) == ThermalState::Normal);
    assert(thermal_state_name(ThermalState::Normal) == "NORMAL");
    assert(thermal_state_name(ThermalState::Warm) == "WARM");
    assert(thermal_state_name(ThermalState::Hot) == "HOT");
    assert(thermal_state_name(ThermalState::Protect) == "PROTECT");

    char dir[] = "/tmp/microduck-thermal-XXXXXX";
    assert(mkdtemp(dir));
    const std::filesystem::path root(dir);
    const auto soc = root / "thermal_zone2";
    const auto hotter_soc = root / "thermal_zone3";
    const auto gpu = root / "thermal_zone0";
    std::filesystem::create_directory(soc);
    std::filesystem::create_directory(hotter_soc);
    std::filesystem::create_directory(gpu);
    std::ofstream(soc / "type") << "soc-thermal\n";
    std::ofstream(soc / "temp") << "64125\n";
    std::ofstream(gpu / "type") << "gpu-thermal\n";
    std::ofstream(gpu / "temp") << "89000\n";
    std::ofstream(hotter_soc / "type") << "soc-aux\n";
    std::ofstream(hotter_soc / "temp") << "67125\n";
    const auto frequency = root / "frequency";
    std::ofstream(frequency) << "816000\n";
    std::ofstream(root / "scaling_max_freq") << "1800000\n";
    std::ofstream(root / "cpuinfo_max_freq") << "1800000\n";
    const auto cooler = root / "cooling_device3";
    std::filesystem::create_directory(cooler);
    std::ofstream(cooler / "type") << "cpufreq-cpu0\n";
    std::ofstream(cooler / "cur_state") << "0\n";
    std::ofstream(cooler / "max_state") << "6\n";

    ThermalMonitor monitor(root, frequency);
    const auto start = ThermalMonitor::Clock::time_point{};
    const auto first = monitor.sample(start);
    assert(first.temperature_mc == 67125 && first.frequency_khz == 816000 && first.state == ThermalState::Warm);
    assert(first.cooling_state == 0 && first.cooling_max_state == 6 && first.max_khz == first.hardware_max_khz);
    std::ofstream(cooler / "cur_state") << "3\n";
    std::ofstream(root / "scaling_max_freq") << "1104000\n";
    std::ofstream(hotter_soc / "temp") << "78125\n";
    std::ofstream(frequency) << "1800000\n";
    const auto cached = monitor.sample(start + 999ms);
    assert(cached.temperature_mc == 67125 && cached.frequency_khz == 816000);
    const auto updated = monitor.sample(start + 1s);
    assert(updated.temperature_mc == 78125 && updated.frequency_khz == 1800000 && updated.state == ThermalState::Hot);
    assert(updated.cooling_state == 3 && updated.max_khz == 1104000 && updated.hardware_max_khz == 1800000);
    std::ofstream(cooler / "type") << "devfreq-gpu\n";

    std::filesystem::remove(hotter_soc / "temp");
    std::ofstream(soc / "temp") << "64000invalid\n";
    std::ofstream(frequency) << "0\n";
    const auto unavailable = monitor.sample(start + 2s);
    assert(!unavailable.temperature_mc && !unavailable.frequency_khz && !unavailable.state);
    assert(!unavailable.cooling_state);
    std::ofstream(soc / "temp") << "71000\n";
    const auto recovered = monitor.sample(start + 3s);
    assert(recovered.temperature_mc == 71000 && recovered.state == ThermalState::Hot);
    const auto absent = ThermalMonitor(root / "missing", root / "missing-frequency").sample(start);
    assert(!absent.temperature_mc && !absent.frequency_khz && !absent.state);
    std::filesystem::remove_all(root);
}
