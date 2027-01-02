#pragma once

#include <string>

enum class PttBackendType {
    None = 0,
    SmartSDR = 1,
    Rigctld = 2,
    Serial = 3
};

struct AppSettings {
    std::string callsign;
    std::string grid;
    std::string model = "full"; // "full" or "lite"

    std::string mic_device;      // empty = Default
    std::string speaker_device;  // empty = Default
    std::string radio_rx_device; // empty = Default
    std::string radio_tx_device; // empty = Default

    float tx_drive_db = 0.0f;    // -30.0 .. +6.0 dB
    float rx_volume = 100.0f;    // 0 .. 150 %

    PttBackendType ptt_backend = PttBackendType::None;
    bool follow_radio_ptt = false;
    std::string smartsdr_host = "127.0.0.1";
    int smartsdr_port = 5002;
    std::string rigctld_host = "127.0.0.1";
    int rigctld_port = 4532;
    std::string serial_port;
    std::string serial_line = "RTS"; // "RTS" or "DTR"
    bool serial_invert = false;

    int tx_timeout_sec = 180;
    std::string record_folder;

    bool report_enabled = false;
    std::string report_message;

    int window_width = 1280;
    int window_height = 800;
};

// Returns the directory containing Mondrian.exe (UTF-8, no trailing slash).
std::string get_exe_dir();

// Returns default record folder: C:\Users\k5po\Downloads if it exists,
// otherwise the user's Downloads folder via SHGetKnownFolderPath / USERPROFILE.
std::string get_default_record_folder();

// Resolves path to weights file (full or lite), checking exe_dir/weights/ then ./weights/.
std::string find_weights_path(const std::string& model);

// Load/save settings.json.
// By default uses %APPDATA%\Mondrian\settings.json (importing a local settings.json
// next to Mondrian.exe on first run) and mirrors a best-effort backup copy next to
// Mondrian.exe. If portable.txt exists next to Mondrian.exe, strictly uses the local
// settings.json and never touches %APPDATA%.
void load_settings(AppSettings& s);
bool save_settings(const AppSettings& s);
