#pragma once

#include "audio_engine.h"
#include "dsp_worker.h"
#include "settings.h"

#include <cstdint>
#include <string>
#include <vector>

class MondrianUI {
public:
    MondrianUI(AppSettings& settings, AudioEngine& audio, DspWorker& dsp);
    ~MondrianUI();

    void init_gl();
    void shutdown_gl();
    void render();

private:
    void apply_ptt_config();
    void refresh_devices_and_ports();
    void update_waterfall_texture();
    void draw_level_meter(const char* label, float dbfs);
    void draw_waterfall_panel(float width, float height);
    void draw_constellation_panel(const DspSnapshot& snap, float width, float height);
    void draw_carrier_snr_panel(const DspSnapshot& snap, float width, float height);
    void draw_impulse_panel(const DspSnapshot& snap, float width, float height);
    void draw_about_modal();
    void export_heard_csv();

    AppSettings& settings_;
    AudioEngine& audio_;
    DspWorker& dsp_;

    AudioDeviceLists devices_;
    std::vector<std::string> com_ports_;

    char callsign_buf_[32]{};
    char grid_buf_[16]{};
    char smartsdr_host_buf_[128]{};
    char rigctld_host_buf_[128]{};
    char record_folder_buf_[512]{};

    bool loopback_ = false;
    bool record_rx_ = false;
    bool show_about_ = false;

    std::string audio_error_;
    std::string csv_status_;

    // OpenGL waterfall texture
    unsigned int wf_tex_ = 0;
    uint64_t wf_last_gen_ = 0;
    std::vector<float> wf_float_buf_;
    std::vector<uint8_t> wf_rgba_buf_;
};
