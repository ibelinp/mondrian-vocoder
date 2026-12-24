#include "ui.h"

#include <windows.h>
#include <shellapi.h>
#include <GL/gl.h>

#include "imgui.h"
#include "version.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

static const char* kMondrianLicenseText =
    "MIT License\n"
    "\n"
    "Copyright (c) 2026 Pieter Ibelings\n"
    "\n"
    "Permission is hereby granted, free of charge, to any person obtaining a copy\n"
    "of this software and associated documentation files (the \"Software\"), to deal\n"
    "in the Software without restriction, including without limitation the rights\n"
    "to use, copy, modify, merge, publish, distribute, sublicense, and/or sell\n"
    "copies of the Software, and to permit persons to whom the Software is\n"
    "furnished to do so, subject to the following conditions:\n"
    "\n"
    "The above copyright notice and this permission notice shall be included in all\n"
    "copies or substantial portions of the Software.\n"
    "\n"
    "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
    "IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
    "FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n"
    "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
    "LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,\n"
    "OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE\n"
    "SOFTWARE.";

static void colormap_rgba(float v, uint8_t& r, uint8_t& g, uint8_t& b) {
    v = std::clamp(v, 0.0f, 1.0f);
    // Dark navy -> blue -> cyan -> yellow -> red/white
    float fr = 0.0f, fg = 0.0f, fb = 0.0f;
    if (v < 0.25f) {
        float t = v / 0.25f;
        fr = 0.02f;
        fg = 0.04f + 0.16f * t;
        fb = 0.12f + 0.48f * t;
    } else if (v < 0.50f) {
        float t = (v - 0.25f) / 0.25f;
        fr = 0.02f + 0.08f * t;
        fg = 0.20f + 0.65f * t;
        fb = 0.60f + 0.30f * t;
    } else if (v < 0.78f) {
        float t = (v - 0.50f) / 0.28f;
        fr = 0.10f + 0.88f * t;
        fg = 0.85f + 0.10f * t;
        fb = 0.90f * (1.0f - t);
    } else {
        float t = (v - 0.78f) / 0.22f;
        fr = 0.98f;
        fg = 0.95f * (1.0f - 0.65f * t);
        fb = 0.25f * t;
    }
    r = (uint8_t)std::clamp(fr * 255.0f, 0.0f, 255.0f);
    g = (uint8_t)std::clamp(fg * 255.0f, 0.0f, 255.0f);
    b = (uint8_t)std::clamp(fb * 255.0f, 0.0f, 255.0f);
}

MondrianUI::MondrianUI(AppSettings& settings, AudioEngine& audio, DspWorker& dsp, Reporter& reporter)
    : settings_(settings), audio_(audio), dsp_(dsp), reporter_(reporter) {
    std::snprintf(callsign_buf_, sizeof(callsign_buf_), "%s", settings_.callsign.c_str());
    std::snprintf(grid_buf_, sizeof(grid_buf_), "%s", settings_.grid.c_str());
    std::snprintf(smartsdr_host_buf_, sizeof(smartsdr_host_buf_), "%s", settings_.smartsdr_host.c_str());
    std::snprintf(rigctld_host_buf_, sizeof(rigctld_host_buf_), "%s", settings_.rigctld_host.c_str());
    std::snprintf(record_folder_buf_, sizeof(record_folder_buf_), "%s", settings_.record_folder.c_str());
    std::snprintf(report_msg_buf_, sizeof(report_msg_buf_), "%s", settings_.report_message.c_str());

    refresh_devices_and_ports();
    apply_smart_audio_defaults();
    audio_.set_tx_drive_db(settings_.tx_drive_db);
    audio_.set_rx_volume_pct(settings_.rx_volume);
    dsp_.set_tx_timeout_sec(settings_.tx_timeout_sec);
    dsp_.request_set_station_id(settings_.callsign, settings_.grid);
    apply_ptt_config();
    dsp_.request_load_weights(find_weights_path(settings_.model));
}

MondrianUI::~MondrianUI() {
    shutdown_gl();
}

void MondrianUI::init_gl() {
    if (wf_tex_ != 0) return;
    glGenTextures(1, &wf_tex_);
    glBindTexture(GL_TEXTURE_2D, wf_tex_);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);

    wf_rgba_buf_.assign((size_t)(DspWorker::kWaterfallRows * DspWorker::kWaterfallBins * 4), 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA,
                 DspWorker::kWaterfallBins, DspWorker::kWaterfallRows,
                 0, GL_RGBA, GL_UNSIGNED_BYTE, wf_rgba_buf_.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void MondrianUI::shutdown_gl() {
    if (wf_tex_ != 0) {
        glDeleteTextures(1, &wf_tex_);
        wf_tex_ = 0;
    }
}

void MondrianUI::refresh_devices_and_ports() {
    devices_ = audio_.enumerate_devices();
    com_ports_ = PttController::enumerate_com_ports();
}

static std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = (char)std::tolower((unsigned char)c);
    }
    return out;
}

static bool contains_ci(const std::string& haystack, const char* needle_lower) {
    return to_lower_ascii(haystack).find(needle_lower) != std::string::npos;
}

static bool contains_rx1_ci(const std::string& name) {
    std::string low = to_lower_ascii(name);
    const std::string target = "rx 1";
    size_t pos = 0;
    while ((pos = low.find(target, pos)) != std::string::npos) {
        size_t after = pos + target.size();
        if (after >= low.size() || !std::isdigit((unsigned char)low[after])) {
            return true;
        }
        pos += 1;
    }
    return false;
}

void MondrianUI::apply_smart_audio_defaults() {
    // Only fill unset (empty) device slots; never override a saved non-empty device.
    if (settings_.mic_device.empty() && contains_ci(devices_.default_capture_name, "dax")) {
        for (const auto& name : devices_.capture_names) {
            if (!contains_ci(name, "dax")) {
                settings_.mic_device = name;
                break;
            }
        }
    }

    if (settings_.speaker_device.empty() && contains_ci(devices_.default_playback_name, "dax")) {
        for (const auto& name : devices_.playback_names) {
            if (!contains_ci(name, "dax")) {
                settings_.speaker_device = name;
                break;
            }
        }
    }

    if (settings_.radio_rx_device.empty()) {
        for (const auto& name : devices_.capture_names) {
            if (contains_ci(name, "dax") && contains_rx1_ci(name)) {
                settings_.radio_rx_device = name;
                break;
            }
        }
    }

    if (settings_.radio_tx_device.empty()) {
        for (const auto& name : devices_.playback_names) {
            if (contains_ci(name, "dax") && contains_ci(name, "tx")) {
                settings_.radio_tx_device = name;
                break;
            }
        }
    }
}

