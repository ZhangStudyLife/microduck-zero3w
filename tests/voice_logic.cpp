#include "voice_logic.hpp"
#include "kws_audio_gate.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

using namespace microduck::voice;

namespace {

void decimation() {
    const std::array<float, 6> input{0.0f, 3.0f, 6.0f, -6.0f, 3.0f, -9.0f};
    std::array<float, 2> output{};
    decimate_48k_to_16k(input.data(), output.data(), output.size());
    assert((output == std::array<float, 2>{3.0f, -4.0f}));
    decimate_48k_to_16k(nullptr, nullptr, 0);
}

void automatic_gain() {
    AudioFeConfig config;
    config.gain = 2.0f;
    config.agc = false;
    SoftAgc fixed(config);
    const std::array<float, 3> input{0.125f, 0.5f, -0.5f};
    std::array<int16_t, 3> output{};
    fixed.process(input.data(), output.data(), input.size());
    const float limited = 0.85f + 0.14f * std::tanh((1.0f - 0.85f) / 0.14f);
    assert(output[0] == std::lrintf(0.25f * 32767.0f));
    assert(output[1] == std::lrintf(limited * 32767.0f) && output[2] == -output[1]);
    assert(fixed.current_gain() == config.gain);

    config.agc = true;
    SoftAgc automatic(config);
    std::array<float, 64> quiet{};
    std::array<int16_t, 64> pcm{};
    quiet.fill(0.002f);
    float rms = 0.0f;
    for (int block = 0; block < 12; ++block)
        automatic.process(quiet.data(), pcm.data(), pcm.size(), &rms);
    assert(automatic.current_gain() > 40.0f && rms > 0.08f);
    for (const float peak : {10.0f, 1e4f}) {
        std::array<float, 2> bang{peak, -peak};
        std::array<int16_t, 2> clipped{};
        automatic.process(bang.data(), clipped.data(), bang.size(), &rms);
        assert(std::abs(automatic.current_gain() - 0.85f / peak) <= 1e-7f);
        assert(clipped[0] == std::lrintf(0.85f * 32767.0f) && clipped[1] == -clipped[0]);
    }

    for (bool agc : {false, true}) {
        config.agc = agc;
        automatic.set_config(config);
        for (float peak : {0.0f, 1e-7f, 0.01f, 1.0f, 1e6f}) {
            const std::array<float, 2> samples{peak, -peak};
            std::array<int16_t, 2> result{};
            automatic.process(samples.data(), result.data(), samples.size(), &rms);
            assert(std::isfinite(rms) && rms >= 0.0f && rms <= 1.0f);
            assert(std::isfinite(automatic.current_gain()));
            assert(result[0] >= 0 && result[0] <= 32440 && result[1] == -result[0]);
        }
    }
    automatic.process(nullptr, nullptr, 0, &rms);
    assert(rms == 0.0f);
}

void pre_roll() {
    PreRollRing ring;
    std::vector<int16_t> input(3 * PreRollRing::CAP + 53);
    for (size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<int16_t>((i * 7 + i / PreRollRing::CAP) % 32003);
    for (size_t start = 0; start < input.size();) {
        size_t size = std::min<size_t>(1201, input.size() - start);
        ring.push(input.data() + start, size);
        start += size;
    }
    assert(ring.write_seq() == input.size());
    const size_t oldest = input.size() - PreRollRing::CAP;
    uint64_t cursor = oldest + 100;
    std::array<int16_t, 90> piece{};
    assert(ring.read_from(cursor, piece.data(), piece.size()) == piece.size());
    assert(std::equal(piece.begin(), piece.end(), input.begin() + oldest + 100));
    assert(cursor == oldest + 100 + piece.size());

    std::vector<int16_t> all(PreRollRing::CAP);
    cursor = 0;
    assert(ring.read_from(cursor, all.data(), all.size()) == all.size());
    assert(std::equal(all.begin(), all.end(), input.begin() + oldest));
    assert(cursor == ring.write_seq());
    assert(ring.read_from(cursor, piece.data(), piece.size()) == 0);

    ring.push(input.data(), input.size());
    cursor = 0;
    assert(ring.read_from(cursor, all.data(), all.size()) == all.size());
    assert(std::equal(all.begin(), all.end(), input.begin() + oldest));
    assert(cursor == 2 * input.size());
}

using VadFrame = std::array<float, VadGate::frame_size>;

VadFrame voiced_frame() {
    VadFrame frame{};
    for (size_t i = 0; i < frame.size(); ++i) {
        const float t = static_cast<float>(i) / 16000.0f;
        frame[i] = 0.031f * std::sin(6.2831853f * 200 * t) +
                   0.013f * std::sin(6.2831853f * 700 * t);
    }
    return frame;
}

void vad_transitions() {
    VadGate gate;
    const VadFrame quiet{};
    const auto voice = voiced_frame();
    assert(std::string_view(gate.snapshot().state) == "waiting");
    assert(std::string_view(gate.snapshot(true).state) == "suspended");
    VadConfig disabled;
    disabled.enabled = false;
    assert(std::string_view(VadGate(disabled).snapshot().state) == "bypass");
    assert(gate.process(nullptr, 0) == VadEvent::STAY_SLEEP);
    for (int i = 0; i < 500; ++i)
        assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_SLEEP);
    assert(gate.noise_floor() == VadGate::min_noise_rms);
    const auto settled_noise = gate.noise_floor();

    auto transient = quiet;
    transient.back() = 1;
    assert(gate.process(transient.data(), transient.size()) == VadEvent::STAY_SLEEP);
    assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_SLEEP);
    assert(gate.noise_floor() == settled_noise);
    assert(gate.process(voice.data(), voice.size()) == VadEvent::STAY_SLEEP);
    assert(std::string_view(gate.snapshot().state) == "candidate" && gate.snapshot().triggers == 0);
    assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_SLEEP);
    assert(gate.process(voice.data(), voice.size()) == VadEvent::STAY_SLEEP);
    assert(gate.process(voice.data(), voice.size()) == VadEvent::ENTER_ACTIVE);
    const auto active = gate.snapshot();
    assert(std::string_view(active.state) == "active" && active.triggers == 1 && active.rms > active.noise);
    assert(gate.process(nullptr, 0) == VadEvent::STAY_ACTIVE);
    for (int i = 0; i < 50; ++i)
        assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_ACTIVE);
    assert(std::string_view(gate.snapshot().state) == "hangover" && gate.snapshot().remaining_ms == 500);
    assert(gate.process(voice.data(), voice.size()) == VadEvent::STAY_ACTIVE);
    for (int i = 0; i < 74; ++i)
        assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_ACTIVE);
    assert(gate.process(quiet.data(), quiet.size()) == VadEvent::ENTER_SLEEP);
    assert(std::string_view(gate.snapshot().state) == "sleep" && gate.snapshot().remaining_ms == 0);

    for (int cycle = 0; cycle < 100; ++cycle) {
        for (int i = 0; i < 23; ++i)
            assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_SLEEP);
        assert(gate.process(voice.data(), voice.size()) == VadEvent::STAY_SLEEP);
        assert(gate.process(voice.data(), voice.size()) == VadEvent::ENTER_ACTIVE);
        for (int i = 0; i < 74; ++i)
            assert(gate.process(quiet.data(), quiet.size()) == VadEvent::STAY_ACTIVE);
        assert(gate.process(quiet.data(), quiet.size()) == VadEvent::ENTER_SLEEP);
        assert(gate.noise_floor() == settled_noise);
    }

    VadFrame noise{};
    for (int i = 0; i < 1000; ++i) {
        for (size_t j = 0; j < noise.size(); ++j)
            noise[j] = (j % 2 ? -1.0f : 1.0f) * gate.noise_floor() * 1.3f;
        assert(gate.process(noise.data(), noise.size()) == VadEvent::STAY_SLEEP);
    }
    assert(gate.noise_floor() == VadGate::max_noise_rms);
    gate.reset();
    assert(gate.snapshot().triggers == 101);
    assert(gate.noise_floor() == VadGate::max_noise_rms);
}

