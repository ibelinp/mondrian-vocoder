#include "ptt.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

PttController::PttController()
    : sock_((uintptr_t)INVALID_SOCKET), serial_handle_(INVALID_HANDLE_VALUE) {}

PttController::~PttController() {
    force_unkey_and_close();
}

void PttController::set_status(const std::string& text, bool err) {
    std::lock_guard<std::mutex> lk(status_mtx_);
    status_text_ = text;
    status_error_ = err;
}

std::string PttController::status_text() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    return status_text_;
}

bool PttController::is_error() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    return status_error_;
}

bool PttController::is_keyed() const {
    return keyed_;
}

void PttController::configure(const PttConfig& cfg) {
    if (keyed_) {
        set_ptt(false);
    }
    close_connection();
    cfg_ = cfg;
    switch (cfg_.backend) {
        case PttBackendType::None:
            set_status("Manual / None", false);
            break;
        case PttBackendType::SmartSDR:
            set_status("SmartSDR CAT (ready)", false);
            break;
        case PttBackendType::Rigctld:
            set_status("Hamlib rigctld (ready)", false);
            break;
        case PttBackendType::Serial:
            set_status(cfg_.serial_port.empty() ? "Serial (no port)" : ("Serial " + cfg_.serial_port + " (ready)"), false);
            break;
    }
}

void PttController::close_connection() {
    if (sock_ != (uintptr_t)INVALID_SOCKET) {
        closesocket((SOCKET)sock_);
        sock_ = (uintptr_t)INVALID_SOCKET;
    }
    if (serial_handle_ != INVALID_HANDLE_VALUE && serial_handle_ != nullptr) {
        CloseHandle((HANDLE)serial_handle_);
        serial_handle_ = INVALID_HANDLE_VALUE;
    }
}

void PttController::force_unkey_and_close() {
    if (keyed_) {
        set_ptt(false);
    }
    close_connection();
    keyed_ = false;
}

bool PttController::tcp_connect(const std::string& host, int port) {
    close_connection();

    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0 || !res) {
        set_status("Resolve failed: " + host, true);
        return false;
    }

    SOCKET s = INVALID_SOCKET;
    bool connected = false;
    for (struct addrinfo* p = res; p != nullptr; p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        int rc = connect(s, p->ai_addr, (int)p->ai_addrlen);
        if (rc == 0) {
            connected = true;
            break;
        }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
            fd_set wfds, efds;
            FD_ZERO(&wfds);
            FD_ZERO(&efds);
            FD_SET(s, &wfds);
            FD_SET(s, &efds);
            timeval tv{};
            tv.tv_sec = 0;
            tv.tv_usec = 500000; // 500 ms timeout
            int sel = select(0, nullptr, &wfds, &efds, &tv);
            if (sel > 0 && FD_ISSET(s, &wfds)) {
                int so_err = 0;
                int optlen = sizeof(so_err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&so_err, &optlen);
                if (so_err == 0) {
                    connected = true;
                    break;
                }
            }
        }
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);

    if (!connected || s == INVALID_SOCKET) {
        set_status("TCP connect failed (" + host + ":" + port_str + ")", true);
        return false;
    }

    sock_ = (uintptr_t)s;

    // Drain any initial greeting (e.g. SmartSDR version line) without blocking
    char tmp[512];
    for (int i = 0; i < 4; ++i) {
        int r = recv(s, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }
    return true;
}

bool PttController::tcp_send_and_drain(const char* cmd, int len) {
    if (sock_ == (uintptr_t)INVALID_SOCKET) return false;
    SOCKET s = (SOCKET)sock_;

    // Drain any stale incoming bytes first
    char tmp[512];
    for (int i = 0; i < 4; ++i) {
        int r = recv(s, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }

    int sent = 0;
    while (sent < len) {
        int n = send(s, cmd + sent, len - sent, 0);
        if (n > 0) {
            sent += n;
        } else {
            int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                fd_set wfds;
                FD_ZERO(&wfds);
                FD_SET(s, &wfds);
                timeval tv{0, 200000};
                if (select(0, nullptr, &wfds, nullptr, &tv) <= 0) {
                    close_connection();
                    return false;
                }
            } else {
                close_connection();
                return false;
            }
        }
    }

    // Non-blocking drain of any immediate reply
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(s, &rfds);
    timeval tv{0, 15000}; // 15 ms
    if (select(0, &rfds, nullptr, nullptr, &tv) > 0) {
        recv(s, tmp, sizeof(tmp), 0);
    }
    return true;
}