void MondrianUI::apply_ptt_config() {
    PttConfig cfg;
    cfg.backend = settings_.ptt_backend;
    cfg.smartsdr_host = settings_.smartsdr_host;
    cfg.smartsdr_port = settings_.smartsdr_port;
    cfg.rigctld_host = settings_.rigctld_host;
    cfg.rigctld_port = settings_.rigctld_port;
    cfg.serial_port = settings_.serial_port;
    cfg.serial_line = settings_.serial_line;
    cfg.serial_invert = settings_.serial_invert;
    cfg.follow_radio_ptt = settings_.follow_radio_ptt;
    dsp_.request_ptt_config(cfg);
}

void MondrianUI::update_waterfall_texture() {
    if (wf_tex_ == 0) return;
    uint64_t gen = dsp_.copy_waterfall(wf_float_buf_);
    if (gen == wf_last_gen_ || wf_float_buf_.size() != (size_t)(DspWorker::kWaterfallRows * DspWorker::kWaterfallBins)) {
        return;
    }
    wf_last_gen_ = gen;
    wf_rgba_buf_.resize(wf_float_buf_.size() * 4);
    for (size_t i = 0; i < wf_float_buf_.size(); ++i) {
        uint8_t r, g, b;
        colormap_rgba(wf_float_buf_[i], r, g, b);
        wf_rgba_buf_[i * 4 + 0] = r;
        wf_rgba_buf_[i * 4 + 1] = g;
        wf_rgba_buf_[i * 4 + 2] = b;
        wf_rgba_buf_[i * 4 + 3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, wf_tex_);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0,
                    DspWorker::kWaterfallBins, DspWorker::kWaterfallRows,
                    GL_RGBA, GL_UNSIGNED_BYTE, wf_rgba_buf_.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

void MondrianUI::draw_level_meter(const char* label, float dbfs) {
    float norm = std::clamp((dbfs + 60.0f) / 60.0f, 0.0f, 1.0f);
    ImVec4 col = (dbfs > -3.0f) ? ImVec4(0.95f, 0.25f, 0.20f, 1.0f)
               : (dbfs > -12.0f) ? ImVec4(0.95f, 0.78f, 0.20f, 1.0f)
                                 : ImVec4(0.25f, 0.80f, 0.40f, 1.0f);
    char overlay[32];
    if (dbfs <= -95.0f) std::snprintf(overlay, sizeof(overlay), "-inf dBFS");
    else std::snprintf(overlay, sizeof(overlay), "%.1f dBFS", dbfs);

    ImGui::Text("%-10s", label);
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, col);
    ImGui::ProgressBar(norm, ImVec2(-1.0f, 16.0f), overlay);
    ImGui::PopStyleColor();
}

void MondrianUI::draw_waterfall_panel(float width, float height) {
    ImGui::BeginChild("WaterfallPanel", ImVec2(width, height), true);
    ImGui::Text("Audio Waterfall (0 - 3 kHz)");
    update_waterfall_texture();
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float img_h = std::max(40.0f, avail.y - 18.0f);
    if (wf_tex_ != 0) {
        ImGui::Image((ImTextureID)(intptr_t)wf_tex_, ImVec2(avail.x, img_h));
    }
    // Simple frequency scale labels
    ImGui::TextDisabled("0 Hz");
    ImGui::SameLine(avail.x * 0.33f);
    ImGui::TextDisabled("1 kHz");
    ImGui::SameLine(avail.x * 0.66f);
    ImGui::TextDisabled("2 kHz");
    ImGui::SameLine(std::max(10.0f, avail.x - 36.0f));
    ImGui::TextDisabled("3 kHz");
    ImGui::EndChild();
}

void MondrianUI::draw_constellation_panel(const DspSnapshot& snap, float width, float height) {
    ImGui::BeginChild("ConstellationPanel", ImVec2(width, height), true);
    ImGui::Text("Constellation (%d pts)", snap.scope_points);
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 sz(std::max(60.0f, avail.x), std::max(60.0f, avail.y));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 22, 28, 255));
    dl->AddRect(p0, p1, IM_COL32(60, 70, 85, 255));

    float cx = p0.x + sz.x * 0.5f;
    float cy = p0.y + sz.y * 0.5f;
    dl->AddLine(ImVec2(p0.x, cy), ImVec2(p1.x, cy), IM_COL32(55, 65, 80, 255));
    dl->AddLine(ImVec2(cx, p0.y), ImVec2(cx, p1.y), IM_COL32(55, 65, 80, 255));

    float scale = std::min(sz.x, sz.y) * 0.22f;
    if (snap.scope_points > 0) {
        int n = std::min(snap.scope_points, MONDRIAN_SCOPE_POINTS);
        for (int i = 0; i < n; ++i) {
            float x = snap.scope_iq[i * 2 + 0];
            float y = snap.scope_iq[i * 2 + 1];
            float px = std::clamp(cx + x * scale, p0.x + 2.0f, p1.x - 2.0f);
            float py = std::clamp(cy - y * scale, p0.y + 2.0f, p1.y - 2.0f);
            dl->AddCircleFilled(ImVec2(px, py), 2.2f, IM_COL32(90, 220, 255, 220));
        }
    }
    ImGui::Dummy(sz);
    ImGui::EndChild();
}

void MondrianUI::draw_carrier_snr_panel(const DspSnapshot& snap, float width, float height) {
    ImGui::BeginChild("CarrierSnrPanel", ImVec2(width, height), true);
    ImGui::Text("47-Carrier SNR (dB)");
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 sz(std::max(60.0f, avail.x), std::max(60.0f, avail.y));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 22, 28, 255));
    dl->AddRect(p0, p1, IM_COL32(60, 70, 85, 255));

    if (snap.scope_points > 0) {
        float bar_w = sz.x / (float)MONDRIAN_CARRIERS;
        for (int i = 0; i < MONDRIAN_CARRIERS; ++i) {
            float db = snap.carrier_snr_db[i];
            float norm = std::clamp((db + 5.0f) / 35.0f, 0.0f, 1.0f); // -5..+30 dB
            float h = norm * (sz.y - 4.0f);
            ImU32 col = (db > 10.0f) ? IM_COL32(65, 210, 120, 230)
                      : (db > 3.0f)  ? IM_COL32(235, 195, 60, 230)
                                     : IM_COL32(230, 80, 70, 230);
            float bx0 = p0.x + i * bar_w + 1.0f;
            float bx1 = p0.x + (i + 1) * bar_w - 1.0f;
            dl->AddRectFilled(ImVec2(bx0, p1.y - 2.0f - h), ImVec2(std::max(bx0 + 1.0f, bx1), p1.y - 2.0f), col);
        }
    }
    ImGui::Dummy(sz);
    ImGui::EndChild();
}

