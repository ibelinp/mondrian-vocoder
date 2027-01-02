#include "dsp_worker.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
using steady_clock_t = std::chrono::steady_clock;

static constexpr float kPi = 3.14159265358979323846f;

// In-place radix-2 Cooley-Tukey FFT
static void fft_radix2(float* re, float* im, int n) {
    int j = 0;
    for (int i = 1; i < n; ++i) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        float ang = -2.0f * kPi / (float)len;
        float wlen_re = std::cos(ang);
        float wlen_im = std::sin(ang);
        for (int i = 0; i < n; i += len) {
            float w_re = 1.0f, w_im = 0.0f;
            int half = len >> 1;
            for (int k = 0; k < half; ++k) {
                float u_re = re[i + k];
                float u_im = im[i + k];
                float v_re = re[i + k + half] * w_re - im[i + k + half] * w_im;
                float v_im = re[i + k + half] * w_im + im[i + k + half] * w_re;
                re[i + k] = u_re + v_re;
                im[i + k] = u_im + v_im;
                re[i + k + half] = u_re - v_re;
                im[i + k + half] = u_im - v_im;
                float next_re = w_re * wlen_re - w_im * wlen_im;
                w_im = w_re * wlen_im + w_im * wlen_re;
                w_re = next_re;
            }
        }
    }
}

static int set_tx_station_id_with_fallback(mondrian_t* tx_m, const std::string& callsign, const std::string& grid) {
    int rc = mondrian_tx_set_id(tx_m, callsign.c_str(), grid.c_str());
    if (rc == -1 && grid.size() > 4) {
        std::string grid4 = grid.substr(0, 4);
        rc = mondrian_tx_set_id(tx_m, callsign.c_str(), grid4.c_str());
    }
    return rc;
}

static std::string local_time_hms() {
    std::time_t t = std::time(nullptr);
    std::tm tm_val{};
    localtime_s(&tm_val, &t);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return buf;
}

static std::string local_timestamp_filename() {
    std::time_t t = std::time(nullptr);
    std::tm tm_val{};
    localtime_s(&tm_val, &t);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "Mondrian-RX-%04d%02d%02d-%02d%02d%02d.wav",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    return buf;
}

DspWorker::DspWorker(AudioEngine& audio)
    : audio_(audio), wf_data_((size_t)(kWaterfallRows * kWaterfallBins), 0.0f) {
    for (int i = 0; i < kFftSize; ++i) {
        hann_[i] = 0.5f * (1.0f - std::cos(2.0f * kPi * (float)i / (float)(kFftSize - 1)));
    }
}

DspWorker::~DspWorker() {
    stop();
}

void DspWorker::start() {
    if (thread_.joinable()) return;
    stop_flag_.store(false);
    thread_ = std::thread(&DspWorker::worker_loop, this);
}

void DspWorker::stop() {
    stop_flag_.store(true);
    if (thread_.joinable()) {
        thread_.join();
    }
}

void DspWorker::request_load_weights(const std::string& path) {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    pending_weights_ = true;
    pending_weights_path_ = path;
}

void DspWorker::request_set_station_id(const std::string& callsign, const std::string& grid) {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    pending_id_ = true;
    pending_callsign_ = callsign;
    pending_grid_ = grid;
}

void DspWorker::request_ptt_config(const PttConfig& cfg) {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    pending_ptt_cfg_ = true;
    pending_ptt_config_ = cfg;
}

void DspWorker::set_ptt_requested(bool on) {
    ptt_requested_.store(on);
}

void DspWorker::set_loopback(bool on) {
    loopback_.store(on);
}

void DspWorker::set_tx_timeout_sec(int sec) {
    tx_timeout_sec_.store(std::clamp(sec, 10, 3600));
}

void DspWorker::set_recording(bool enable, const std::string& folder) {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    pending_rec_ = true;
    pending_rec_enable_ = enable;
    pending_rec_folder_ = folder;
}

void DspWorker::notify_audio_stopped() {
    std::lock_guard<std::mutex> lk(cmd_mtx_);
    pending_audio_stopped_ = true;
}

