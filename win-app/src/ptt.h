#pragma once

#include "settings.h"

#include <mutex>
#include <string>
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
