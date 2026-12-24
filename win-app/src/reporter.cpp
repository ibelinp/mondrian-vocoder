#include "reporter.h"
#include "version.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <vector>

static std::wstring utf8_to_wide_rep(const std::string& s) {
    if (s.empty()) return {};
    int sz = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (sz <= 0) return {};
    std::wstring out((size_t)sz, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), sz);
    return out;
}

static double steady_now_sec() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

Reporter::Reporter(ReporterEndpoint endpoint)
    : endpoint_(std::move(endpoint)) {}

Reporter::~Reporter() {
    stop();
}

void Reporter::start() {
    if (cat_thread_.joinable() || ws_thread_.joinable()) return;
    stop_flag_.store(false, std::memory_order_release);
    cat_thread_ = std::thread(&Reporter::cat_loop, this);
    ws_thread_ = std::thread(&Reporter::ws_loop, this);
}

void Reporter::stop() {
    stop_flag_.store(true, std::memory_order_release);
    cfg_cv_.notify_all();
    if (cat_thread_.joinable()) cat_thread_.join();
    if (ws_thread_.joinable()) ws_thread_.join();
    set_status("Off");
}

void Reporter::set_status(const std::string& text) {
    std::lock_guard<std::mutex> lk(status_mtx_);
    status_text_ = text;
}

std::string Reporter::status_text() const {
    std::lock_guard<std::mutex> lk(status_mtx_);
    return status_text_;
}

void Reporter::update_config(const ReporterConfig& cfg) {
    bool notify = false;
    {
        std::lock_guard<std::mutex> lk(cfg_mtx_);
        if (cfg.enabled != cfg_.enabled ||
            cfg.callsign != cfg_.callsign ||
            cfg.grid != cfg_.grid) {
            ++identity_gen_;
            notify = true;
        }
        if (cfg.ptt_backend != cfg_.ptt_backend ||
            cfg.smartsdr_host != cfg_.smartsdr_host ||
            cfg.smartsdr_port != cfg_.smartsdr_port ||
            cfg.rigctld_host != cfg_.rigctld_host ||
            cfg.rigctld_port != cfg_.rigctld_port) {
            ++cat_cfg_gen_;
            notify = true;
        }
        if (cfg.audio_running != cfg_.audio_running ||
            cfg.loopback != cfg_.loopback ||
            cfg.status_message != cfg_.status_message) {
            notify = true;
        }
        cfg_ = cfg;
    }
    if (notify) {
        cfg_cv_.notify_all();
    }
}

void Reporter::update_radio_input(const ReporterRadioInput& input) {
    std::lock_guard<std::mutex> lk(radio_mtx_);
    radio_input_ = input;
}

bool Reporter::is_eligible_locked() const {
    if (!cfg_.enabled) return false;
    if (!cfg_.audio_running) return false;
    if (cfg_.loopback) return false;
    if (cfg_.ptt_backend != PttBackendType::Rigctld &&
        cfg_.ptt_backend != PttBackendType::SmartSDR) {
        return false;
    }
    if (!reporter::is_valid_callsign(cfg_.callsign)) return false;
    if (!reporter::is_valid_grid(cfg_.grid)) return false;
    return true;
}

void Reporter::sleep_interruptible_ms(int total_ms) {
    int slept = 0;
    while (slept < total_ms && !stop_flag_.load(std::memory_order_acquire)) {
        int step = std::min(50, total_ms - slept);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        slept += step;
    }
}

// ---- Read-only CAT TCP helpers ----

