#include "kws.hpp"
#include "c-api.h"
#include "onnxruntime_c_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace {
using std::string;
constexpr size_t window = 16080, stride = 800, bands = 32, steps = 98;

struct Tcn {
    const OrtApi* api = OrtGetApiBase()->GetApi(20);
    OrtEnv* env = nullptr;
    OrtSessionOptions* options = nullptr;
    OrtMemoryInfo* memory = nullptr;
    OrtSession *mel = nullptr, *model = nullptr;
    std::array<float, window> audio{};
    std::array<float, steps * bands> features{};
    size_t filled = 0;

    ~Tcn() {
        if (model) api->ReleaseSession(model);
        if (mel) api->ReleaseSession(mel);
        if (memory) api->ReleaseMemoryInfo(memory);
        if (options) api->ReleaseSessionOptions(options);
        if (env) api->ReleaseEnv(env);
    }

    void check(OrtStatus* status) {
        if (status) {
            std::runtime_error error(api->GetErrorMessage(status));
            api->ReleaseStatus(status);
            throw error;
        }
    }

    void open(const KwsConfig& cfg) {
        if (!api) throw std::runtime_error("ONNX Runtime API 20 unavailable");
        string dir = cfg.models_dir + "/tcn_friday/";
        check(api->CreateEnv(ORT_LOGGING_LEVEL_ERROR, "friday", &env));
        check(api->CreateSessionOptions(&options));
        check(api->SetIntraOpNumThreads(options, cfg.threads));
        check(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory));
        check(api->CreateSession(env, (dir + "melspectrogram.onnx").c_str(), options, &mel));
        check(api->CreateSession(env, (dir + "hey_friday.onnx").c_str(), options, &model));
    }

    using Value = std::unique_ptr<OrtValue, decltype(OrtApi::ReleaseValue)>;
    template<size_t N, size_t D>
    Value run(OrtSession* session, std::array<float, N>& data, const int64_t (&shape)[D]) {
        OrtValue *input = nullptr, *output = nullptr;
        check(api->CreateTensorWithDataAsOrtValue(memory, data.data(), N * sizeof(float),
              shape, D, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &input));
        Value owner(input, api->ReleaseValue);
        const OrtValue* inputs[] = {input};
        const char *in = "input", *out = "output";
        auto* status = api->Run(session, nullptr, &in, inputs, 1, &out, 1, &output);
        Value result(output, api->ReleaseValue);
        check(status);
        return result;
    }

    float score() {
        float sum_squares = 0.0f;
        for (float sample : audio) sum_squares += sample * sample;
        if (std::sqrt(sum_squares / audio.size()) < 0.001f) return 0.0f;

        const int64_t audio_shape[] = {1, window}, feature_shape[] = {1, steps, bands};
        auto result = run(mel, audio, audio_shape);
        OrtTensorTypeAndShapeInfo* info = nullptr;
        check(api->GetTensorTypeAndShape(result.get(), &info));
        std::unique_ptr<OrtTensorTypeAndShapeInfo, decltype(OrtApi::ReleaseTensorTypeAndShapeInfo)>
            shape(info, api->ReleaseTensorTypeAndShapeInfo);
        size_t count = 0;
        check(api->GetTensorShapeElementCount(info, &count));
        if (count % bands) throw std::runtime_error("invalid mel shape");
        void* raw = nullptr;
        check(api->GetTensorMutableData(result.get(), &raw));
        size_t used = std::min(count, features.size());
        auto* start = static_cast<float*>(raw) + (count - used);
        std::transform(start, start + used, features.begin(), [](float v) { return v / 10 + 2; });
        std::fill(features.begin() + used, features.end(), 0.0f);
        auto prob = run(model, features, feature_shape);
        check(api->GetTensorMutableData(prob.get(), &raw));
        return *static_cast<float*>(raw);
    }
};
} // namespace

struct KwsEngine::Impl {
    KwsConfig cfg;
    std::unique_ptr<Tcn> tcn;
    const SherpaOnnxKeywordSpotter* spotter = nullptr;
    const SherpaOnnxOnlineStream* stream = nullptr;
    std::vector<float> normalized;
    int64_t samples_seen = 0, last_ms = -1;
    int cons = 0, gap = 0;

    ~Impl() {
        if (stream) SherpaOnnxDestroyOnlineStream(stream);
        if (spotter) SherpaOnnxDestroyKeywordSpotter(spotter);
    }

    void reset() {
        samples_seen = cons = gap = 0;
        last_ms = -1;
        if (tcn) tcn->filled = 0;
        else {
            if (stream) SherpaOnnxDestroyOnlineStream(stream);
            stream = SherpaOnnxCreateKeywordStream(spotter);
            if (!stream) throw std::runtime_error("cannot create keyword stream");
        }
    }

    void prime_silence(uint64_t skipped_samples) {
        // Zipformer c16 advances by 32 input feature frames at 10 ms each.
        // The c8 cadence divides that period. TCN advances by its waveform stride.
        static constexpr std::array<float, 5120> silence{};
        const auto padding = skipped_samples % (tcn ? stride : silence.size());
        if (!padding) return;
        samples_seen += padding;
        if (tcn) {
            std::fill_n(tcn->audio.begin(), padding, 0.0f);
            tcn->filled = padding;
        } else {
            SherpaOnnxOnlineStreamAcceptWaveform(stream, 16000, silence.data(), padding);
        }
    }

