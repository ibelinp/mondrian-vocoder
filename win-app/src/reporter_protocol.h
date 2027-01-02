#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace reporter {

// Read-only CAT query commands (never write frequency, mode, or PTT).
constexpr const char* kRigctldFreqQuery = "f\n";
constexpr const char* kRigctldModeQuery = "m\n";
constexpr const char* kSmartSdrFreqQuery = "FA;";
constexpr const char* kSmartSdrModeQuery = "MD;";

// Mode name sent to hamdv.rfcake.com (always MONDRIAN1 for full and lite).
constexpr const char* kMondrianModeName = "MONDRIAN1";

// Maximum status message length in bytes/characters.
constexpr size_t kMaxStatusMessageLen = 100;

// ---- Validation & Normalization ----

// Callsign: letters plus at least one digit, '/' allowed; case-insensitive.
bool is_valid_callsign(const std::string& callsign);
std::string normalize_callsign(const std::string& callsign);

// Grid: 4- or 6-character Maidenhead locator (A-R, A-R, 0-9, 0-9[, A-X, A-X]).
bool is_valid_grid(const std::string& grid);
std::string normalize_grid(const std::string& grid);

// Truncates UTF-8 string to at most max_bytes without splitting a multi-byte character.
std::string truncate_utf8(const std::string& s, size_t max_bytes);

// ---- JSON Helpers ----

std::string json_escape(const std::string& s);

// Extracts a string field (e.g. "message") from a flat JSON object. Returns empty if not found.
std::string json_extract_string_field(const std::string& json, const std::string& key);

// ---- Socket.IO v4 Packet Builders ----

std::string build_signon_packet(const std::string& callsign,
                                const std::string& grid,
                                const std::string& app_version);

std::string build_freq_change_packet(int64_t freq_hz, const std::string& sideband);
std::string build_tx_report_packet(bool transmitting);
std::string build_rx_report_packet(const std::string& callsign, float snr_db);
std::string build_message_update_packet(const std::string& message);

// ---- CAT Response Parsing (Read-Only) ----

// Maps Hamlib rigctld mode string (first line of "m\n" response) to "USB", "LSB", or "".
std::string map_rigctld_mode(const std::string& mode_line);

// Parses rigctld "f\n" response line. Returns false on RPRT error or non-numeric line.
bool parse_rigctld_freq(const std::string& line, int64_t& out_freq_hz);

// Returns true if a rigctld line is an RPRT error (e.g. "RPRT -1").
bool is_rigctld_rprt_error(const std::string& line);

// Parses SmartSDR CAT "FA;" answer (e.g. "FA00014236000;").
bool parse_smartsdr_freq(const std::string& resp, int64_t& out_freq_hz);

// Maps SmartSDR CAT mode answer ("MD2;", "MD1;", or text "USB"/"DIGU"/"LSB"/"DIGL") to "USB", "LSB", or "".
std::string map_smartsdr_mode(const std::string& resp);

// ---- Protocol State Machine ----

enum class ProtocolState {
    Disconnected = 0,
    WaitEngineOpen = 1,
    WaitSignOnAck = 2,
    Connected = 3,
    Refused = 4
};

struct StationState {
    int64_t freq_hz = 0;
    std::string sideband; // "USB", "LSB", or ""
    bool transmitting = false;
    bool rx_sync = false;
    std::string rx_callsign;
    float rx_snr_db = 0.0f;
    std::string status_message;
};

class ReporterProtocol {
public:
    ReporterProtocol();

    // Reset for a new WebSocket connection attempt.
    void on_transport_open(const std::string& callsign,
                           const std::string& grid,
                           const std::string& app_version,
                           double now_sec);

    // Handle transport drop / close.
    void on_transport_closed();

    // Clear refusal state (e.g. when operator changes callsign, grid, or checkbox).
    void clear_refusal();

    // Feed an incoming WebSocket text frame. Appends any immediate replies (sign-on, pong, initial reports) to out_frames.
    void on_incoming_frame(const std::string& frame,
                           const StationState& st,
                           double now_sec,
                           std::vector<std::string>& out_frames);

    // Periodic tick (e.g. every 100 ms) while connected. Appends scheduled reports to out_frames.
    void tick(const StationState& st,
              double now_sec,
              std::vector<std::string>& out_frames);

    ProtocolState state() const { return state_; }
    const std::string& refusal_reason() const { return refusal_reason_; }

    // Reconnect backoff helper (5s, 10s, 20s, 40s, max 60s).
    static double next_backoff_sec(int attempt);

private:
    bool try_consume_token(double now_sec);
    void enqueue_report(const std::string& frame, double now_sec, std::vector<std::string>& out_frames);
    void update_lock_tracking(const StationState& st);
    void maybe_send_initial_reports(const StationState& st, double now_sec, std::vector<std::string>& out_frames);

    ProtocolState state_ = ProtocolState::Disconnected;
    std::string callsign_;
    std::string grid_;
    std::string app_version_;
    std::string refusal_reason_;

    bool namespace_acked_ = false;
    bool initial_freq_sent_ = false;
    bool initial_tx_sent_ = false;
    bool initial_msg_sent_ = false;

    // Freq debounce
    int64_t reported_freq_hz_ = 0;
    std::string reported_sideband_;
    bool freq_pending_ = false;
    int64_t pending_freq_hz_ = 0;
    std::string pending_sideband_;
    double freq_changed_at_ = 0.0;

    // TX state & post-TX suppression
    bool last_tx_ = false;
    double last_unkey_sec_ = -1e9;

    // RX lock & fresh-lock callsign tracking
    bool prev_rx_sync_ = false;
    std::string lock_initial_callsign_;
    bool lock_callsign_fresh_ = false;
    double last_rx_report_sec_ = -1e9;

    // Status message debounce
    std::string reported_message_;
    bool msg_pending_ = false;
    std::string pending_message_;
    double msg_changed_at_ = 0.0;

    // Rate limiter (token bucket: 3.0 msg/s average, burst 20)
    double tokens_ = 20.0;
    double last_token_sec_ = 0.0;
};

} // namespace reporter
