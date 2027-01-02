#include "settings.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>

namespace fs = std::filesystem;

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int sz = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (sz <= 0) return {};
    std::string out((size_t)sz, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), sz, nullptr, nullptr);
    return out;
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int sz = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (sz <= 0) return {};
    std::wstring out((size_t)sz, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), sz);
    return out;
}

std::string get_exe_dir() {
    std::wstring buf(32768, L'\0');
    DWORD len = GetModuleFileNameW(nullptr, buf.data(), (DWORD)buf.size());
    if (len == 0 || len >= buf.size()) return ".";
    buf.resize(len);
    fs::path p(buf);
    return wide_to_utf8(p.parent_path().wstring());
}

std::string get_default_record_folder() {
    std::error_code ec;
    const std::string preferred = "C:\\Users\\k5po\\Downloads";
    if (fs::exists(utf8_to_wide(preferred), ec) && fs::is_directory(utf8_to_wide(preferred), ec)) {
        return preferred;
    }

    PWSTR known = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &known)) && known) {
        std::string res = wide_to_utf8(known);
        CoTaskMemFree(known);
        if (!res.empty()) return res;
    }

    const char* up = std::getenv("USERPROFILE");
    if (up && up[0]) {
        return std::string(up) + "\\Downloads";
    }
    return get_exe_dir();
}

std::string find_weights_path(const std::string& model) {
    const std::string fname = (model == "lite") ? "mondrian_lite.bin" : "mondrian.bin";
    std::error_code ec;

    fs::path p1 = fs::path(utf8_to_wide(get_exe_dir())) / L"weights" / utf8_to_wide(fname);
    if (fs::exists(p1, ec)) return wide_to_utf8(p1.wstring());

    fs::path p2 = fs::path(L"weights") / utf8_to_wide(fname);
    if (fs::exists(p2, ec)) return wide_to_utf8(p2.wstring());

    // Fallback: parent of exe_dir (useful if running from win-app/build/bin/Release)
    fs::path p3 = fs::path(utf8_to_wide(get_exe_dir())) / L".." / L".." / L".." / L"weights" / utf8_to_wide(fname);
    if (fs::exists(p3, ec)) return wide_to_utf8(p3.wstring());

    return wide_to_utf8(p1.wstring());
}

// ---- Tiny self-contained flat JSON parser/writer ----

