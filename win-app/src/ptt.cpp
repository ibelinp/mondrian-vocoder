#include "ptt.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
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
