#include "reporter_protocol.h"
#include "version.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace reporter;

static int g_failures = 0;

static void check(bool cond, const char* name) {
    if (cond) {
        std::printf("PASS: %s\n", name);
    } else {
        std::printf("FAIL: %s\n", name);
        ++g_failures;
    }
}

int main() {
    // 1. Callsign & Grid validation
    {
        check(is_valid_callsign("W1AW"), "callsign valid W1AW");
        check(is_valid_callsign("k5po/p"), "callsign valid lowercase with slash");
        check(is_valid_callsign("VE3/N4IP"), "callsign valid prefix slash");
        check(!is_valid_callsign(""), "callsign invalid empty");
        check(!is_valid_callsign("NOCALL"), "callsign invalid no digit");
        check(!is_valid_callsign("12345"), "callsign invalid no letter");
        check(!is_valid_callsign("/W1AW"), "callsign invalid leading slash");
        check(!is_valid_callsign("W1AW/"), "callsign invalid trailing slash");
        check(!is_valid_callsign("W1 AW"), "callsign invalid space");
        check(normalize_callsign(" k5po/m ") == "K5PO/M", "callsign normalized uppercase");

        check(is_valid_grid("FN31"), "grid valid 4-char");
        check(is_valid_grid("em26vl"), "grid valid 6-char lowercase");
        check(is_valid_grid("RR99XX"), "grid valid bounds");
        check(!is_valid_grid("FN3"), "grid invalid 3-char");
        check(!is_valid_grid("FN31V"), "grid invalid 5-char");
        check(!is_valid_grid("SZ31"), "grid invalid field > R");
        check(!is_valid_grid("FN31YZ"), "grid invalid subsquare > X");
        check(!is_valid_grid("FNAB"), "grid invalid non-digit square");
        check(normalize_grid("em26vl") == "EM26VL", "grid normalized uppercase");
    }

    // 2. Read-only CAT query strings
    {
        check(std::strcmp(kRigctldFreqQuery, "f\n") == 0, "rigctld freq query is read-only f\\n");
        check(std::strcmp(kRigctldModeQuery, "m\n") == 0, "rigctld mode query is read-only m\\n");
        check(std::strcmp(kSmartSdrFreqQuery, "FA;") == 0, "smartsdr freq query is read-only FA;");
        check(std::strcmp(kSmartSdrModeQuery, "MD;") == 0, "smartsdr mode query is read-only MD;");
    }

    // 3. CAT parsing & mode mapping (rigctld & SmartSDR)
    {
        int64_t freq = 0;
        check(parse_rigctld_freq("14236000\n", freq) && freq == 14236000, "rigctld parse freq");
        check(!parse_rigctld_freq("RPRT -1\n", freq), "rigctld reject RPRT error on freq");
        check(is_rigctld_rprt_error("RPRT -5\n"), "rigctld detect RPRT error");
        check(!is_rigctld_rprt_error("RPRT 0\n"), "rigctld RPRT 0 is not error");

        check(map_rigctld_mode("USB\n") == "USB", "rigctld mode USB");
        check(map_rigctld_mode("PKTUSB\n") == "USB", "rigctld mode PKTUSB");
        check(map_rigctld_mode("DIGU\n") == "USB", "rigctld mode DIGU");
        check(map_rigctld_mode("LSB\n") == "LSB", "rigctld mode LSB");
        check(map_rigctld_mode("PKTLSB\n") == "LSB", "rigctld mode PKTLSB");
        check(map_rigctld_mode("DIGL\n") == "LSB", "rigctld mode DIGL");
        check(map_rigctld_mode("FM\n").empty(), "rigctld mode FM -> empty");
        check(map_rigctld_mode("RPRT -1\n").empty(), "rigctld mode RPRT -> empty");

        check(parse_smartsdr_freq("FA00014236000;", freq) && freq == 14236000, "smartsdr parse FA freq");
        check(!parse_smartsdr_freq("FB00014236000;", freq), "smartsdr reject non-FA");
        check(map_smartsdr_mode("MD2;") == "USB", "smartsdr MD2 -> USB");
        check(map_smartsdr_mode("MD1;") == "LSB", "smartsdr MD1 -> LSB");
        check(map_smartsdr_mode("MD3;").empty(), "smartsdr MD3 (CW) -> empty");
        check(map_smartsdr_mode("ZZMD01;") == "USB", "smartsdr ZZMD01 -> USB");
        check(map_smartsdr_mode("ZZMD00;") == "LSB", "smartsdr ZZMD00 -> LSB");
        check(map_smartsdr_mode("ZZMD07;") == "USB", "smartsdr ZZMD07 (DIGU) -> USB");
        check(map_smartsdr_mode("ZZMD06;") == "LSB", "smartsdr ZZMD06 (DIGL) -> LSB");
        check(map_smartsdr_mode("DIGU") == "USB", "smartsdr text DIGU -> USB");
        check(map_smartsdr_mode("DIGL") == "LSB", "smartsdr text DIGL -> LSB");
    }

    // 4. JSON escaping & message_update framing
    {
        std::string tricky = "Hi \"all\" \\ test\nline2\t\x01 \xC3\xA9";
        std::string pkt = build_message_update_packet(tricky);
        check(pkt.find("42[\"message_update\",{\"message\":\"") == 0, "message_update prefix");
        check(pkt.find("\\\"all\\\"") != std::string::npos, "json escape quotes");
        check(pkt.find("\\\\ test") != std::string::npos, "json escape backslash");
        check(pkt.find("\\nline2\\t\\u0001") != std::string::npos, "json escape control chars");
        check(pkt.find("\xC3\xA9") != std::string::npos, "json preserve UTF-8");

        std::string long_msg(150, 'A');
        std::string long_pkt = build_message_update_packet(long_msg);
        std::string expected_100(100, 'A');
        check(long_pkt == "42[\"message_update\",{\"message\":\"" + expected_100 + "\"}]",
              "message_update truncated to 100 chars");
    }

    // 5. Socket.IO handshake, initial freq_change + tx_report, and Engine.IO ping/pong
    {
        ReporterProtocol proto;
        StationState st;
        st.freq_hz = 14236000;
        st.sideband = "USB";
        st.transmitting = false;
        st.status_message = "CQ Mondrian";

        proto.on_transport_open("k5po", "em26", MONDRIAN_APP_VERSION, 10.0);
        std::vector<std::string> out;

        // Server Engine.IO open
        proto.on_incoming_frame("0{\"sid\":\"abc\",\"pingInterval\":25000}", st, 10.1, out);
        check(out.size() == 1, "signon sent on Engine.IO open");
        check(out[0].find("40{\"role\":\"report_wo\",\"callsign\":\"K5PO\",\"grid_square\":\"EM26\"") == 0,
              "signon callsign/grid uppercase");
        check(out[0].find(std::string("\"version\":\"Mondrian Windows ") + MONDRIAN_APP_VERSION + "\"") != std::string::npos,
              "signon includes MONDRIAN_APP_VERSION");
        check(out[0].find("\"rx_only\":false,\"os\":\"windows\",\"protocol_version\":2") != std::string::npos,
              "signon has rx_only/os/protocol_version");

        // Engine.IO ping "2" -> "3" and "2probe" -> "3probe"
        out.clear();
        proto.on_incoming_frame("2", st, 10.2, out);
        check(out.size() == 1 && out[0] == "3", "Engine.IO ping 2 -> pong 3");
        out.clear();
        proto.on_incoming_frame("2probe", st, 10.3, out);
        check(out.size() == 1 && out[0] == "3probe", "Engine.IO ping with payload");

        // Socket.IO connect ack + connection_successful
        out.clear();
        proto.on_incoming_frame("40{\"sid\":\"ns1\"}", st, 10.4, out);
        check(out.empty(), "wait for connection_successful before reports");

        proto.on_incoming_frame("42[\"connection_successful\"]", st, 10.5, out);
        check(proto.state() == ProtocolState::Connected, "state Connected after connection_successful");
        check(out.size() == 3, "initial freq_change + tx_report + message_update sent");
        check(out[0] == "42[\"freq_change\",{\"freq\":14236000,\"sideband\":\"USB\"}]",
              "initial freq_change immediately on sign-on");
        check(out[1] == "42[\"tx_report\",{\"mode\":\"MONDRIAN1\",\"transmitting\":false}]",
              "initial tx_report false right after freq_change");
        check(out[2] == "42[\"message_update\",{\"message\":\"CQ Mondrian\"}]",
              "initial non-empty message_update sent");

        // 6. freq_change ~1 s debounce
        out.clear();
        st.freq_hz = 7197000;
        proto.tick(st, 11.0, out);
        check(out.empty(), "freq_change debounced at t=0.0s");
        proto.tick(st, 11.8, out);
        check(out.empty(), "freq_change still debounced at t=0.8s");
        proto.tick(st, 12.1, out);
        check(out.size() == 1 && out[0] == "42[\"freq_change\",{\"freq\":7197000,\"sideband\":\"USB\"}]",
              "freq_change emitted after >=1.0s steady");

        // 7. tx_report transitions + 2.0s post-TX rx_report suppression
        out.clear();
        st.transmitting = true;
        st.rx_sync = true;
        st.rx_snr_db = 8.5f;
        proto.tick(st, 13.0, out);
        check(out.size() == 1 && out[0] == "42[\"tx_report\",{\"mode\":\"MONDRIAN1\",\"transmitting\":true}]",
              "tx_report true on key, no rx_report while TX");

        out.clear();
        st.transmitting = false;
        proto.tick(st, 14.0, out);
        check(out.size() == 1 && out[0] == "42[\"tx_report\",{\"mode\":\"MONDRIAN1\",\"transmitting\":false}]",
              "tx_report false on unkey, rx_report suppressed at 0.0s post-TX");

        out.clear();
        proto.tick(st, 15.5, out);
        check(out.empty(), "rx_report still suppressed at 1.5s post-TX");

        out.clear();
        proto.tick(st, 16.05, out);
        check(out.size() == 1 && out[0] == "42[\"rx_report\",{\"callsign\":\"\",\"mode\":\"MONDRIAN1\",\"snr\":8.5}]",
              "rx_report resumes at >=2.0s post-TX");

        // 8. Fresh-lock callsign reset logic
        out.clear();
        // Unlock
        st.rx_sync = false;
        st.rx_callsign = "W1AW"; // stale callsign remains in mondrian_rx_status
        proto.tick(st, 17.0, out);
        check(out.empty(), "no rx_report when unlocked");

        // Lock begins with stale "W1AW" still in status
        st.rx_sync = true;
        st.rx_snr_db = 6.5f;
        proto.tick(st, 18.1, out);
        check(out.size() == 1 && out[0] == "42[\"rx_report\",{\"callsign\":\"\",\"mode\":\"MONDRIAN1\",\"snr\":6.5}]",
              "fresh-lock sends empty callsign while stale W1AW unchanged");

        // Now receiver decodes new callsign "K1ABC"
        out.clear();
        st.rx_callsign = "K1ABC";
        st.rx_snr_db = 7.0f;
        proto.tick(st, 19.2, out);
        check(out.size() == 1 && out[0] == "42[\"rx_report\",{\"callsign\":\"K1ABC\",\"mode\":\"MONDRIAN1\",\"snr\":7.0}]",
              "fresh-lock sends K1ABC once callsign changed since lock began");

        // Unlock and relock with "K1ABC" still stale -> must reset to "" again
        out.clear();
        st.rx_sync = false;
        proto.tick(st, 20.0, out);
        st.rx_sync = true;
        proto.tick(st, 21.1, out);
        check(out.size() == 1 && out[0] == "42[\"rx_report\",{\"callsign\":\"\",\"mode\":\"MONDRIAN1\",\"snr\":7.0}]",
              "subsequent lock resets callsign to empty until fresh decode");
    }

    // 9. Refusal handling (44{...}) and backoff
    {
        ReporterProtocol proto;
        StationState st;
        std::vector<std::string> out;
        proto.on_transport_open("W1AW", "FN31", MONDRIAN_APP_VERSION, 100.0);
        proto.on_incoming_frame("0{\"sid\":\"x\"}", st, 100.1, out);
        out.clear();
        proto.on_incoming_frame("44{\"message\":\"Invalid callsign\"}", st, 100.2, out);
        check(proto.state() == ProtocolState::Refused, "44 transitions to Refused");
        check(proto.refusal_reason() == "Invalid callsign", "44 extracts refusal reason");
        proto.on_transport_closed();
        check(proto.state() == ProtocolState::Refused, "stays Refused after close (no tight reconnect loop)");
        proto.clear_refusal();
        check(proto.state() == ProtocolState::Disconnected, "clear_refusal allows reconnect on operator change");

        check(ReporterProtocol::next_backoff_sec(0) == 5.0, "backoff 0 = 5s");
        check(ReporterProtocol::next_backoff_sec(1) == 10.0, "backoff 1 = 10s");
        check(ReporterProtocol::next_backoff_sec(2) == 20.0, "backoff 2 = 20s");
        check(ReporterProtocol::next_backoff_sec(3) == 40.0, "backoff 3 = 40s");
        check(ReporterProtocol::next_backoff_sec(4) == 60.0, "backoff 4 = 60s cap");
        check(ReporterProtocol::next_backoff_sec(10) == 60.0, "backoff 10 = 60s cap");
    }

    if (g_failures == 0) {
        std::printf("RESULT: PASS\n");
        return 0;
    } else {
        std::printf("RESULT: FAIL (%d failures)\n", g_failures);
        return 1;
    }
}