DspSnapshot DspWorker::get_snapshot() const {
    std::lock_guard<std::mutex> lk(snap_mtx_);
    return snap_;
}

std::vector<HeardStation> DspWorker::get_heard_stations() const {
    std::lock_guard<std::mutex> lk(heard_mtx_);
    return heard_;
}

void DspWorker::clear_heard_stations() {
    std::lock_guard<std::mutex> lk(heard_mtx_);
    heard_.clear();
    last_heard_call_.clear();
    last_heard_grid_.clear();
}

uint64_t DspWorker::copy_waterfall(std::vector<float>& dst) const {
    std::lock_guard<std::mutex> lk(wf_mtx_);
    dst = wf_data_;
    return wf_gen_;
}

void DspWorker::open_wav(const std::string& folder) {
    close_wav();
    std::error_code ec;
    fs::path dir(folder);
    if (!fs::exists(dir, ec)) {
        fs::create_directories(dir, ec);
    }
    fs::path full = dir / local_timestamp_filename();
    FILE* f = std::fopen(full.string().c_str(), "wb");
    if (!f) {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        snap_.recording_active = false;
        snap_.recording_path = "Failed to open WAV file";
        return;
    }

    uint8_t h[44]{};
    std::memcpy(h + 0, "RIFF", 4);
    std::memcpy(h + 8, "WAVEfmt ", 8);
    uint32_t v = 16; std::memcpy(h + 16, &v, 4);
    h[20] = 1; h[22] = 1; // PCM, mono
    v = MONDRIAN_SPEECH_RATE; std::memcpy(h + 24, &v, 4);
    v = MONDRIAN_SPEECH_RATE * 2; std::memcpy(h + 28, &v, 4);
    h[32] = 2; h[34] = 16;
    std::memcpy(h + 36, "data", 4);
    std::fwrite(h, 1, 44, f);

    wav_file_ = f;
    wav_data_bytes_ = 0;
    wav_path_ = full.string();

    std::lock_guard<std::mutex> lk(snap_mtx_);
    snap_.recording_active = true;
    snap_.recording_path = wav_path_;
}

void DspWorker::close_wav() {
    if (!wav_file_) return;
    uint32_t riff_sz = 36 + wav_data_bytes_;
    std::fseek(wav_file_, 4, SEEK_SET);
    std::fwrite(&riff_sz, 4, 1, wav_file_);
    std::fseek(wav_file_, 40, SEEK_SET);
    std::fwrite(&wav_data_bytes_, 4, 1, wav_file_);
    std::fclose(wav_file_);
    wav_file_ = nullptr;
    wav_data_bytes_ = 0;

    std::lock_guard<std::mutex> lk(snap_mtx_);
    snap_.recording_active = false;
}

void DspWorker::write_wav_samples(const float* samples, int count) {
    if (!wav_file_ || count <= 0) return;
    std::vector<int16_t> pcm((size_t)count);
    for (int i = 0; i < count; ++i) {
        float s = samples[i] * 32767.0f;
        pcm[i] = (int16_t)std::clamp(s, -32768.0f, 32767.0f);
    }
    size_t written = std::fwrite(pcm.data(), sizeof(int16_t), (size_t)count, wav_file_);
    wav_data_bytes_ += (uint32_t)(written * sizeof(int16_t));
}

void DspWorker::push_waterfall_samples(const float* samples, int count) {
    for (int i = 0; i < count; ++i) {
        fft_in_[fft_fill_++] = samples[i];
        if (fft_fill_ >= kFftSize) {
            compute_fft_row();
            std::memmove(fft_in_.data(), fft_in_.data() + kFftHop, (size_t)(kFftSize - kFftHop) * sizeof(float));
            fft_fill_ = kFftSize - kFftHop;
        }
    }
}

