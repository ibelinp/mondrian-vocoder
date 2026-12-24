#include "mondrian.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static constexpr double kPi = 3.14159265358979323846;

static bool read_wav_16k_mono(const char* path, std::vector<float>& out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    uint8_t h[12], c[8];
    if (std::fread(h, 1, 12, f) != 12 || std::memcmp(h, "RIFF", 4) != 0 || std::memcmp(h + 8, "WAVE", 4) != 0) {
        std::fclose(f);
        return false;
    }
    uint32_t sr = 0, data_len = 0;
    uint16_t ch = 0, bits = 0;
    while (std::fread(c, 1, 8, f) == 8) {
        uint32_t sz = (uint32_t)c[4] | ((uint32_t)c[5] << 8) | ((uint32_t)c[6] << 16) | ((uint32_t)c[7] << 24);
        if (std::memcmp(c, "fmt ", 4) == 0) {
            uint8_t b[16];
            if (std::fread(b, 1, 16, f) != 16) break;
            ch = (uint16_t)(b[2] | (b[3] << 8));
            sr = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
            bits = (uint16_t)(b[14] | (b[15] << 8));
            if (sz > 16) std::fseek(f, (long)(sz - 16), SEEK_CUR);
        } else if (std::memcmp(c, "data", 4) == 0) {
            data_len = sz;
            break;
        } else {
            std::fseek(f, (long)(sz + (sz & 1u)), SEEK_CUR);
        }
    }
    if (ch != 1 || bits != 16 || sr != MONDRIAN_SPEECH_RATE || data_len == 0) {
        std::fclose(f);
        return false;
    }
    size_t n = data_len / 2;
    std::vector<int16_t> raw(n);
    n = std::fread(raw.data(), 2, n, f);
    std::fclose(f);
    out.resize(n);
    for (size_t i = 0; i < n; ++i) {
        out[i] = (float)raw[i] / 32768.0f;
    }
    return true;
}