void MondrianUI::draw_impulse_panel(const DspSnapshot& snap, float width, float height) {
    ImGui::BeginChild("ImpulsePanel", ImVec2(width, height), true);
    ImGui::Text("Multipath Impulse (-1.5 to +6.375 ms)");
    ImVec2 avail = ImGui::GetContentRegionAvail();
    ImVec2 p0 = ImGui::GetCursorScreenPos();
    ImVec2 sz(std::max(60.0f, avail.x), std::max(60.0f, avail.y));
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->AddRectFilled(p0, p1, IM_COL32(18, 22, 28, 255));
    dl->AddRect(p0, p1, IM_COL32(60, 70, 85, 255));

    // Zero-delay marker at bin 12 (-1.5 ms + 12 * 0.125 ms = 0 ms)
    float zero_x = p0.x + (12.0f / (float)(MONDRIAN_IMPULSE_POINTS - 1)) * sz.x;
    dl->AddLine(ImVec2(zero_x, p0.y), ImVec2(zero_x, p1.y), IM_COL32(90, 90, 110, 180));

    if (snap.impulse_points > 0) {
        int n = std::min(snap.impulse_points, MONDRIAN_IMPULSE_POINTS);
        float max_p = 1e-6f;
        for (int i = 0; i < n; ++i) {
            if (snap.impulse_power[i] > max_p) max_p = snap.impulse_power[i];
        }
        float dx = sz.x / (float)(n - 1);
        for (int i = 1; i < n; ++i) {
            float y0 = p1.y - 3.0f - (snap.impulse_power[i - 1] / max_p) * (sz.y - 8.0f);
            float y1 = p1.y - 3.0f - (snap.impulse_power[i] / max_p) * (sz.y - 8.0f);
            dl->AddLine(ImVec2(p0.x + (i - 1) * dx, y0), ImVec2(p0.x + i * dx, y1), IM_COL32(255, 180, 70, 240), 1.8f);
        }
    }
    ImGui::Dummy(sz);
    ImGui::EndChild();
}

void MondrianUI::export_heard_csv() {
    auto list = dsp_.get_heard_stations();
    std::time_t t = std::time(nullptr);
    std::tm tm_val{};
    localtime_s(&tm_val, &t);
    char fname[64];
    std::snprintf(fname, sizeof(fname), "Mondrian-Heard-%04d%02d%02d-%02d%02d%02d.csv",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);

    fs::path dir = settings_.record_folder.empty() ? fs::path(get_exe_dir()) : fs::path(settings_.record_folder);
    std::error_code ec;
    if (!fs::exists(dir, ec)) fs::create_directories(dir, ec);
    fs::path out_path = dir / fname;

    std::ofstream f(out_path, std::ios::binary | std::ios::trunc);
    if (!f) {
        csv_status_ = "Failed to write CSV";
        return;
    }
    f << "Time,Callsign,Grid,SNR_dB,Offset_Hz\n";
    for (const auto& h : list) {
        f << h.time_str << "," << h.callsign << "," << h.grid << ","
          << h.snr_db << "," << h.freq_offset << "\n";
    }
    csv_status_ = "Saved: " + out_path.string();
}

