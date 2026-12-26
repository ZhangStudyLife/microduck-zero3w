#include <microduck/bridge.hpp>
#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>
#include <microduck/tof.hpp>
#include "cam_stream.hpp"
#include "cam_webrtc.hpp"
#include "presence.hpp"
#include "thermal_monitor.hpp"
#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/http.h>
#include <json-c/json.h>

#include <arpa/inet.h>
#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <iostream>
#include <list>
#include <memory>
#include <netinet/tcp.h>
#include <signal.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;

constexpr std::string_view unavailable = R"({"online":false,"state":"unavailable","age_ms":-1})";
constexpr int send_buffer = 16384;
constexpr timeval tick_interval{0, 250000};
constexpr timeval control_timeout{2, 500000};

} // namespace

int local_socket(int type, const char* path) {
    sockaddr_un address{};
    if (!unix_address(address, path)) return -1;
    const int fd = socket(AF_UNIX, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    const sockaddr_un local{AF_UNIX, {}};
    if (type == SOCK_DGRAM &&
        bind(fd, reinterpret_cast<const sockaddr*>(&local), offsetof(sockaddr_un, sun_path)) < 0) {
        close(fd);
        return -1;
    }
    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void respond(evhttp_request* req, int code, std::string_view data) {
    evhttp_add_header(evhttp_request_get_output_headers(req), "Content-Type", "application/json");
    auto* buffer = evbuffer_new();
    evbuffer_add(buffer, data.data(), data.size());
    evhttp_send_reply(req, code, nullptr, buffer);
    evbuffer_free(buffer);
}

namespace {
template <typename T>
T number(std::string_view value) {
    T result{};
    if (!value.empty()) std::from_chars(value.data(), value.data() + value.size(), result);
    return result;
}

void append_json_string(std::string& out, std::string_view value) {
    out.push_back('"');
    for (const char ch : value) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (ch == '"' || ch == '\\') {
            out.push_back('\\');
            out.push_back(ch);
        } else if (u >= 0x20) {
            out.push_back(ch);
        }
    }
    out.push_back('"');
}

std::string_view gamepad_field(std::string_view wire, std::string_view prefix) {
    const auto position = wire.find(prefix);
    if (position == std::string_view::npos) return {};
    const auto value = wire.substr(position + prefix.size());
    return value.substr(0, value.find_first_of(" \r\n"));
}

std::string gamepad_json(std::string_view wire) {
    bool online = false;
    std::int64_t stamp = 0;
    std::string_view state = "unavailable", error = "-", input = "-";
    int paired = -1, trusted = -1, connected = -1, buttons = 0, dx = 0, dy = 0;
    double lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0;

    while (!wire.empty()) {
        const auto space = wire.find_first_of(" \n\r");
        const auto field = wire.substr(0, space);
        const auto eq = field.find('=');
        if (eq != std::string_view::npos) {
            const auto key = field.substr(0, eq);
            const auto value = field.substr(eq + 1);
            if (key == "online") online = value == "1";
            else if (key == "time_ns") stamp = number<std::int64_t>(value);
            else if (key == "state") state = value;
            else if (key == "error") error = value;
            else if (key == "event") input = value;
            else if (key == "paired") paired = number<int>(value);
            else if (key == "trusted") trusted = number<int>(value);
            else if (key == "connected") connected = number<int>(value);
            else if (key == "buttons") buttons = number<int>(value);
            else if (key == "dx") dx = number<int>(value);
            else if (key == "dy") dy = number<int>(value);
            else if (key == "lx") { const double v = number<double>(value); if (std::isfinite(v)) lx = v; }
            else if (key == "ly") { const double v = number<double>(value); if (std::isfinite(v)) ly = v; }
            else if (key == "rx") { const double v = number<double>(value); if (std::isfinite(v)) rx = v; }
            else if (key == "ry") { const double v = number<double>(value); if (std::isfinite(v)) ry = v; }
            else if (key == "lt") { const double v = number<double>(value); if (std::isfinite(v)) lt = v; }
            else if (key == "rt") { const double v = number<double>(value); if (std::isfinite(v)) rt = v; }
        }
        if (space == std::string_view::npos) break;
        wire.remove_prefix(space + 1);
    }

    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now().time_since_epoch()).count();
    const auto age = stamp ? (ns - stamp) / 1000000 : -1;
    const bool is_online = online && age >= 0 && age <= 200;

    std::string out;
    out.reserve(320);
    out += R"({"state":)";
    append_json_string(out, state);
    out += R"(,"input":)";
    append_json_string(out, input);
    out += R"(,"error":)";
    append_json_string(out, error);
    char tail[256];
    const int n = std::snprintf(
        tail, sizeof(tail),
        R"(,"paired":%d,"trusted":%d,"connected":%d,"buttons":%d,"dx":%d,"dy":%d,)"
        R"("lx":%.4f,"ly":%.4f,"rx":%.4f,"ry":%.4f,"lt":%.4f,"rt":%.4f,"online":%s,"age_ms":%lld})",
        paired, trusted, connected, buttons, dx, dy, lx, ly, rx, ry, lt, rt,
        is_online ? "true" : "false", static_cast<long long>(age));
    if (n > 0) out.append(tail, std::size_t(n));
    return out;
}

struct Subscriber {
    evhttp_connection* conn;
    evhttp_request* request;
    std::string page;
};

void release_subscribers(std::list<Subscriber>& clients, std::string_view page) {
    for (auto it = clients.begin(); it != clients.end();) {
        auto& client = *it++;
        if (client.page == page) evhttp_connection_free(client.conn);
    }
}

class Feed {
public:
    Feed(event_base* base, const char* path, bool pad, std::chrono::milliseconds interval)
        : base_(base), path_(path), pad_(pad), interval_(interval), buffer_(evbuffer_new()),
          tick_(event_new(base, -1, EV_PERSIST, [](evutil_socket_t, short, void* arg) {
              static_cast<Feed*>(arg)->tick();
          }, this)) {}

    void warm(bool enabled) {
        if (warm_ == enabled) return;
        warm_ = enabled;
        if (subscribers_.empty()) update_source();
    }

    void release(std::string_view page) { release_subscribers(subscribers_, page); }

    void attach(evhttp_request* req, std::string_view page) {
        if (subscribers_.size() >= 16) {
            respond(req, 503, R"({"ok":false,"error":"viewers"})");
            return;
        }
        auto* headers = evhttp_request_get_output_headers(req);
        evhttp_add_header(headers, "Content-Type", "text/event-stream");
        evhttp_add_header(headers, "Cache-Control", "no-cache");
        evhttp_add_header(headers, "X-Accel-Buffering", "no");
        auto* conn = evhttp_request_get_connection(req);
        const int fd = bufferevent_getfd(evhttp_connection_get_bufferevent(conn));
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer));
        const int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        evhttp_connection_set_closecb(conn, [](evhttp_connection* conn, void* arg) {
            static_cast<Feed*>(arg)->detach(conn);
        }, this);
        subscribers_.push_back({conn, req, std::string(page)});
        evhttp_send_reply_start(req, 200, nullptr);
        if (subscribers_.size() == 1 && !warm_) update_source();
        if (fd_ < 0) send_event(req, unavailable);
        else if (!latest_.empty()) send_snapshot(req);
    }