static std::vector<float> generate_synthetic_speech(double seconds) {
    const size_t n = (size_t)(seconds * MONDRIAN_SPEECH_RATE);
    std::vector<float> s(n, 0.0f);
    double phase = 0.0;
    float peak = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        double t = (double)i / (double)MONDRIAN_SPEECH_RATE;
        // Varying pitch (115..185 Hz) + syllable-like amplitude envelope
        double f0 = 145.0 + 30.0 * std::sin(2.0 * kPi * 0.7 * t) + 10.0 * std::sin(2.0 * kPi * 2.1 * t);
        phase += 2.0 * kPi * f0 / (double)MONDRIAN_SPEECH_RATE;
        double env = 0.55 + 0.45 * std::sin(2.0 * kPi * 3.2 * t);
        double fade_in = std::min(1.0, t / 0.05);
        double fade_out = std::min(1.0, (seconds - t) / 0.05);
        double v = 0.0;
        for (int h = 1; h <= 8; ++h) {
            v += (1.0 / (double)h) * std::sin((double)h * phase);
        }
        float val = (float)(v * env * fade_in * fade_out);
        s[i] = val;
        if (std::fabs(val) > peak) peak = std::fabs(val);
    }
    if (peak > 1e-6f) {
        float scale = 0.5f / peak;
        for (float& x : s) x *= scale;
    }
    return s;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <weights.bin> [speech16k.wav]\n", argv[0]);
        return 1;
    }

    const char* weights_path = argv[1];
    std::vector<float> speech;
    if (argc >= 3) {
        if (!read_wav_16k_mono(argv[2], speech)) {
            std::fprintf(stderr, "Failed to read 16 kHz mono 16-bit WAV: %s\n", argv[2]);
            return 1;
        }
    } else {
        speech = generate_synthetic_speech(6.0);
    }

    mondrian_t* tx = mondrian_open(weights_path);
    mondrian_t* rx = mondrian_open(weights_path);
    if (!tx || !rx) {
        if (tx) mondrian_close(tx);
        if (rx) mondrian_close(rx);
        std::printf("WEIGHTS: %s\n", weights_path);
        std::printf("LOADED: no\n");
        std::printf("RESULT: FAIL\n");
        return 1;
    }

    int id_rc = mondrian_tx_set_id(tx, "K5PO", "EM26");
    mondrian_tx_reset(tx);

    // Prepend 0.5 s silence (4000 samples at 8 kHz)
    std::vector<float> modem(4000, 0.0f);
    std::vector<float> tx_chunk_out(4096);

    auto tx_t0 = std::chrono::steady_clock::now();
    const size_t tx_step = 960;
    for (size_t i = 0; i < speech.size(); i += tx_step) {
        int n = (int)std::min(tx_step, speech.size() - i);
        int wrote = mondrian_tx(tx, speech.data() + i, n, tx_chunk_out.data());
        if (wrote > 0) {
            modem.insert(modem.end(), tx_chunk_out.begin(), tx_chunk_out.begin() + wrote);
        }
    }
    int end_wrote = mondrian_tx_end(tx, tx_chunk_out.data());
    if (end_wrote > 0) {
        modem.insert(modem.end(), tx_chunk_out.begin(), tx_chunk_out.begin() + end_wrote);
    }
    auto tx_t1 = std::chrono::steady_clock::now();

    // Append 0.5 s silence (4000 samples at 8 kHz)
    modem.insert(modem.end(), 4000, 0.0f);

    // RX decode in 960-sample chunks
    mondrian_rx_reset(rx);
    std::vector<float> rx_chunk_out((size_t)MONDRIAN_RX_MAX_OUT(960));
    size_t total_decoded_speech = 0;

    bool sync_locked = false;
    bool scope_checked = false;
    int scope_pts = 0;
    int impulse_pts = 0;
    double snr_sum = 0.0;
    int snr_count = 0;
    float last_locked_offset = 0.0f;
    std::string decoded_callsign;
    std::string decoded_grid;

    auto rx_t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < modem.size(); i += 960) {
        int n = (int)std::min<size_t>(960, modem.size() - i);
        int wrote = mondrian_rx(rx, modem.data() + i, n, rx_chunk_out.data());
        if (wrote > 0) total_decoded_speech += (size_t)wrote;

        mondrian_status_t st{};
        mondrian_rx_status(rx, &st);
        if (st.sync) {
            sync_locked = true;
            snr_sum += st.snr_db;
            snr_count++;
            last_locked_offset = st.freq_offset;
            if (st.callsign[0] != '\0') decoded_callsign = st.callsign;
            if (st.grid[0] != '\0') decoded_grid = st.grid;

            if (!scope_checked) {
                float iq[MONDRIAN_SCOPE_POINTS * 2]{};
                float csnr[MONDRIAN_CARRIERS]{};
                float imp[MONDRIAN_IMPULSE_POINTS]{};
                scope_pts = mondrian_rx_scope(rx, iq, csnr);
                impulse_pts = mondrian_rx_impulse(rx, imp);
                if (scope_pts > 0 && impulse_pts > 0) {
                    scope_checked = true;
                }
            }
        }
    }
    auto rx_t1 = std::chrono::steady_clock::now();

    mondrian_status_t final_st{};
    mondrian_rx_status(rx, &final_st);
    if (decoded_callsign.empty() && final_st.callsign[0] != '\0') decoded_callsign = final_st.callsign;
    if (decoded_grid.empty() && final_st.grid[0] != '\0') decoded_grid = final_st.grid;

    mondrian_close(tx);
    mondrian_close(rx);

    double audio_seconds = (double)modem.size() / (double)MONDRIAN_MODEM_RATE;
    double tx_seconds = std::chrono::duration<double>(tx_t1 - tx_t0).count();
    double rx_seconds = std::chrono::duration<double>(rx_t1 - rx_t0).count();
    double total_proc = tx_seconds + rx_seconds;

    double tx_rtf = tx_seconds / audio_seconds;
    double rx_rtf = rx_seconds / audio_seconds;
    double rtf = total_proc / audio_seconds;

    double tx_speed = (tx_seconds > 0.0) ? (audio_seconds / tx_seconds) : 0.0;
    double rx_speed = (rx_seconds > 0.0) ? (audio_seconds / rx_seconds) : 0.0;
    double speed_factor = (total_proc > 0.0) ? (audio_seconds / total_proc) : 0.0;

    double mean_snr = (snr_count > 0) ? (snr_sum / (double)snr_count) : (double)final_st.snr_db;
    float freq_off = (snr_count > 0) ? last_locked_offset : final_st.freq_offset;

    bool pass = (id_rc == 0) &&
                sync_locked &&
                (decoded_callsign == "K5PO") &&
                (decoded_grid == "EM26") &&
                (rtf < 1.0);

    std::printf("WEIGHTS: %s\n", weights_path);
    std::printf("LOADED: yes\n");
    std::printf("AUDIO_SECONDS: %.3f\n", audio_seconds);
    std::printf("TX_SECONDS: %.4f\n", tx_seconds);
    std::printf("TX_RTF: %.4f\n", tx_rtf);
    std::printf("TX_SPEED_FACTOR: %.2fx\n", tx_speed);
    std::printf("RX_SECONDS: %.4f\n", rx_seconds);
    std::printf("RX_RTF: %.4f\n", rx_rtf);
    std::printf("RX_SPEED_FACTOR: %.2fx\n", rx_speed);
    std::printf("TOTAL_PROC_SECONDS: %.4f\n", total_proc);
    std::printf("RTF: %.4f\n", rtf);
    std::printf("SPEED_FACTOR: %.2fx\n", speed_factor);
    std::printf("SYNC_LOCKED: %s\n", sync_locked ? "yes" : "no");
    std::printf("SCOPE_POINTS: %d\n", scope_pts);
    std::printf("IMPULSE_POINTS: %d\n", impulse_pts);
    std::printf("SNR_DB: %.2f\n", mean_snr);
    std::printf("FREQ_OFFSET_HZ: %.2f\n", freq_off);
    std::printf("DECODED_CALLSIGN: %s\n", decoded_callsign.empty() ? "(none)" : decoded_callsign.c_str());
    std::printf("DECODED_GRID: %s\n", decoded_grid.empty() ? "(none)" : decoded_grid.c_str());
    std::printf("DECODED_SPEECH_SAMPLES: %zu\n", total_decoded_speech);
    std::printf("RESULT: %s\n", pass ? "PASS" : "FAIL");

    return pass ? 0 : 1;
}