bool PttController::serial_open(const std::string& port) {
    close_connection();
    if (port.empty()) {
        set_status("Serial: no COM port selected", true);
        return false;
    }
    std::string path = "\\\\.\\" + port;
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        set_status("Cannot open " + port, true);
        return false;
    }
    serial_handle_ = h;
    // Immediately ensure unkeyed state on open
    serial_apply_line(false);
    set_status("Serial " + port + " connected", false);
    return true;
}

bool PttController::serial_apply_line(bool keyed) {
    if (serial_handle_ == INVALID_HANDLE_VALUE || serial_handle_ == nullptr) return false;
    bool active = cfg_.serial_invert ? !keyed : keyed;
    DWORD func = 0;
    if (cfg_.serial_line == "DTR") {
        func = active ? SETDTR : CLRDTR;
    } else {
        func = active ? SETRTS : CLRRTS;
    }
    if (!EscapeCommFunction((HANDLE)serial_handle_, func)) {
        set_status("Serial EscapeCommFunction failed", true);
        close_connection();
        return false;
    }
    return true;
}

bool PttController::ensure_connected() {
    switch (cfg_.backend) {
        case PttBackendType::None:
            return true;
        case PttBackendType::SmartSDR:
            if (sock_ != (uintptr_t)INVALID_SOCKET) return true;
            if (tcp_connect(cfg_.smartsdr_host, cfg_.smartsdr_port)) {
                set_status("SmartSDR CAT connected", false);
                return true;
            }
            return false;
        case PttBackendType::Rigctld:
            if (sock_ != (uintptr_t)INVALID_SOCKET) return true;
            if (tcp_connect(cfg_.rigctld_host, cfg_.rigctld_port)) {
                set_status("Hamlib rigctld connected", false);
                return true;
            }
            return false;
        case PttBackendType::Serial:
            if (serial_handle_ != INVALID_HANDLE_VALUE && serial_handle_ != nullptr) return true;
            return serial_open(cfg_.serial_port);
    }
    return false;
}

bool PttController::set_ptt(bool on) {
    if (cfg_.backend == PttBackendType::None) {
        keyed_ = on;
        set_status(on ? "Manual / None (TX)" : "Manual / None", false);
        return true;
    }

    if (!ensure_connected()) {
        if (!on) keyed_ = false;
        return false;
    }

    bool ok = false;
    if (cfg_.backend == PttBackendType::SmartSDR) {
        const char* cmd = on ? "TX;" : "RX;";
        ok = tcp_send_and_drain(cmd, 3);
        if (!ok && ensure_connected()) {
            ok = tcp_send_and_drain(cmd, 3);
        }
        if (ok) {
            set_status(on ? "SmartSDR CAT (TX)" : "SmartSDR CAT connected", false);
        } else {
            set_status("SmartSDR CAT send error", true);
        }
    } else if (cfg_.backend == PttBackendType::Rigctld) {
        const char* cmd = on ? "T 1\n" : "T 0\n";
        ok = tcp_send_and_drain(cmd, 4);
        if (!ok && ensure_connected()) {
            ok = tcp_send_and_drain(cmd, 4);
        }
        if (ok) {
            set_status(on ? "Hamlib rigctld (TX)" : "Hamlib rigctld connected", false);
        } else {
            set_status("Hamlib rigctld send error", true);
        }
    } else if (cfg_.backend == PttBackendType::Serial) {
        ok = serial_apply_line(on);
        if (ok) {
            set_status("Serial " + cfg_.serial_port + (on ? " (TX)" : " connected"), false);
        }
    }

    if (ok) {
        keyed_ = on;
    } else if (!on) {
        keyed_ = false;
    }
    return ok;
}

