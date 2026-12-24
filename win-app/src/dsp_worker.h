#pragma once

#include "audio_engine.h"
#include "ptt.h"
#include "mondrian.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct HeardStation {
    std::string time_str;
    std::string callsign;
    std::string grid;
    float snr_db = 0.0f;
    float freq_offset = 0.0f;
};

struct DspSnapshot {
    bool weights_loaded = false;
    std::string weights_error;
    bool callsign_invalid = false;

    bool tx_active = false;
    bool tx_draining = false;
    bool tx_external = false;
    double tx_rx_elapsed_sec = 0.0;

    bool sync = false;
    float snr_db = 0.0f;
    float freq_offset = 0.0f;
    std::string rx_callsign;
    std::string rx_grid;

    int scope_points = 0;
    std::array<float, MONDRIAN_SCOPE_POINTS * 2> scope_iq{};
    std::array<float, MONDRIAN_CARRIERS> carrier_snr_db{};

    int impulse_points = 0;
    std::array<float, MONDRIAN_IMPULSE_POINTS> impulse_power{};

    std::string ptt_status;
    bool ptt_error = false;

    bool recording_active = false;
    std::string recording_path;
};

class DspWorker {
public:
    static constexpr int kWaterfallBins = 192; // 0..3000 Hz at 8000 Hz / 512 FFT (15.625 Hz/bin -> 192 bins = 3000 Hz)
    static constexpr int kWaterfallRows = 128;

    explicit DspWorker(AudioEngine& audio);
    ~DspWorker();

    DspWorker(const DspWorker&) = delete;
    DspWorker& operator=(const DspWorker&) = delete;

    void start();
    void stop();

    // Commands from UI thread (thread-safe)
    void request_load_weights(const std::string& path);
    void request_set_station_id(const std::string& callsign, const std::string& grid);
    void request_ptt_config(const PttConfig& cfg);
    void set_ptt_requested(bool on);
    void set_loopback(bool on);
    void set_tx_timeout_sec(int sec);
    void set_recording(bool enable, const std::string& folder);
    void notify_audio_stopped();

    // Readouts for UI thread
    DspSnapshot get_snapshot() const;
    std::vector<HeardStation> get_heard_stations() const;
    void clear_heard_stations();

    // Copy latest waterfall rows (kWaterfallRows * kWaterfallBins floats in [0, 1], newest at row 0).
    // Returns generation counter so UI only uploads texture when changed.
    uint64_t copy_waterfall(std::vector<float>& dst) const;

private:
    void worker_loop();
    void process_commands();
    void feed_rx_modem(const float* samples, int count);
    void push_waterfall_samples(const float* samples, int count);
    void compute_fft_row();
    void open_wav(const std::string& folder);
    void close_wav();
    void write_wav_samples(const float* samples, int count);

    AudioEngine& audio_;
    PttController ptt_;
    PttPoller poller_;
    PttConfig current_ptt_cfg_;

    std::thread thread_;
    std::atomic<bool> stop_flag_{false};

    std::atomic<bool> ptt_requested_{false};
    std::atomic<bool> loopback_{false};
    std::atomic<int> tx_timeout_sec_{180};

    // Pending commands protected by cmd_mtx_
    mutable std::mutex cmd_mtx_;
    bool pending_weights_ = false;
    std::string pending_weights_path_;
    bool pending_id_ = false;
    std::string pending_callsign_;
    std::string pending_grid_;
    bool pending_ptt_cfg_ = false;
    PttConfig pending_ptt_config_;
    bool pending_rec_ = false;
    bool pending_rec_enable_ = false;
    std::string pending_rec_folder_;
    bool pending_audio_stopped_ = false;

    // Mondrian instances (touched ONLY by worker thread)
    mondrian_t* tx_m_ = nullptr;
    mondrian_t* rx_m_ = nullptr;
    std::string current_callsign_;
    std::string current_grid_;

    // Snapshot for UI
    mutable std::mutex snap_mtx_;
    DspSnapshot snap_;

    // Heard stations
    mutable std::mutex heard_mtx_;
    std::vector<HeardStation> heard_;
    std::string last_heard_call_;
    std::string last_heard_grid_;
    double last_heard_time_sec_ = -1e9;

    // Waterfall ring buffer (512-point FFT, 256-sample hop)
    static constexpr int kFftSize = 512;
    static constexpr int kFftHop = 256;
    std::array<float, kFftSize> fft_in_{};
    std::array<float, kFftSize> hann_{};
    int fft_fill_ = 0;

    mutable std::mutex wf_mtx_;
    std::vector<float> wf_data_; // kWaterfallRows * kWaterfallBins
    uint64_t wf_gen_ = 0;

    // WAV recorder (worker thread only)
    FILE* wav_file_ = nullptr;
    uint32_t wav_data_bytes_ = 0;
    std::string wav_path_;
};
