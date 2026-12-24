#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

struct AudioDeviceLists {
    std::vector<std::string> capture_names;
    std::vector<std::string> playback_names;
    std::string default_capture_name;
    std::string default_playback_name;
};

struct AudioLevels {
    float mic_dbfs = -96.0f;
    float speaker_dbfs = -96.0f;
    float radio_rx_dbfs = -96.0f;
    float radio_tx_dbfs = -96.0f;
};

class AudioEngine {
public:
    AudioEngine();
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    // Enumerate WASAPI capture and playback devices.
    AudioDeviceLists enumerate_devices();

    // Start all 4 devices. Empty device name means system Default.
    // On failure, stops all devices, returns false, and fills error_out.
    bool start(const std::string& mic_name,
               const std::string& speaker_name,
               const std::string& radio_rx_name,
               const std::string& radio_tx_name,
               std::string& error_out);

    void stop();
    bool is_running() const { return running_.load(); }

    // Set gains (thread-safe, called from UI).
    void set_tx_drive_db(float db);
    void set_rx_volume_pct(float pct);

    // Ring buffer access (called from single DSP worker thread).
    uint32_t read_mic(float* dst, uint32_t max_frames);
    uint32_t write_speaker(const float* src, uint32_t frames);
    uint32_t read_radio_rx(float* dst, uint32_t max_frames);
    uint32_t write_radio_tx(const float* src, uint32_t frames);

    uint32_t radio_tx_queued_frames() const;
    void clear_mic();
    void clear_radio_rx();
    void clear_radio_tx();

    AudioLevels get_levels() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
    std::atomic<bool> running_{false};
};
