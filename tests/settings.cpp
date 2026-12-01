#include "base64.hpp"
#include "controls.hpp"
#include "json_strings.hpp"
#include "settings.hpp"
#include <microduck/ipc/unix_address.hpp>
#include <cassert>

int main() {
    MppEncConfig config{};
    for (auto value : {"width=64", "width=1920", "height=64", "height=1080", "fps=1", "fps=30",
                       "bitrate_kbps=200", "bitrate_kbps=12000", "quality=10", "quality=99",
                       "gop=1", "gop=300", "codec=h264", "codec=h265", "codec=mjpeg",
                       "vflip=0", "hflip=1"}) assert(setting(config, value));
    assert(config.width == 1920 && config.height == 1080 && config.fps == 30 && config.quality == 99);
    assert(config.bitrate_kbps == 12000 && config.gop == 300 && config.codec == CamCodec::Mjpeg);
    assert(config.hflip && !config.vflip);
    for (auto value : {"fps", "width=65", "height=1088", "fps=0", "fps=31", "fps=2x", "fps=-1",
                       "fps=4294967296", "bitrate_kbps=199", "quality=100", "gop=301", "codec=av1",
                       "vflip=yes", "wide=800"}) assert(!setting(config, value));
    assert(config.fps == 30 && config.codec == CamCodec::Mjpeg);

    Rumble rumble;
    assert(parse_rumble("rumble 0 0 0 0 0", rumble));
    assert(parse_rumble("rumble 100 1 0 99 2550", rumble));
    assert((rumble.motors == std::array<int, 4>{100, 1, 0, 99}) && rumble.duration == 2550);
    for (auto value : {"stop", "rumble 0 0 0 0", "rumble 1 0 0 0 0", "rumble -1 0 0 0 10",
                       "rumble 101 0 0 0 10", "rumble 1 0 0 0 1", "rumble 1 0 0 0 2560",
                       "rumble 1 0 0 0 10x"}) assert(!parse_rumble(value, rumble));
    AxisScale stick{1, 0.25, 0.5}, trigger{0, 0, 0.25};
    assert(stick.normalize(-10) == -1 && stick.normalize(0) == -0.25 && stick.normalize(1) == 0);
    assert(stick.normalize(2) == 0.5 && stick.normalize(20) == 1);
    assert(trigger.normalize(-1) == 0 && trigger.normalize(2) == 0.5 && trigger.normalize(6) == 1);

    sockaddr_un address{};
    std::string path(sizeof address.sun_path - 1, 'x');
    assert(unix_address(address, path) && address.sun_family == AF_UNIX && address.sun_path == path);
    assert(!unix_address(address, path + "x") && errno == ENAMETOOLONG);

    using namespace microduck::speech;
    std::string controls{"\"\\\b\f\n\r\t\0\x1f", 9};
    assert(json_str("{\"text\":\"" + json_escape(controls) + "\"}", "text") == controls);
    assert(json_str(R"({"x":{"text":"part"},"text":"\u96ea\ud83e\udd86"})", "text") == u8"雪🦆");
    assert(json_bool(R"({"done":true})", "done") && !json_bool(R"({"done":false})", "done"));
    assert(json_str(R"({"text":"unfinished)", "text").empty());
    for (auto text : { "\\", "\\x", "\\u001", "\\u00:@", "\\udc00",
                      "\\ud800x", "\\ud800\\u0001", "raw\ncontrol"}) {
        std::string json = "{\"text\":\"" + std::string(text);
        json += "\"}";
        assert(json_str(json, "text").empty());
    }
    std::string sample(48, 'a');
    assert(base64(reinterpret_cast<const unsigned char*>(sample.data()), sample.size()) ==
           "YWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFhYWFh");
}
