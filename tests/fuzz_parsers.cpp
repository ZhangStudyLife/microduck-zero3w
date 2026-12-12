#include <microduck/at32_imu.hpp>
#include <microduck/tof.hpp>

#include "controls.hpp"
#include "json_strings.hpp"
#include "settings.hpp"
#include "voice_logic.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <pty.h>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>
#include <zlib.h>

namespace {
using Byte = std::uint8_t;
constexpr int rounds = 10000;

void store_le32(std::vector<Byte>& bytes, size_t offset, std::uint32_t value) {
    for (unsigned byte = 0; byte < 4; ++byte)
        bytes[offset + byte] = static_cast<Byte>(value >> (byte * 8));
}

void fuzz_packages() {
    std::mt19937 rng(0x32554d49);
    constexpr size_t max_length = at32_package_limit + 256;
    std::vector<Byte> noise(max_length * 2);
    for (Byte& byte : noise) byte = static_cast<Byte>(rng());
    for (int round = 0; round < rounds; ++round) {
        const size_t length = rng() % (max_length + 1);
        const size_t offset = rng() % max_length;
        At32ImuFirmware result{};
        // An exact-length buffer lets ASan detect reads past the caller's extent.
        std::vector<Byte> input(noise.begin() + offset, noise.begin() + offset + length);
        assert(!at32_package(input.data(), input.size(), result));

        const size_t payload = round == 0 ? at32_package_limit - 12 : rng() % 257 + 1;
        std::vector<Byte> valid(payload + 12);
        std::copy_n(noise.data() + offset, payload, valid.data() + 12);
        store_le32(valid, 0, 0x32554d49);
        store_le32(valid, 4, static_cast<std::uint32_t>(payload));
        const auto crc = static_cast<std::uint32_t>(crc32(0, valid.data() + 12, static_cast<uInt>(payload)));
        store_le32(valid, 8, crc);
        assert(at32_package(valid.data(), valid.size(), result));
        assert(result.size == payload && result.crc == crc);
        for (size_t field : {0u, 4u, 8u, 12u}) {
            size_t index = field + rng() % std::min<size_t>(4, valid.size() - field);
            Byte mask = static_cast<Byte>(1u << (rng() % 8));
            valid[index] ^= mask;
            assert(!at32_package(valid.data(), valid.size(), result));
            valid[index] ^= mask;
        }
        const std::vector<Byte> truncated(valid.begin(), valid.begin() + rng() % valid.size());
        assert(!at32_package(truncated.data(), truncated.size(), result));
    }
}

struct Pty {
    int master = -1, slave = -1;
    char name[128]{};
    Pty() { assert(openpty(&master, &slave, name, nullptr, nullptr) == 0); }
    ~Pty() { close(master); close(slave); }
};

void fuzz_serial() {
    std::mt19937 rng(0xa55a0001);
    Pty pty;
    At32Imu imu;
    assert(imu.open(pty.name));
    const std::array<Byte, 28> good{0xa5, 0x5a, 1, 18, 17, 0, 0, 0, 0xd2, 4, 0, 0, 1, 1, 0, 0,
                                   0xc0, 0x3f, 0, 0, 0, 0xc0, 0, 0, 0x40, 0x40, 9, 0x1d};
    std::vector<Byte> wire;
    for (int chunk = 0; chunk < 256; ++chunk) {
        for (unsigned i = 0; i < 31; ++i) wire.push_back(static_cast<Byte>(rng()));
        wire.insert(wire.end(), {0xa5, 0x5a});
        auto bad = good;
        bad[3] = static_cast<Byte>(rng());
        if (bad[3] == good[3]) ++bad[3];
        wire.insert(wire.end(), bad.begin(), bad.end());
        bad = good;
        bad.back() ^= 1;
        wire.insert(wire.end(), bad.begin(), bad.end());
        wire.insert(wire.end(), good.begin(), good.begin() + 7);
    }
    // Let any pending frame with a corrupt 255-byte length finish before the sentinel.
    wire.insert(wire.end(), 265, 0);
    wire.insert(wire.end(), good.begin(), good.end());
    std::thread writer([&] {
        for (size_t offset = 0; offset < wire.size();) {
            const ssize_t sent = write(pty.master, wire.data() + offset, std::min<size_t>(253, wire.size() - offset));
            if (sent < 0 && errno == EINTR) continue;
            assert(sent > 0);
            offset += static_cast<size_t>(sent);
        }
    });
    At32ImuState recovered{};
    assert(imu.read(recovered, 2000));
    assert(recovered.valid() && recovered.seq == 17 && recovered.time_us == 1234);
    assert((recovered.euler_deg == std::array<float, 3>{1.5f, -2.0f, 3.0f}));
    writer.join();
}

std::string random_text(std::mt19937& rng, size_t max_size) {
    std::string result(rng() % (max_size + 1), '\0');
    for (char& c : result) c = static_cast<char>(rng() & 0xffu);
    return result;
}

void fuzz_speech_json() {
    using namespace microduck::speech;
    std::mt19937 rng(0x4a534f4e);
    const std::array<std::string, 8> bad{
        R"("not closed)", "\"ends in slash\\", R"("\u12xz")", R"("\ud800")",
        R"("\udfff")", R"("\ud800\u0041")", R"("\u")", "\"\x01\"",
    };
    for (const auto& text : bad) {
        size_t position = 0;
        std::string out;
        assert(!read_quoted(text, position, out));
        assert(json_str("{\"text\":" + text + "}", "text").empty());
    }
    assert(json_str(R"({"text":"\ud83d\ude00"})", "text") == "\xf0\x9f\x98\x80");
    assert(json_bool(R"({"ok":true})", "ok") && !json_bool(R"({"ok":false})", "ok"));
    const auto deep = std::string(4096, '{') + std::string(4096, '[') + R"({"text":"deep","ok":true})";
    assert(json_str(deep, "text") == "deep" && json_bool(deep, "ok"));
    for (int round = 0; round < rounds; ++round) {
        const auto raw = random_text(rng, 192);
        const auto escaped = "\"" + microduck::speech::json_escape(raw) + "\"";
        assert(json_str("{\"text\":" + escaped + "}", "text") == raw);
        size_t position = 0;
        std::string out;
        assert(read_quoted(escaped, position, out) && out == raw && position == escaped.size());

        auto mutated = bad[rng() % bad.size()];
        mutated.insert(1 + rng() % mutated.size(), raw);
        const std::string prefix(rng() % 64, '{');
        const std::string brackets(rng() % 64, '[');
        const auto object = prefix + brackets + R"({"ok":)" + mutated + ",\"text\":" + mutated;
        const auto flag = json_bool(object, "ok");
        const auto value = json_str(object, "text");
        if (flag) assert(json_value(object, "ok", true) < object.size());
        assert(value.size() <= object.size());
        position = 0;
        out.clear();
        if (read_quoted(mutated, position, out)) {
            assert(position <= mutated.size());
            assert(mutated[position - 1] == '"' && out.size() < position);
        }
    }
}