    void open_sherpa() {
        const auto& name = cfg.engine;
        bool en = name == "sherpa-en-int8" || name == "sherpa-en-fp32";
        bool c8 = name == "sherpa-zhen-c8-int8" || name == "sherpa-zhen-c8-fp32";
        if (!en && !c8 && name != "sherpa-zhen-c16-int8" && name != "sherpa-zhen-c16-fp32")
            throw std::runtime_error("unknown engine: " + name);
        bool quant = name.substr(name.size() - 4) == "int8";
        string dir = cfg.models_dir + (en ? "/sherpa_en/" : "/sherpa_zhen/");
        string suffix = "-epoch-" + string(en ? "12" : "13") + "-avg-2-chunk-" +
                        (c8 ? "8" : "16") + "-left-64";
        string ext = quant ? ".int8.onnx" : ".onnx";
        string enc = dir + "encoder" + suffix + ext, join = dir + "joiner" + suffix + ext;
        string dec = dir + "decoder" + suffix + (en ? ext : ".onnx");
        string tokens = dir + "tokens.txt";
        string kw = cfg.keywords_file.empty() ? dir + "keywords.txt" : cfg.keywords_file;
        SherpaOnnxKeywordSpotterConfig s{};
        s.feat_config.sample_rate = 16000;
        s.feat_config.feature_dim = 80;
        s.model_config.transducer.encoder = enc.c_str();
        s.model_config.transducer.decoder = dec.c_str();
        s.model_config.transducer.joiner = join.c_str();
        s.model_config.tokens = tokens.c_str();
        s.model_config.provider = "cpu";
        s.model_config.num_threads = cfg.threads;
        s.max_active_paths = 4;
        s.num_trailing_blanks = 1;
        s.keywords_score = cfg.boost;
        s.keywords_threshold = cfg.effective_threshold();
        s.keywords_file = kw.c_str();
        spotter = SherpaOnnxCreateKeywordSpotter(&s);
        if (!spotter) throw std::runtime_error("cannot open " + name);
        reset();
    }

    bool ready() {
        int64_t ms = samples_seen / 16;
        if (last_ms >= 0 && ms - last_ms < cfg.cooldown_ms) return false;
        last_ms = ms;
        return true;
    }

    bool feed(const int16_t* pcm, size_t frames, KwsHit& hit, float& peak) {
        bool found = false;
        while (frames) {
            size_t n = std::min(frames, tcn ? window - tcn->filled : size_t(320));
            samples_seen += n;
            if (tcn) {
                std::transform(pcm, pcm + n, tcn->audio.begin() + tcn->filled,
                               [](int16_t v) { return v / 32768.0f; });
                tcn->filled += n;
                if (tcn->filled == window) {
                    float p = tcn->score();
                    peak = std::max(peak, p);
                    if (p >= cfg.effective_threshold()) { ++cons; gap = 0; }
                    else if (cons && ++gap > 2) cons = gap = 0;
                    if (cons >= cfg.cons_frames && ready()) {
                        cons = gap = 0;
                        hit = {"hey friday", p};
                        found = true;
                    }
                    tcn->filled -= stride;
                    std::memmove(tcn->audio.data(), tcn->audio.data() + stride,
                                 tcn->filled * sizeof(float));
                }
            } else {
                normalized.resize(n);
                std::transform(pcm, pcm + n, normalized.begin(), [](int16_t v) { return v / 32768.f; });
                SherpaOnnxOnlineStreamAcceptWaveform(stream, 16000, normalized.data(), n);
                while (SherpaOnnxIsKeywordStreamReady(spotter, stream)) {
                    SherpaOnnxDecodeKeywordStream(spotter, stream);
                    auto* r = SherpaOnnxGetKeywordResult(spotter, stream);
                    std::unique_ptr<const SherpaOnnxKeywordResult, decltype(&SherpaOnnxDestroyKeywordResult)>
                        owner(r, SherpaOnnxDestroyKeywordResult);
                    if (r && r->keyword && *r->keyword) {
                        SherpaOnnxResetKeywordStream(spotter, stream);
                        peak = 1;
                        if (ready()) { hit = {r->keyword, 1}; found = true; }
                    }
                }
            }
            frames -= n;
            pcm += n;
        }
        return found;
    }
};

KwsEngine::KwsEngine() = default;
KwsEngine::~KwsEngine() = default;
bool KwsEngine::open(const KwsConfig& cfg) {
    close();
    try {
        auto engine = std::make_unique<Impl>();
        engine->cfg = cfg;
        if (cfg.engine == "tcn-friday") {
            engine->tcn = std::make_unique<Tcn>();
            engine->tcn->open(cfg);
        } else engine->open_sherpa();
        impl_ = std::move(engine);
        return true;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "KWS: %s\n", e.what());
        return false;
    }
}

bool KwsEngine::feed(const int16_t* pcm, size_t frames, KwsHit& hit, float* peak_score) {
    float peak = 0;
    bool found = impl_->feed(pcm, frames, hit, peak);
    if (peak_score) *peak_score = peak;
    return found;
}
void KwsEngine::reset() { impl_->reset(); }
void KwsEngine::prime_silence(uint64_t skipped_samples) { impl_->prime_silence(skipped_samples); }
void KwsEngine::close() { impl_.reset(); }