private:
    void send_snapshot(evhttp_request* req) {
        if (!warm_) return send_event(req, latest_);
        // The age in a cached packet was measured before it spent time in View.
        const auto held = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - cached_at_);
        if (held > 200ms) return;
        Json packet(json_tokener_parse(latest_.c_str()), json_object_put);
        json_object* age = nullptr;
        if (!packet || !json_object_object_get_ex(packet.get(), "age_ms", &age)) return;
        if (json_object_get_int64(age) >= 0) {
            const auto total = json_object_get_int64(age) + held.count();
            if (total > 200) return;
            json_object_set_int64(age, total);
        }
        send_event(req, json_object_to_json_string_ext(packet.get(), JSON_C_TO_STRING_PLAIN));
    }

    void detach(evhttp_connection* conn) {
        for (auto it = subscribers_.begin(); it != subscribers_.end(); ++it) {
            if (it->conn != conn) continue;
            // libevent unlinks an unfinished request before signaling a remote EOF.
            if (evhttp_request_get_connection(it->request) == nullptr)
                evhttp_request_free(it->request);
            subscribers_.erase(it);
            break;
        }
        if (subscribers_.empty() && !warm_) update_source();
    }

    void update_source() {
        if (warm_ || !subscribers_.empty()) {
            event_add(tick_, &tick_interval);
            open_source();
        } else {
            event_del(tick_);
            close_source();
            latest_.clear();
        }
    }

    void open_source() {
        fd_ = local_socket(SOCK_SEQPACKET, path_);
        if (fd_ < 0) return;
        last_frame_ = Clock::now();
        next_emit_ = {};
        read_ = event_new(base_, fd_, EV_READ | EV_PERSIST, [](evutil_socket_t, short, void* arg) {
            static_cast<Feed*>(arg)->read_source();
        }, this);
        event_add(read_, nullptr);
    }

    void close_source() {
        if (read_) event_free(read_);
        read_ = nullptr;
        if (fd_ >= 0) close(fd_);
        fd_ = -1;
    }

    void tick() {
        if (fd_ >= 0 && Clock::now() - last_frame_ > (pad_ ? 300ms : 1600ms))
            close_source();
        if (fd_ >= 0) return;
        publish(unavailable);
        if (warm_ || !subscribers_.empty()) open_source();
    }

    void read_source() {
        char packet[8192];
        for (int i = 0; i < 16 && fd_ >= 0; ++i) {
            const auto size = recv(fd_, packet, sizeof(packet), MSG_DONTWAIT | MSG_TRUNC);
            if (size < 0 && errno == EAGAIN) return;
            if (size <= 0 || size > ssize_t(sizeof(packet))) {
                close_source();
                publish(unavailable);
                return;
            }
            last_frame_ = Clock::now();
            const std::string_view wire(packet, std::size_t(size));
            if (pad_) {
                const std::array<int, 4> controls{
                    number<int>(gamepad_field(wire, " buttons=")),
                    number<int>(gamepad_field(wire, " dx=")),
                    number<int>(gamepad_field(wire, " dy=")),
                    gamepad_field(wire, " online=") == "1"
                };
                const bool edge = controls != controls_;
                controls_ = controls;
                const bool due = advance_period(interval_);
                if (edge || due) {
                    // Forward full 50 Hz stream and immediate digital edges without coalescing drops.
                    publish(gamepad_json(wire));
                }
            } else if (advance_period(interval_)) {
                publish(wire);
            } else if (warm_) {
                latest_ = wire;
                cached_at_ = last_frame_;
            }
        }
    }

    bool advance_period(std::chrono::milliseconds interval) {
        if (last_frame_ < next_emit_) return false;
        next_emit_ += interval;
        if (next_emit_ <= last_frame_) next_emit_ = last_frame_ + interval;
        return true;
    }

    void send_event(evhttp_request* req, std::string_view message) {
        evbuffer_add(buffer_, "data: ", 6);
        evbuffer_add(buffer_, message.data(), message.size());
        evbuffer_add(buffer_, "\n\n", 2);
        evhttp_send_reply_chunk(req, buffer_);
    }

    void publish(std::string_view message) {
        latest_ = message;
        cached_at_ = last_frame_;
        for (auto it = subscribers_.begin(); it != subscribers_.end();) {
            const auto& client = *it++;
            auto* output = bufferevent_get_output(evhttp_connection_get_bufferevent(client.conn));
            const auto queued = evbuffer_get_length(output);
            // A live page wants the newest pose or depth grid after a network stall.
            // Its heartbeat already bounds the lifetime of an abandoned connection.
            if (warm_ && !client.page.empty() && queued) continue;
            if (queued >= send_buffer) {
                evhttp_connection_free(client.conn);
            } else {
                send_event(client.request, message);
            }
        }
    }

    event_base* base_;
    const char* path_;
    bool pad_;
    std::chrono::milliseconds interval_;
    evbuffer* buffer_;
    event* tick_;
    event* read_ = nullptr;
    int fd_ = -1;
    bool warm_ = false;
    Clock::time_point last_frame_{}, next_emit_{}, cached_at_{};
    std::array<int, 4> controls_{};
    std::list<Subscriber> subscribers_;
    std::string latest_;
};

