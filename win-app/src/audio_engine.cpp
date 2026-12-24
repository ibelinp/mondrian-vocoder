#include "audio_engine.h"

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#include "miniaudio.h"

#include <algorithm>
#include <cmath>
#include <cstring>

static float linear_to_dbfs(float peak) {
    if (peak <= 1e-5f) return -96.0f;
    float db = 20.0f * std::log10(peak);
    return std::clamp(db, -96.0f, 0.0f);
}

static void update_peak_meter(std::atomic<float>& meter, const float* samples, uint32_t count, float sample_rate) {
    float buf_peak = 0.0f;
    for (uint32_t i = 0; i < count; ++i) {
        float a = std::fabs(samples[i]);
        if (a > buf_peak) buf_peak = a;
    }
    // Exponential release (~250 ms time constant)
    float prev = meter.load(std::memory_order_relaxed);
    float decay = std::exp(-static_cast<float>(count) / (0.25f * sample_rate));
    float next = std::max(buf_peak, prev * decay);
    meter.store(next, std::memory_order_relaxed);
}

struct AudioEngine::Impl {
    ma_context ctx{};
    bool ctx_init = false;

    ma_device mic_dev{};
    ma_device speaker_dev{};
    ma_device radio_rx_dev{};
    ma_device radio_tx_dev{};

    bool mic_init = false;
    bool speaker_init = false;
    bool radio_rx_init = false;
    bool radio_tx_init = false;

    ma_pcm_rb mic_rb{};
    ma_pcm_rb speaker_rb{};
    ma_pcm_rb radio_rx_rb{};
    ma_pcm_rb radio_tx_rb{};
    bool rbs_init = false;

    std::atomic<float> tx_drive_gain{1.0f};
    std::atomic<float> rx_volume_gain{1.0f};

    std::atomic<float> mic_peak{0.0f};
    std::atomic<float> speaker_peak{0.0f};
    std::atomic<float> radio_rx_peak{0.0f};
    std::atomic<float> radio_tx_peak{0.0f};

    static void mic_callback(ma_device* dev, void* /*pOutput*/, const void* pInput, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(dev->pUserData);
        const auto* in = static_cast<const float*>(pInput);
        if (!in || frameCount == 0) return;

        update_peak_meter(self->mic_peak, in, frameCount, 16000.0f);

        ma_uint32 remaining = frameCount;
        const float* ptr = in;
        while (remaining > 0) {
            ma_uint32 avail = remaining;
            void* dst = nullptr;
            if (ma_pcm_rb_acquire_write(&self->mic_rb, &avail, &dst) != MA_SUCCESS || avail == 0) break;
            std::memcpy(dst, ptr, avail * sizeof(float));
            ma_pcm_rb_commit_write(&self->mic_rb, avail);
            ptr += avail;
            remaining -= avail;
        }
    }

    static void speaker_callback(ma_device* dev, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(dev->pUserData);
        auto* out = static_cast<float*>(pOutput);
        if (!out || frameCount == 0) return;

        std::memset(out, 0, frameCount * sizeof(float));

        ma_uint32 remaining = frameCount;
        float* ptr = out;
        while (remaining > 0) {
            ma_uint32 avail = remaining;
            void* src = nullptr;
            if (ma_pcm_rb_acquire_read(&self->speaker_rb, &avail, &src) != MA_SUCCESS || avail == 0) break;
            std::memcpy(ptr, src, avail * sizeof(float));
            ma_pcm_rb_commit_read(&self->speaker_rb, avail);
            ptr += avail;
            remaining -= avail;
        }

        float gain = self->rx_volume_gain.load(std::memory_order_relaxed);
        for (ma_uint32 i = 0; i < frameCount; ++i) {
            out[i] = std::clamp(out[i] * gain, -1.0f, 1.0f);
        }
        update_peak_meter(self->speaker_peak, out, frameCount, 16000.0f);
    }

