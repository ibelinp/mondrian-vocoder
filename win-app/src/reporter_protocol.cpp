#include "reporter_protocol.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace reporter {

static std::string trim_ascii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace((unsigned char)s[start])) ++start;
    size_t end = s.size();
    while (end > start && std::isspace((unsigned char)s[end - 1])) --end;
    return s.substr(start, end - start);
}

static std::string to_upper_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = (char)std::toupper((unsigned char)c);
    }
    return out;
}

bool is_valid_callsign(const std::string& callsign) {
    std::string s = trim_ascii(callsign);
    if (s.size() < 2 || s.size() > 24) return false;
    if (s.front() == '/' || s.back() == '/') return false;

    bool has_letter = false;
    bool has_digit = false;
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        if (std::isalpha(c)) {
            has_letter = true;
        } else if (std::isdigit(c)) {
            has_digit = true;
        } else if (c == '/') {
            if (i > 0 && s[i - 1] == '/') return false;
        } else {
            return false;
        }
    }
    return has_letter && has_digit;
}

std::string normalize_callsign(const std::string& callsign) {
    return to_upper_ascii(trim_ascii(callsign));
}

bool is_valid_grid(const std::string& grid) {
    std::string s = to_upper_ascii(trim_ascii(grid));
    if (s.size() != 4 && s.size() != 6) return false;
    if (s[0] < 'A' || s[0] > 'R') return false;
    if (s[1] < 'A' || s[1] > 'R') return false;
    if (s[2] < '0' || s[2] > '9') return false;
    if (s[3] < '0' || s[3] > '9') return false;
    if (s.size() == 6) {
        if (s[4] < 'A' || s[4] > 'X') return false;
        if (s[5] < 'A' || s[5] > 'X') return false;
    }
    return true;
}

std::string normalize_grid(const std::string& grid) {
    return to_upper_ascii(trim_ascii(grid));
}

std::string truncate_utf8(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t len = max_bytes;
    // Back up if we landed in the middle of a UTF-8 continuation byte (10xxxxxx)
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) {
        --len;
    }
    return s.substr(0, len);
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", (unsigned)c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    return out;
}

std::string json_extract_string_field(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < json.size() && std::isspace((unsigned char)json[pos])) ++pos;
    if (pos >= json.size() || json[pos] != ':') return {};
    ++pos;
    while (pos < json.size() && std::isspace((unsigned char)json[pos])) ++pos;
    if (pos >= json.size() || json[pos] != '"') return {};
    ++pos;

    std::string out;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '"') return out;
        if (c == '\\' && pos < json.size()) {
            char e = json[pos++];
            switch (e) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                default:   out.push_back(e); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::string build_signon_packet(const std::string& callsign,
                                const std::string& grid,
                                const std::string& app_version) {
    std::string ver = "Mondrian Windows " + app_version;
    return "40{\"role\":\"report_wo\",\"callsign\":\"" + json_escape(normalize_callsign(callsign)) +
           "\",\"grid_square\":\"" + json_escape(normalize_grid(grid)) +
           "\",\"version\":\"" + json_escape(ver) +
           "\",\"rx_only\":false,\"os\":\"windows\",\"protocol_version\":2}";
}

std::string build_freq_change_packet(int64_t freq_hz, const std::string& sideband) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%lld", (long long)freq_hz);
    return std::string("42[\"freq_change\",{\"freq\":") + buf +
           ",\"sideband\":\"" + json_escape(sideband) + "\"}]";
}

std::string build_tx_report_packet(bool transmitting) {
    return std::string("42[\"tx_report\",{\"mode\":\"") + kMondrianModeName +
           "\",\"transmitting\":" + (transmitting ? "true" : "false") + "}]";
}

std::string build_rx_report_packet(const std::string& callsign, float snr_db) {
    float clean_snr = std::isfinite(snr_db) ? snr_db : 0.0f;
    // Format with '.' decimal separator (C locale default)
    char snr_buf[32];
    std::snprintf(snr_buf, sizeof(snr_buf), "%.1f", (double)clean_snr);
    return "42[\"rx_report\",{\"callsign\":\"" + json_escape(callsign) +
           "\",\"mode\":\"" + kMondrianModeName +
           "\",\"snr\":" + snr_buf + "}]";
}

std::string build_message_update_packet(const std::string& message) {
    std::string trimmed = truncate_utf8(message, kMaxStatusMessageLen);
    return "42[\"message_update\",{\"message\":\"" + json_escape(trimmed) + "\"}]";
}