void gated_kws_audio() {
    const VadFrame quiet{};
    const auto voice = voiced_frame();
    PreRollRing ring;
    KwsAudioGate audio(VadConfig{});
    const auto initial = audio.generation();
    std::array<int16_t, VadGate::frame_size> pcm{}, decoded{};
    int16_t frame_id = 0;
    auto feed = [&](const VadFrame& frame) {
        pcm.fill(++frame_id);
        ring.push(pcm.data(), pcm.size());
        return audio.frame(frame.data(), frame.size(), ring.write_seq());
    };
    auto check_read = [&](int16_t expected) {
        assert(audio.read(ring, decoded.data(), decoded.size()) == decoded.size());
        assert(std::all_of(decoded.begin(), decoded.end(), [&](int16_t v) { return v == expected; }));
    };
    for (int i = 0; i < 30; ++i) assert(!feed(quiet));
    assert(!feed(voice));
    assert(feed(voice) && audio.ready());
    // Two voiced frames and 18 preceding 20 ms frames are replayed.
    assert(ring.write_seq() - audio.cursor() == 400 * VadGate::samples_per_ms);
    check_read(13);
    assert(audio.stream_offset(decoded.size()) == 240 * VadGate::samples_per_ms);
    for (int16_t id = 14; id <= frame_id; ++id) check_read(id);
    assert(!audio.ready());
    for (int i = 0; i < 74; ++i) {
        assert(feed(quiet));
        check_read(frame_id);
    }
    assert(feed(quiet));
    assert(!audio.ready() && audio.generation() == initial + 1);
    assert(!feed(voice));
    assert(feed(voice));
    // The second replay excludes everything already submitted to the decoder.
    for (int16_t id = frame_id - 2; id <= frame_id; ++id) check_read(id);
    assert(!audio.ready());

    audio.reset(ring.write_seq());
    assert(audio.generation() == initial + 2 && !audio.ready());
    assert(!audio.suspend(ring.write_seq()));
    assert(!feed(voice));
    assert(feed(voice));
    check_read(frame_id - 1);
    check_read(frame_id);
    assert(audio.suspend(ring.write_seq()));

    VadConfig disabled;
    disabled.enabled = false;
    audio.set_config(disabled, ring.write_seq());
    const auto before_overrun = audio.generation();
    for (int i = 0; i < 300; ++i) assert(feed(quiet));
    assert(audio.read(ring, decoded.data(), decoded.size()) == decoded.size());
    assert(audio.generation() == before_overrun + 1);
    assert(audio.cursor() == ring.write_seq() - PreRollRing::CAP + decoded.size());
}