std::vector<std::string> PttController::enumerate_com_ports() {
    std::vector<std::string> ports;
    char target[512];
    for (int i = 1; i <= 256; ++i) {
        char name[16];
        std::snprintf(name, sizeof(name), "COM%d", i);
        DWORD rc = QueryDosDeviceA(name, target, sizeof(target));
        if (rc > 0) {
            ports.emplace_back(name);
        }
    }
    return ports;
}

// ---- PttPoller implementation ----

static std::string trim_ascii(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace((unsigned char)s[start])) ++start;
    size_t end = s.size();
    while (end > start && std::isspace((unsigned char)s[end - 1])) --end;
    return s.substr(start, end - start);
}

static bool parse_strict_int(const std::string& s, long& out) {
    std::string t = trim_ascii(s);
    if (t.empty()) return false;
    char* endp = nullptr;
    long v = std::strtol(t.c_str(), &endp, 10);
    if (endp == t.c_str() || *endp != '\0') return false;
    out = v;
    return true;
}

PttPoller::PttPoller() = default;

PttPoller::~PttPoller() {
    stop();
}

void PttPoller::start(PttBackendType backend, const std::string& host, int port) {
    stop();
    if (backend != PttBackendType::Rigctld && backend != PttBackendType::SmartSDR) {
        return;
    }
    if (host.empty() || port <= 0 || port > 65535) {
        return;
    }
    stop_flag_.store(false, std::memory_order_release);
    ext_ptt_state_.store(-1, std::memory_order_release);
    conn_state_.store(PollConnState::Reconnecting, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread(&PttPoller::poll_loop, this, backend, host, port);
}

void PttPoller::stop() {
    stop_flag_.store(true, std::memory_order_release);
    if (thread_.joinable()) {
        thread_.join();
    }
    running_.store(false, std::memory_order_release);
    ext_ptt_state_.store(-1, std::memory_order_release);
    conn_state_.store(PollConnState::Disconnected, std::memory_order_release);
}

void PttPoller::sleep_interruptible_ms(int total_ms) {
    int slept = 0;
    while (slept < total_ms && !stop_flag_.load(std::memory_order_acquire)) {
        int step = std::min(50, total_ms - slept);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        slept += step;
    }
}

uintptr_t PttPoller::tcp_connect(const std::string& host, int port) {
    struct addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char port_str[16];
    std::snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0 || !res) {
        return (uintptr_t)INVALID_SOCKET;
    }

    SOCKET s = INVALID_SOCKET;
    bool connected = false;
    for (struct addrinfo* p = res; p != nullptr && !stop_flag_.load(std::memory_order_acquire); p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;

        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);

        int rc = connect(s, p->ai_addr, (int)p->ai_addrlen);
        if (rc == 0) {
            connected = true;
            break;
        }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK || err == WSAEINPROGRESS) {
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
            while (!stop_flag_.load(std::memory_order_acquire)) {
                auto now = std::chrono::steady_clock::now();
                if (now >= deadline) break;
                auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
                int slice_ms = (int)std::min<long long>(50, std::max<long long>(1, rem_ms));

                fd_set wfds, efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(s, &wfds);
                FD_SET(s, &efds);
                timeval tv{};
                tv.tv_sec = 0;
                tv.tv_usec = slice_ms * 1000;
                int sel = select(0, nullptr, &wfds, &efds, &tv);
                if (sel > 0) {
                    if (FD_ISSET(s, &wfds)) {
                        int so_err = 0;
                        int optlen = sizeof(so_err);
                        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&so_err, &optlen);
                        if (so_err == 0) {
                            connected = true;
                        }
                    }
                    break;
                } else if (sel < 0) {
                    break;
                }
            }
            if (connected) break;
        }
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);

    if (!connected || s == INVALID_SOCKET) {
        return (uintptr_t)INVALID_SOCKET;
    }

    // Drain any immediate greeting (e.g. SmartSDR version line) without blocking
    char tmp[512];
    for (int i = 0; i < 4; ++i) {
        int r = recv(s, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }
    return (uintptr_t)s;
}