uintptr_t Reporter::cat_tcp_connect(const std::string& host, int port) {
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
                timeval tv{0, slice_ms * 1000};
                int sel = select(0, nullptr, &wfds, &efds, &tv);
                if (sel > 0) {
                    if (FD_ISSET(s, &wfds)) {
                        int so_err = 0;
                        int optlen = sizeof(so_err);
                        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&so_err, &optlen);
                        if (so_err == 0) connected = true;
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

    // Drain any initial greeting without blocking
    char tmp[512];
    for (int i = 0; i < 4; ++i) {
        int r = recv(s, tmp, sizeof(tmp), 0);
        if (r <= 0) break;
    }
    return (uintptr_t)s;
}

bool Reporter::cat_tcp_send_all(uintptr_t sock, const char* data, int len) {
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

bool Reporter::cat_tcp_recv_until(uintptr_t sock, std::string& out, char delim, int timeout_ms) {
    SOCKET s = (SOCKET)sock;
    out.clear();
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!stop_flag_.load(std::memory_order_acquire)) {
        char ch = 0;
        int r = recv(s, &ch, 1, 0);
        if (r == 1) {
            out.push_back(ch);
            if (ch == delim || out.size() >= 512) return true;
            continue;
        }
        if (r == 0) return false;
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK) return false;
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

bool Reporter::cat_poll_rigctld(uintptr_t sock, int64_t& out_freq, std::string& out_sideband) {
    // Drain stale bytes
    char tmp[256];
    for (int i = 0; i < 4; ++i) {
        if (recv((SOCKET)sock, tmp, sizeof(tmp), 0) <= 0) break;
    }

    // 1. Read-only frequency query: "f\n"
    if (!cat_tcp_send_all(sock, reporter::kRigctldFreqQuery, 2)) return false;
    std::string freq_line;
    if (!cat_tcp_recv_until(sock, freq_line, '\n', 400)) return false;
    if (reporter::is_rigctld_rprt_error(freq_line)) return false;
    int64_t freq = 0;
    if (!reporter::parse_rigctld_freq(freq_line, freq)) return false;

    // 2. Read-only mode query: "m\n"
    if (!cat_tcp_send_all(sock, reporter::kRigctldModeQuery, 2)) return false;
    std::string mode_line;
    if (!cat_tcp_recv_until(sock, mode_line, '\n', 400)) return false;
    if (reporter::is_rigctld_rprt_error(mode_line)) {
        out_freq = freq;
        out_sideband.clear();
        return true;
    }
    std::string sb = reporter::map_rigctld_mode(mode_line);
    // Hamlib rigctld "m\n" typically returns a second line with passband Hz; drain it with short timeout.
    std::string passband_line;
    cat_tcp_recv_until(sock, passband_line, '\n', 80);

    out_freq = freq;
    out_sideband = sb;
    return true;
}

bool Reporter::cat_poll_smartsdr(uintptr_t sock, int64_t& out_freq, std::string& out_sideband) {
    // Drain stale bytes
    char tmp[256];
    for (int i = 0; i < 8; ++i) {
        if (recv((SOCKET)sock, tmp, sizeof(tmp), 0) <= 0) break;
    }

    // 1. Read-only frequency query: "FA;"
    if (!cat_tcp_send_all(sock, reporter::kSmartSdrFreqQuery, 3)) return false;
    int64_t freq = 0;
    bool got_freq = false;
    for (int attempt = 0; attempt < 6; ++attempt) {
        std::string resp;
        if (!cat_tcp_recv_until(sock, resp, ';', 400)) return false;
        if (reporter::parse_smartsdr_freq(resp, freq)) {
            got_freq = true;
            break;
        }
    }
    if (!got_freq) return false;

    // 2. Read-only mode query: "MD;"
    std::string sb;
    if (cat_tcp_send_all(sock, reporter::kSmartSdrModeQuery, 3)) {
        for (int attempt = 0; attempt < 4; ++attempt) {
            std::string resp;
            if (!cat_tcp_recv_until(sock, resp, ';', 300)) break;
            if (resp.find("MD") != std::string::npos ||
                resp.find("USB") != std::string::npos ||
                resp.find("LSB") != std::string::npos ||
                resp.find("DIG") != std::string::npos) {
                sb = reporter::map_smartsdr_mode(resp);
                break;
            }
        }
    }

    out_freq = freq;
    out_sideband = sb;
    return true;
}

void Reporter::cat_loop() {
    uintptr_t sock = (uintptr_t)INVALID_SOCKET;
    uint64_t active_cat_gen = 0;

    auto close_cat_sock = [&]() {
        if (sock != (uintptr_t)INVALID_SOCKET) {
            closesocket((SOCKET)sock);
            sock = (uintptr_t)INVALID_SOCKET;
        }
        std::lock_guard<std::mutex> lk(cat_mtx_);
        cat_active_ = false;
    };

    while (!stop_flag_.load(std::memory_order_acquire)) {
        bool eligible = false;
        PttBackendType backend = PttBackendType::None;
        std::string host;
        int port = 0;
        uint64_t cur_gen = 0;

        {
            std::lock_guard<std::mutex> lk(cfg_mtx_);
            eligible = is_eligible_locked();
            backend = cfg_.ptt_backend;
            if (backend == PttBackendType::Rigctld) {
                host = cfg_.rigctld_host;
                port = cfg_.rigctld_port;
            } else if (backend == PttBackendType::SmartSDR) {
                host = cfg_.smartsdr_host;
                port = cfg_.smartsdr_port;
            }
            cur_gen = cat_cfg_gen_;
        }

        if (!eligible || host.empty() || port <= 0 || port > 65535) {
            close_cat_sock();
            sleep_interruptible_ms(200);
            continue;
        }

        if (cur_gen != active_cat_gen) {
            close_cat_sock();
            active_cat_gen = cur_gen;
        }

        if (sock == (uintptr_t)INVALID_SOCKET) {
            sock = cat_tcp_connect(host, port);
            if (sock == (uintptr_t)INVALID_SOCKET) {
                sleep_interruptible_ms(1000);
                continue;
            }
        }

        int64_t freq = 0;
        std::string sb;
        bool ok = false;
        if (backend == PttBackendType::Rigctld) {
            ok = cat_poll_rigctld(sock, freq, sb);
        } else if (backend == PttBackendType::SmartSDR) {
            ok = cat_poll_smartsdr(sock, freq, sb);
        }

        if (!ok) {
            close_cat_sock();
            sleep_interruptible_ms(1000);
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(cat_mtx_);
            cat_active_ = true;
            cat_freq_hz_ = freq;
            cat_sideband_ = sb;
        }

        // Poll every ~600 ms
        sleep_interruptible_ms(600);
    }

    close_cat_sock();
}

// ---- WinHTTP WebSocket background loop ----

void Reporter::ws_loop() {
    reporter::ReporterProtocol proto;
    uint64_t last_identity_gen = 0;
    int reconnect_attempt = 0;
    double next_connect_sec = 0.0;

    while (!stop_flag_.load(std::memory_order_acquire)) {
        ReporterConfig cfg_snap;
        bool eligible = false;
        uint64_t cur_identity_gen = 0;
        {
            std::lock_guard<std::mutex> lk(cfg_mtx_);
            cfg_snap = cfg_;
            eligible = is_eligible_locked();
            cur_identity_gen = identity_gen_;
        }

        if (cur_identity_gen != last_identity_gen) {
            last_identity_gen = cur_identity_gen;
            proto.clear_refusal();
            reconnect_attempt = 0;
            next_connect_sec = 0.0;
        }

        if (!eligible) {
            set_status("Off");
            reconnect_attempt = 0;
            sleep_interruptible_ms(150);
            continue;
        }

        bool cat_ok = false;
        {
            std::lock_guard<std::mutex> lk(cat_mtx_);
            cat_ok = cat_active_;
        }

        if (!cat_ok) {
            set_status("Waiting for CAT");
            reconnect_attempt = 0;
            sleep_interruptible_ms(150);
            continue;
        }

        if (proto.state() == reporter::ProtocolState::Refused) {
            set_status("Refused: " + proto.refusal_reason());
            sleep_interruptible_ms(250);
            continue;
        }

        double now = steady_now_sec();
        if (now < next_connect_sec) {
            set_status("Reconnecting");
            sleep_interruptible_ms(150);
            continue;
        }

        set_status(reconnect_attempt == 0 ? "Connecting" : "Reconnecting");

        // Open WinHTTP WebSocket
        std::wstring w_host = utf8_to_wide_rep(endpoint_.host);
        std::wstring w_path = utf8_to_wide_rep(endpoint_.path);
        std::wstring w_ua = utf8_to_wide_rep(std::string("Mondrian Windows ") + MONDRIAN_APP_VERSION);

        HINTERNET hSession = WinHttpOpen(w_ua.c_str(),
                                         WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                         WINHTTP_NO_PROXY_NAME,
                                         WINHTTP_NO_PROXY_BYPASS,
                                         0);
        if (!hSession) {
            ++reconnect_attempt;
            next_connect_sec = steady_now_sec() + reporter::ReporterProtocol::next_backoff_sec(reconnect_attempt - 1);
            continue;
        }

        // Bounded timeouts: resolve 5s, connect 5s, send 5s, receive 60s
        WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 60000);

        HINTERNET hConnect = WinHttpConnect(hSession, w_host.c_str(), (INTERNET_PORT)endpoint_.port, 0);
        HINTERNET hRequest = nullptr;
        HINTERNET hWebSocket = nullptr;

        if (hConnect) {
            DWORD req_flags = endpoint_.secure ? WINHTTP_FLAG_SECURE : 0;
            hRequest = WinHttpOpenRequest(hConnect, L"GET", w_path.c_str(),
                                          nullptr, WINHTTP_NO_REFERER,
                                          WINHTTP_DEFAULT_ACCEPT_TYPES, req_flags);
        }

        bool upgraded = false;
        if (hRequest) {
            if (WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0) &&
                WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
                WinHttpReceiveResponse(hRequest, nullptr)) {
                hWebSocket = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
                if (hWebSocket) {
                    upgraded = true;
                }
            }
            WinHttpCloseHandle(hRequest);
            hRequest = nullptr;
        }

        if (!upgraded) {
            if (hConnect) WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            ++reconnect_attempt;
            next_connect_sec = steady_now_sec() + reporter::ReporterProtocol::next_backoff_sec(reconnect_attempt - 1);
            continue;
        }

        // Connected at WebSocket layer
        proto.on_transport_open(cfg_snap.callsign, cfg_snap.grid, MONDRIAN_APP_VERSION, steady_now_sec());

        // Spawn reader thread so WinHttpWebSocketReceive never blocks tick()
        std::mutex rx_mtx;
        std::condition_variable rx_cv;
        std::deque<std::string> rx_queue;
        std::atomic<bool> rx_closed{false};

        std::thread recv_thread([&]() {
            std::string accum;
            char buf[4096];
            while (!stop_flag_.load(std::memory_order_acquire)) {
                DWORD bytes_read = 0;
                WINHTTP_WEB_SOCKET_BUFFER_TYPE buf_type = WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE;
                DWORD err = WinHttpWebSocketReceive(hWebSocket, buf, sizeof(buf), &bytes_read, &buf_type);
                if (err != NO_ERROR) {
                    break;
                }
                if (buf_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                    break;
                }
                if (buf_type == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
                    buf_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                    if (accum.size() + bytes_read <= 16384) {
                        accum.append(buf, bytes_read);
                    }
                    if (buf_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                        {
                            std::lock_guard<std::mutex> lk(rx_mtx);
                            rx_queue.push_back(std::move(accum));
                        }
                        accum.clear();
                        rx_cv.notify_one();
                    }
                }
            }
            rx_closed.store(true, std::memory_order_release);
            rx_cv.notify_one();
        });

        auto build_station_state = [&]() -> reporter::StationState {
            reporter::StationState st;
            {
                std::lock_guard<std::mutex> lk(cat_mtx_);
                st.freq_hz = cat_freq_hz_;
                st.sideband = cat_sideband_;
            }
            {
                std::lock_guard<std::mutex> lk(radio_mtx_);
                st.transmitting = radio_input_.transmitting;
                st.rx_sync = radio_input_.rx_sync;
                st.rx_callsign = radio_input_.rx_callsign;
                st.rx_snr_db = radio_input_.rx_snr_db;
            }
            {
                std::lock_guard<std::mutex> lk(cfg_mtx_);
                st.status_message = cfg_.status_message;
            }
            return st;
        };

        bool send_failed = false;
        while (!stop_flag_.load(std::memory_order_acquire) && !rx_closed.load(std::memory_order_acquire)) {
            // Re-check eligibility, identity change, and CAT active
            bool still_ok = false;
            uint64_t now_id_gen = 0;
            {
                std::lock_guard<std::mutex> lk(cfg_mtx_);
                still_ok = is_eligible_locked();
                now_id_gen = identity_gen_;
            }
            bool now_cat = false;
            {
                std::lock_guard<std::mutex> lk(cat_mtx_);
                now_cat = cat_active_;
            }
            if (!still_ok || !now_cat || now_id_gen != last_identity_gen) {
                break;
            }

            // Wait up to 100 ms for incoming frames
            std::vector<std::string> incoming;
            {
                std::unique_lock<std::mutex> lk(rx_mtx);
                rx_cv.wait_for(lk, std::chrono::milliseconds(100), [&]() {
                    return !rx_queue.empty() || rx_closed.load(std::memory_order_acquire) ||
                           stop_flag_.load(std::memory_order_acquire);
                });
                while (!rx_queue.empty()) {
                    incoming.push_back(std::move(rx_queue.front()));
                    rx_queue.pop_front();
                }
            }

            reporter::StationState st = build_station_state();
            double t_now = steady_now_sec();
            std::vector<std::string> out_frames;

            for (const auto& f : incoming) {
                proto.on_incoming_frame(f, st, t_now, out_frames);
            }
            proto.tick(st, t_now, out_frames);

            if (proto.state() == reporter::ProtocolState::Connected) {
                reconnect_attempt = 0;
                set_status("Connected");
            } else if (proto.state() == reporter::ProtocolState::Refused) {
                set_status("Refused: " + proto.refusal_reason());
                break;
            }

            for (const auto& out : out_frames) {
                DWORD err = WinHttpWebSocketSend(hWebSocket,
                                                 WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                                 (PVOID)out.data(),
                                                 (DWORD)out.size());
                if (err != NO_ERROR) {
                    send_failed = true;
                    break;
                }
            }
            if (send_failed) break;
        }

        // Clean WebSocket close (unblocks recv_thread if still waiting)
        WinHttpWebSocketClose(hWebSocket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
        WinHttpCloseHandle(hWebSocket);
        if (recv_thread.joinable()) recv_thread.join();
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);

        proto.on_transport_closed();

        if (proto.state() == reporter::ProtocolState::Refused) {
            set_status("Refused: " + proto.refusal_reason());
        } else if (!stop_flag_.load(std::memory_order_acquire)) {
            ++reconnect_attempt;
            next_connect_sec = steady_now_sec() + reporter::ReporterProtocol::next_backoff_sec(reconnect_attempt - 1);
        }
    }

    set_status("Off");
}
