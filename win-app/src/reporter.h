#pragma once

#include "reporter_protocol.h"
#include "settings.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

struct ReporterEndpoint {
    std::string host = "hamdv.rfcake.com";
    int port = 443;
    std::string path = "/socket.io/?EIO=4&transport=websocket";
    bool secure = true;
};

struct ReporterConfig {
    bool enabled = false;
    std::string callsign;
    std::string grid;
    std::string status_message;

    PttBackendType ptt_backend = PttBackendType::None;
    std::string smartsdr_host = "127.0.0.1";
    int smartsdr_port = 5002;
    std::string rigctld_host = "127.0.0.1";
    int rigctld_port = 4532;

    bool audio_running = false;
    bool loopback = false;
};

struct ReporterRadioInput {
    bool transmitting = false;
    bool rx_sync = false;
    std::string rx_callsign;
    float rx_snr_db = 0.0f;
};

class Reporter {
public:
    explicit Reporter(ReporterEndpoint endpoint = ReporterEndpoint{});
    ~Reporter();

    Reporter(const Reporter&) = delete;
    Reporter& operator=(const Reporter&) = delete;

    void start();
    void stop();

    // Update configuration from UI thread (thread-safe).
    void update_config(const ReporterConfig& cfg);

    // Update live TX/RX telemetry from UI/DSP (thread-safe).
    void update_radio_input(const ReporterRadioInput& input);

    // Compact status string for UI:
    // "Off", "Waiting for CAT", "Connecting", "Connected", "Reconnecting", "Refused: <reason>"
    std::string status_text() const;

private:
    bool is_eligible_locked() const;
    void set_status(const std::string& text);

    // Background threads
    void cat_loop();
    void ws_loop();

    // Read-only CAT TCP helpers (separate socket, never touches PttController/PttPoller)
    uintptr_t cat_tcp_connect(const std::string& host, int port);
    bool cat_tcp_send_all(uintptr_t sock, const char* data, int len);
    bool cat_tcp_recv_until(uintptr_t sock, std::string& out, char delim, int timeout_ms);
    bool cat_poll_rigctld(uintptr_t sock, int64_t& out_freq, std::string& out_sideband);
    bool cat_poll_smartsdr(uintptr_t sock, int64_t& out_freq, std::string& out_sideband);
    void sleep_interruptible_ms(int total_ms);

    ReporterEndpoint endpoint_;

    std::atomic<bool> stop_flag_{false};
    std::thread cat_thread_;
    std::thread ws_thread_;

    mutable std::mutex cfg_mtx_;
    std::condition_variable cfg_cv_;
    ReporterConfig cfg_;
    uint64_t identity_gen_ = 0; // bumped when callsign/grid/enabled changes (clears refusal)
    uint64_t cat_cfg_gen_ = 0;  // bumped when CAT backend/host/port changes

    mutable std::mutex radio_mtx_;
    ReporterRadioInput radio_input_;

    mutable std::mutex cat_mtx_;
    bool cat_active_ = false;
    int64_t cat_freq_hz_ = 0;
    std::string cat_sideband_;

    mutable std::mutex status_mtx_;
    std::string status_text_ = "Off";
};