static std::string json_escape(const std::string& s) {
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

struct JsonParser {
    const std::string& src;
    size_t pos = 0;

    void skip_ws() {
        while (pos < src.size() && std::isspace((unsigned char)src[pos])) ++pos;
    }

    bool consume(char c) {
        skip_ws();
        if (pos < src.size() && src[pos] == c) {
            ++pos;
            return true;
        }
        return false;
    }

    bool parse_string(std::string& out) {
        skip_ws();
        if (pos >= src.size() || src[pos] != '"') return false;
        ++pos;
        out.clear();
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= src.size()) return false;
                char e = src[pos++];
                switch (e) {
                    case '"':  out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/'); break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > src.size()) return false;
                        unsigned code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src[pos++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code |= (unsigned)(h - '0');
                            else if (h >= 'a' && h <= 'f') code |= (unsigned)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') code |= (unsigned)(h - 'A' + 10);
                            else return false;
                        }
                        if (code < 0x80) out.push_back((char)code);
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_raw_token(std::string& out) {
        skip_ws();
        size_t start = pos;
        while (pos < src.size()) {
            char c = src[pos];
            if (c == ',' || c == '}' || c == ']' || std::isspace((unsigned char)c)) break;
            ++pos;
        }
        if (pos == start) return false;
        out = src.substr(start, pos - start);
        return true;
    }

    bool parse_object(std::unordered_map<std::string, std::string>& kv) {
        if (!consume('{')) return false;
        if (consume('}')) return true;
        while (pos < src.size()) {
            std::string key;
            if (!parse_string(key)) return false;
            if (!consume(':')) return false;
            skip_ws();
            std::string val;
            if (pos < src.size() && src[pos] == '"') {
                if (!parse_string(val)) return false;
            } else {
                if (!parse_raw_token(val)) return false;
            }
            kv[key] = val;
            if (consume('}')) return true;
            if (!consume(',')) return false;
        }
        return false;
    }
};

static std::string ptt_to_string(PttBackendType t) {
    switch (t) {
        case PttBackendType::SmartSDR: return "smartsdr";
        case PttBackendType::Rigctld:  return "rigctld";
        case PttBackendType::Serial:   return "serial";
        default:                       return "none";
    }
}

static PttBackendType string_to_ptt(const std::string& s) {
    if (s == "smartsdr") return PttBackendType::SmartSDR;
    if (s == "rigctld")  return PttBackendType::Rigctld;
    if (s == "serial")   return PttBackendType::Serial;
    return PttBackendType::None;
}

static fs::path local_settings_path() {
    return fs::path(utf8_to_wide(get_exe_dir())) / L"settings.json";
}

static bool is_portable_mode() {
    std::error_code ec;
    fs::path marker = fs::path(utf8_to_wide(get_exe_dir())) / L"portable.txt";
    return fs::exists(marker, ec) && !fs::is_directory(marker, ec);
}

static fs::path get_appdata_mondrian_dir() {
    PWSTR known = nullptr;
    HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &known);
    std::wstring base;
    if (known) {
        if (SUCCEEDED(hr) && known[0] != L'\0') {
            base = known;
        }
        CoTaskMemFree(known);
    }

    if (base.empty()) {
        DWORD needed = GetEnvironmentVariableW(L"APPDATA", nullptr, 0);
        if (needed > 1) {
            std::wstring buf(needed, L'\0');
            DWORD len = GetEnvironmentVariableW(L"APPDATA", buf.data(), needed);
            if (len > 0 && len < needed) {
                buf.resize(len);
                base = std::move(buf);
            }
        }
    }

    if (base.empty()) return {};
    return fs::path(base) / L"Mondrian";
}

static fs::path resolve_load_settings_path() {
    fs::path local_path = local_settings_path();
    if (is_portable_mode()) {
        return local_path;
    }

    fs::path appdata_dir = get_appdata_mondrian_dir();
    if (!appdata_dir.empty()) {
        std::error_code ec;
        fs::path appdata_path = appdata_dir / L"settings.json";
        if (fs::exists(appdata_path, ec) && !fs::is_directory(appdata_path, ec)) {
            return appdata_path;
        }
    }

    return local_path;
}

static std::string serialize_settings(const AppSettings& s) {
    std::ostringstream f;
    f << "{\n";
    f << "  \"callsign\": \"" << json_escape(s.callsign) << "\",\n";
    f << "  \"grid\": \"" << json_escape(s.grid) << "\",\n";
    f << "  \"model\": \"" << json_escape(s.model) << "\",\n";
    f << "  \"mic_device\": \"" << json_escape(s.mic_device) << "\",\n";
    f << "  \"speaker_device\": \"" << json_escape(s.speaker_device) << "\",\n";
    f << "  \"radio_rx_device\": \"" << json_escape(s.radio_rx_device) << "\",\n";
    f << "  \"radio_tx_device\": \"" << json_escape(s.radio_tx_device) << "\",\n";
    f << "  \"tx_drive_db\": " << s.tx_drive_db << ",\n";
    f << "  \"rx_volume\": " << s.rx_volume << ",\n";
    f << "  \"ptt_backend\": \"" << ptt_to_string(s.ptt_backend) << "\",\n";
    f << "  \"follow_radio_ptt\": " << (s.follow_radio_ptt ? "true" : "false") << ",\n";
    f << "  \"smartsdr_host\": \"" << json_escape(s.smartsdr_host) << "\",\n";
    f << "  \"smartsdr_port\": " << s.smartsdr_port << ",\n";
    f << "  \"rigctld_host\": \"" << json_escape(s.rigctld_host) << "\",\n";
    f << "  \"rigctld_port\": " << s.rigctld_port << ",\n";
    f << "  \"serial_port\": \"" << json_escape(s.serial_port) << "\",\n";
    f << "  \"serial_line\": \"" << json_escape(s.serial_line) << "\",\n";
    f << "  \"serial_invert\": " << (s.serial_invert ? "true" : "false") << ",\n";
    f << "  \"tx_timeout_sec\": " << s.tx_timeout_sec << ",\n";
    f << "  \"record_folder\": \"" << json_escape(s.record_folder) << "\",\n";
    f << "  \"report_enabled\": " << (s.report_enabled ? "true" : "false") << ",\n";
    f << "  \"report_message\": \"" << json_escape(s.report_message) << "\",\n";
    f << "  \"window_width\": " << s.window_width << ",\n";
    f << "  \"window_height\": " << s.window_height << "\n";
    f << "}\n";
    return f.str();
}

static bool write_text_file(const fs::path& path, const std::string& content) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    f.write(content.data(), (std::streamsize)content.size());
    f.flush();
    return f.good();
}