json_object* field(json_object* body, const char* key, json_type type) {
    json_object* value = nullptr;
    if (json_object_object_get_ex(body, key, &value) && json_object_get_type(value) == type)
        return value;
    return nullptr;
}

int integer(json_object* body, const char* key) {
    const auto* value = field(body, key, json_type_int);
    const auto n = value ? json_object_get_int64(value) : -1;
    return n >= 0 && n <= 6000000 ? int(n) : -1;
}

std::string encode_tof(std::string_view action, json_object* body) {
    if (action == "status" || action == "scan" || action == "sleep" ||
        action == "wake" || action == "reset" || action == "save") return std::string(action);
    if (action != "set" || json_object_object_length(body) == 0) return {};
    const int resolution = integer(body, "resolution");
    std::string command = "set";
    json_object_object_foreach(body, key, value) {
        const std::string_view name(key);
        std::string wire;
        if (name == "target_order" || name == "ranging_mode") {
            if (!json_object_is_type(value, json_type_string)) return {};
            wire.assign(json_object_get_string(value), json_object_get_string_len(value));
            if (name == "target_order" && wire != "closest" && wire != "strongest") return {};
            if (name == "ranging_mode" && wire != "continuous" && wire != "autonomous") return {};
        } else if (name == "hflip" || name == "vflip") {
            if (!json_object_is_type(value, json_type_boolean)) return {};
            wire = json_object_get_boolean(value) ? "1" : "0";
        } else {
            const int n = integer(body, key);
            if (!((name == "resolution" && (n == 16 || n == 64)) ||
                  (name == "freq_hz" && n >= 1 && n <= (resolution == 64 ? 15 : 60)) ||
                  (name == "spi_hz" && n >= microduck::tof::spi_min_hz && n <= microduck::tof::spi_max_hz) ||
                  (name == "integration_ms" && n >= 2 && n <= 1000) ||
                  (name == "sharpener_pct" && n >= 0 && n <= 99) ||
                  (name == "idle_sleep_ms" && n >= 0 && n <= 600000) ||
                  (name == "rotate_deg" && (n == 0 || n == 90 || n == 180 || n == 270)))) return {};
            wire = std::to_string(n);
        }
        command += " " + std::string(name) + "=" + wire;
    }
    return command;
}

std::string encode(std::string_view module, std::string_view action, json_object* body) {
    if (module == "control") {
        if (action!="imu-bed" && action!="imu-stand" &&
            action!="connect" && action!="calibrate" && action!="start" && action!="shadow" &&
            action!="command" && action!="reset" && action!="stop") return {};
        auto* token=field(body,"session",json_type_string);
        auto seq=integer(body,"seq"), key=integer(body,"key");
        if (!token || json_object_get_string_len(token)!=32 || seq<=0 || key<0 || key>6) return {};
        std::string id(json_object_get_string(token),32);
        if (id.find_first_not_of("0123456789abcdef")!=std::string::npos) return {};
        auto now=std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
        return std::string(action)+" "+id+" "+std::to_string(seq)+" "+std::to_string(now)+" "+std::to_string(key);
    }
    if (module == "tof") return encode_tof(action, body);
    if (module == "gamepad" && action == "rumble") {
        const int left = integer(body, "left"), right = integer(body, "right"), duration = integer(body, "duration");
        if (left >= 0 && left <= 100 && right >= 0 && right <= 100 && duration >= 0 &&
            duration <= 2550 && duration % 10 == 0 && (duration || (!left && !right))) {
            return "rumble " + std::to_string(left) + " " + std::to_string(right) + " 0 0 " + std::to_string(duration);
        }
    }
    if (module == "cam") {
        if (action == "status" || action == "keyframe" || action == "save") return std::string(action);
        if (action != "set" || json_object_object_length(body) == 0) return {};
        std::string command = "set";
        json_object_object_foreach(body, key, value) {
            const std::string_view name(key);
            std::string wire;
            if (name == "codec") {
                if (!json_object_is_type(value, json_type_string)) return {};
                wire.assign(json_object_get_string(value), json_object_get_string_len(value));
                if (wire != "h264" && wire != "h265" && wire != "mjpeg") return {};
            } else if (name == "hflip" || name == "vflip") {
                if (!json_object_is_type(value, json_type_boolean)) return {};
                wire = json_object_get_boolean(value) ? "1" : "0";
            } else {
                const int n = integer(body, key);
                if (!((name == "width" && n >= 64 && n <= 1920 && n % 8 == 0) ||
                      (name == "height" && n >= 64 && n <= 1080 && n % 8 == 0) ||
                      (name == "fps" && n >= 1 && n <= 30) ||
                      (name == "bitrate_kbps" && n >= 200 && n <= 12000) ||
                      (name == "quality" && n >= 10 && n <= 99) ||
                      (name == "gop" && n >= 1 && n <= 300))) return {};
                wire = std::to_string(n);
            }
            command += " " + std::string(key) + "=" + wire;
        }
        return command;
    }
    if (module == "imu") {
        if (action == "firmware" || action == "debug" || action == "params" || action == "scan") return std::string(action);
        if (action == "set") {
            const int baud = integer(body, "baud"), rate = integer(body, "rate"), mask = integer(body, "mask");
            constexpr int rates[] = {50, 100};
            bool valid_rate = false;
            for (const int option : rates) valid_rate |= rate == option;
            if ((baud == 115200 || baud == 460800 || baud == 921600 || baud == 1000000 ||
                 baud == 2000000 || baud == 3000000 || baud == 4000000 || baud == 6000000) &&
                valid_rate && mask == 10) {
                return "set " + std::to_string(baud) + " " + std::to_string(rate) + " " + std::to_string(mask);
            }
        }
        if (action == "cal") {
            if (auto* value = field(body, "action", json_type_string)) {
                constexpr std::string_view actions[] = {"gyro", "accel", "capture", "solve", "cancel"};
                const std::string_view name(json_object_get_string(value),
                                            json_object_get_string_len(value));
                for (int i = 0; i < 5; ++i) if (name == actions[i]) return "cal " + std::to_string(i + 1);
            }
        }
        if (action == "save" && json_object_get_boolean(field(body, "confirm", json_type_boolean)))
            return "save";
    }
    return {};
}