// ---- CAT Response Parsing ----

bool is_rigctld_rprt_error(const std::string& line) {
    std::string t = trim_ascii(line);
    if (t.rfind("RPRT", 0) != 0) return false;
    std::string rest = trim_ascii(t.substr(4));
    if (rest.empty()) return true;
    char* endp = nullptr;
    long v = std::strtol(rest.c_str(), &endp, 10);
    if (endp == rest.c_str()) return true;
    return v != 0;
}

bool parse_rigctld_freq(const std::string& line, int64_t& out_freq_hz) {
    std::string t = trim_ascii(line);
    if (t.empty() || t.rfind("RPRT", 0) == 0) return false;
    // Handle optional "Frequency: <hz>" extended format
    if (t.rfind("Frequency:", 0) == 0) {
        t = trim_ascii(t.substr(10));
    }
    if (t.empty()) return false;
    char* endp = nullptr;
    long long v = std::strtoll(t.c_str(), &endp, 10);
    if (endp == t.c_str() || *endp != '\0' || v <= 0) return false;
    out_freq_hz = (int64_t)v;
    return true;
}

std::string map_rigctld_mode(const std::string& mode_line) {
    std::string t = trim_ascii(mode_line);
    if (t.empty() || t.rfind("RPRT", 0) == 0) return {};
    if (t.rfind("Mode:", 0) == 0) {
        t = trim_ascii(t.substr(5));
    }
    // Take first whitespace-delimited token if passband was on same line
    size_t sp = t.find_first_of(" \t\r\n");
    if (sp != std::string::npos) t = t.substr(0, sp);
    t = to_upper_ascii(t);

    if (t == "USB" || t == "PKTUSB" || t == "DIGU") return "USB";
    if (t == "LSB" || t == "PKTLSB" || t == "DIGL") return "LSB";
    return {};
}

bool parse_smartsdr_freq(const std::string& resp, int64_t& out_freq_hz) {
    size_t pos = resp.find("FA");
    if (pos == std::string::npos) return false;
    pos += 2;
    size_t end = resp.find(';', pos);
    std::string digits = (end == std::string::npos) ? resp.substr(pos) : resp.substr(pos, end - pos);
    digits = trim_ascii(digits);
    if (digits.empty()) return false;
    for (char c : digits) {
        if (!std::isdigit((unsigned char)c)) return false;
    }
    char* endp = nullptr;
    long long v = std::strtoll(digits.c_str(), &endp, 10);
    if (endp == digits.c_str() || v <= 0) return false;
    out_freq_hz = (int64_t)v;
    return true;
}

std::string map_smartsdr_mode(const std::string& resp) {
    std::string t = to_upper_ascii(trim_ascii(resp));
    if (t.empty()) return {};

    // Strip trailing ';'
    if (!t.empty() && t.back() == ';') t.pop_back();

    // Check ZZMDxx format
    size_t zz = t.find("ZZMD");
    if (zz != std::string::npos) {
        std::string code = trim_ascii(t.substr(zz + 4));
        if (code == "00") return "LSB";
        if (code == "01") return "USB";
        if (code == "06") return "LSB"; // DIGL
        if (code == "07") return "USB"; // DIGU
        if (code == "USB" || code == "DIGU") return "USB";
        if (code == "LSB" || code == "DIGL") return "LSB";
        return {};
    }

    // Check MDx format (Kenwood/SmartSDR CAT)
    size_t md = t.find("MD");
    if (md != std::string::npos) {
        std::string code = trim_ascii(t.substr(md + 2));
        if (code == "1") return "LSB";
        if (code == "2") return "USB";
        if (code == "USB" || code == "DIGU") return "USB";
        if (code == "LSB" || code == "DIGL") return "LSB";
        return {};
    }

    // Plain mode string
    if (t == "USB" || t == "DIGU") return "USB";
    if (t == "LSB" || t == "DIGL") return "LSB";
    return {};
}

// ---- ReporterProtocol ----

ReporterProtocol::ReporterProtocol() = default;