static bool write_text_file_atomic(const fs::path& path, const std::string& content) {
    fs::path tmp_path = path;
    tmp_path += L".tmp";
    if (!write_text_file(tmp_path, content)) {
        std::error_code ec;
        fs::remove(tmp_path, ec);
        return false;
    }
    // MoveFileEx with REPLACE_EXISTING: std::filesystem::rename fails on MSVC when the destination already exists.
    if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code rm_ec;
        fs::remove(tmp_path, rm_ec);
        return false;
    }
    return true;
}

void load_settings(AppSettings& s) {
    s = AppSettings{};
    s.record_folder = get_default_record_folder();

    std::ifstream f(resolve_load_settings_path(), std::ios::binary);
    if (!f) return;

    std::ostringstream ss;
    ss << f.rdbuf();
    std::string content = ss.str();

    std::unordered_map<std::string, std::string> kv;
    JsonParser parser{content, 0};
    if (!parser.parse_object(kv)) return; // corrupt -> keep defaults

    auto get_str = [&](const char* k, std::string& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) dst = it->second;
    };
    auto get_int = [&](const char* k, int& dst, int lo, int hi) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            try {
                int v = std::stoi(it->second);
                dst = std::clamp(v, lo, hi);
            } catch (...) {}
        }
    };
    auto get_flt = [&](const char* k, float& dst, float lo, float hi) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            try {
                float v = std::stof(it->second);
                dst = std::clamp(v, lo, hi);
            } catch (...) {}
        }
    };
    auto get_bool = [&](const char* k, bool& dst) {
        auto it = kv.find(k);
        if (it != kv.end()) {
            dst = (it->second == "true" || it->second == "1");
        }
    };

    get_str("callsign", s.callsign);
    get_str("grid", s.grid);
    get_str("model", s.model);
    if (s.model != "full" && s.model != "lite") s.model = "full";

    get_str("mic_device", s.mic_device);
    get_str("speaker_device", s.speaker_device);
    get_str("radio_rx_device", s.radio_rx_device);
    get_str("radio_tx_device", s.radio_tx_device);

    get_flt("tx_drive_db", s.tx_drive_db, -30.0f, 6.0f);
    get_flt("rx_volume", s.rx_volume, 0.0f, 150.0f);

    std::string ptt_str;
    get_str("ptt_backend", ptt_str);
    if (!ptt_str.empty()) s.ptt_backend = string_to_ptt(ptt_str);

    if (kv.find("follow_radio_ptt") != kv.end()) {
        get_bool("follow_radio_ptt", s.follow_radio_ptt);
    } else {
        s.follow_radio_ptt = (s.ptt_backend == PttBackendType::Rigctld ||
                              s.ptt_backend == PttBackendType::SmartSDR);
    }

    get_str("smartsdr_host", s.smartsdr_host);
    get_int("smartsdr_port", s.smartsdr_port, 1, 65535);
    get_str("rigctld_host", s.rigctld_host);
    get_int("rigctld_port", s.rigctld_port, 1, 65535);
    get_str("serial_port", s.serial_port);
    get_str("serial_line", s.serial_line);
    if (s.serial_line != "RTS" && s.serial_line != "DTR") s.serial_line = "RTS";
    get_bool("serial_invert", s.serial_invert);

    get_int("tx_timeout_sec", s.tx_timeout_sec, 10, 3600);
    get_str("record_folder", s.record_folder);
    if (s.record_folder.empty()) s.record_folder = get_default_record_folder();

    get_bool("report_enabled", s.report_enabled);
    get_str("report_message", s.report_message);
    if (s.report_message.size() > 100) s.report_message.resize(100);

    get_int("window_width", s.window_width, 640, 7680);
    get_int("window_height", s.window_height, 480, 4320);
}

bool save_settings(const AppSettings& s) {
    const std::string content = serialize_settings(s);
    const fs::path local_path = local_settings_path();

    if (is_portable_mode()) {
        return write_text_file(local_path, content);
    }

    bool appdata_ok = false;
    fs::path appdata_dir = get_appdata_mondrian_dir();
    if (!appdata_dir.empty()) {
        std::error_code ec;
        fs::create_directories(appdata_dir, ec);
        if (!ec) {
            appdata_ok = write_text_file_atomic(appdata_dir / L"settings.json", content);
        }
    }

    // Best-effort backup mirror next to Mondrian.exe (silently ignored if read-only).
    bool local_ok = write_text_file(local_path, content);
    return appdata_ok || local_ok;
}