bool PttPoller::tcp_send_all(uintptr_t sock, const char* data, int len) {
    SOCKET s = (SOCKET)sock;
    int sent = 0;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (sent < len && !stop_flag_.load(std::memory_order_acquire)) {
        int n = send(s, data + sent, len - sent, 0);
        if (n > 0) {
            sent += n;
            continue;
        }
        int err = WSAGetLastError();
        if (err == WSAEWOULDBLOCK) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
            int slice_ms = (int)std::min<long long>(50, std::max<long long>(1, rem_ms));
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(s, &wfds);
            timeval tv{0, slice_ms * 1000};
            if (select(0, nullptr, &wfds, nullptr, &tv) < 0) return false;
        } else {
            return false;
        }
    }
    return (sent == len);
}

bool PttPoller::tcp_recv_until(uintptr_t sock, std::string& out, char delim, int timeout_ms) {
    SOCKET s = (SOCKET)sock;
    out.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!stop_flag_.load(std::memory_order_acquire)) {
        char ch = 0;
        int r = recv(s, &ch, 1, 0);
        if (r == 1) {
            out.push_back(ch);
            if (ch == delim || out.size() >= 512) {
                return true;
            }
            continue;
        }
        if (r == 0) {
            return false; // peer closed
        }
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) {
            return false;
        }
        auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return false;
        auto rem_ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
        int slice_ms = (int)std::min<long long>(50, std::max<long long>(1, rem_ms));
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(s, &rfds);
        timeval tv{0, slice_ms * 1000};
        if (select(0, &rfds, nullptr, nullptr, &tv) < 0) return false;
    }
    return false;
}