void DspWorker::compute_fft_row() {
    float re[kFftSize];
    float im[kFftSize];
    for (int i = 0; i < kFftSize; ++i) {
        re[i] = fft_in_[i] * hann_[i];
        im[i] = 0.0f;
    }
    fft_radix2(re, im, kFftSize);

    std::lock_guard<std::mutex> lk(wf_mtx_);
    // Shift rows down by 1 (newest at row 0)
    std::memmove(wf_data_.data() + kWaterfallBins,
                 wf_data_.data(),
                 (size_t)((kWaterfallRows - 1) * kWaterfallBins) * sizeof(float));

    const float norm = 2.0f / (float)kFftSize;
    for (int b = 0; b < kWaterfallBins; ++b) {
        float mag = std::sqrt(re[b] * re[b] + im[b] * im[b]) * norm;
        float db = 20.0f * std::log10(mag + 1e-6f);
        // Map -85 dB .. -10 dB -> [0, 1]
        float v = std::clamp((db + 85.0f) / 75.0f, 0.0f, 1.0f);
        wf_data_[b] = v;
    }
    ++wf_gen_;
}

void DspWorker::feed_rx_modem(const float* samples, int count) {
    if (!rx_m_ || count <= 0) return;

    push_waterfall_samples(samples, count);

    std::vector<float> speech((size_t)MONDRIAN_RX_MAX_OUT(count));
    int n_out = mondrian_rx(rx_m_, samples, count, speech.data());
    if (n_out > 0) {
        audio_.write_speaker(speech.data(), (uint32_t)n_out);
        write_wav_samples(speech.data(), n_out);
    }

    mondrian_status_t st{};
    mondrian_rx_status(rx_m_, &st);

    float iq[MONDRIAN_SCOPE_POINTS * 2]{};
    float csnr[MONDRIAN_CARRIERS]{};
    int scope_n = mondrian_rx_scope(rx_m_, iq, csnr);

    float imp[MONDRIAN_IMPULSE_POINTS]{};
    int imp_n = mondrian_rx_impulse(rx_m_, imp);

    {
        std::lock_guard<std::mutex> lk(snap_mtx_);
        snap_.sync = (st.sync != 0);
        snap_.snr_db = st.snr_db;
        snap_.freq_offset = st.freq_offset;
        snap_.rx_callsign = st.callsign;
        snap_.rx_grid = st.grid;
        snap_.scope_points = scope_n;
        if (scope_n > 0) {
            std::memcpy(snap_.scope_iq.data(), iq, sizeof(iq));
            std::memcpy(snap_.carrier_snr_db.data(), csnr, sizeof(csnr));
        }
        snap_.impulse_points = imp_n;
        if (imp_n > 0) {
            std::memcpy(snap_.impulse_power.data(), imp, sizeof(imp));
        }
    }

    if (st.sync && st.callsign[0] != '\0') {
        double now_sec = std::chrono::duration<double>(steady_clock_t::now().time_since_epoch()).count();
        std::lock_guard<std::mutex> lk(heard_mtx_);
        std::string call(st.callsign);
        std::string grid(st.grid);
        bool is_new = (call != last_heard_call_) || (grid != last_heard_grid_) || ((now_sec - last_heard_time_sec_) > 15.0);
        if (is_new) {
            HeardStation hs;
            hs.time_str = local_time_hms();
            hs.callsign = call;
            hs.grid = grid;
            hs.snr_db = st.snr_db;
            hs.freq_offset = st.freq_offset;
            heard_.push_back(hs);
            if (heard_.size() > 500) {
                heard_.erase(heard_.begin());
            }
            last_heard_call_ = call;
            last_heard_grid_ = grid;
            last_heard_time_sec_ = now_sec;
        }
    }
}