class Control {
public:
    Control(event_base* base, const char* path, bool pad) : base_(base), path_(path), pad_(pad) {}

    void send(evhttp_request* req, std::string_view command, bool mutates) {
        if (fd_ >= 0) {
            respond(req, 409, R"({"ok":false,"error":"busy"})");
            return;
        }
        fd_ = local_socket(SOCK_DGRAM, path_);
        if (fd_ < 0) {
            respond(req, 503, R"({"ok":false,"error":"offline"})");
            return;
        }
        if (::send(fd_, command.data(), command.size(), MSG_NOSIGNAL) != ssize_t(command.size())) {
            close(fd_);
            fd_ = -1;
            respond(req, 503, R"({"ok":false,"error":"service"})");
            return;
        }
        request_ = req;
        mutates_ = mutates;
        evhttp_connection_set_closecb(evhttp_request_get_connection(req), [](evhttp_connection*, void* arg) {
            auto& control = *static_cast<Control*>(arg);
            if (evhttp_request_get_connection(control.request_) == nullptr)
                evhttp_request_free(control.request_);
            control.request_ = nullptr;
        }, this);
        reply_ = event_new(base_, fd_, EV_READ, [](evutil_socket_t, short events, void* arg) {
            static_cast<Control*>(arg)->finish(events);
        }, this);
        event_add(reply_, &control_timeout);
    }

private:
    void finish(short events) {
        char packet[8193]{};
        const auto received = events & EV_READ ? recv(fd_, packet, sizeof(packet) - 1, MSG_DONTWAIT) : -1;
        event_free(reply_);
        close(fd_);
        fd_ = -1;
        if (!request_) return;

        auto* req = request_;
        request_ = nullptr;
        evhttp_connection_set_closecb(evhttp_request_get_connection(req), nullptr, nullptr);
        if (received <= 0) {
            respond(req, 504, mutates_ ? R"({"ok":false,"error":"timeout","uncertain":true})" :
                                        R"({"ok":false,"error":"timeout"})");
            return;
        }
        if (pad_) {
            std::string_view text(packet, std::size_t(received));
            if (text.back() == '\n') text.remove_suffix(1);
            const bool ok = text.substr(0, 3) == "ok ";
            if (text.substr(0, 6) == "error=") text.remove_prefix(6);
            Json result(json_object_new_object(), json_object_put);
            json_object_object_add(result.get(), "ok", json_object_new_boolean(ok));
            json_object_object_add(result.get(), ok ? "reply" : "error",
                                   json_object_new_string_len(text.data(), int(text.size())));
            respond(req, ok ? 200 : 422, json_object_to_json_string_ext(result.get(), JSON_C_TO_STRING_PLAIN));
            return;
        }

        Json result(json_tokener_parse(packet), json_object_put);
        if (!result) {
            respond(req, 502, R"({"ok":false,"error":"service"})");
            return;
        }
        int code = 422;
        if (json_object_get_boolean(field(result.get(), "ok", json_type_boolean))) code = 200;
        if (auto* error = field(result.get(), "error", json_type_string)) {
            const std::string_view reason = json_object_get_string(error);
            if (reason == "busy") code = 409;
            if (reason == "offline") code = 503;
            if (reason == "timeout") code = 504;
        }
        respond(req, code, {packet, std::size_t(received)});
    }

    event_base* base_;
    const char* path_;
    bool pad_;
    int fd_ = -1;
    bool mutates_ = false;
    event* reply_ = nullptr;
    evhttp_request* request_ = nullptr;
};

bool same_origin(evhttp_request* req, std::string& local_ip) {
    auto* socket_buffer = evhttp_connection_get_bufferevent(evhttp_request_get_connection(req));
    sockaddr_in local{};
    socklen_t length = sizeof(local);
    char host[INET_ADDRSTRLEN]{};
    if (getsockname(bufferevent_getfd(socket_buffer), reinterpret_cast<sockaddr*>(&local), &length) < 0 ||
        local.sin_family != AF_INET || !inet_ntop(AF_INET, &local.sin_addr, host, sizeof(host)))
        return false;
    local_ip = host;
    const auto expected = local_ip + ":" + std::to_string(ntohs(local.sin_port));
    auto* headers = evhttp_request_get_input_headers(req);
    const char* requested = evhttp_find_header(headers, "Host");
    const char* origin = evhttp_find_header(headers, "Origin");
    return requested && origin && requested == expected && origin == "http://" + expected;
}

bool accepts_gzip(const char* header) {
    std::string_view rest = header ? header : "";
    while (!rest.empty()) {
        const auto comma = rest.find(',');
        auto item = rest.substr(0, comma);
        const auto first = item.find_first_not_of(" \t");
        if (first != item.npos) item.remove_prefix(first);
        if (item.substr(0, item.find_first_of("; \t")) == "gzip") {
            const auto q = item.find("q=");
            return q == item.npos || std::strtod(item.data() + q + 2, nullptr) > 0;
        }
        if (comma == rest.npos) break;
        rest.remove_prefix(comma + 1);
    }
    return false;
}