struct TempDirectory {
    char path[32] = "/tmp/microduck-voice-XXXXXX";
    TempDirectory() { assert(mkdtemp(path) != nullptr); }
    ~TempDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

void configuration_and_keywords() {
    TempDirectory temp;
    const string directory = temp.path;
    const string path = directory + "/voice.conf";
    Options options;
    assert(options.kws.threads == 1 && options.asr_threads == 1 && options.kws.effective_threshold() == 0.80f);
    assert(options.vad == VadConfig{});
    assert(is_valid_kws_engine("sherpa-en-fp32") && !is_valid_kws_engine("invalid"));
    assert(is_valid_asr_backend("cloud-aliyun") && !is_valid_asr_backend("invalid"));
    assert(is_cloud_asr("cloud-aliyun") && is_cloud_asr("doubao-2.0") && !is_cloud_asr("vad-paraformer"));
    bool kws = false, fe = false;
    string error;
    auto config = parse_flat_json(R"({"kws_engine":"sherpa-en-int8", "thresh":0.53,
      "boost":1.25, "cons":4, "cooldown_ms":700, "threads":1, "agc":false, "gain":31,
      "verify":1, "ding":0, "preroll":1700, "hot":5000, "asr_threads":3,
      "asr_primary":"vad-sensevoice", "asr_secondary":"vad-sensevoice",
      "vad_enabled":false, "vad_preroll_ms":300, "vad_hangover_ms":430,
      "vad_enter_frames":4, "vad_snr_enter":3.52, "vad_snr_exit":1.7, "vad_min_rms":0.002})");
    apply_kv(config, options, kws, fe, error);
    assert(error.empty() && kws && fe && !options.fe.agc && !options.ding);
    assert(!options.verify && options.asr_secondary.empty());
    assert(options.kws.effective_threshold() == 0.53f && options.kws.cons_frames == 4);
    assert(options.preroll == 1700 && options.hot == 5000 && options.asr_threads == 1);
    assert((options.vad == VadConfig{false, 300, 430, 4, 3.52f, 1.7f, 0.002f}));
    const string saved = config_json(options);
    assert(save_config_file(path, options));
    assert(!std::filesystem::exists(path + ".tmp"));
    assert(!save_config_file(directory + "/missing/voice.conf", options));
    Options loaded;
    load_config_file(path, loaded);
    assert(config_json(loaded) == saved);
    load_config_file(directory + "/missing.conf", loaded);
    assert(config_json(loaded) == saved);

    for (const auto& [key, value] : std::array<std::pair<const char*, const char*>, 28>{{
             {"kws_engine", "invalid"}, {"thresh", "nan"}, {"thresh", "1.0"},
             {"boost", "0.01"}, {"cons", "0"}, {"cooldown_ms", "10001"}, {"threads", "5"},
             {"agc", "yes"}, {"gain", "65"}, {"verify", "maybe"}, {"ding", "yes"},
             {"preroll", "-1"}, {"hot", "30001"}, {"asr_primary", "invalid"},
             {"asr_secondary", "invalid"}, {"asr_threads", "3x"}, {"gain", "1e1000"},
             {"vad_enabled", "maybe"}, {"vad_preroll_ms", "199"}, {"vad_preroll_ms", "1001"},
             {"vad_hangover_ms", "299"}, {"vad_hangover_ms", "5001"}, {"vad_enter_frames", "0"},
             {"vad_enter_frames", "11"}, {"vad_snr_enter", "nan"}, {"vad_snr_exit", "5"},
             {"vad_min_rms", "0"}, {"vad_min_rms", "inf"},
         }}) {
        error.clear();
        kws = fe = false;
        std::unordered_map<string, string> bad{{"kws_engine", "tcn-friday"}};
        bad[key] = value;
        apply_kv(bad, loaded, kws, fe, error);
        assert(!error.empty() && config_json(loaded) == saved);
    }
    std::ofstream(path) << R"({"gain":65})";
    load_config_file(path, loaded);
    assert(config_json(loaded) == saved);