void fuzz_config() {
    using namespace microduck::voice;
    std::mt19937 rng(0x434f4e46);
    const std::array<std::string_view, 11> keys{
        "width", "height", "fps", "bitrate_kbps", "quality", "gop", "codec", "hflip", "vflip", "unknown", "",
    };
    const std::array<std::pair<std::string_view, std::string_view>, 7> vad_fields{{
        {"vad_enabled", "false"}, {"vad_preroll_ms", "500"}, {"vad_hangover_ms", "1900"},
        {"vad_enter_frames", "4"}, {"vad_snr_enter", "4.125"}, {"vad_snr_exit", "2.487"},
        {"vad_min_rms", "0.0051"},
    }};
    for (int round = 0; round < rounds; ++round) {
        const auto raw = random_text(rng, 192);
        const auto number = round % 3 == 0 ? raw : round % 5 == 0 ? std::string(256, '9')
                           : std::to_string(static_cast<int>(rng() % 16000) - 2000);
        const std::string command = std::string(keys[rng() % keys.size()]) + "=" + number;
        MppEncConfig camera{640, 480, 640, 480, 20, 1200, 85, 30, CamCodec::H264, false, false};
        if (setting(camera, command)) {
            assert(camera.width >= 64 && camera.width <= 1920 && camera.width % 8 == 0);
            assert(camera.height >= 64 && camera.height <= 1080 && camera.height % 8 == 0);
            assert(camera.fps >= 1 && camera.fps <= 30);
            assert(camera.bitrate_kbps >= 200 && camera.bitrate_kbps <= 12000);
            assert(camera.quality >= 10 && camera.quality <= 99 && camera.gop >= 1 && camera.gop <= 300);
        }
        const auto motor = std::to_string(rng() % 101);
        const auto duration = std::to_string((rng() % 255 + 1) * 10);
        const auto valid_rumble = "rumble " + motor + " 0 1 2 " + duration;
        Rumble effect;
        assert(parse_rumble(valid_rumble, effect));
        assert(effect.motors[0] == std::stoi(motor) && effect.duration == std::stoi(duration));
        auto candidate = valid_rumble;
        if (round % 4 != 0) {
            const size_t offset = rng() % candidate.size();
            const size_t replaced = rng() % 6;
            candidate.replace(offset, replaced, number);
        }
        if (parse_rumble(candidate, effect)) {
            for (int strength : effect.motors) assert(strength >= 0 && strength <= 100);
            assert(effect.duration >= 0 && effect.duration <= 2550 && effect.duration % 10 == 0);
            if (effect.duration == 0)
                assert(std::all_of(effect.motors.begin(), effect.motors.end(), [](int strength) { return strength == 0; }));
        }

        const auto json = "{\"threads\":" + number + ",\"gain\":\"" + raw + "\"}";
        const auto values = parse_flat_json(json);
        assert(values.size() <= json.size());
        Options config;
        const auto original = config_json(config);
        bool kws = false, fe = false;
        std::string error;
        apply_kv(values, config, kws, fe, error);
        if (!error.empty()) assert(config_json(config) == original);
        else {
            assert(config.kws.threads == 1 && config.asr_threads == 1);
            assert(config.fe.gain >= 1.0f && config.fe.gain <= 64.0f);
        }
        const auto& [vad_key, vad_valid] = vad_fields[rng() % vad_fields.size()];
        const auto vad_value = round % 3 == 0 ? string(vad_valid) : number;
        const auto vad_json = "{" + quote(string(vad_key)) + ":" + quote(vad_value) + "}";
        const auto before = config_json(config);
        error.clear();
        apply_kv(parse_flat_json(vad_json), config, kws, fe, error);
        if (!error.empty()) {
            assert(config_json(config) == before);
        } else {
            assert(config.vad.preroll_ms >= 200 && config.vad.preroll_ms <= 1000);
            assert(config.vad.hangover_ms >= 300 && config.vad.hangover_ms <= 5000);
            assert(config.vad.enter_frames >= 1 && config.vad.enter_frames <= 10);
            assert(config.vad.snr_exit <= config.vad.snr_enter);
            assert(config.vad.min_rms >= 0.0001f && config.vad.min_rms <= 1.f);
            Options reloaded;
            apply_kv(parse_flat_json(config_json(config)), reloaded, kws, fe, error);
            assert(error.empty() && reloaded.vad == config.vad);
        }
        std::string stripped;
        const auto transcript = round % 3 == 0 ? "Hey, Friday. " + raw
                              : round % 3 == 1 ? "天猫精灵，" + raw : raw;
        if (match_and_strip_wake(transcript, stripped)) {
            assert(stripped.size() < transcript.size());
            assert(transcript.compare(transcript.size() - stripped.size(), stripped.size(), stripped) == 0);
        } else {
            assert(round % 3 == 2 && transcript == stripped);
        }
    }
}