void send_file(evhttp_request* req, const char* file, const char* mime) {
    const std::string path = std::string(VIEW_STATIC_DIR) + file;
    auto* input = evhttp_request_get_input_headers(req);
    const bool gzip = std::string_view(file) != "/index.html" &&
                      accepts_gzip(evhttp_find_header(input, "Accept-Encoding"));
    const int fd = open((gzip ? path + ".gz" : path).c_str(), O_RDONLY | O_CLOEXEC);
    struct stat info{};
    if (fd < 0 || fstat(fd, &info) < 0) {
        if (fd >= 0) close(fd);
        evhttp_send_error(req, 404, nullptr);
        return;
    }
    auto* headers = evhttp_request_get_output_headers(req);
    evhttp_add_header(headers, "Content-Type", mime);
    evhttp_add_header(headers, "Cache-Control", "no-cache");
    evhttp_add_header(headers, "Vary", "Accept-Encoding");
    if (gzip) evhttp_add_header(headers, "Content-Encoding", "gzip");
    const auto tag = "W/\"" + std::to_string(info.st_ino) + "-" + std::to_string(info.st_size) + "-" +
                     std::to_string(info.st_ctim.tv_sec) + "-" + std::to_string(info.st_ctim.tv_nsec) + "\"";
    evhttp_add_header(headers, "ETag", tag.c_str());
    const char* match = evhttp_find_header(input, "If-None-Match");
    if (match && (tag == match || std::string_view(match) == "*")) {
        close(fd);
        evhttp_send_reply(req, 304, nullptr, nullptr);
        return;
    }
    auto* buffer = evbuffer_new();
    if (evbuffer_add_file(buffer, fd, 0, info.st_size) < 0) {
        close(fd);
        evhttp_send_error(req, 500, nullptr);
    } else {
        evhttp_send_reply(req, 200, nullptr, buffer);
    }
    evbuffer_free(buffer);
}

class VoiceBridge {
public:
    VoiceBridge(event_base* base, const char* path)
        : base_(base), path_(path), buffer_(evbuffer_new()),
          tick_(event_new(base, -1, EV_PERSIST, [](evutil_socket_t, short, void* arg) {
              static_cast<VoiceBridge*>(arg)->tick();
          }, this)) {}

    void release(std::string_view page) { release_subscribers(subscribers_, page); }

    void attach(evhttp_request* req, std::string_view page) {
        if (subscribers_.size() >= 16) {
            respond(req, 503, R"({"ok":false,"error":"viewers"})");
            return;
        }
        auto* headers = evhttp_request_get_output_headers(req);
        evhttp_add_header(headers, "Content-Type", "text/event-stream");
        evhttp_add_header(headers, "Cache-Control", "no-cache");
        evhttp_add_header(headers, "X-Accel-Buffering", "no");
        auto* conn = evhttp_request_get_connection(req);
        const int fd = bufferevent_getfd(evhttp_connection_get_bufferevent(conn));
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer));
        const int nodelay = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
        evhttp_connection_set_closecb(conn, [](evhttp_connection* conn, void* arg) {
            static_cast<VoiceBridge*>(arg)->detach(conn);
        }, this);
        subscribers_.push_back({conn, req, std::string(page)});
        evhttp_send_reply_start(req, 200, nullptr);
        if (subscribers_.size() == 1 && fd_ < 0) {
            event_add(tick_, &voice_tick_interval);
            open_source();
        }
        send_event(req, latest_status_.empty() ? unavailable : std::string_view(latest_status_));
        for (const auto& item : sessions_) send_event(req, item);
        for (const auto& item : history_) send_event(req, item);
    }

    void handle_post(evhttp_request* req, std::string_view action, json_object* body) {
        if (action == "clear") {
            history_.clear();
            respond(req, 200, R"({"ok":true})");
            return;
        }
        if (action == "clear_sessions") {
            sessions_.clear();
            respond(req, 200, R"({"ok":true})");
            return;
        }
        if (action != "status" && action != "wake" && action != "stop" &&
            action != "save" && action != "set") {
            respond(req, 404, R"({"ok":false,"error":"arguments"})");
            return;
        }
        if (fd_ < 0) {
            open_source();
            if (fd_ < 0) {
                respond(req, 503, R"({"ok":false,"error":"offline"})");
                return;
            }
        }
        if (pending_req_) {
            respond(req, 409, R"({"ok":false,"error":"busy"})");
            return;
        }
        std::string cmd;
        if (action == "set") {
            if (!body || !json_object_is_type(body, json_type_object)) {
                respond(req, 400, R"({"ok":false,"error":"arguments"})");
                return;
            }
            json_object_object_add(body, "cmd", json_object_new_string("set"));
            cmd = json_object_to_json_string_ext(body, JSON_C_TO_STRING_PLAIN);
            cmd.push_back('\n');
        } else {
            cmd = std::string(R"({"cmd":")") + std::string(action) + "\"}\n";
        }
        if (::send(fd_, cmd.data(), cmd.size(), MSG_NOSIGNAL) != ssize_t(cmd.size())) {
            close_source();
            respond(req, 503, R"({"ok":false,"error":"service"})");
            return;
        }
        pending_req_ = req;
        pending_action_ = std::string(action);
        evhttp_connection_set_closecb(evhttp_request_get_connection(req), [](evhttp_connection*, void* arg) {
            auto& self = *static_cast<VoiceBridge*>(arg);
            if (self.pending_req_ && evhttp_request_get_connection(self.pending_req_) == nullptr)
                evhttp_request_free(self.pending_req_);
            self.pending_req_ = nullptr;
        }, this);
        if (!cmd_timer_) {
            cmd_timer_ = event_new(base_, -1, 0, [](evutil_socket_t, short, void* arg) {
                static_cast<VoiceBridge*>(arg)->on_cmd_timeout();
            }, this);
        }
        constexpr timeval voice_timeout{8, 0};
        event_add(cmd_timer_, &voice_timeout);
    }