    static void radio_rx_callback(ma_device* dev, void* /*pOutput*/, const void* pInput, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(dev->pUserData);
        const auto* in = static_cast<const float*>(pInput);
        if (!in || frameCount == 0) return;

        update_peak_meter(self->radio_rx_peak, in, frameCount, 8000.0f);

        ma_uint32 remaining = frameCount;
        const float* ptr = in;
        while (remaining > 0) {
            ma_uint32 avail = remaining;
            void* dst = nullptr;
            if (ma_pcm_rb_acquire_write(&self->radio_rx_rb, &avail, &dst) != MA_SUCCESS || avail == 0) break;
            std::memcpy(dst, ptr, avail * sizeof(float));
            ma_pcm_rb_commit_write(&self->radio_rx_rb, avail);
            ptr += avail;
            remaining -= avail;
        }
    }

    static void radio_tx_callback(ma_device* dev, void* pOutput, const void* /*pInput*/, ma_uint32 frameCount) {
        auto* self = static_cast<Impl*>(dev->pUserData);
        auto* out = static_cast<float*>(pOutput);
        if (!out || frameCount == 0) return;

        std::memset(out, 0, frameCount * sizeof(float));

        ma_uint32 remaining = frameCount;
        float* ptr = out;
        while (remaining > 0) {
            ma_uint32 avail = remaining;
            void* src = nullptr;
            if (ma_pcm_rb_acquire_read(&self->radio_tx_rb, &avail, &src) != MA_SUCCESS || avail == 0) break;
            std::memcpy(ptr, src, avail * sizeof(float));
            ma_pcm_rb_commit_read(&self->radio_tx_rb, avail);
            ptr += avail;
            remaining -= avail;
        }

        float gain = self->tx_drive_gain.load(std::memory_order_relaxed);
        for (ma_uint32 i = 0; i < frameCount; ++i) {
            out[i] = std::clamp(out[i] * gain, -1.0f, 1.0f);
        }
        update_peak_meter(self->radio_tx_peak, out, frameCount, 8000.0f);
    }

    bool init_context() {
        if (ctx_init) return true;
        ma_backend backends[] = { ma_backend_wasapi };
        if (ma_context_init(backends, 1, nullptr, &ctx) == MA_SUCCESS) {
            ctx_init = true;
            return true;
        }
        // Fallback to default backend list if WASAPI init somehow fails
        if (ma_context_init(nullptr, 0, nullptr, &ctx) == MA_SUCCESS) {
            ctx_init = true;
            return true;
        }
        return false;
    }

    void init_rbs() {
        if (rbs_init) {
            ma_pcm_rb_reset(&mic_rb);
            ma_pcm_rb_reset(&speaker_rb);
            ma_pcm_rb_reset(&radio_rx_rb);
            ma_pcm_rb_reset(&radio_tx_rb);
            return;
        }
        ma_pcm_rb_init(ma_format_f32, 1, 16000, nullptr, nullptr, &mic_rb);
        ma_pcm_rb_init(ma_format_f32, 1, 32000, nullptr, nullptr, &speaker_rb);
        ma_pcm_rb_init(ma_format_f32, 1, 8000,  nullptr, nullptr, &radio_rx_rb);
        ma_pcm_rb_init(ma_format_f32, 1, 16000, nullptr, nullptr, &radio_tx_rb);
        rbs_init = true;
    }

    void uninit_devices() {
        if (mic_init)      { ma_device_uninit(&mic_dev);      mic_init = false; }
        if (speaker_init)  { ma_device_uninit(&speaker_dev);  speaker_init = false; }
        if (radio_rx_init) { ma_device_uninit(&radio_rx_dev); radio_rx_init = false; }
        if (radio_tx_init) { ma_device_uninit(&radio_tx_dev); radio_tx_init = false; }
        mic_peak.store(0.0f);
        speaker_peak.store(0.0f);
        radio_rx_peak.store(0.0f);
        radio_tx_peak.store(0.0f);
    }

    ~Impl() {
        uninit_devices();
        if (rbs_init) {
            ma_pcm_rb_uninit(&mic_rb);
            ma_pcm_rb_uninit(&speaker_rb);
            ma_pcm_rb_uninit(&radio_rx_rb);
            ma_pcm_rb_uninit(&radio_tx_rb);
        }
        if (ctx_init) {
            ma_context_uninit(&ctx);
        }
    }
};