    assert(parse_flat_json("").empty() && parse_flat_json("\xff\xfe").empty());
    assert(parse_flat_json(R"({"unterminated)").empty());
    // The legacy flat parser keeps the partial value and copies unknown escapes literally.
    assert(parse_flat_json(R"({"partial":"abc)").at("partial") == "abc");
    assert(parse_flat_json(R"({"x":"a\q\n\r\t\"","":1})").at("x") == "aq\n\r\t\"");

    const string keywords = directory + "/keywords.txt";
    std::ofstream(keywords) << "  # comment\r\n\n\tHH EH @HEY_FRIDAY  \r\n"
                              "  天猫精灵 \n P9 @天猫精灵 \nHey Friday\n  星期五\t\n";
    assert((read_keywords_file(keywords) == std::vector<string>{"Hey Friday", "天猫精灵", "星期五"}));
    assert(read_keywords_file(directory + "/missing").empty());
}

void wake_and_sessions() {
    string stripped;
    assert(match_and_strip_wake("Hey Friday, what is the weather?", stripped));
    assert(stripped == "what is the weather?");
    assert(match_and_strip_wake("Hey, Friday.", stripped) && stripped.empty());
    assert(match_and_strip_wake("天猫精灵，今天天气怎么样？", stripped));
    assert(stripped == "今天天气怎么样？");
    for (const string text : {"Hey Ryan, open camera", "", "...，！！"}) {
        assert(!match_and_strip_wake(text, stripped) && stripped == text);
    }
    assert(match_and_strip_wake("noise FRIDAY: 星期五", stripped) && stripped == "星期五");

    SessionTracker tracker;
    tracker.reset("doubao-2.0");
    tracker.connect_ms = 40;
    tracker.ttft_ms = 120;
    tracker.total_ms = 250;
    tracker.definite = 1;
    tracker.previous = tracker.raw_text = tracker.final_text = "earlier";
    tracker.push({100, "one", "", "one", 0, false});
    tracker.push({200, "two", "two", "", 1, true});
    assert(tracker.results.size() == 2 && tracker.results.front().utterance == "one");
    assert(tracker.results.back().definite_count == 1 && tracker.results.back().is_final);
    tracker.reset("vad-sensevoice");
    assert(tracker.backend == "vad-sensevoice" && tracker.results.empty());
    assert(tracker.connect_ms == -1 && tracker.ttft_ms == -1 && tracker.total_ms == -1 && tracker.definite == 0);
    assert(tracker.previous.empty() && tracker.raw_text.empty() && tracker.final_text.empty());

    SessionTiming timing;
    assert(timing.state == IDLE && timing.wakes == 0 && timing.rejects == 0);
    assert(!timing.verification_timed_out(99999, true, false) && !timing.in_hot_window(true));
    timing.state = VERIFYING;
    timing.verify_ready_ms = 100;
    assert(!timing.verification_timed_out(2599, true, false));
    assert(!timing.verification_timed_out(2600, true, true));
    assert(!timing.verification_timed_out(2600, false, false));
    assert(timing.verification_timed_out(2600, true, false));
    timing.record_rejection();
    timing.state = IDLE;
    assert(timing.rejects == 1 && timing.wakes == 0);
    timing.state = LISTENING;
    timing.record_wake();
    assert(timing.in_hot_window(true) && !timing.in_hot_window(false));
    timing.restart_hot_window(1500, 6000);
    timing.extend_hot_window(1000, 6000);
    assert(timing.deadline == 7500);
    timing.state = HOT_WINDOW;
    timing.extend_hot_window(2000, 6000);
    assert(timing.in_hot_window(true) && timing.deadline == 8000);
    assert(!timing.hot_window_expired(7999, false) && !timing.hot_window_expired(8000, true));
    assert(timing.hot_window_expired(8000, false));
    timing.state = IDLE;
    assert(!timing.in_hot_window(true) && timing.wakes == 1 && timing.rejects == 1);
}

}  // namespace

int main() {
    decimation();
    automatic_gain();
    pre_roll();
    vad_transitions();
    gated_kws_audio();
    configuration_and_keywords();
    wake_and_sessions();
}
