#include <microduck/ipc/paths.hpp>
#include <fstream>
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/un.h>
#include <unistd.h>

#include <libevdev/libevdev.h>
#include <linux/hidraw.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <systemd/sd-event.h>

namespace {

std::string address;
constexpr char bluez[] = "org.bluez";
constexpr char adapter_path[] = "/org/bluez/hci0";
constexpr char adapter_interface[] = "org.bluez.Adapter1";
constexpr char device_interface[] = "org.bluez.Device1";
constexpr char hid_profile[] = "00001124-0000-1000-8000-00805f9b34fb";
constexpr char properties[] = "org.freedesktop.DBus.Properties";
constexpr char object_manager[] = "org.freedesktop.DBus.ObjectManager";
constexpr uint64_t publish_us = 20'000;
constexpr uint64_t fast_publish_us = 1'000;
constexpr uint64_t retry_us = 8'000'000;
constexpr uint64_t incoming_hid_wait_us = 3'000'000;
constexpr char neutral_values[] =
    "lx=0.00000 ly=0.00000 rx=0.00000 ry=0.00000 lt=0.00000 rt=0.00000 dx=0 dy=0 buttons=0\n";

constexpr std::array axis_codes{ABS_X, ABS_Y, ABS_RX, ABS_RY, ABS_Z, ABS_RZ, ABS_HAT0X, ABS_HAT0Y};
// 位号沿用 A7Z 的 A、B、X、Y、LB、RB、VIEW、MENU、L3、R3、Logo。
constexpr std::array button_codes{304, 305, 306, 307, 308, 309, 310, 311, 312, 313, 139};

// 本机蓝牙档的 HID Output Report 3。强度为百分比，持续时长的单位为 10 ms。
constexpr uint8_t rumble_descriptor[]{
    0x05, 0x0f, 0x09, 0x21, 0x85, 0x03, 0xa1, 0x02, 0x09, 0x97, 0x15, 0x00,
    0x25, 0x01, 0x75, 0x04, 0x95, 0x01, 0x91, 0x02, 0x15, 0x00, 0x25, 0x00,
    0x75, 0x04, 0x95, 0x01, 0x91, 0x03, 0x09, 0x70, 0x15, 0x00, 0x25, 0x64,
    0x75, 0x08, 0x95, 0x04, 0x91, 0x02, 0x09, 0x50, 0x66, 0x01, 0x10, 0x55,
    0x0e, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x91, 0x02,
    0x09, 0xa7, 0x15, 0x00, 0x26, 0xff, 0x00, 0x75, 0x08, 0x95, 0x01, 0x91,
    0x02, 0x65, 0x00, 0x55, 0x00, 0x09, 0x7c, 0x15, 0x00, 0x26, 0xff, 0x00,
    0x75, 0x08, 0x95, 0x01, 0x91, 0x02, 0xc0,
};

enum State { WaitingBluetooth, NeedsPairing, Connecting, WaitingInput, Online };
constexpr const char* state_names[]{"waiting_bluetooth", "needs_pairing", "connecting",
                                    "waiting_input", "online"};

struct Bluetooth {
    int powered = -1;
    int paired = 0;
    int trusted = 0;
    int connected = 0;
};

struct Controls {
    std::array<int, axis_codes.size()> axes{};
    unsigned buttons = 0;
};

struct AxisScale {
    double center;
    double negative;
    double positive;

