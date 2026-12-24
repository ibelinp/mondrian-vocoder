#pragma once

#include "settings.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct PttConfig {
    PttBackendType backend = PttBackendType::None;
    std::string smartsdr_host = "127.0.0.1";
    int smartsdr_port = 5002;
    std::string rigctld_host = "127.0.0.1";
    int rigctld_port = 4532;
    std::string serial_port;
    std::string serial_line = "RTS"; // "RTS" or "DTR"
    bool serial_invert = false;
    bool follow_radio_ptt = false;
};

class PttController {
public:
    PttController();
    ~PttController();

    PttController(const PttController&) = delete;
    PttController& operator=(const PttController&) = delete;

    // Update configuration; closes any existing connection after unkeying.
    void configure(const PttConfig& cfg);

    // Key or unkey PTT. Safe to call from worker thread; uses short timeouts.
    bool set_ptt(bool on);

    // Guaranteed unkey and close handle/socket.
    void force_unkey_and_close();

    // Thread-safe status for UI.
    std::string status_text() const;
    bool is_error() const;
    bool is_keyed() const;

    // Enumerate available COM ports using QueryDosDevice (COM1..COM256, non-intrusive).
    static std::vector<std::string> enumerate_com_ports();

private:
    bool ensure_connected();
    void close_connection();
    bool tcp_connect(const std::string& host, int port);
    bool tcp_send_and_drain(const char* cmd, int len);
    bool serial_open(const std::string& port);
    bool serial_apply_line(bool keyed);
    void set_status(const std::string& text, bool err);

    PttConfig cfg_;
    uintptr_t sock_ = ~uintptr_t(0); // INVALID_SOCKET
    void* serial_handle_ = nullptr;  // HANDLE (INVALID_HANDLE_VALUE when closed)
    bool keyed_ = false;

    mutable std::mutex status_mtx_;
    std::string status_text_ = "Manual / None";
    bool status_error_ = false;
};

enum class PollConnState {
    Disconnected = 0,
    Reconnecting = 1,
    Connected = 2
};

// Dedicated background TCP poller for Follow Radio PTT (Footswitch) mode.
// Uses its own separate TCP connection so poll queries never interleave with
// UI-initiated PTT commands on PttController.
class PttPoller {
public:
    PttPoller();
    ~PttPoller();

    PttPoller(const PttPoller&) = delete;
    PttPoller& operator=(const PttPoller&) = delete;

    // Start polling on a background thread (stops any previous thread first).
    // Only Rigctld and SmartSDR backends are supported.
    void start(PttBackendType backend, const std::string& host, int port);

    // Stop and join the polling thread cleanly.
    void stop();

    bool is_running() const { return running_.load(std::memory_order_acquire); }

    // Polled external PTT state: -1 = unknown/disconnected, 0 = RX, 1 = TX.
    int ext_ptt_state() const { return ext_ptt_state_.load(std::memory_order_acquire); }

    PollConnState conn_state() const { return conn_state_.load(std::memory_order_acquire); }

private:
    void poll_loop(PttBackendType backend, std::string host, int port);
    uintptr_t tcp_connect(const std::string& host, int port);
    bool tcp_send_all(uintptr_t sock, const char* data, int len);
    bool tcp_recv_until(uintptr_t sock, std::string& out, char delim, int timeout_ms);
    bool poll_rigctld(uintptr_t sock, int& out_state, bool& out_proto_error);
    bool poll_smartsdr(uintptr_t sock, int& out_state, bool& use_if_fallback);
    void sleep_interruptible_ms(int total_ms);

    std::thread thread_;
    std::atomic<bool> stop_flag_{false};
    std::atomic<bool> running_{false};
    std::atomic<int> ext_ptt_state_{-1};
    std::atomic<PollConnState> conn_state_{PollConnState::Disconnected};
};