private:
    static constexpr timeval voice_tick_interval{0, 500000};

    void detach(evhttp_connection* conn) {
        for (auto it = subscribers_.begin(); it != subscribers_.end(); ++it) {
            if (it->conn != conn) continue;
            if (evhttp_request_get_connection(it->request) == nullptr)
                evhttp_request_free(it->request);
            subscribers_.erase(it);
            break;
        }
        if (subscribers_.empty() && !pending_req_) {
            event_del(tick_);
            close_source();
        }
    }

    void open_source() {
        fd_ = local_socket(SOCK_STREAM, path_);
        if (fd_ < 0) return;
        recv_buf_.clear();
        read_ = event_new(base_, fd_, EV_READ | EV_PERSIST, [](evutil_socket_t, short, void* arg) {
            static_cast<VoiceBridge*>(arg)->read_source();
        }, this);
        event_add(read_, nullptr);
        constexpr std::string_view init_cmd = "{\"cmd\":\"status\"}\n";
        ::send(fd_, init_cmd.data(), init_cmd.size(), MSG_NOSIGNAL);
    }

    void close_source() {
        if (read_) event_free(read_);
        read_ = nullptr;
        if (fd_ >= 0) close(fd_);
        fd_ = -1;
        recv_buf_.clear();
        latest_status_.clear();
        if (pending_req_) {
            if (cmd_timer_) event_del(cmd_timer_);
            auto* req = pending_req_;
            pending_req_ = nullptr;
            evhttp_connection_set_closecb(evhttp_request_get_connection(req), nullptr, nullptr);
            respond(req, 503, R"({"ok":false,"error":"offline"})");
        }
    }

    void on_cmd_timeout() {
        if (!pending_req_) return;
        auto* req = pending_req_;
        pending_req_ = nullptr;
        evhttp_connection_set_closecb(evhttp_request_get_connection(req), nullptr, nullptr);
        respond(req, 504, R"({"ok":false,"error":"timeout"})");
    }

    void tick() {
        if (fd_ < 0 && !subscribers_.empty()) {
            publish(unavailable);
            open_source();
        }
    }

    void read_source() {
        char buf[4096];
        for (int i = 0; i < 16 && fd_ >= 0; ++i) {
            const auto n = recv(fd_, buf, sizeof(buf), MSG_DONTWAIT);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n <= 0) {
                close_source();
                publish(unavailable);
                return;
            }
            recv_buf_.append(buf, std::size_t(n));
            std::size_t pos = 0;
            while (true) {
                const auto nl = recv_buf_.find('\n', pos);
                if (nl == std::string::npos) break;
                const std::string_view line(recv_buf_.data() + pos, nl - pos);
                pos = nl + 1;
                if (!line.empty()) handle_line(line);
            }
            if (pos > 0) recv_buf_.erase(0, pos);
            if (recv_buf_.size() > 65536) recv_buf_.clear();
        }
    }

    void handle_line(std::string_view line) {
        Json parsed(json_tokener_parse(std::string(line).c_str()), json_object_put);
        if (!parsed) return;
        auto* ev_obj = field(parsed.get(), "ev", json_type_string);
        const std::string_view ev = ev_obj ? json_object_get_string(ev_obj) : "";

        if (pending_req_ && ev == pending_action_) {
            if (cmd_timer_) event_del(cmd_timer_);
            auto* req = pending_req_;
            pending_req_ = nullptr;
            evhttp_connection_set_closecb(evhttp_request_get_connection(req), nullptr, nullptr);
            auto* ok_obj = field(parsed.get(), "ok", json_type_boolean);
            const bool ok = !ok_obj || json_object_get_boolean(ok_obj);
            respond(req, ok ? 200 : 422, line);
        }

        if (ev == "status") {
            json_object_object_add(parsed.get(), "online", json_object_new_boolean(1));
            latest_status_ = json_object_to_json_string_ext(parsed.get(), JSON_C_TO_STRING_PLAIN);
            publish(latest_status_);
            return;
        }
        if (ev == "asr_session") {
            sessions_.emplace_back(line);
            if (sessions_.size() > 24) sessions_.pop_front();
            publish(line);
            return;
        }
        if (ev != "telemetry" && ev != "set" && ev != "save" && ev != "asr_partial") {
            history_.emplace_back(line);
            if (history_.size() > 80) history_.pop_front();
        }
        publish(line);
    }

    void send_event(evhttp_request* req, std::string_view message) {
        evbuffer_add(buffer_, "data: ", 6);
        evbuffer_add(buffer_, message.data(), message.size());
        evbuffer_add(buffer_, "\n\n", 2);
        evhttp_send_reply_chunk(req, buffer_);
    }

    void publish(std::string_view message) {
        for (auto it = subscribers_.begin(); it != subscribers_.end();) {
            const auto& client = *it++;
            auto* output = bufferevent_get_output(evhttp_connection_get_bufferevent(client.conn));
            if (evbuffer_get_length(output) >= send_buffer) {
                evhttp_connection_free(client.conn);
            } else {
                send_event(client.request, message);
            }
        }
    }

    event_base* base_;
    const char* path_;
    evbuffer* buffer_;
    event* tick_;
    event* read_ = nullptr;
    event* cmd_timer_ = nullptr;
    int fd_ = -1;
    std::string recv_buf_;
    std::string latest_status_;
    std::deque<std::string> history_;
    std::deque<std::string> sessions_;
    std::list<Subscriber> subscribers_;
    evhttp_request* pending_req_ = nullptr;
    std::string pending_action_;
};

std::string_view parameter(const evhttp_uri* uri, std::string_view key) {
    const auto* raw = evhttp_uri_get_query(uri);
    std::string_view query = raw ? raw : "";
    while (!query.empty()) {
        const auto end = query.find('&');
        const auto item = query.substr(0, end);
        if (item.substr(0, key.size()) == key) return item.substr(key.size());
        if (end == query.npos) break;
        query.remove_prefix(end + 1);
    }
    return {};
}

std::string thermal_json(const ThermalReading& reading) {
    const auto value = [](std::optional<int> n) { return n ? std::to_string(*n) : "null"; };
    return "{\"temperature_mc\":" + value(reading.temperature_mc) +
           ",\"frequency_khz\":" + value(reading.frequency_khz) +
           ",\"max_khz\":" + value(reading.max_khz) +
           ",\"hardware_max_khz\":" + value(reading.hardware_max_khz) +
           ",\"cooling_state\":" + value(reading.cooling_state) +
           ",\"cooling_max_state\":" + value(reading.cooling_max_state) +
           ",\"state\":" + (reading.state ? "\"" + std::string(thermal_state_name(*reading.state)) + "\"" : "null") + "}";
}