void MondrianUI::draw_about_modal() {
    if (show_about_) {
        ImGui::OpenPopup("About / Licenses");
        show_about_ = false;
    }
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(620, 460), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("About / Licenses", nullptr, ImGuiWindowFlags_None)) {
        ImGui::Text("Mondrian Windows app " MONDRIAN_APP_VERSION);
        ImGui::Separator();
        ImGui::TextWrapped("Neural digital voice transceiver for HF SSB radio.");
        ImGui::TextWrapped("App icon by Pieter Ibelings (N4IP), from ibelinp/mondrian-vocoder-demo/icon.png.");
        ImGui::Spacing();

        ImGui::Text("Mondrian License:");
        ImGui::BeginChild("LicenseScroll", ImVec2(0, 230), true);
        ImGui::TextUnformatted(kMondrianLicenseText);
        ImGui::EndChild();

        ImGui::Spacing();
        ImGui::Text("Third-Party Libraries:");
        ImGui::BulletText("GLFW - zlib/libpng license (https://www.glfw.org/)");
        ImGui::BulletText("Dear ImGui - MIT license (https://github.com/ocornut/imgui)");
        ImGui::BulletText("miniaudio - MIT-0 / Public Domain (https://miniaud.io/)");

        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(100, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void MondrianUI::draw_setup_guide_modal() {
    if (show_setup_guide_) {
        if (!ImGui::IsPopupOpen("Setup Guide")) {
            ImGui::OpenPopup("Setup Guide");
        }
        show_setup_guide_ = false;
    }
    ImVec2 center = ImGui::GetMainViewport()->GetCenter();
    ImGui::SetNextWindowPos(center, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(760, 560), ImGuiCond_Appearing);
    if (ImGui::BeginPopupModal("Setup Guide", nullptr, ImGuiWindowFlags_None)) {
        const ImVec4 heading_col(0.45f, 0.82f, 1.0f, 1.0f);
        auto bullet_wrapped = [](const char* text) {
            ImGui::Bullet();
            ImGui::SameLine();
            ImGui::TextWrapped("%s", text);
        };

        ImGui::TextColored(heading_col, "Local Loopback check (test without a radio)");
        ImGui::TextWrapped(
            "Pick Operator Mic In and Operator Speaker Out (headphones), enter Callsign + 4-character Grid, "
            "enable Local Loopback, click Start Audio, hold Spacebar and speak to verify mic level, decode "
            "and voice playback.");

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        static const char* kRadioTypes[] = {
            "FlexRadio (SmartSDR / AetherSDR)",
            "Icom USB Rigs (IC-7300 / IC-7300MK2 / IC-705 / IC-7610)",
            "Yaesu Modern SDRs (FT-710 / FT-DX10 / FT-DX101)",
            "Yaesu FT-DX3000 / FT-DX5000",
            "Yaesu FT-991A / FT-891",
            "Kenwood USB Rigs (TS-590S / TS-590SG / TS-890S)",
            "Elecraft (K3 / K3S / K4)",
            "Xiegu (G90 / X6100)",
            "Other / Generic SSB Radio"
        };
        constexpr int kNumRadioTypes = (int)(sizeof(kRadioTypes) / sizeof(kRadioTypes[0]));
        if (setup_guide_radio_idx_ < 0 || setup_guide_radio_idx_ >= kNumRadioTypes) {
            setup_guide_radio_idx_ = 0;
        }
        ImGui::Text("Radio Type:");
        ImGui::SameLine();
        ImGui::PushItemWidth(-1.0f);
        if (ImGui::BeginCombo("##SetupGuideRadioType", kRadioTypes[setup_guide_radio_idx_], ImGuiComboFlags_HeightLarge)) {
            for (int i = 0; i < kNumRadioTypes; ++i) {
                bool sel = (setup_guide_radio_idx_ == i);
                if (ImGui::Selectable(kRadioTypes[i], sel)) {
                    setup_guide_radio_idx_ = i;
                }
                if (sel) {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();
        ImGui::Spacing();

        ImGui::BeginChild("SetupGuideScroll", ImVec2(0, -36), true);

        const ImVec4 subheading_col(0.85f, 0.88f, 0.55f, 1.0f);

        if (setup_guide_radio_idx_ == 0) {
            ImGui::TextColored(heading_col, "FlexRadio (SmartSDR / AetherSDR)");
            ImGui::Spacing();
            bullet_wrapped("Turn Local Loopback off. Radio RX In = DAX RX 1, Radio TX Out = DAX TX. Keep DAX.exe running.");
            bullet_wrapped("Mode DIGU (or USB), filter at least 2.4 kHz wide (recommended 100-2800 Hz or 100-3100 Hz).");
            bullet_wrapped("Speech Processor / Compander / TX EQ: OFF. Turn DAX ON in the TX profile; save as a dedicated \"Mondrian\" TX profile.");
            bullet_wrapped("PTT, Spacebar / UI PTT: SmartSDR users select SmartSDR CAT TCP (127.0.0.1:5002, matching Slice A's CAT TCP port) or a SmartSDR CAT virtual COM RTS/DTR port. AetherSDR users select Hamlib rigctld TCP (127.0.0.1:4532).");
            bullet_wrapped("Optional hardware footswitch / external PTT: enable Follow Radio PTT (Footswitch) so keying via the radio's RCA PTT jack, hand mic, or Maestro switches Mondrian into TX (status shows [TX - EXT]).");
            bullet_wrapped("Adjust TX Drive (dB) so the Flex ALC meter stays at 0 dB. Start at low RF power into a dummy load.");
        } else if (setup_guide_radio_idx_ == 1) {
            ImGui::TextColored(heading_col, "Icom USB Rigs (IC-7300 / IC-7300MK2 / IC-705 / IC-7610)");
            ImGui::Spacing();
            bullet_wrapped("Mode & Filter: USB-D, FIL1 = 3.0 kHz (>= 2.4 kHz), PROC / NB / NR / NOTCH OFF.");
            bullet_wrapped("Menu (SET -> Connectors): MOD Input -> DATA MOD = USB (or LAN on IC-7300MK2 over Icom Network); MOD Input -> USB MOD Level = 50% (starting point); USB AF/IF Output -> Output Select = AF, AF Output Level = 25-50% (target -20 to -15 dBFS on Radio RX); USB Serial Function / USB (B) Function (MK2) = CI-V; CI-V -> CI-V Baud Rate = 19200 or 115200 (avoid Auto), CI-V USB Echo Back = ON.");
            bullet_wrapped("Audio: Radio RX/TX = USB Audio CODEC.");
            bullet_wrapped("PTT: SET -> Connectors -> USB SEND = RTS (or DTR) and pick Serial COM RTS/DTR in Mondrian, or use Hamlib rigctld TCP (supports Follow Radio PTT). Trim TX Drive + USB MOD Level for 0 dB ALC.");
            ImGui::Spacing();
            ImGui::TextColored(subheading_col, "Default CI-V Addresses");
            ImGui::Indent(16.0f);
            bullet_wrapped("IC-7300: 94h  |  IC-7300MK2: B6h  |  IC-705: A4h  |  IC-7610: 98h");
            ImGui::Unindent(16.0f);
        } else if (setup_guide_radio_idx_ == 2) {
            ImGui::TextColored(heading_col, "Yaesu Modern SDRs (FT-710 / FT-DX10 / FT-DX101)");
            ImGui::Spacing();
            bullet_wrapped("Driver & Ports: Install Yaesu Silicon Labs CP210x driver -> creates Enhanced COM (CAT), Standard COM (PTT), and USB Audio Device.");
            bullet_wrapped("Mode: DATA-U (or front-panel PRESET).");
            bullet_wrapped("Menu (FUNC -> RADIO SETTING -> MODE PSK/DATA): TX BPF SEL = 50-3050 Hz (or 100-2900 Hz); MOD SOURCE = USB (or AUTO); USB MOD GAIN = 50 (starting point); RPTT SELECT = RTS. (FUNC -> OPERATION SETTING -> GENERAL -> CAT-1 RATE = 38400 bps default.)");
            bullet_wrapped("Audio: Radio RX/TX = USB Audio Device.");
            bullet_wrapped("PTT: Serial COM RTS on the Standard COM port (zero extra software), or Hamlib rigctld TCP on Enhanced COM (38400 bps). Trim TX Drive + USB MOD GAIN for 0 dB ALC.");
        } else if (setup_guide_radio_idx_ == 3) {
            ImGui::TextColored(heading_col, "Yaesu FT-DX3000 / FT-DX5000");
            ImGui::Spacing();
            ImGui::TextColored(subheading_col, "FT-DX3000 (built-in USB)");
            bullet_wrapped("Driver & Ports: Install Yaesu's Silicon Labs CP210x USB driver first. Connecting USB creates two virtual COM ports (Enhanced COM for CAT, Standard COM for PTT) plus USB Audio CODEC in Windows.");
            bullet_wrapped("Radio Mode: Set the FT-DX3000 to DATA-USB (keeps normal SSB voice settings untouched). Set front-panel WIDTH >= 2.4 kHz (3.0 kHz recommended).");
            bullet_wrapped("FT-DX3000 Menu Settings:");
            ImGui::Indent(16.0f);
            bullet_wrapped("037 CAT SELECT = USB");
            bullet_wrapped("038 CAT RATE = 38400 bps");
            bullet_wrapped("040 CAT RTS = DISABLE (when using CAT/rigctld)");
            bullet_wrapped("067 DATA MODE = OTHERS");
            bullet_wrapped("069 OTHER DISP (SSB) = 1500 Hz and 070 OTHER SHIFT (SSB) = 1500 Hz (keep 069 and 070 matched so TX and RX stay on the same frequency)");
            bullet_wrapped("071 DATA LCUT FREQ = OFF (or 100 Hz) and 073 DATA HCUT FREQ = OFF (or 3000+ Hz)");
            bullet_wrapped("075 DATA IN SELECT = USB");
            bullet_wrapped("076 DATA MIC GAIN = start around 30-50");
            bullet_wrapped("077 DATA OUT LEVEL = adjust for roughly -20 to -15 dBFS on Mondrian's Radio RX meter");
            ImGui::Unindent(16.0f);
            bullet_wrapped("Mondrian Audio: Operator Mic / Speaker = PC mic & headphones; Radio RX In / Radio TX Out = USB Audio CODEC.");
            bullet_wrapped("PTT Options:");
            ImGui::Indent(16.0f);
            bullet_wrapped("Hamlib rigctld TCP (recommended, supports Follow Radio PTT): run rigctld -m 1037 -r <Enhanced COM> -s 38400 and connect Mondrian to 127.0.0.1:4532.");
            bullet_wrapped("Serial COM RTS/DTR (no extra software): select the FT-DX3000 Standard COM port with RTS.");
            bullet_wrapped("Manual / VOX: select None / Manual if using rig DATA VOX or manual PTT.");
            ImGui::Unindent(16.0f);
            bullet_wrapped("TX Level / ALC: Start at low RF power into a dummy load and trim Mondrian's TX Drive (dB) and menu 076 so the FT-DX3000 ALC meter stays at 0 dB.");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextColored(subheading_col, "FT-DX5000 (external SCU-17 / rear PKT)");
            bullet_wrapped("Interface: No built-in USB soundcard - connect an external USB audio/CAT interface (Yaesu SCU-17, Digirig, SignaLink, microHAM) to the rear PKT/DATA DIN jack + rear RS-232C CAT port.");
            bullet_wrapped("Mode & Filter: USB (recommended over PKT-U to avoid PKT RX bandwidth limits; set width >= 2.4 kHz, 2.8-3.0 kHz ideal, Processor/EQ OFF). If using PKT-U, set 083 PKT LCUT = OFF, 085 PKT HCUT = OFF, and match 087 PKT DISP / 088 PKT SHIFT.");
            bullet_wrapped("Menu Settings: 032 CAT RATE = 38400; 069 DATA IN SELECT = DATA; 070 DATA TX GAIN = start 30-50; 072 DATA OUT LEVEL = adjust for -20 to -15 dBFS in Mondrian; 103 A3J MIC SEL = DATA (when running in plain USB via rear DATA; return to FRONT for voice mic).");
            bullet_wrapped("PTT: Interface Standard COM RTS (separate from CAT COM), or Hamlib rigctld TCP on the CAT COM port, or None / Manual with DATA VOX (073/074). Trim TX Drive for 0 dB ALC.");
        } else if (setup_guide_radio_idx_ == 4) {
            ImGui::TextColored(heading_col, "Yaesu FT-991A / FT-891");
            ImGui::Spacing();
            ImGui::TextColored(subheading_col, "FT-991A (3-digit menus)");
            bullet_wrapped("Driver & Ports: Single USB cable (CP210x driver -> Enhanced COM + Standard COM + USB Audio CODEC).");
            bullet_wrapped("Mode & Filter: DATA-USB, width >= 2.4 kHz.");
            bullet_wrapped("Menus: 031 CAT RATE = 38400; 033 CAT RTS = DISABLE; 062 DATA MODE = OTHERS; 064/065 OTHER DISP/SHIFT = 1500 Hz; 066/068 DATA LCUT/HCUT = OFF; 070 DATA IN SELECT = REAR; 071 DATA PTT SELECT = RTS; 072 DATA PORT SELECT = USB; 073 DATA OUT LEVEL = 20-50.");
            bullet_wrapped("PTT: Standard COM RTS or Hamlib rigctld TCP on Enhanced COM. Trim TX Drive for 0 dB ALC.");
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            ImGui::TextColored(subheading_col, "FT-891 (05-06 / 08-xx menus)");
            bullet_wrapped("Interface: External audio/PTT interface (Digirig, SignaLink, SCU-17) on rear DATA jack + USB CAT.");
            bullet_wrapped("Mode & Filter: DATA, width >= 2.4 kHz.");
            bullet_wrapped("Menus: 05-06 CAT RATE = 38400; 08-01 DATA MODE = OTHERS; 08-03/08-04 OTHERS DISP/SHIFT = 1500 Hz; 08-11 DATA OUT LEVEL = 50; 08-12 DAT BFO = USB.");
            bullet_wrapped("PTT: Interface COM RTS/DTR, Hamlib rigctld TCP, or VOX. Trim TX Drive for 0 dB ALC.");
        } else if (setup_guide_radio_idx_ == 5) {
            ImGui::TextColored(heading_col, "Kenwood USB Rigs (TS-590S / TS-590SG / TS-890S)");
            ImGui::Spacing();
            bullet_wrapped("Driver: Install Silicon Labs CP210x driver BEFORE plugging in USB.");
            bullet_wrapped("Mode & Filter: USB (3.4 kHz max) or USB-DATA (2.5 kHz max), PROC / EQ OFF.");
            bullet_wrapped("Menus (TS-590SG): 68 baud (115200 or 19200), 69 = USB (audio input), 70 = REAR, 71/72 USB audio levels 1-4 (on TS-590S: 63 = USB, 64/65 levels; on TS-890S: USB Audio input/output in Data settings).");
            bullet_wrapped("PTT: Hamlib rigctld CAT PTT or DATA VOX (menu 76). Trim TX Drive for minimal / 0 ALC.");
        } else if (setup_guide_radio_idx_ == 6) {
            ImGui::TextColored(heading_col, "Elecraft (K3 / K3S / K4)");
            ImGui::Spacing();
            bullet_wrapped("Mode & Filter: DATA, sub-mode DATA A, width >= 2.4 kHz.");
            bullet_wrapped("K3 / K3S: MIC SEL = LINE IN, CONFIG: PTT-KEY = RTS-OFF (or DTR-OFF), LINE OUT ~010.");
            bullet_wrapped("K4: USB-B USB AUDIO CODEC + TX -> Line IN = Sound Card, COM RTS or Hamlib rigctld TCP.");
            bullet_wrapped("Elecraft ALC note: In DATA A, Elecraft's meter shows drive level - adjust for 4 solid bars with the 5th flickering (normal for Elecraft, not overdrive).");
        } else if (setup_guide_radio_idx_ == 7) {
            ImGui::TextColored(heading_col, "Xiegu (G90 / X6100)");
            ImGui::Spacing();
            bullet_wrapped("Mode & Filter: U-D (digital USB), filter >= 2.4 kHz.");
            bullet_wrapped("Audio & CAT: X6100 uses built-in USB audio + CI-V (A4h @ 19200); G90 uses Digirig/CE-19 on rear ACC + CI-V (19200).");
            bullet_wrapped("PTT: Hamlib rigctld TCP or Serial COM RTS/DTR. Trim TX Drive for 0 dB ALC.");
        } else {
            ImGui::TextColored(heading_col, "Other / Generic SSB Radio");
            ImGui::Spacing();
            bullet_wrapped("Radio RX In / Radio TX Out = the soundcard / interface audio device.");
            bullet_wrapped("Mode USB / DATA-U, filter at least 2.4 kHz wide, processor and EQ off.");
            bullet_wrapped("PTT Control: Hamlib rigctld TCP, Serial COM RTS/DTR, or None / Manual (VOX).");
            bullet_wrapped("Adjust TX Drive (dB) for 0 dB ALC.");
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        ImGui::TextColored(heading_col, "Finding Activity");
        ImGui::Spacing();
        bullet_wrapped("Check Pieter N4IP's live map, \"HF Digital Voice Reporter\", to see who is on Mondrian, Escher, NORA, and FreeDV right now and on what frequency.");
        if (ImGui::Button("Open HF Digital Voice Reporter")) {
            ShellExecuteW(nullptr, L"open", L"https://hamdv.rfcake.com", nullptr, nullptr, SW_SHOWNORMAL);
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("https://hamdv.rfcake.com");
        ImGui::Spacing();
        bullet_wrapped("Opt-in Reporting: check \"Report to hamdv.rfcake.com\" in the left panel (off by default) to show your station on the public map. The public map shows your callsign, grid, frequency, and heard stations. Requires a valid callsign and 4- or 6-character grid, and only connects while Hamlib rigctld or SmartSDR CAT is active, audio is running, and Local Loopback is off.");
        bullet_wrapped("Mode: use USB on all HF bands (per Mondrian's waveform spec, matching FreeDV RADEV2).");
        bullet_wrapped("Common US / Region 2 HF digital voice watering holes (USB, +/- QRM): 3.850, 7.177 / 7.197, 14.236, and 28.330 MHz.");
        bullet_wrapped("Note: these are shared HF DV calling frequencies (there are no official Mondrian-only frequencies yet). Stay off 60m in the US (Part 97 restricts 60m phone to J3E).");

        ImGui::EndChild();

        ImGui::Spacing();
        if (ImGui::Button("Close", ImVec2(100, 0))) {
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}

void MondrianUI::render() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGuiWindowFlags root_flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                  ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                  ImGuiWindowFlags_MenuBar;

    DspSnapshot snap = dsp_.get_snapshot();
    AudioLevels levels = audio_.get_levels();
    bool settings_dirty = false;

    ImGui::Begin("MondrianRoot", nullptr, root_flags);

    if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("Help")) {
            if (ImGui::MenuItem("Setup Guide")) {
                show_setup_guide_ = true;
            }
            if (ImGui::MenuItem("About / Licenses")) {
                show_about_ = true;
            }
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }
    draw_about_modal();
    draw_setup_guide_modal();

    // ---- Top Control Bar ----
    ImGui::PushItemWidth(110.0f);
    if (ImGui::InputText("Callsign", callsign_buf_, sizeof(callsign_buf_), ImGuiInputTextFlags_CharsUppercase)) {
        settings_.callsign = callsign_buf_;
        dsp_.request_set_station_id(settings_.callsign, settings_.grid);
        settings_dirty = true;
    }
    ImGui::SameLine();
    ImGui::PushItemWidth(75.0f);
    if (ImGui::InputText("Grid", grid_buf_, sizeof(grid_buf_), ImGuiInputTextFlags_CharsUppercase)) {
        settings_.grid = grid_buf_;
        dsp_.request_set_station_id(settings_.callsign, settings_.grid);
        settings_dirty = true;
    }
    ImGui::PopItemWidth();
    ImGui::PopItemWidth();

    if (snap.callsign_invalid) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "[Invalid Callsign]");
    }

    ImGui::SameLine();
    ImGui::Text("Model:");
    ImGui::SameLine();
    bool is_full = (settings_.model == "full");
    if (ImGui::RadioButton("Full", is_full)) {
        if (!is_full) {
            settings_.model = "full";
            dsp_.request_load_weights(find_weights_path(settings_.model));
            settings_dirty = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::RadioButton("Lite", !is_full)) {
        if (is_full) {
            settings_.model = "lite";
            dsp_.request_load_weights(find_weights_path(settings_.model));
            settings_dirty = true;
        }
    }

    ImGui::SameLine();
    bool audio_running = audio_.is_running();
    if (audio_running) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.70f, 0.22f, 0.22f, 1.0f));
        if (ImGui::Button("Stop Audio", ImVec2(105, 0))) {
            dsp_.set_ptt_requested(false);
            audio_.stop();
            dsp_.notify_audio_stopped();
        }
        ImGui::PopStyleColor();
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.18f, 0.55f, 0.28f, 1.0f));
        if (ImGui::Button("Start Audio", ImVec2(105, 0))) {
            audio_error_.clear();
            if (!audio_.start(settings_.mic_device, settings_.speaker_device,
                              settings_.radio_rx_device, settings_.radio_tx_device, audio_error_)) {
                // error displayed below
            }
        }
        ImGui::PopStyleColor();
    }

    ImGui::SameLine();
    if (ImGui::Checkbox("Local Loopback", &loopback_)) {
        dsp_.set_loopback(loopback_);
    }

    ImGui::SameLine();
    // Big PTT Button (hold with mouse or Spacebar)
    bool modal_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
    bool space_ptt = (!ImGui::GetIO().WantTextInput) && !modal_open && ImGui::IsKeyDown(ImGuiKey_Space);
    ImVec4 ptt_col = snap.tx_active ? ImVec4(0.88f, 0.14f, 0.14f, 1.0f) : ImVec4(0.24f, 0.36f, 0.55f, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Button, ptt_col);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(ptt_col.x + 0.08f, ptt_col.y + 0.08f, ptt_col.z + 0.08f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.95f, 0.18f, 0.18f, 1.0f));
    ImGui::Button(snap.tx_active ? "TX ACTIVE (Hold / Space)" : "PTT (Hold / Space)", ImVec2(190, 26));
    bool mouse_ptt = ImGui::IsItemActive();
    ImGui::PopStyleColor(3);

    dsp_.set_ptt_requested(audio_running && snap.weights_loaded && (mouse_ptt || space_ptt));

    if (!snap.weights_loaded && !snap.weights_error.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Weights Error: %s", snap.weights_error.c_str());
    }
    if (!audio_error_.empty()) {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Audio Error: %s", audio_error_.c_str());
    }

    ImGui::Separator();

    // ---- RX / TX Status Bar ----
    {
        if (snap.tx_active) {
            const char* tx_label = snap.tx_draining ? "[TX DRAINING]"
                                 : (snap.tx_external ? "[TX - EXT]" : "[TX]");
            ImGui::TextColored(ImVec4(1.0f, 0.22f, 0.22f, 1.0f), "%s", tx_label);
        } else {
            ImGui::TextColored(ImVec4(0.35f, 0.85f, 0.45f, 1.0f), "[RX]");
        }
        ImGui::SameLine();
        ImGui::Text("| Sync:");
        ImGui::SameLine();
        if (snap.sync) {
            ImGui::TextColored(ImVec4(0.25f, 0.95f, 0.45f, 1.0f), "LOCKED");
        } else {
            ImGui::TextDisabled("UNLOCKED");
        }
        ImGui::SameLine();
        ImGui::Text("| SNR: %.1f dB | Offset: %+.1f Hz | Station: %s %s | Timer: %.1f s",
                    snap.sync ? snap.snr_db : 0.0f,
                    snap.sync ? snap.freq_offset : 0.0f,
                    snap.rx_callsign.empty() ? "---" : snap.rx_callsign.c_str(),
                    snap.rx_grid.c_str(),
                    snap.tx_rx_elapsed_sec);
    }

    ImGui::Separator();

    // ---- Main Bench Layout: Left Column (Audio/PTT/Recording) + Right Column (DSP + Heard Log) ----
    ImVec2 avail = ImGui::GetContentRegionAvail();
    float left_w = std::clamp(avail.x * 0.30f, 320.0f, 420.0f);

    ImGui::BeginChild("LeftBench", ImVec2(left_w, 0), true);

    // Audio Devices
    ImGui::Text("Audio Devices");
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) {
        refresh_devices_and_ports();
    }

    auto device_combo = [&](const char* label, std::string& current, const std::vector<std::string>& list) {
        const char* preview = current.empty() ? "Default" : current.c_str();
        ImGui::PushItemWidth(-1.0f);
        if (ImGui::BeginCombo(label, preview)) {
            bool is_def = current.empty();
            if (ImGui::Selectable("Default", is_def)) {
                current.clear();
                settings_dirty = true;
            }
            for (const auto& name : list) {
                bool sel = (current == name);
                if (ImGui::Selectable(name.c_str(), sel)) {
                    current = name;
                    settings_dirty = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::PopItemWidth();
    };

    ImGui::TextDisabled("Operator Mic In (16 kHz)");
    device_combo("##MicDev", settings_.mic_device, devices_.capture_names);
    ImGui::TextDisabled("Operator Speaker Out (16 kHz)");
    device_combo("##SpkDev", settings_.speaker_device, devices_.playback_names);
    ImGui::TextDisabled("Radio RX In (8 kHz)");
    device_combo("##RxDev", settings_.radio_rx_device, devices_.capture_names);
    ImGui::TextDisabled("Radio TX Out (8 kHz)");
    device_combo("##TxDev", settings_.radio_tx_device, devices_.playback_names);

    ImGui::Spacing();
    draw_level_meter("Mic In", levels.mic_dbfs);
    draw_level_meter("Speaker", levels.speaker_dbfs);
    draw_level_meter("Radio RX", levels.radio_rx_dbfs);
    draw_level_meter("Radio TX", levels.radio_tx_dbfs);

    ImGui::Spacing();
    if (ImGui::SliderFloat("TX Drive (dB)", &settings_.tx_drive_db, -30.0f, 6.0f, "%.1f dB")) {
        audio_.set_tx_drive_db(settings_.tx_drive_db);
        settings_dirty = true;
    }
    if (ImGui::SliderFloat("RX Volume", &settings_.rx_volume, 0.0f, 150.0f, "%.0f%%")) {
        audio_.set_rx_volume_pct(settings_.rx_volume);
        settings_dirty = true;
    }

    ImGui::Separator();

    // PTT Backend
    ImGui::Text("PTT Control");
    const char* ptt_items[] = { "None / Manual", "SmartSDR CAT TCP", "Hamlib rigctld TCP", "Serial COM RTS/DTR" };
    int ptt_idx = (int)settings_.ptt_backend;
    ImGui::PushItemWidth(-1.0f);
    if (ImGui::Combo("##PttBackend", &ptt_idx, ptt_items, 4)) {
        settings_.ptt_backend = (PttBackendType)ptt_idx;
        apply_ptt_config();
        settings_dirty = true;
    }
    ImGui::PopItemWidth();

    if (settings_.ptt_backend == PttBackendType::SmartSDR) {
        if (ImGui::InputText("Host##SSDR", smartsdr_host_buf_, sizeof(smartsdr_host_buf_))) {
            settings_.smartsdr_host = smartsdr_host_buf_;
            apply_ptt_config();
            settings_dirty = true;
        }
        if (ImGui::InputInt("Port##SSDR", &settings_.smartsdr_port)) {
            settings_.smartsdr_port = std::clamp(settings_.smartsdr_port, 1, 65535);
            apply_ptt_config();
            settings_dirty = true;
        }
    } else if (settings_.ptt_backend == PttBackendType::Rigctld) {
        if (ImGui::InputText("Host##RIG", rigctld_host_buf_, sizeof(rigctld_host_buf_))) {
            settings_.rigctld_host = rigctld_host_buf_;
            apply_ptt_config();
            settings_dirty = true;
        }
        if (ImGui::InputInt("Port##RIG", &settings_.rigctld_port)) {
            settings_.rigctld_port = std::clamp(settings_.rigctld_port, 1, 65535);
            apply_ptt_config();
            settings_dirty = true;
        }
    } else if (settings_.ptt_backend == PttBackendType::Serial) {
        const char* com_preview = settings_.serial_port.empty() ? "(Select COM)" : settings_.serial_port.c_str();
        if (ImGui::BeginCombo("COM Port", com_preview)) {
            for (const auto& p : com_ports_) {
                bool sel = (settings_.serial_port == p);
                if (ImGui::Selectable(p.c_str(), sel)) {
                    settings_.serial_port = p;
                    apply_ptt_config();
                    settings_dirty = true;
                }
            }
            ImGui::EndCombo();
        }
        bool is_rts = (settings_.serial_line == "RTS");
        if (ImGui::RadioButton("RTS", is_rts)) {
            settings_.serial_line = "RTS";
            apply_ptt_config();
            settings_dirty = true;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton("DTR", !is_rts)) {
            settings_.serial_line = "DTR";
            apply_ptt_config();
            settings_dirty = true;
        }
        ImGui::SameLine();
        if (ImGui::Checkbox("Invert", &settings_.serial_invert)) {
            apply_ptt_config();
            settings_dirty = true;
        }
    }

    if (ImGui::InputInt("TX Timeout (s)", &settings_.tx_timeout_sec)) {
        settings_.tx_timeout_sec = std::clamp(settings_.tx_timeout_sec, 10, 3600);
        dsp_.set_tx_timeout_sec(settings_.tx_timeout_sec);
        settings_dirty = true;
    }

    bool follow_supported = (settings_.ptt_backend == PttBackendType::Rigctld ||
                             settings_.ptt_backend == PttBackendType::SmartSDR);
    ImGui::BeginDisabled(!follow_supported);
    if (ImGui::Checkbox("Follow Radio PTT (Footswitch)", &settings_.follow_radio_ptt)) {
        apply_ptt_config();
        settings_dirty = true;
    }
    ImGui::EndDisabled();

    ImGui::Text("PTT Status:");
    ImGui::SameLine();
    if (snap.ptt_error) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "%s", snap.ptt_status.c_str());
    } else {
        ImGui::TextColored(ImVec4(0.45f, 0.85f, 0.55f, 1.0f), "%s", snap.ptt_status.c_str());
    }

    ImGui::Separator();

    // HF Digital Voice Reporter (opt-in)
    {
        static const char* kReporterNote =
            "Public map: shows your callsign, grid, frequency, and heard stations on hamdv.rfcake.com.";
        if (ImGui::Checkbox("Report to hamdv.rfcake.com", &settings_.report_enabled)) {
            settings_dirty = true;
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s", kReporterNote);
        }
        ImGui::TextWrapped("%s", kReporterNote);

        ImGui::TextDisabled("Status Message (optional, max 100 chars)");
        ImGui::PushItemWidth(-1.0f);
        if (ImGui::InputText("##ReportMsg", report_msg_buf_, sizeof(report_msg_buf_))) {
            settings_.report_message = report_msg_buf_;
            settings_dirty = true;
        }
        ImGui::PopItemWidth();

        std::string rep_status = reporter_.status_text();
        ImGui::Text("Reporter:");
        ImGui::SameLine();
        if (rep_status == "Connected") {
            ImGui::TextColored(ImVec4(0.35f, 0.90f, 0.45f, 1.0f), "%s", rep_status.c_str());
        } else if (rep_status.rfind("Refused:", 0) == 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.30f, 1.0f), "%s", rep_status.c_str());
        } else if (rep_status == "Off") {
            ImGui::TextDisabled("%s", rep_status.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.80f, 0.30f, 1.0f), "%s", rep_status.c_str());
        }
    }

    ImGui::Separator();

    // RX Speech WAV Recorder
    ImGui::Text("RX Speech Recorder (16 kHz WAV)");
    if (ImGui::Checkbox("Record RX Speech", &record_rx_)) {
        dsp_.set_recording(record_rx_, settings_.record_folder);
    }
    ImGui::PushItemWidth(-1.0f);
    if (ImGui::InputText("##RecFolder", record_folder_buf_, sizeof(record_folder_buf_))) {
        settings_.record_folder = record_folder_buf_;
        settings_dirty = true;
    }
    ImGui::PopItemWidth();
    if (snap.recording_active) {
        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "REC: %s", snap.recording_path.c_str());
    }

    ImGui::EndChild();

    // ---- Right Column: 4 DSP Panels + Heard Stations Log ----
    ImGui::SameLine();
    ImGui::BeginChild("RightBench", ImVec2(0, 0), false);

    ImVec2 r_avail = ImGui::GetContentRegionAvail();
    float dsp_h = std::max(280.0f, r_avail.y * 0.65f);
    float row_h = (dsp_h - 6.0f) * 0.5f;
    float col_w = (r_avail.x - 6.0f) * 0.5f;

    draw_waterfall_panel(col_w, row_h);
    ImGui::SameLine();
    draw_constellation_panel(snap, 0.0f, row_h);

    draw_carrier_snr_panel(snap, col_w, row_h);
    ImGui::SameLine();
    draw_impulse_panel(snap, 0.0f, row_h);

    // Heard Stations Log
    ImGui::BeginChild("HeardPanel", ImVec2(0, 0), true);
    ImGui::Text("Heard Stations");
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear")) {
        dsp_.clear_heard_stations();
        csv_status_.clear();
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Save CSV")) {
        export_heard_csv();
    }
    if (!csv_status_.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", csv_status_.c_str());
    }

    auto heard = dsp_.get_heard_stations();
    if (ImGui::BeginTable("HeardTable", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 75.0f);
        ImGui::TableSetupColumn("Callsign", ImGuiTableColumnFlags_WidthFixed, 100.0f);
        ImGui::TableSetupColumn("Grid", ImGuiTableColumnFlags_WidthFixed, 70.0f);
        ImGui::TableSetupColumn("SNR (dB)", ImGuiTableColumnFlags_WidthFixed, 80.0f);
        ImGui::TableSetupColumn("Offset (Hz)", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();

        for (auto it = heard.rbegin(); it != heard.rend(); ++it) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(it->time_str.c_str());
            ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(it->callsign.c_str());
            ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(it->grid.c_str());
            ImGui::TableSetColumnIndex(3); ImGui::Text("%.1f", it->snr_db);
            ImGui::TableSetColumnIndex(4); ImGui::Text("%+.1f", it->freq_offset);
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    ImGui::EndChild(); // RightBench
    ImGui::End();      // MondrianRoot

    // Update Reporter state (non-blocking)
    {
        ReporterConfig rcfg;
        rcfg.enabled = settings_.report_enabled;
        rcfg.callsign = settings_.callsign;
        rcfg.grid = settings_.grid;
        rcfg.status_message = settings_.report_message;
        rcfg.ptt_backend = settings_.ptt_backend;
        rcfg.smartsdr_host = settings_.smartsdr_host;
        rcfg.smartsdr_port = settings_.smartsdr_port;
        rcfg.rigctld_host = settings_.rigctld_host;
        rcfg.rigctld_port = settings_.rigctld_port;
        rcfg.audio_running = audio_running;
        rcfg.loopback = loopback_;
        reporter_.update_config(rcfg);

        ReporterRadioInput rin;
        rin.transmitting = snap.tx_active || snap.tx_external;
        rin.rx_sync = snap.sync;
        rin.rx_callsign = snap.rx_callsign;
        rin.rx_snr_db = snap.snr_db;
        reporter_.update_radio_input(rin);
    }

    if (settings_dirty) {
        save_settings(settings_);
    }
}