void fuzz_tof() {
    using namespace microduck::tof;
    std::mt19937 rng(0x544f4601);
    const std::array<std::string_view, 12> fields{
        "resolution", "freq_hz", "spi_hz", "integration_ms", "sharpener_pct", "target_order",
        "ranging_mode", "idle_sleep_ms", "hflip", "vflip", "rotate_deg", "device",
    };
    for (int round = 0; round < rounds; ++round) {
        TofConfig config;
        const auto field = fields[rng() % fields.size()];
        const auto value = round % 2 ? random_text(rng, 128) : std::to_string(static_cast<int>(rng() % 1500) - 100);
        const auto input = std::string(field) + "=" + value;
        const auto original = TofSettings::serialize(config);
        if (TofSettings::apply(config, input, true)) {
            TofConfig restored;
            const auto serialized = TofSettings::serialize(config);
            assert(TofSettings::valid(config) && TofSettings::apply(restored, serialized, true));
            assert(TofSettings::serialize(restored) == serialized);
        } else {
            assert(TofSettings::serialize(config) == original);
        }
        TofFrame frame{};
        frame.resolution = round % 2 ? 16 : 64;
        frame.seq = rng();
        auto wire = TofBinaryPacket::encode(frame);
        wire.bytes[rng() % wire.size] ^= 1u << (rng() % 8);
        assert(!TofBinaryPacket::decode(wire.bytes.data(), wire.size, frame));
    }
}