void DspWorker::process_commands() {
    bool do_weights = false;
    std::string weights_path;
    bool do_id = false;
    std::string callsign, grid;
    bool do_ptt = false;
    PttConfig ptt_cfg;
    bool do_rec = false;
    bool rec_enable = false;
    std::string rec_folder;
    bool do_audio_stop = false;

    {
        std::lock_guard<std::mutex> lk(cmd_mtx_);
        if (pending_weights_) {
            do_weights = true;
            weights_path = pending_weights_path_;
            pending_weights_ = false;
        }
        if (pending_id_) {
            do_id = true;
            callsign = pending_callsign_;
            grid = pending_grid_;
            pending_id_ = false;
        }
        if (pending_ptt_cfg_) {
            do_ptt = true;
            ptt_cfg = pending_ptt_config_;
            pending_ptt_cfg_ = false;
        }
        if (pending_rec_) {
            do_rec = true;
            rec_enable = pending_rec_enable_;
            rec_folder = pending_rec_folder_;
            pending_rec_ = false;
        }
        if (pending_audio_stopped_) {
            do_audio_stop = true;
            pending_audio_stopped_ = false;
        }
    }

    if (do_audio_stop) {
        ptt_.force_unkey_and_close();
    }

    if (do_ptt) {
        current_ptt_cfg_ = ptt_cfg;
        ptt_.configure(ptt_cfg);
    }

    if (do_weights) {
        if (tx_m_) { mondrian_close(tx_m_); tx_m_ = nullptr; }
        if (rx_m_) { mondrian_close(rx_m_); rx_m_ = nullptr; }

        tx_m_ = mondrian_open(weights_path.c_str());
        rx_m_ = mondrian_open(weights_path.c_str());

        bool ok = (tx_m_ != nullptr && rx_m_ != nullptr);
        if (!ok) {
            if (tx_m_) { mondrian_close(tx_m_); tx_m_ = nullptr; }
            if (rx_m_) { mondrian_close(rx_m_); rx_m_ = nullptr; }
        } else {
            int id_rc = set_tx_station_id_with_fallback(tx_m_, current_callsign_, current_grid_);
            mondrian_tx_reset(tx_m_);
            mondrian_rx_reset(rx_m_);
            std::lock_guard<std::mutex> lk(snap_mtx_);
            snap_.callsign_invalid = (id_rc != 0);
        }

        std::lock_guard<std::mutex> lk(snap_mtx_);
        snap_.weights_loaded = ok;
        snap_.weights_error = ok ? "" : ("Failed to load weights: " + weights_path);
    }

    if (do_id) {
        current_callsign_ = callsign;
        current_grid_ = grid;
        bool invalid = false;
        if (tx_m_) {
            int rc = set_tx_station_id_with_fallback(tx_m_, current_callsign_, current_grid_);
            invalid = (rc != 0);
        }
        std::lock_guard<std::mutex> lk(snap_mtx_);
        snap_.callsign_invalid = invalid;
    }

    if (do_rec) {
        if (rec_enable) {
            open_wav(rec_folder);
        } else {
            close_wav();
        }
    }
}