class App {
public:
    explicit App(event_base* base)
        : gamepad_(base, GAMEPAD_STATE_SOCK, true, 15ms), imu_(base, IMU_STATE_SOCK, false, 10ms),
          cam_(base, CAM_STATE_SOCK, false, 40ms), tof_(base, TOF_STATE_SOCK, false, 60ms),
          motion_(base, CONTROL_STATE_SOCK, false, 20ms), gamepad_control_(base, GAMEPAD_CONTROL_SOCK, true),
          imu_control_(base, IMU_CONTROL_SOCK, false), cam_control_(base, CAM_CONTROL_SOCK, false),
          tof_control_(base, TOF_CONTROL_SOCK, false),
          motion_cmd_(base, CONTROL_CMD_SOCK, false), connect_(base, CONTROL_START_SOCK, false),
          emergency_(base, CONTROL_CMD_SOCK, false), status_(base, CONTROL_CMD_SOCK, false),
          cam_stream_(base), cam_webrtc_(base, cam_stream_), voice_(base, VOICE_SOCK) {
        cam_stream_.set_webrtc(&cam_webrtc_);
        expiry_ = evtimer_new(base, [](evutil_socket_t, short, void* arg) {
            static_cast<App*>(arg)->sync_presence();
        }, this);
    }

    void route(evhttp_request* req) {
        const auto* uri = evhttp_request_get_evhttp_uri(req);
        if (!uri || !evhttp_uri_get_path(uri)) {
            evhttp_send_error(req, 400, nullptr);
            return;
        }
        const std::string_view path = evhttp_uri_get_path(uri);
        const auto method = evhttp_request_get_command(req);
        if (method == EVHTTP_REQ_GET && path == "/api/thermal")
            return respond(req, 200, thermal_json(thermal_.sample()));
        const auto page = parameter(uri, "page=");
        const bool video = path == "/api/cam/stream.mp4" || path == "/api/cam/stream.mjpeg";
        if (!page.empty() && !presence_.active(page, video || path == "/api/cam/webrtc/offer"))
            return respond(req, 409, R"({"ok":false,"error":"inactive"})");
        if (method == EVHTTP_REQ_GET && path == "/api/events") {
            const auto module = parameter(uri, "module=");
            if (module == "control") return motion_.attach(req, page);
            if (module == "gamepad") return gamepad_.attach(req, page);
            if (module == "cam") return cam_.attach(req, page);
            if (module == "imu") return imu_.attach(req, page);
            if (module == "tof") return tof_.attach(req, page);
            if (module == "voice") return voice_.attach(req, page);
            evhttp_send_error(req, 400, nullptr);
            return;
        }
        if (method == EVHTTP_REQ_GET && video)
            return cam_stream_.attach(req, path == "/api/cam/stream.mjpeg", page);
        if (method == EVHTTP_REQ_GET || method == EVHTTP_REQ_HEAD) {
            if (path == "/api/control/status") return status_.send(req,"status",false);
            if (path == "/static/astra.glb") return send_file(req,"/astra.glb","model/gltf-binary");
            if (path == "/static/astra.json") return send_file(req,"/astra.json","application/json");
            if (path == "/") return send_file(req, "/index.html", "text/html; charset=utf-8");
            if (path == "/static/view.css") return send_file(req, "/view.css", "text/css; charset=utf-8");
            if (path == "/static/view.js") return send_file(req, "/view.js", "application/javascript; charset=utf-8");
            if (path == "/static/scene.js") return send_file(req, "/scene.js", "application/javascript; charset=utf-8");
        }
        if (method == EVHTTP_REQ_POST) {
            if (path.substr(0,13)=="/api/control/") {
                auto action=path.substr(13);
                auto& port=action=="connect"?connect_:action=="stop"?emergency_:motion_cmd_;
                return handle(req,"control",action,port);
            }
            if (path.substr(0, 9) == "/api/tof/") return handle(req, "tof", path.substr(9), tof_control_);
            if (path.substr(0, 9) == "/api/cam/") return handle(req, "cam", path.substr(9), cam_control_);
            if (path.substr(0, 9) == "/api/imu/") return handle(req, "imu", path.substr(9), imu_control_);
            if (path.substr(0, 13) == "/api/gamepad/") return handle(req, "gamepad", path.substr(13), gamepad_control_);
            if (path == "/api/view/presence") return handle_local(req, "view", "presence");
            if (path.substr(0, 11) == "/api/voice/") return handle_local(req, "voice", path.substr(11));
        }
        evhttp_send_error(req, 404, nullptr);
    }

private:
    ThermalMonitor thermal_;
    ViewPresence presence_;
    event* expiry_ = nullptr;
    int warm_fd_ = -1;

    void release(std::string_view page, bool media_only = false) {
        cam_stream_.release(page);
        cam_webrtc_.release(page);
        if (media_only) return;
        for (Feed* feed : {&gamepad_, &imu_, &tof_, &cam_, &motion_}) feed->release(page);
        voice_.release(page);
    }

    void sync_presence() {
        const auto now = Clock::now();
        const auto next = presence_.expire(now, [this](const auto& page) { release(page); });
        const bool visible = presence_.needed();
        imu_.warm(visible);
        tof_.warm(visible);
        const bool camera = presence_.needed(true);
        if (warm_fd_ >= 0) {
            char unused;
            const auto count = recv(warm_fd_, &unused, 1, MSG_DONTWAIT | MSG_PEEK);
            if (!camera || count == 0 || (count < 0 && errno != EAGAIN && errno != EINTR)) {
                close(warm_fd_);
                warm_fd_ = -1;
            }
        }
        if (camera && warm_fd_ < 0) warm_fd_ = local_socket(SOCK_SEQPACKET, CAM_WARM_SOCK);
        if (next != Clock::time_point::max()) {
            const auto us = std::chrono::ceil<std::chrono::microseconds>(next - now).count();
            const timeval delay{us / 1000000, us % 1000000};
            evtimer_add(expiry_, &delay);
        }
    }