void ReporterProtocol::on_transport_open(const std::string& callsign,
                                         const std::string& grid,
                                         const std::string& app_version,
                                         double now_sec) {
    callsign_ = normalize_callsign(callsign);
    grid_ = normalize_grid(grid);
    app_version_ = app_version;
    state_ = ProtocolState::WaitEngineOpen;
    refusal_reason_.clear();
    namespace_acked_ = false;
    initial_freq_sent_ = false;
    initial_tx_sent_ = false;
    initial_msg_sent_ = false;

    reported_freq_hz_ = 0;
    reported_sideband_.clear();
    freq_pending_ = false;
    pending_freq_hz_ = 0;
    pending_sideband_.clear();
    freq_changed_at_ = now_sec;

    last_tx_ = false;
    last_unkey_sec_ = -1e9;

    prev_rx_sync_ = false;
    lock_initial_callsign_.clear();
    lock_callsign_fresh_ = false;
    last_rx_report_sec_ = -1e9;

    reported_message_.clear();
    msg_pending_ = false;
    pending_message_.clear();
    msg_changed_at_ = now_sec;

    tokens_ = 20.0;
    last_token_sec_ = now_sec;
}

void ReporterProtocol::on_transport_closed() {
    if (state_ != ProtocolState::Refused) {
        state_ = ProtocolState::Disconnected;
    }
    namespace_acked_ = false;
    initial_freq_sent_ = false;
    initial_tx_sent_ = false;
    initial_msg_sent_ = false;
}

void ReporterProtocol::clear_refusal() {
    if (state_ == ProtocolState::Refused) {
        state_ = ProtocolState::Disconnected;
        refusal_reason_.clear();
    }
}

double ReporterProtocol::next_backoff_sec(int attempt) {
    if (attempt <= 0) return 5.0;
    double delay = 5.0;
    for (int i = 0; i < attempt && delay < 60.0; ++i) {
        delay *= 2.0;
    }
    return std::min(delay, 60.0);
}

bool ReporterProtocol::try_consume_token(double now_sec) {
    constexpr double kRatePerSec = 3.0;
    constexpr double kBurst = 20.0;
    if (now_sec > last_token_sec_) {
        tokens_ = std::min(kBurst, tokens_ + (now_sec - last_token_sec_) * kRatePerSec);
        last_token_sec_ = now_sec;
    }
    if (tokens_ >= 1.0) {
        tokens_ -= 1.0;
        return true;
    }
    return false;
}

void ReporterProtocol::enqueue_report(const std::string& frame,
                                      double now_sec,
                                      std::vector<std::string>& out_frames) {
    if (try_consume_token(now_sec)) {
        out_frames.push_back(frame);
    }
}

void ReporterProtocol::update_lock_tracking(const StationState& st) {
    if (st.rx_sync && !prev_rx_sync_) {
        // Unlocked -> Locked: start of a new lock.
        // Remember whatever stale callsign is currently in mondrian_rx_status.
        lock_initial_callsign_ = st.rx_callsign;
        lock_callsign_fresh_ = false;
    } else if (!st.rx_sync && prev_rx_sync_) {
        lock_initial_callsign_.clear();
        lock_callsign_fresh_ = false;
    }

    if (st.rx_sync && !lock_callsign_fresh_) {
        if (!st.rx_callsign.empty() && st.rx_callsign != lock_initial_callsign_) {
            lock_callsign_fresh_ = true;
        }
    }
    prev_rx_sync_ = st.rx_sync;
}

void ReporterProtocol::maybe_send_initial_reports(const StationState& st,
                                                  double now_sec,
                                                  std::vector<std::string>& out_frames) {
    if (!initial_freq_sent_ && st.freq_hz > 0) {
        enqueue_report(build_freq_change_packet(st.freq_hz, st.sideband), now_sec, out_frames);
        reported_freq_hz_ = st.freq_hz;
        reported_sideband_ = st.sideband;
        freq_pending_ = false;
        initial_freq_sent_ = true;
    }

    if (initial_freq_sent_ && !initial_tx_sent_) {
        enqueue_report(build_tx_report_packet(st.transmitting), now_sec, out_frames);
        last_tx_ = st.transmitting;
        initial_tx_sent_ = true;
    }

    if (!initial_msg_sent_) {
        std::string cur_msg = truncate_utf8(st.status_message, kMaxStatusMessageLen);
        reported_message_ = cur_msg;
        msg_pending_ = false;
        initial_msg_sent_ = true;
        if (!cur_msg.empty()) {
            enqueue_report(build_message_update_packet(cur_msg), now_sec, out_frames);
        }
    }
}