void fuzz_audio() {
    std::mt19937 rng(0x41554449);
    SoftAgc agc;
    PreRollRing ring;
    std::deque<int16_t> reference;
    uint64_t written = 0;
    for (unsigned round = 0; round < 400; ++round) {
        const size_t size = round % 100 == 0 ? PreRollRing::CAP + 17 : 1 + rng() % 1024;
        const float scale = std::array<float, 5>{0.0f, 1e-7f, 0.003f, 1.0f, 1e6f}[rng() % 5];
        std::vector<float> input(size);
        for (float& sample : input) sample = scale * (static_cast<int>(rng() % 2001) - 1000) / 1000.0f;
        std::vector<int16_t> output(size);
        float rms = 0.0f;
        agc.process(input.data(), output.data(), output.size(), &rms);
        assert(std::isfinite(rms) && rms >= 0.0f && rms <= 1.0f);
        assert(std::isfinite(agc.current_gain()));
        for (int16_t sample : output) assert(std::abs(sample) <= 32440);
        ring.push(output.data(), output.size());
        reference.insert(reference.end(), output.begin(), output.end());
        if (reference.size() > PreRollRing::CAP)
            reference.erase(reference.begin(), reference.end() - PreRollRing::CAP);
        written += size;
        assert(ring.write_seq() == written);
        uint64_t cursor = rng() % (written + 16);
        const uint64_t oldest = written - reference.size();
        const uint64_t start = std::clamp(cursor, oldest, written);
        std::vector<int16_t> actual(1 + rng() % 1024);
        const size_t expected = std::min<uint64_t>(written - start, actual.size());
        const size_t count = ring.read_from(cursor, actual.data(), actual.size());
        assert(count == expected && cursor == start + expected);
        assert(std::equal(actual.begin(), actual.begin() + count, reference.begin() + (start - oldest)));
    }
}
}  // namespace

int main(int argc, char** argv) {
    const std::string_view scenario = argc == 2 ? argv[1] : "";
    if (scenario == "at32-package") fuzz_packages();
    else if (scenario == "at32-serial") fuzz_serial();
    else if (scenario == "speech-json") fuzz_speech_json();
    else if (scenario == "config-parsers") fuzz_config();
    else if (scenario == "audio-fe") fuzz_audio();
    else if (scenario == "tof-config") fuzz_tof();
    else {
        std::fprintf(stderr, "Unknown fuzz scenario: %s\n", argc > 1 ? argv[1] : "(missing)");
        return 2;
    }
    std::printf("%s: deterministic corpus passed\n", argv[1]);
}