    void presence(evhttp_request* req, json_object* body) {
        auto* id = field(body, "id", json_type_string);
        auto* seq = field(body, "seq", json_type_int);
        auto* visible = field(body, "visible", json_type_boolean);
        auto* camera = field(body, "camera", json_type_boolean);
        if (!id || !seq || !visible || !camera || json_object_get_string_len(id) != 32)
            return respond(req, 400, R"({"ok":false,"error":"arguments"})");
        const std::string page = json_object_get_string(id);
        const bool active = json_object_get_boolean(visible);
        const bool warm = json_object_get_boolean(camera);
        if (!presence_.update(page, json_object_get_int64(seq), active, warm, Clock::now()))
            return respond(req, 409, R"({"ok":false,"error":"presence"})");
        if (!active || !warm) release(page, active);
        sync_presence();
        respond(req, 200, thermal_json(thermal_.sample()));
    }

    void handle(evhttp_request* req, std::string_view module, std::string_view action, Control& port) {
        std::string local_ip;
        if (!same_origin(req, local_ip)) {
            respond(req, 403, R"({"ok":false,"error":"origin"})");
            return;
        }
        const char* content_type = evhttp_find_header(evhttp_request_get_input_headers(req), "Content-Type");
        const std::string_view mime = content_type ? content_type : "";
        if (module == "imu" && action == "flash") {
            if (mime != "application/octet-stream")
                return respond(req, 415, R"({"ok":false,"error":"arguments"})");
            auto* input = evhttp_request_get_input_buffer(req);
            const auto size = evbuffer_get_length(input);
            if (size <= 12 || size > microduck::bridge::package_limit)
                return respond(req, 400, R"({"ok":false,"error":"package"})");
            std::string packet("flash ");
            packet.resize(6 + size);
            evbuffer_copyout(input, packet.data() + 6, size);
            return port.send(req, packet, true);
        }
        if (mime != "application/json" && mime.substr(0, 17) != "application/json;") {
            respond(req, 415, R"({"ok":false,"error":"arguments"})");
            return;
        }
        bool offer = module == "cam" && action == "webrtc/offer";
        auto* input = evhttp_request_get_input_buffer(req);
        const auto size = evbuffer_get_length(input);
        if (size > (offer ? 65536u : 4096u)) {
            respond(req, 400, R"({"ok":false,"error":"arguments"})");
            return;
        }
        std::string body(size, '\0');
        evbuffer_copyout(input, body.data(), size);
        auto* parser = json_tokener_new();
        json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
        Json input_json(json_tokener_parse_ex(parser, body.c_str(), int(size + 1)), json_object_put);
        json_tokener_free(parser);
        if (offer) {
            auto* sdp = field(input_json.get(), "sdp", json_type_string);
            auto* codec = field(input_json.get(), "codec", json_type_string);
            if (!sdp || !codec) return respond(req, 400, R"({"ok":false,"error":"arguments"})");
            int code;
            auto reply = cam_webrtc_.offer(json_object_get_string(sdp), local_ip, json_object_get_string(codec), code,
                                           parameter(evhttp_request_get_evhttp_uri(req), "page="));
            return respond(req, code, reply);
        }
        if (module == "cam" && action == "webrtc/close") {
            auto* session = field(input_json.get(), "session", json_type_string);
            if (!session || json_object_get_string_len(session) != 32)
                return respond(req, 400, R"({"ok":false,"error":"arguments"})");
            cam_webrtc_.close_session({json_object_get_string(session), 32});
            return respond(req, 200, R"({"ok":true})");
        }
        const auto command = input_json && json_object_is_type(input_json.get(), json_type_object) ?
            encode(module, action, input_json.get()) : std::string{};
        if (command.empty()) {
            respond(req, 400, R"({"ok":false,"error":"arguments"})");
            return;
        }
        const bool mutates = module == "control" || action == "cal" || action == "set" || action == "save" || action == "rumble" ||
            (module == "tof" && (action == "sleep" || action == "wake" || action == "reset"));
        port.send(req, command, mutates);
    }

    void handle_local(evhttp_request* req, std::string_view module, std::string_view action) {
        std::string local_ip;
        if (!same_origin(req, local_ip)) {
            respond(req, 403, R"({"ok":false,"error":"origin"})");
            return;
        }
        const char* content_type = evhttp_find_header(evhttp_request_get_input_headers(req), "Content-Type");
        const std::string_view mime = content_type ? content_type : "";
        if (mime != "application/json" && mime.substr(0, 17) != "application/json;") {
            respond(req, 415, R"({"ok":false,"error":"arguments"})");
            return;
        }
        auto* input = evhttp_request_get_input_buffer(req);
        const auto size = evbuffer_get_length(input);
        if (size > 4096u) {
            respond(req, 400, R"({"ok":false,"error":"arguments"})");
            return;
        }
        std::string body(size, '\0');
        evbuffer_copyout(input, body.data(), size);
        auto* parser = json_tokener_new();
        json_tokener_set_flags(parser, JSON_TOKENER_STRICT);
        Json input_json(json_tokener_parse_ex(parser, body.c_str(), int(size + 1)), json_object_put);
        json_tokener_free(parser);
        if (!input_json || !json_object_is_type(input_json.get(), json_type_object)) {
            respond(req, 400, R"({"ok":false,"error":"arguments"})");
            return;
        }
        if (module == "view") return presence(req, input_json.get());
        voice_.handle_post(req, action, input_json.get());
    }

    Feed gamepad_, imu_, cam_, tof_, motion_;
    Control gamepad_control_, imu_control_, cam_control_, tof_control_;
    Control motion_cmd_, connect_, emergency_, status_;
    CamStream cam_stream_;
    CamWebRtc cam_webrtc_;
    VoiceBridge voice_;
};
} // namespace

int main() {
    signal(SIGPIPE, SIG_IGN);
    auto* base = event_base_new();
    auto* http = base ? evhttp_new(base) : nullptr;
    if (!http || evhttp_bind_socket(http, "0.0.0.0", 8080) < 0) {
        std::cerr << "microduck-view: cannot listen on TCP port 8080\n";
        return 1;
    }
    App app(base);
    evhttp_set_max_headers_size(http, 8192);
    evhttp_set_max_body_size(http, microduck::bridge::package_limit);
    evhttp_set_timeout(http, 10);
    evhttp_set_gencb(http, [](evhttp_request* req, void* arg) {
        static_cast<App*>(arg)->route(req);
    }, &app);
    return event_base_dispatch(base) == 0 ? 0 : 1;
}