AudioEngine::AudioEngine() : impl_(new Impl()) {
    impl_->init_context();
    impl_->init_rbs();
}

AudioEngine::~AudioEngine() {
    stop();
    delete impl_;
}

AudioDeviceLists AudioEngine::enumerate_devices() {
    AudioDeviceLists lists;
    if (!impl_->init_context()) return lists;

    ma_device_info* playback_infos = nullptr;
    ma_uint32 playback_count = 0;
    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;

    if (ma_context_get_devices(&impl_->ctx, &playback_infos, &playback_count, &capture_infos, &capture_count) == MA_SUCCESS) {
        for (ma_uint32 i = 0; i < capture_count; ++i) {
            lists.capture_names.emplace_back(capture_infos[i].name);
            if (capture_infos[i].isDefault) {
                lists.default_capture_name = capture_infos[i].name;
            }
        }
        for (ma_uint32 i = 0; i < playback_count; ++i) {
            lists.playback_names.emplace_back(playback_infos[i].name);
            if (playback_infos[i].isDefault) {
                lists.default_playback_name = playback_infos[i].name;
            }
        }
    }
    return lists;
}

static bool find_device_id(ma_device_info* infos, ma_uint32 count, const std::string& name, ma_device_id& out_id) {
    if (name.empty()) return false;
    for (ma_uint32 i = 0; i < count; ++i) {
        if (name == infos[i].name) {
            out_id = infos[i].id;
            return true;
        }
    }
    return false;
}

bool AudioEngine::start(const std::string& mic_name,
                        const std::string& speaker_name,
                        const std::string& radio_rx_name,
                        const std::string& radio_tx_name,
                        std::string& error_out) {
    stop();
    error_out.clear();

    if (!impl_->init_context()) {
        error_out = "Failed to initialize audio context (WASAPI).";
        return false;
    }
    impl_->init_rbs();

    ma_device_info* playback_infos = nullptr;
    ma_uint32 playback_count = 0;
    ma_device_info* capture_infos = nullptr;
    ma_uint32 capture_count = 0;
    ma_context_get_devices(&impl_->ctx, &playback_infos, &playback_count, &capture_infos, &capture_count);

    auto open_dev = [&](ma_device& dev, bool& init_flag, ma_device_type type,
                        uint32_t rate, const std::string& dev_name,
                        ma_device_info* infos, ma_uint32 count,
                        ma_device_data_proc cb, const char* label) -> bool {
        ma_device_config cfg = ma_device_config_init(type);
        cfg.sampleRate = rate;
        cfg.dataCallback = cb;
        cfg.pUserData = impl_;
        cfg.periodSizeInMilliseconds = 20;

        ma_device_id id{};
        bool has_id = find_device_id(infos, count, dev_name, id);
        if (type == ma_device_type_capture) {
            cfg.capture.format = ma_format_f32;
            cfg.capture.channels = 1;
            cfg.capture.shareMode = ma_share_mode_shared;
            cfg.capture.pDeviceID = has_id ? &id : nullptr;
        } else {
            cfg.playback.format = ma_format_f32;
            cfg.playback.channels = 1;
            cfg.playback.shareMode = ma_share_mode_shared;
            cfg.playback.pDeviceID = has_id ? &id : nullptr;
        }

        ma_result r = ma_device_init(&impl_->ctx, &cfg, &dev);
        if (r != MA_SUCCESS) {
            error_out = std::string("Failed to open ") + label + " (" + (dev_name.empty() ? "Default" : dev_name) + "): " + ma_result_description(r);
            return false;
        }
        init_flag = true;

        r = ma_device_start(&dev);
        if (r != MA_SUCCESS) {
            error_out = std::string("Failed to start ") + label + ": " + ma_result_description(r);
            return false;
        }
        return true;
    };

    if (!open_dev(impl_->mic_dev, impl_->mic_init, ma_device_type_capture, 16000, mic_name, capture_infos, capture_count, Impl::mic_callback, "Operator Mic") ||
        !open_dev(impl_->speaker_dev, impl_->speaker_init, ma_device_type_playback, 16000, speaker_name, playback_infos, playback_count, Impl::speaker_callback, "Operator Speaker") ||
        !open_dev(impl_->radio_rx_dev, impl_->radio_rx_init, ma_device_type_capture, 8000, radio_rx_name, capture_infos, capture_count, Impl::radio_rx_callback, "Radio RX") ||
        !open_dev(impl_->radio_tx_dev, impl_->radio_tx_init, ma_device_type_playback, 8000, radio_tx_name, playback_infos, playback_count, Impl::radio_tx_callback, "Radio TX")) {
        impl_->uninit_devices();
        running_.store(false);
        return false;
    }

    running_.store(true);
    return true;
}