void DspWorker::worker_loop() {
    enum class State { Idle, Transmitting, TxDraining };
    enum class TxSource { None, Ui, External };
    State state = State::Idle;
    TxSource tx_source = TxSource::None;

    auto state_start = steady_clock_t::now();
    auto drain_start = steady_clock_t::now();
    auto drain_zero_time = steady_clock_t::now();
    bool drain_zero_seen = false;
    bool tx_was_loopback = false;
    bool ext_timeout_latched = false;

    bool poller_active = false;
    PttBackendType poller_backend = PttBackendType::None;
    std::string poller_host;
    int poller_port = 0;

    std::vector<float> mic_buf(2048);
    std::vector<float> rx_buf(1024);
    std::vector<float> tx_out(4096);
    std::vector<float> tail_silence(1280, 0.0f); // 160 ms at 8 kHz

    while (!stop_flag_.load()) {
        process_commands();

        const bool audio_on = audio_.is_running();
        const bool ptt_req = ptt_requested_.load();
        const bool lb = loopback_.load();

        const bool backend_supports_follow =
            (current_ptt_cfg_.backend == PttBackendType::Rigctld ||
             current_ptt_cfg_.backend == PttBackendType::SmartSDR);
        const bool follow_enabled = current_ptt_cfg_.follow_radio_ptt && backend_supports_follow;
        const bool want_poll = follow_enabled && audio_on && !lb;

        if (want_poll) {
            const std::string& host = (current_ptt_cfg_.backend == PttBackendType::Rigctld)
                ? current_ptt_cfg_.rigctld_host : current_ptt_cfg_.smartsdr_host;
            const int port = (current_ptt_cfg_.backend == PttBackendType::Rigctld)
                ? current_ptt_cfg_.rigctld_port : current_ptt_cfg_.smartsdr_port;
            if (!poller_active || poller_backend != current_ptt_cfg_.backend ||
                poller_host != host || poller_port != port) {
                poller_.start(current_ptt_cfg_.backend, host, port);
                poller_active = true;
                poller_backend = current_ptt_cfg_.backend;
                poller_host = host;
                poller_port = port;
            }
        } else if (poller_active) {
            poller_.stop();
            poller_active = false;
        }

        const int ext_ptt = want_poll ? poller_.ext_ptt_state() : -1;
        if (ext_ptt != 1) {
            ext_timeout_latched = false;
        }

        if (!audio_on && state != State::Idle) {
            // Only unkey rig if TX was initiated by UI/Spacebar (never for external/footswitch TX)
            if (tx_source == TxSource::Ui) {
                ptt_.force_unkey_and_close();
            }
            if (rx_m_) mondrian_rx_reset(rx_m_);
            state = State::Idle;
            tx_source = TxSource::None;
            state_start = steady_clock_t::now();
        }

        if (audio_on && tx_m_ && rx_m_) {
            if (state == State::Idle) {
                // Process RX audio
                uint32_t n_rx = audio_.read_radio_rx(rx_buf.data(), (uint32_t)rx_buf.size());
                if (n_rx > 0) {
                    feed_rx_modem(rx_buf.data(), (int)n_rx);
                }

                // Check for UI/Spacebar PTT press first, then external/footswitch PTT
                if (ptt_req) {
                    tx_was_loopback = lb;
                    tx_source = TxSource::Ui;
                    if (!tx_was_loopback) {
                        ptt_.set_ptt(true);
                    }
                    mondrian_tx_reset(tx_m_);
                    audio_.clear_mic();
                    audio_.clear_radio_tx();
                    state = State::Transmitting;
                    state_start = steady_clock_t::now();
                } else if (want_poll && ext_ptt == 1 && !ext_timeout_latched) {
                    // External/footswitch PTT 0 -> 1: start TX in DSP without sending any rig key command
                    tx_was_loopback = false;
                    tx_source = TxSource::External;
                    mondrian_tx_reset(tx_m_);
                    audio_.clear_mic();
                    audio_.clear_radio_tx();
                    state = State::Transmitting;
                    state_start = steady_clock_t::now();
                }
            } else if (state == State::Transmitting) {
                double elapsed = std::chrono::duration<double>(steady_clock_t::now() - state_start).count();
                bool timeout_hit = (elapsed >= (double)tx_timeout_sec_.load());

                uint32_t n_mic = audio_.read_mic(mic_buf.data(), (uint32_t)mic_buf.size());
                if (n_mic > 0) {
                    int n_mod = mondrian_tx(tx_m_, mic_buf.data(), (int)n_mic, tx_out.data());
                    if (n_mod > 0) {
                        if (tx_was_loopback) {
                            feed_rx_modem(tx_out.data(), n_mod);
                        } else {
                            audio_.write_radio_tx(tx_out.data(), (uint32_t)n_mod);
                        }
                    }
                }

                bool should_end = false;
                if (tx_source == TxSource::Ui) {
                    // UI-initiated TX ignores external PTT changes so the poll thread never fights UI TX.
                    // When UI releases (or times out), end TX and unkey as before.
                    should_end = (!ptt_req || timeout_hit);
                } else if (tx_source == TxSource::External) {
                    // If UI/Spacebar is also pressed during external TX, keep transmitting until both release.
                    // If external PTT drops (1 -> 0) or poll connection drops (-1) or follow turns off, end TX
                    // cleanly without sending any unkey command.
                    if (timeout_hit) {
                        ext_timeout_latched = true;
                        should_end = true;
                    } else if (!ptt_req && (!want_poll || ext_ptt != 1)) {
                        should_end = true;
                    }
                }

                if (should_end) {
                    int n_end = mondrian_tx_end(tx_m_, tx_out.data());
                    if (tx_was_loopback) {
                        if (n_end > 0) feed_rx_modem(tx_out.data(), n_end);
                        feed_rx_modem(tail_silence.data(), (int)tail_silence.size());
                        mondrian_rx_reset(rx_m_);
                        state = State::Idle;
                        tx_source = TxSource::None;
                        state_start = steady_clock_t::now();
                    } else {
                        if (n_end > 0) audio_.write_radio_tx(tx_out.data(), (uint32_t)n_end);
                        // Append ~160 ms of silence so closing pilot/end marker plays out fully
                        audio_.write_radio_tx(tail_silence.data(), (uint32_t)tail_silence.size());
                        state = State::TxDraining;
                        drain_start = steady_clock_t::now();
                        drain_zero_seen = false;
                    }
                }
            } else if (state == State::TxDraining) {
                // Wait for Radio TX ring buffer to drain + small hardware buffer margin
                auto now = steady_clock_t::now();
                uint32_t queued = audio_.radio_tx_queued_frames();
                double drain_elapsed = std::chrono::duration<double>(now - drain_start).count();
                if (queued == 0) {
                    if (!drain_zero_seen) {
                        drain_zero_seen = true;
                        drain_zero_time = now;
                    }
                }
                bool hw_margin_done = drain_zero_seen &&
                    (std::chrono::duration<double>(now - drain_zero_time).count() >= 0.06);

                if (hw_margin_done || drain_elapsed >= 1.5) {
                    // Only send rig unkey command for UI-initiated TX; never for external/footswitch TX
                    if (tx_source == TxSource::Ui) {
                        ptt_.set_ptt(false);
                    }
                    mondrian_rx_reset(rx_m_);
                    audio_.clear_radio_rx();
                    state = State::Idle;
                    tx_source = TxSource::None;
                    state_start = steady_clock_t::now();
                }
            }
        }

        // Update snapshot
        {
            double elapsed = std::chrono::duration<double>(steady_clock_t::now() - state_start).count();
            std::string ptt_st;
            bool ptt_err = false;
            if (follow_enabled) {
                if (!want_poll) {
                    ptt_st = "Disconnected";
                    ptt_err = false;
                } else {
                    PollConnState cs = poller_.conn_state();
                    if (cs == PollConnState::Connected) {
                        if (tx_source == TxSource::Ui) {
                            ptt_st = "Connected (UI TX)";
                        } else if (tx_source == TxSource::External || ext_ptt == 1) {
                            ptt_st = "Connected (EXT TX)";
                        } else {
                            ptt_st = "Connected (RX)";
                        }
                        ptt_err = false;
                    } else if (cs == PollConnState::Reconnecting) {
                        ptt_st = "Reconnecting...";
                        ptt_err = true;
                    } else {
                        ptt_st = "Disconnected";
                        ptt_err = false;
                    }
                }
            } else {
                ptt_st = ptt_.status_text();
                ptt_err = ptt_.is_error();
            }

            std::lock_guard<std::mutex> lk(snap_mtx_);
            snap_.tx_active = (state == State::Transmitting || state == State::TxDraining);
            snap_.tx_draining = (state == State::TxDraining);
            snap_.tx_external = (tx_source == TxSource::External);
            snap_.tx_rx_elapsed_sec = elapsed;
            snap_.ptt_status = ptt_st;
            snap_.ptt_error = ptt_err;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    // Guaranteed cleanup on worker exit
    poller_.stop();
    ptt_.force_unkey_and_close();
    close_wav();
    if (tx_m_) { mondrian_close(tx_m_); tx_m_ = nullptr; }
    if (rx_m_) { mondrian_close(rx_m_); rx_m_ = nullptr; }
}