    double normalize(int value) const {
        const double offset = value - center;
        return std::clamp(offset * (offset < 0.0 ? negative : positive),
                          negative == 0.0 ? 0.0 : -1.0, 1.0);
    }
};

int check(int result, const char* operation) {
    if (result < 0) {
        throw std::system_error(-result, std::generic_category(), operation);
    }
    return result;
}

int check_fd(int fd, const char* operation) {
    return check(fd < 0 ? -errno : fd, operation);
}

uint64_t monotonic_ns() {
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<uint64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
}

int bind_socket(int type, const char* path) {
    const int fd = check_fd(socket(AF_UNIX, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0), "socket");
    sockaddr_un local{};
    local.sun_family = AF_UNIX;
    std::strcpy(local.sun_path, path);
    if (bind(fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        const int error = errno;
        close(fd);
        return check(-error, path);
    }
    return fd;
}

struct Rumble {
    std::array<int, 4> motors{};
    int duration = 0;
};

bool parse_rumble(std::string_view request, Rumble& effect) {
    constexpr std::string_view command = "rumble ";
    if (request.substr(0, command.size()) != command) {
        return false;
    }
    request.remove_prefix(command.size());
    for (int& strength : effect.motors) {
        const char* end = request.data() + request.size();
        const auto result = std::from_chars(request.data(), end, strength);
        if (result.ec != std::errc{} || strength < 0 || strength > 100
            || result.ptr == end || *result.ptr != ' ') {
            return false;
        }
        request.remove_prefix(result.ptr - request.data() + 1);
    }
    const char* end = request.data() + request.size();
    const auto result = std::from_chars(request.data(), end, effect.duration);
    return result.ec == std::errc{} && result.ptr == end && effect.duration >= 0
           && effect.duration <= 2550 && effect.duration % 10 == 0
           && (effect.duration != 0 || std::all_of(effect.motors.begin(), effect.motors.end(),
                                                  [](int value) { return value == 0; }));
}

int write_rumble(int fd, const Rumble& effect) {
    hidraw_devinfo info{};
    char uniq[64]{};
    if (ioctl(fd, HIDIOCGRAWINFO, &info) < 0
        || ioctl(fd, HIDIOCGRAWUNIQ(sizeof(uniq) - 1), uniq) < 0) {
        return -errno;
    }
    if (info.bustype != BUS_BLUETOOTH || info.vendor != 0x045e || info.product != 0x02e0
        || strcasecmp(uniq, address.c_str()) != 0) {
        return -ENODEV;
    }
    int descriptor_size;
    if (ioctl(fd, HIDIOCGRDESCSIZE, &descriptor_size) < 0) return -errno;
    hidraw_report_descriptor descriptor{};
    if (descriptor_size <= 0 || descriptor_size > static_cast<int>(sizeof(descriptor.value))) {
        return -EOPNOTSUPP;
    }
    descriptor.size = descriptor_size;
    if (ioctl(fd, HIDIOCGRDESC, &descriptor) < 0) return -errno;
    const uint8_t* end = descriptor.value + descriptor.size;
    if (std::search(static_cast<const uint8_t*>(descriptor.value), end, std::begin(rumble_descriptor),
                    std::end(rumble_descriptor)) == end) {
        return -EOPNOTSUPP;
    }
    // 这只手柄的原生蓝牙档不执行独立扳机振动。报告中的 LT/RT 位置填零。
    const uint8_t report[]{0x03, 0x0f, 0, 0, static_cast<uint8_t>(effect.motors[0]),
                           static_cast<uint8_t>(effect.motors[1]), static_cast<uint8_t>(effect.duration / 10),
                           0, 0};
    const ssize_t written = write(fd, report, sizeof(report));
    if (written < 0) return -errno;
    return written == sizeof(report) ? 0 : -EIO;
}

class Gamepad {
public:
    ~Gamepad();
    int run();

private:
    void set_state(State next, std::string_view error = "-");
    int frame(char (&packet)[512], bool fast);
    void publish(bool regular = true, bool fast = true);
    void accept_clients(int server);
    void set_heartbeat();
    void receive_control();
    int send_rumble(const Rumble& effect);
    void stop_rumble();

    void refresh();
    int read_properties(sd_bus_message* message, Bluetooth& current, bool adapter);
    int read_objects(sd_bus_message* message, Bluetooth& current);
    void apply_bluetooth();
    void request_connection();
    void arm_retry(uint64_t delay_us = retry_us);

    bool open_input(const char* path);
    void find_input();
    void close_input();
    void input_ready(uint32_t events);
    void commit_input(bool received);

    std::string device_path = std::string(adapter_path) + "/dev_" + address;
    sd_event* loop = nullptr;
    sd_bus* bus = nullptr;
    sd_bus_slot* snapshot_call = nullptr;
    sd_bus_slot* connection_call = nullptr;
    sd_event_source* retry = nullptr;
    sd_event_source* rumble_timer = nullptr;
    sd_event_source* input_watch = nullptr;
    int listener = -1;
    int fast_listener = -1;
    int control_fd = -1;
    int heartbeat_fd = -1;
    int notify_fd = -1;
    int input_fd = -1;
    libevdev* input = nullptr;
    bool refreshing_again = false;
    bool syncing = false;
    Bluetooth bluetooth;
    State state = WaitingBluetooth;
    std::string error = "-";
    std::string last_connect_error;
    std::string event_name = "-";
    Controls controls;
    bool values_changed = true;
    char frame_header[256]{};
    size_t header_size = 0;
    char values_text[128]{};
    size_t values_size = 0;
    uint64_t input_seq = 0;
    uint64_t input_time_ns = 0;
    uint64_t heartbeat_us = 0;
    uint64_t regular_ticks = 0;
    std::array<AxisScale, 6> scales{};
    std::vector<int> clients;
    std::vector<int> fast_clients;
};

Gamepad::~Gamepad() {
    close_input();
    sd_bus_slot_unref(snapshot_call);
    sd_bus_slot_unref(connection_call);
    sd_event_source_unref(retry);
    sd_event_source_unref(rumble_timer);
    sd_bus_unref(bus);
    sd_event_unref(loop);
    for (int client : clients) {
        close(client);
    }
    for (int client : fast_clients) {
        close(client);
    }
    if (listener >= 0) close(listener);
    if (fast_listener >= 0) close(fast_listener);
    if (control_fd >= 0) close(control_fd);
    if (heartbeat_fd >= 0) close(heartbeat_fd);
    if (notify_fd >= 0) close(notify_fd);
}

void Gamepad::set_state(State next, std::string_view reason) {
    if (next == state && reason == error) {
        return;
    }
    state = next;
    error = reason;
    header_size = 0;
    std::fprintf(stderr, "state=%s error=%s\n", state_names[state], error.c_str());
    publish();
}

int Gamepad::frame(char (&packet)[512], bool fast) {
    const bool online = state == Online;
    if (online && values_changed) {
        std::array<double, 6> analog{};
        for (size_t i = 0; i < analog.size(); ++i) {
            analog[i] = scales[i].normalize(controls.axes[i]);
        }
        values_size = std::snprintf(values_text, sizeof(values_text),
                                    "lx=%.5f ly=%.5f rx=%.5f ry=%.5f lt=%.5f rt=%.5f dx=%d dy=%d buttons=%u\n",
                                    analog[0], analog[1], analog[2], analog[3], analog[4], analog[5],
                                    controls.axes[6], controls.axes[7], controls.buttons);
        values_changed = false;
    }
    if (header_size == 0) {
        const bool powered = bluetooth.powered == 1;
        header_size = std::snprintf(frame_header, sizeof(frame_header),
                                    "state=%s online=%d paired=%d trusted=%d connected=%d event=%s "
                                    "error=%.120s time_ns=",
                                    state_names[state], online, powered ? bluetooth.paired : -1,
                                    powered ? bluetooth.trusted : -1, powered ? bluetooth.connected : -1,
                                    event_name.c_str(), error.c_str());
    }
    char* cursor = packet;
    const auto append = [&cursor](std::string_view text) {
        std::memcpy(cursor, text.data(), text.size());
        cursor += text.size();
    };
    char* end = packet + sizeof(packet);
    append({frame_header, header_size});
    cursor = std::to_chars(cursor, end, monotonic_ns()).ptr;
    if (fast) {
        append(" input_seq=");
        cursor = std::to_chars(cursor, end, input_seq).ptr;
        append(" input_time_ns=");
        cursor = std::to_chars(cursor, end, online ? input_time_ns : 0).ptr;
    }
    *cursor++ = ' ';
    append(online ? std::string_view(values_text, values_size) : std::string_view(neutral_values));
    return cursor - packet;
}

void Gamepad::set_heartbeat() {
    const uint64_t period = !fast_clients.empty() ? fast_publish_us : clients.empty() ? 0 : publish_us;
    if (period == heartbeat_us) {
        return;
    }
    const timespec tick{0, static_cast<long>(period * 1000)};
    const itimerspec timer{tick, tick};
    timerfd_settime(heartbeat_fd, 0, &timer, nullptr);
    heartbeat_us = period;
    regular_ticks = 0;
}

void Gamepad::publish(bool regular, bool fast) {
    const auto send_frames = [this](std::vector<int>& subscribers, bool high_rate) {
        if (subscribers.empty()) {
            return;
        }
        char packet[512];
        const int size = frame(packet, high_rate);
        // 非阻塞发送，缓冲区满时断开该订阅者，避免积压旧输入。
        subscribers.erase(std::remove_if(subscribers.begin(), subscribers.end(), [&](int client) {
            if (send(client, packet, size, MSG_NOSIGNAL) == size) {
                return false;
            }
            close(client);
            return true;
        }), subscribers.end());
    };
    if (regular) send_frames(clients, false);
    if (fast) send_frames(fast_clients, true);
    set_heartbeat();
}

void Gamepad::accept_clients(int server) {
    const bool fast = server == fast_listener;
    auto& subscribers = fast ? fast_clients : clients;
    for (;;) {
        const int client = accept4(server, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (client < 0) {
            break;
        }
        const int buffer_size = fast ? 16384 : 4096;
        setsockopt(client, SOL_SOCKET, SO_SNDBUF, &buffer_size, sizeof(buffer_size));
        char packet[512];
        const int size = frame(packet, fast);
        if (send(client, packet, size, MSG_NOSIGNAL) == size) {
            subscribers.push_back(client);
        } else {
            close(client);
        }
    }
    set_heartbeat();
}

int Gamepad::send_rumble(const Rumble& effect) {
    if (!input) {
        return -ENOTCONN;
    }
    // evdev 和 hidraw 属于同一个 HID 设备，节点号可在每次重连时改变。
    const std::string raw_directory = "/sys/class/input/" + event_name + "/device/device/hidraw";
    DIR* directory = opendir(raw_directory.c_str());
    if (!directory) return -errno;
    int result = -ENODEV;
    while (const dirent* node = readdir(directory)) {
        if (std::strncmp(node->d_name, "hidraw", 6) != 0) {
            continue;
        }
        const std::string path = std::string("/dev/") + node->d_name;
        const int fd = open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            result = -errno;
        } else {
            result = write_rumble(fd, effect);
            close(fd);
        }
        break;
    }
    closedir(directory);
    return result;
}

void Gamepad::stop_rumble() {
    const int result = send_rumble(Rumble{});
    if (result < 0 && result != -ENOTCONN && result != -ENODEV && result != -ENOENT) {
        std::fprintf(stderr, "停震失败 errno=%d\n", -result);
    }
}

void Gamepad::receive_control() {
    sockaddr_un peer{};
    socklen_t peer_size = sizeof(peer);
    char message[96];
    const ssize_t size = recvfrom(control_fd, message, sizeof(message), MSG_TRUNC,
                                  reinterpret_cast<sockaddr*>(&peer), &peer_size);
    if (size < 0 || peer_size <= offsetof(sockaddr_un, sun_path)) {
        return;
    }
    Rumble effect;
    char response[64];
    int length;
    if (size > static_cast<ssize_t>(sizeof(message))
        || !parse_rumble({message, static_cast<size_t>(size)}, effect)) {
        length = std::snprintf(response, sizeof(response), "error=invalid_command\n");
    } else {
        const bool triggers_requested = effect.motors[2] != 0 || effect.motors[3] != 0;
        const bool grips_requested = effect.motors[0] != 0 || effect.motors[1] != 0;
        int result = -ENOTCONN;
        if (state == Online) {
            result = triggers_requested && !grips_requested ? -EOPNOTSUPP : send_rumble(effect);
        }
        if (result == 0) {
            if (grips_requested) {
                // 到时再发一次零强度，避免蓝牙档固件忽略 Output Report 的持续时长。
                sd_event_source_set_time_relative(rumble_timer, effect.duration * 1000);
                sd_event_source_set_enabled(rumble_timer, SD_EVENT_ONESHOT);
            } else {
                sd_event_source_set_enabled(rumble_timer, SD_EVENT_OFF);
            }
        }
        if (result == 0) {
            length = std::snprintf(response, sizeof(response), "ok duration_ms=%d%s\n", effect.duration,
                                   triggers_requested ? " warning=trigger_rumble_unsupported" : "");
        } else if (result == -EOPNOTSUPP && triggers_requested && !grips_requested) {
            length = std::snprintf(response, sizeof(response), "error=trigger_rumble_unsupported\n");
        } else {
            length = std::snprintf(response, sizeof(response), "error=errno_%d\n", -result);
        }
    }
    sendto(control_fd, response, length, MSG_NOSIGNAL, reinterpret_cast<sockaddr*>(&peer), peer_size);
}

int Gamepad::read_properties(sd_bus_message* message, Bluetooth& current, bool adapter) {
    int result = sd_bus_message_enter_container(message, 'a', "{sv}");
    if (result < 0) return result;
    while ((result = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
        const char* property;
        if ((result = sd_bus_message_read(message, "s", &property)) < 0) return result;
        int* value = nullptr;
        const std::string_view name(property);
        if (adapter && name == "Powered") value = &current.powered;
        if (!adapter && name == "Paired") value = &current.paired;
        if (!adapter && name == "Trusted") value = &current.trusted;
        if (!adapter && name == "Connected") value = &current.connected;
        result = value ? sd_bus_message_read(message, "v", "b", value)
                       : sd_bus_message_skip(message, "v");
        if (result < 0) return result;
        if ((result = sd_bus_message_exit_container(message)) < 0) return result;
    }
    return result < 0 ? result : sd_bus_message_exit_container(message);
}

int Gamepad::read_objects(sd_bus_message* message, Bluetooth& current) {
    int result = sd_bus_message_enter_container(message, 'a', "{oa{sa{sv}}}");
    if (result < 0) return result;
    while ((result = sd_bus_message_enter_container(message, 'e', "oa{sa{sv}}")) > 0) {
        const char* path;
        if ((result = sd_bus_message_read(message, "o", &path)) < 0) return result;
        const bool adapter = std::string_view(path) == adapter_path;
        if (!adapter && device_path != path) {
            if ((result = sd_bus_message_skip(message, "a{sa{sv}}")) < 0) return result;
        } else {
            if ((result = sd_bus_message_enter_container(message, 'a', "{sa{sv}}")) < 0) return result;
            while ((result = sd_bus_message_enter_container(message, 'e', "sa{sv}")) > 0) {
                const char* interface;
                if ((result = sd_bus_message_read(message, "s", &interface)) < 0) return result;
                result = std::string_view(interface) == (adapter ? adapter_interface : device_interface)
                         ? read_properties(message, current, adapter)
                         : sd_bus_message_skip(message, "a{sv}");
                if (result < 0) return result;
                if ((result = sd_bus_message_exit_container(message)) < 0) return result;
            }
            if (result < 0) return result;
            if ((result = sd_bus_message_exit_container(message)) < 0) return result;
        }
        if ((result = sd_bus_message_exit_container(message)) < 0) return result;
    }
    return result < 0 ? result : sd_bus_message_exit_container(message);
}

void Gamepad::refresh() {
    if (snapshot_call) {
        refreshing_again = true;
        return;
    }
    const int result = sd_bus_call_method_async(bus, &snapshot_call, bluez, "/",
        object_manager, "GetManagedObjects",
        [](sd_bus_message* message, void* data, sd_bus_error*) {
            auto& pad = *static_cast<Gamepad*>(data);
            pad.snapshot_call = sd_bus_slot_unref(pad.snapshot_call);
            Bluetooth current;
            const sd_bus_error* failure = sd_bus_message_get_error(message);
            if (failure || pad.read_objects(message, current) < 0) {
                pad.bluetooth = {};
                pad.close_input();
                pad.set_state(WaitingBluetooth, failure ? failure->name : "invalid_bluez_reply");
                if (!failure || (std::string_view(failure->name) != SD_BUS_ERROR_SERVICE_UNKNOWN
                                 && std::string_view(failure->name) != SD_BUS_ERROR_NAME_HAS_NO_OWNER)) {
                    pad.arm_retry();
                }
            } else {
                pad.bluetooth = current;
                pad.apply_bluetooth();
            }
            if (std::exchange(pad.refreshing_again, false)) {
                pad.refresh();
            }
            return 0;
        }, this, "");
    if (result < 0) {
        bluetooth = {};
        close_input();
        set_state(WaitingBluetooth, "dbus_query_failed");
        arm_retry();
    }
}

void Gamepad::apply_bluetooth() {
    header_size = 0;
    if (bluetooth.powered != 1 || !bluetooth.paired || !bluetooth.connected) {
        close_input();
    }
    if (bluetooth.powered < 0) {
        set_state(WaitingBluetooth);
    } else if (!bluetooth.powered) {
        if (state != WaitingBluetooth) set_state(WaitingBluetooth);
        request_connection();
    } else if (!bluetooth.paired) {
        sd_event_source_set_enabled(retry, SD_EVENT_OFF);
        set_state(NeedsPairing);
    } else if (!bluetooth.connected) {
        if (state != Connecting) {
            set_state(Connecting);
            // 手柄开机也会主动发起 HID 连接，先给它留出连接窗口。
            arm_retry();
        }
        request_connection();
    } else if (!input) {
        if (state != WaitingInput) {
            // 手柄也会打开 HID 通道。先让它完成，避免两端同时连接同一 PSM。
            arm_retry(incoming_hid_wait_us);
            set_state(WaitingInput);
        }
        find_input();
        if (!input) request_connection();
    }
}

void Gamepad::arm_retry(uint64_t delay_us) {
    sd_event_source_set_time_relative(retry, delay_us);
    sd_event_source_set_enabled(retry, SD_EVENT_ONESHOT);
}

void Gamepad::request_connection() {
    int retry_enabled = SD_EVENT_OFF;
    sd_event_source_get_enabled(retry, &retry_enabled);
    if (connection_call || retry_enabled != SD_EVENT_OFF) {
        return;
    }
    const auto finished = [](sd_bus_message* message, void* data, sd_bus_error*) {
        auto& pad = *static_cast<Gamepad*>(data);
        pad.connection_call = sd_bus_slot_unref(pad.connection_call);
        const auto* failure = sd_bus_message_get_error(message);
        if (pad.state == WaitingBluetooth || pad.state == Connecting) {
            if (failure && std::string_view(failure->name) != "org.bluez.Error.AlreadyConnected") {
                if (failure->message && pad.last_connect_error != failure->message) {
                    pad.last_connect_error = failure->message;
                    std::fprintf(stderr, "BlueZ: %s\n", failure->message);
                }
                pad.set_state(pad.state, failure->name);
            }
            pad.arm_retry();
        }
        pad.refresh();
        return 0;
    };
    int result;
    if (!bluetooth.powered) {
        result = sd_bus_call_method_async(bus, &connection_call, bluez, adapter_path, properties,
                                          "Set", finished, this, "ssv", adapter_interface, "Powered", "b", 1);
    } else if (bluetooth.connected) {
        // 手柄主动建立 ACL 后仍可能等主机打开 HID 通道。
        result = sd_bus_call_method_async(bus, &connection_call, bluez, device_path.c_str(), device_interface,
                                          "ConnectProfile", finished, this, "s", hid_profile);
        if (result >= 0) arm_retry();
    } else {
        result = sd_bus_call_method_async(bus, &connection_call, bluez, device_path.c_str(), device_interface,
                                          "Connect", finished, this, "");
    }
    if (result < 0) {
        set_state(state, "dbus_request_failed");
        arm_retry();
    }
}

bool Gamepad::open_input(const char* path) {
    input_fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (input_fd < 0) return false;

    char uniq[64]{};
    if (ioctl(input_fd, EVIOCGUNIQ(sizeof(uniq) - 1), uniq) < 0
        || strcasecmp(uniq, address.c_str()) != 0
        || libevdev_new_from_fd(input_fd, &input) < 0
        || libevdev_get_id_bustype(input) != BUS_BLUETOOTH
        || !libevdev_has_event_code(input, EV_KEY, button_codes.front())) {
        close_input();
        return false;
    }
    for (size_t i = 0; i < axis_codes.size(); ++i) {
        const input_absinfo* bounds = libevdev_get_abs_info(input, axis_codes[i]);
        if (!bounds || bounds->maximum <= bounds->minimum) {
            close_input();
            return false;
        }
        if (i < scales.size()) {
            const double span = static_cast<double>(bounds->maximum) - bounds->minimum;
            const bool trigger = i >= 4;
            const double center = bounds->minimum + (trigger ? 0.0 : (static_cast<int64_t>(span) + 1) / 2);
            if (center == bounds->maximum) {
                close_input();
                return false;
            }
            scales[i] = {center, trigger ? 0.0 : 1.0 / (center - bounds->minimum),
                         1.0 / (bounds->maximum - center)};
        }
    }
    const int result = sd_event_add_io(loop, &input_watch, input_fd, EPOLLIN,
        [](sd_event_source*, int, uint32_t events, void* data) {
            static_cast<Gamepad*>(data)->input_ready(events);
            return 0;
        }, this);
    if (result < 0) {
        close_input();
        set_state(WaitingInput, "input_watch_failed");
        return false;
    }
    event_name = std::strrchr(path, '/') + 1;
    std::fprintf(stderr, "input=%s uniq=%s\n", path, uniq);
    commit_input(false);
    return true;
}

void Gamepad::find_input() {
    DIR* directory = opendir("/dev/input");
    if (!directory) return;
    while (const dirent* node = readdir(directory)) {
        if (std::strncmp(node->d_name, "event", 5) == 0
            && open_input((std::string("/dev/input/") + node->d_name).c_str())) {
            break;
        }
    }
    closedir(directory);
}

void Gamepad::close_input() {
    if (input && rumble_timer) {
        int enabled = SD_EVENT_OFF;
        sd_event_source_get_enabled(rumble_timer, &enabled);
        if (enabled != SD_EVENT_OFF) {
            sd_event_source_set_enabled(rumble_timer, SD_EVENT_OFF);
            stop_rumble();
        }
    }
    input_watch = sd_event_source_unref(input_watch);
    libevdev_free(input);
    input = nullptr;
    if (input_fd >= 0) {
        close(input_fd);
        input_fd = -1;
    }
    event_name = "-";
    header_size = 0;
    input_time_ns = 0;
    syncing = false;
    controls = {};
    values_changed = true;
}

void Gamepad::commit_input(bool received) {
    if (received) {
        ++input_seq;
        input_time_ns = monotonic_ns();
    }
    Controls next;
    for (size_t i = 0; i < axis_codes.size(); ++i) {
        next.axes[i] = libevdev_get_event_value(input, EV_ABS, axis_codes[i]);
    }
    for (size_t i = 0; i < button_codes.size(); ++i) {
        if (libevdev_get_event_value(input, EV_KEY, button_codes[i]) != 0) {
            next.buttons |= 1u << i;
        }
    }
    const bool edge = next.buttons != controls.buttons
                      || next.axes[6] != controls.axes[6] || next.axes[7] != controls.axes[7];
    values_changed = values_changed || edge || next.axes != controls.axes;
    controls = next;
    if (state != Online) {
        sd_event_source_set_enabled(retry, SD_EVENT_OFF);
        last_connect_error.clear();
        set_state(Online);
    } else if (edge) {
        publish();
    }
}

void Gamepad::input_ready(uint32_t events) {
    int result = -ENODEV;
    if (!(events & (EPOLLERR | EPOLLHUP))) {
        input_event event{};
        for (;;) {
            result = libevdev_next_event(input, syncing ? LIBEVDEV_READ_FLAG_SYNC
                                                        : LIBEVDEV_READ_FLAG_NORMAL, &event);
            if (result == LIBEVDEV_READ_STATUS_SYNC) {
                if (!syncing) {
                    syncing = true;
                    set_state(WaitingInput, "SYN_DROPPED");
                }
            } else if (result == -EAGAIN && syncing) {
                // libevdev 已丢弃失效事件，并用内核快照恢复控件值。
                syncing = false;
                commit_input(true);
            } else if (result == -EAGAIN || result == -EINTR) {
                return;
            } else if (result < 0) {
                break;
            } else if (event.type == EV_SYN && event.code == SYN_REPORT) {
                commit_input(true);
            }
        }
    }
    close_input();
    set_state(WaitingInput, "errno_" + std::to_string(-result));
    refresh();
}

int Gamepad::run() {
    std::replace(device_path.begin(), device_path.end(), ':', '_');
    check(sd_event_new(&loop), "事件循环");
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    check_fd(sigprocmask(SIG_BLOCK, &signals, nullptr), "信号掩码");
    check(sd_event_add_signal(loop, nullptr, SIGINT, nullptr, nullptr), "SIGINT");
    check(sd_event_add_signal(loop, nullptr, SIGTERM, nullptr, nullptr), "SIGTERM");

    listener = bind_socket(SOCK_SEQPACKET, GAMEPAD_STATE_SOCK);
    fast_listener = bind_socket(SOCK_SEQPACKET, GAMEPAD_FAST_SOCK);
    for (int server : {listener, fast_listener}) {
        check_fd(listen(server, SOMAXCONN), "监听本地状态 socket");
        check(sd_event_add_io(loop, nullptr, server, EPOLLIN,
            [](sd_event_source*, int fd, uint32_t, void* data) {
                static_cast<Gamepad*>(data)->accept_clients(fd);
                return 0;
            }, this), "监听订阅者");
    }
    control_fd = bind_socket(SOCK_DGRAM, GAMEPAD_CONTROL_SOCK);
    check(sd_event_add_io(loop, nullptr, control_fd, EPOLLIN,
        [](sd_event_source*, int, uint32_t, void* data) {
            static_cast<Gamepad*>(data)->receive_control();
            return 0;
        }, this), "监听控制命令");
    check(sd_event_add_time(loop, &rumble_timer, CLOCK_MONOTONIC, UINT64_MAX, 1'000,
        [](sd_event_source*, uint64_t, void* data) {
            static_cast<Gamepad*>(data)->stop_rumble();
            return 0;
        }, this), "停震定时器");
    check(sd_event_source_set_enabled(rumble_timer, SD_EVENT_OFF), "关闭初始停震定时器");
    heartbeat_fd = check_fd(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC),
                            "创建 50 Hz 定时器");
    check(sd_event_add_io(loop, nullptr, heartbeat_fd, EPOLLIN,
        [](sd_event_source*, int fd, uint32_t, void* data) {
            uint64_t expired;
            if (read(fd, &expired, sizeof(expired)) == sizeof(expired)) {
                auto& pad = *static_cast<Gamepad*>(data);
                if (pad.heartbeat_us == fast_publish_us) {
                    constexpr uint64_t divider = publish_us / fast_publish_us;
                    const uint64_t ticks = pad.regular_ticks + expired;
                    pad.regular_ticks = ticks % divider;
                    pad.publish(ticks >= divider, true);
                } else {
                    pad.publish(true, false);
                }
            }
            return 0;
        }, this), "状态发布定时器");
    check(sd_event_add_time(loop, &retry, CLOCK_MONOTONIC, UINT64_MAX, 10'000,
        [](sd_event_source*, uint64_t, void* data) {
            static_cast<Gamepad*>(data)->refresh();
            return 0;
        }, this), "重连定时器");
    check(sd_event_source_set_enabled(retry, SD_EVENT_OFF), "关闭初始重连定时器");

    notify_fd = check_fd(inotify_init1(IN_NONBLOCK | IN_CLOEXEC), "inotify");
    check_fd(inotify_add_watch(notify_fd, "/dev/input", IN_CREATE | IN_ATTRIB | IN_MOVED_TO),
             "监视 /dev/input");
    check(sd_event_add_io(loop, nullptr, notify_fd, EPOLLIN,
        [](sd_event_source*, int fd, uint32_t, void* data) {
            auto& pad = *static_cast<Gamepad*>(data);
            char pending[4096];
            while (read(fd, pending, sizeof(pending)) > 0) {}
            // udev 设置节点权限时会再收到 IN_ATTRIB。
            if (pad.state == WaitingInput && pad.bluetooth.connected && !pad.input) {
                pad.find_input();
            }
            return 0;
        }, this), "监听输入节点变化");

    check(sd_bus_open_system(&bus), "连接系统 D-Bus");
    check(sd_bus_attach_event(bus, loop, 0), "监听 D-Bus");
    for (const char* path : {adapter_path, device_path.c_str()}) {
        check(sd_bus_match_signal(bus, nullptr, bluez, path, properties, "PropertiesChanged",
            [](sd_bus_message* message, void* data, sd_bus_error*) {
                const char* interface;
                if (sd_bus_message_read(message, "s", &interface) > 0
                    && (std::string_view(interface) == adapter_interface
                        || std::string_view(interface) == device_interface)) {
                    static_cast<Gamepad*>(data)->refresh();
                }
                return 0;
            }, this), "订阅蓝牙属性变化");
        const std::string match = "type='signal',sender='org.bluez',"
            "interface='org.freedesktop.DBus.ObjectManager',arg0path='" + std::string(path) + "'";
        check(sd_bus_add_match(bus, nullptr, match.c_str(),
            [](sd_bus_message*, void* data, sd_bus_error*) {
                static_cast<Gamepad*>(data)->refresh();
                return 0;
            }, this), "订阅蓝牙设备变化");
    }
    check(sd_bus_add_match(bus, nullptr,
        "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
        "member='NameOwnerChanged',arg0='org.bluez'",
        [](sd_bus_message* message, void* data, sd_bus_error*) {
            auto& pad = *static_cast<Gamepad*>(data);
            const char *name, *old_owner, *new_owner;
            if (sd_bus_message_read(message, "sss", &name, &old_owner, &new_owner) <= 0) return 0;
            pad.snapshot_call = sd_bus_slot_unref(pad.snapshot_call);
            pad.connection_call = sd_bus_slot_unref(pad.connection_call);
            pad.refreshing_again = false;
            sd_event_source_set_enabled(pad.retry, SD_EVENT_OFF);
            pad.bluetooth = {};
            pad.close_input();
            pad.set_state(WaitingBluetooth);
            if (*new_owner) pad.refresh();
            return 0;
        }, this), "订阅 BlueZ 进程变化");

    std::fprintf(stderr, "gamepad ready %s %s\n", address.c_str(), GAMEPAD_STATE_SOCK);
    refresh();
    check(sd_notify(0, "READY=1"), "通知服务就绪");
    return check(sd_event_loop(loop), "运行事件循环");
}

}  // namespace

int main() {
    try {
        std::ifstream config(GAMEPAD_CONFIG);
        std::string line;
        if (!std::getline(config, line) || line.compare(0, 8, "address=") != 0 || line.size() != 25) {
            std::fprintf(stderr, "%s: expected address=<MAC>\n", GAMEPAD_CONFIG);
            return 1;
        }
        address = line.substr(8);
        for (char& ch : address) if (ch >= 'a' && ch <= 'f') ch -= 'a' - 'A';
        return Gamepad().run();
    } catch (const std::system_error& failure) {
        std::fprintf(stderr, "%s\n", failure.what());
        return 1;
    }
}