void AudioEngine::stop() {
    running_.store(false);
    impl_->uninit_devices();
}

void AudioEngine::set_tx_drive_db(float db) {
    float g = std::pow(10.0f, std::clamp(db, -30.0f, 6.0f) / 20.0f);
    impl_->tx_drive_gain.store(g, std::memory_order_relaxed);
}

void AudioEngine::set_rx_volume_pct(float pct) {
    float g = std::clamp(pct, 0.0f, 150.0f) / 100.0f;
    impl_->rx_volume_gain.store(g, std::memory_order_relaxed);
}

static uint32_t rb_read_frames(ma_pcm_rb& rb, float* dst, uint32_t max_frames) {
    uint32_t total = 0;
    while (total < max_frames) {
        ma_uint32 avail = max_frames - total;
        void* src = nullptr;
        if (ma_pcm_rb_acquire_read(&rb, &avail, &src) != MA_SUCCESS || avail == 0) break;
        std::memcpy(dst + total, src, avail * sizeof(float));
        ma_pcm_rb_commit_read(&rb, avail);
        total += avail;
    }
    return total;
}

static uint32_t rb_write_frames(ma_pcm_rb& rb, const float* src, uint32_t frames) {
    uint32_t total = 0;
    while (total < frames) {
        ma_uint32 avail = frames - total;
        void* dst = nullptr;
        if (ma_pcm_rb_acquire_write(&rb, &avail, &dst) != MA_SUCCESS || avail == 0) break;
        std::memcpy(dst, src + total, avail * sizeof(float));
        ma_pcm_rb_commit_write(&rb, avail);
        total += avail;
    }
    return total;
}

uint32_t AudioEngine::read_mic(float* dst, uint32_t max_frames) {
    return rb_read_frames(impl_->mic_rb, dst, max_frames);
}

uint32_t AudioEngine::write_speaker(const float* src, uint32_t frames) {
    return rb_write_frames(impl_->speaker_rb, src, frames);
}

uint32_t AudioEngine::read_radio_rx(float* dst, uint32_t max_frames) {
    return rb_read_frames(impl_->radio_rx_rb, dst, max_frames);
}

uint32_t AudioEngine::write_radio_tx(const float* src, uint32_t frames) {
    return rb_write_frames(impl_->radio_tx_rb, src, frames);
}

uint32_t AudioEngine::radio_tx_queued_frames() const {
    return ma_pcm_rb_available_read(&impl_->radio_tx_rb);
}

void AudioEngine::clear_mic() {
    ma_pcm_rb_reset(&impl_->mic_rb);
}

void AudioEngine::clear_radio_rx() {
    ma_pcm_rb_reset(&impl_->radio_rx_rb);
}

void AudioEngine::clear_radio_tx() {
    ma_pcm_rb_reset(&impl_->radio_tx_rb);
}

AudioLevels AudioEngine::get_levels() const {
    AudioLevels lv;
    if (!running_.load()) return lv;
    lv.mic_dbfs      = linear_to_dbfs(impl_->mic_peak.load(std::memory_order_relaxed));
    lv.speaker_dbfs  = linear_to_dbfs(impl_->speaker_peak.load(std::memory_order_relaxed));
    lv.radio_rx_dbfs = linear_to_dbfs(impl_->radio_rx_peak.load(std::memory_order_relaxed));
    lv.radio_tx_dbfs = linear_to_dbfs(impl_->radio_tx_peak.load(std::memory_order_relaxed));
    return lv;
}