void ReporterProtocol::on_incoming_frame(const std::string& frame,
                                         const StationState& st,
                                         double now_sec,
                                         std::vector<std::string>& out_frames) {
    if (frame.empty()) return;

    // Engine.IO ping ("2" or "2<payload>") -> reply "3" + payload immediately (never rate-limited)
    if (frame[0] == '2') {
        out_frames.push_back("3" + frame.substr(1));
        return;
    }

    // Engine.IO open ("0{...}")
    if (frame[0] == '0' && state_ == ProtocolState::WaitEngineOpen) {
        state_ = ProtocolState::WaitSignOnAck;
        out_frames.push_back(build_signon_packet(callsign_, grid_, app_version_));
        return;
    }

    // Socket.IO connect ack ("40{...}")
    if (frame.size() >= 2 && frame[0] == '4' && frame[1] == '0') {
        namespace_acked_ = true;
        return;
    }

    // Socket.IO connect error / refusal ("44{...}")
    if (frame.size() >= 2 && frame[0] == '4' && frame[1] == '4') {
        std::string msg = json_extract_string_field(frame.substr(2), "message");
        refusal_reason_ = msg.empty() ? "Connection refused" : msg;
        state_ = ProtocolState::Refused;
        return;
    }

    // Socket.IO event ("42[...]")
    if (frame.size() >= 2 && frame[0] == '4' && frame[1] == '2') {
        if (state_ == ProtocolState::WaitSignOnAck &&
            frame.find("\"connection_successful\"") != std::string::npos) {
            state_ = ProtocolState::Connected;
            // Initialize lock tracking from current state without false fresh trigger
            prev_rx_sync_ = st.rx_sync;
            lock_initial_callsign_ = st.rx_sync ? st.rx_callsign : std::string{};
            lock_callsign_fresh_ = false;
            maybe_send_initial_reports(st, now_sec, out_frames);
        }
        return;
    }
}

void ReporterProtocol::tick(const StationState& st,
                            double now_sec,
                            std::vector<std::string>& out_frames) {
    if (state_ != ProtocolState::Connected) return;

    update_lock_tracking(st);
    maybe_send_initial_reports(st, now_sec, out_frames);

    // 1. Frequency / sideband change (debounced ~1.0 s)
    if (initial_freq_sent_ && st.freq_hz > 0) {
        if (st.freq_hz != reported_freq_hz_ || st.sideband != reported_sideband_) {
            if (!freq_pending_ || st.freq_hz != pending_freq_hz_ || st.sideband != pending_sideband_) {
                freq_pending_ = true;
                pending_freq_hz_ = st.freq_hz;
                pending_sideband_ = st.sideband;
                freq_changed_at_ = now_sec;
            } else if (now_sec - freq_changed_at_ >= 1.0) {
                enqueue_report(build_freq_change_packet(pending_freq_hz_, pending_sideband_), now_sec, out_frames);
                reported_freq_hz_ = pending_freq_hz_;
                reported_sideband_ = pending_sideband_;
                freq_pending_ = false;
            }
        } else {
            freq_pending_ = false;
        }
    }

    // 2. TX transitions
    if (initial_tx_sent_ && st.transmitting != last_tx_) {
        if (last_tx_ && !st.transmitting) {
            last_unkey_sec_ = now_sec;
        }
        last_tx_ = st.transmitting;
        enqueue_report(build_tx_report_packet(st.transmitting), now_sec, out_frames);
    }

    // 3. RX report (~1 s while locked, not transmitting, and >= 2.0 s after unkey)
    if (initial_tx_sent_ && st.rx_sync && !st.transmitting && (now_sec - last_unkey_sec_ >= 2.0)) {
        if (now_sec - last_rx_report_sec_ >= 1.0) {
            std::string call_to_send = lock_callsign_fresh_ ? normalize_callsign(st.rx_callsign) : std::string{};
            enqueue_report(build_rx_report_packet(call_to_send, st.rx_snr_db), now_sec, out_frames);
            last_rx_report_sec_ = now_sec;
        }
    }

    // 4. Status message change (debounced ~1.0 s)
    if (initial_msg_sent_) {
        std::string cur_msg = truncate_utf8(st.status_message, kMaxStatusMessageLen);
        if (cur_msg != reported_message_) {
            if (!msg_pending_ || cur_msg != pending_message_) {
                msg_pending_ = true;
                pending_message_ = cur_msg;
                msg_changed_at_ = now_sec;
            } else if (now_sec - msg_changed_at_ >= 1.0) {
                enqueue_report(build_message_update_packet(pending_message_), now_sec, out_frames);
                reported_message_ = pending_message_;
                msg_pending_ = false;
            }
        } else {
            msg_pending_ = false;
        }
    }
}

} // namespace reporter