bool PttPoller::poll_rigctld(uintptr_t sock, int& out_state, bool& out_proto_error) {
    out_proto_error = false;
    // Drain any stale bytes before querying
    char tmp[256];
    for (int i = 0; i < 4; ++i) {
        int r = recv((SOCKET)sock, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }

    if (!tcp_send_all(sock, "t\n", 2)) {
        return false;
    }

    std::string line;
    if (!tcp_recv_until(sock, line, '\n', 300)) {
        return false;
    }

    std::string t = trim_ascii(line);

    // Handle Hamlib extended response format:
    //   get_ptt:\nPTT: 0\nRPRT 0\n
    if (t.rfind("get_ptt:", 0) == 0) {
        int parsed_ptt = -1;
        long rprt_val = 0;
        bool saw_rprt = false;
        for (int i = 0; i < 8; ++i) {
            std::string next_line;
            if (!tcp_recv_until(sock, next_line, '\n', 300)) {
                return false;
            }
            std::string nt = trim_ascii(next_line);
            if (nt.rfind("PTT:", 0) == 0) {
                long v = 0;
                if (parse_strict_int(nt.substr(4), v)) {
                    parsed_ptt = (int)v;
                }
            } else if (nt.rfind("RPRT", 0) == 0) {
                parse_strict_int(nt.substr(4), rprt_val);
                saw_rprt = true;
                break;
            }
        }
        if (!saw_rprt || rprt_val < 0 || parsed_ptt < 0 || parsed_ptt > 3) {
            out_proto_error = true;
            return true;
        }
        out_state = (parsed_ptt == 0) ? 0 : 1;
        return true;
    }

    if (t.rfind("PTT:", 0) == 0) {
        long v = 0;
        if (parse_strict_int(t.substr(4), v) && v >= 0 && v <= 3) {
            out_state = (v == 0) ? 0 : 1;
            return true;
        }
        out_proto_error = true;
        return true;
    }

    if (t.rfind("RPRT", 0) == 0) {
        // Standard protocol returns "RPRT -n" on error
        out_proto_error = true;
        return true;
    }

    // Standard rigctld response: "0\n" or "1\n" (2/3 also treated as TX)
    long v = 0;
    if (parse_strict_int(t, v) && v >= 0 && v <= 3) {
        out_state = (v == 0) ? 0 : 1;
        return true;
    }

    out_proto_error = true;
    return true;
}

bool PttPoller::poll_smartsdr(uintptr_t sock, int& out_state, bool& use_if_fallback) {
    (void)use_if_fallback;
    // Read-only PTT query. Never send "TX;" here: SmartSDR CAT documents TX as write-only
    // (TX; with no parameter keys the transmitter via MIC). "ZZTX;" reads the MOX state and
    // answers "ZZTX0;" (RX) or "ZZTX1;" (TX). Kenwood "IF;" is the fallback: the MOX status is
    // the character at index 28 of the IF answer (0 = RX, 1 = TX).
    char tmp[256];
    for (int i = 0; i < 8; ++i) {
        int r = recv((SOCKET)sock, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }

    if (!tcp_send_all(sock, "ZZTX;", 5)) {
        return false;
    }
    // Read ';'-terminated answers, skipping unrelated status lines, until ZZTX or timeout.
    for (int attempt = 0; attempt < 6; ++attempt) {
        std::string resp;
        if (!tcp_recv_until(sock, resp, ';', 300)) {
            break;
        }
        size_t pos = resp.find("ZZTX");
        if (pos != std::string::npos && pos + 5 < resp.size() && resp[pos + 5] == ';') {
            char c = resp[pos + 4];
            if (c == '0') { out_state = 0; return true; }
            if (c == '1') { out_state = 1; return true; }
        }
    }

    if (!tcp_send_all(sock, "IF;", 3)) {
        return false;
    }
    for (int attempt = 0; attempt < 6; ++attempt) {
        std::string resp;
        if (!tcp_recv_until(sock, resp, ';', 300)) {
            return false;
        }
        size_t pos = resp.find("IF");
        // A full Kenwood IF answer is 38 characters: "IF" + 35 data chars + ';'.
        if (pos != std::string::npos && resp.size() >= pos + 38) {
            char tx_ch = resp[pos + 28];
            if (tx_ch == '0') { out_state = 0; return true; }
            if (tx_ch == '1') { out_state = 1; return true; }
        }
    }
    return false;
}

void PttPoller::poll_loop(PttBackendType backend, std::string host, int port) {
    uintptr_t sock = (uintptr_t)INVALID_SOCKET;
    bool use_if_fallback = false;

    while (!stop_flag_.load(std::memory_order_acquire)) {
        if (sock == (uintptr_t)INVALID_SOCKET) {
            conn_state_.store(PollConnState::Reconnecting, std::memory_order_release);
            ext_ptt_state_.store(-1, std::memory_order_release);
            sock = tcp_connect(host, port);
            if (sock == (uintptr_t)INVALID_SOCKET) {
                sleep_interruptible_ms(1000);
                continue;
            }
            use_if_fallback = false;
            conn_state_.store(PollConnState::Connected, std::memory_order_release);
        }

        int new_state = -1;
        bool proto_error = false;
        bool ok = false;
        if (backend == PttBackendType::Rigctld) {
            ok = poll_rigctld(sock, new_state, proto_error);
        } else if (backend == PttBackendType::SmartSDR) {
            ok = poll_smartsdr(sock, new_state, use_if_fallback);
        }

        if (!ok) {
            closesocket((SOCKET)sock);
            sock = (uintptr_t)INVALID_SOCKET;
            ext_ptt_state_.store(-1, std::memory_order_release);
            conn_state_.store(PollConnState::Reconnecting, std::memory_order_release);
            sleep_interruptible_ms(1000);
            continue;
        }

        if (!proto_error && (new_state == 0 || new_state == 1)) {
            ext_ptt_state_.store(new_state, std::memory_order_release);
        }

        // Poll every ~30 ms
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }

    if (sock != (uintptr_t)INVALID_SOCKET) {
        closesocket((SOCKET)sock);
        sock = (uintptr_t)INVALID_SOCKET;
    }
    ext_ptt_state_.store(-1, std::memory_order_release);
    conn_state_.store(PollConnState::Disconnected, std::memory_order_release);
}
