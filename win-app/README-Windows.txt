Mondrian for Windows (Portable) v1.3
====================================

1. What This Zip Contains
-------------------------
This portable archive contains everything needed to run Mondrian on 64-bit
Windows 10/11 without an installer:
  - Mondrian.exe            : Windows desktop transceiver app (statically linked)
  - weights\mondrian.bin    : Full neural vocoder weights
  - weights\mondrian_lite.bin : Lite neural vocoder weights (lower CPU usage)
  - LICENSE                 : Mondrian MIT License
  - README-Windows.txt      : This file

To run:
  1. Unzip the entire folder anywhere you have write access (e.g. Desktop or
     Documents).
  2. Double-click Mondrian.exe.
  3. No installer is required and nothing is written to the Windows Registry.

Settings Storage:
  - By default, settings are stored in %APPDATA%\Mondrian\settings.json so they
    persist across upgrades, with a backup mirror copy written to settings.json
    next to Mondrian.exe whenever the app folder is writable.
  - If an existing settings.json is present next to Mondrian.exe on first run
    (before %APPDATA%\Mondrian\settings.json exists), it is automatically
    imported.
  - To run in true portable mode (never reading or writing %APPDATA%), place an
    empty file named portable.txt next to Mondrian.exe. Settings will then stay
    strictly in settings.json next to Mondrian.exe.


2. Audio Device Setup (4 Independent Channels)
----------------------------------------------
Mondrian uses four independent WASAPI audio streams:
  - Operator Mic In (16 kHz)      : Your headset or desktop microphone
  - Operator Speaker Out (16 kHz) : Your headphones or PC speakers
  - Radio RX In (8 kHz)           : Audio coming FROM your transceiver
  - Radio TX Out (8 kHz)          : Modem audio going TO your transceiver

Select your devices in the left panel and click "Start Audio".
On first launch (when a device slot is not yet saved in settings.json),
Mondrian automatically picks smart defaults for FlexRadio DAX systems:
  - Radio RX In prefers a "DAX ... RX 1" capture device.
  - Radio TX Out prefers a "DAX ... TX" playback device.
  - Operator Mic In / Speaker Out avoid DAX devices if the Windows default
    device is a DAX device, choosing the first non-DAX device instead.


3. Setup Guide
--------------
Local Loopback check (test without a radio):
  Pick Operator Mic In and Operator Speaker Out (headphones), enter Callsign
  + 4-character Grid, enable Local Loopback, click Start Audio, hold Spacebar
  and speak to verify mic level, decode and voice playback.

1. FlexRadio (SmartSDR / AetherSDR):
  - Turn Local Loopback off. Radio RX In = DAX RX 1, Radio TX Out = DAX TX.
    Keep DAX.exe running.
  - Mode DIGU (or USB), filter at least 2.4 kHz wide (recommended
    100-2800 Hz or 100-3100 Hz).
  - Speech Processor / Compander / TX EQ: OFF.
  - Turn DAX ON in the TX profile; save as a dedicated "Mondrian" TX profile.
  - PTT, Spacebar / UI PTT: SmartSDR users select SmartSDR CAT TCP
    (127.0.0.1:5002, matching Slice A's CAT TCP port) or a SmartSDR CAT
    virtual COM RTS/DTR port. AetherSDR users select Hamlib rigctld TCP
    (127.0.0.1:4532).
  - Optional hardware footswitch / external PTT: enable Follow Radio PTT
    (Footswitch) so keying via the radio's RCA PTT jack, hand mic, or Maestro
    switches Mondrian into TX (status shows [TX - EXT]).
  - Adjust TX Drive (dB) so the Flex ALC meter stays at 0 dB. Start at low RF
    power into a dummy load.

2. Icom USB Rigs (IC-7300 / IC-7300MK2 / IC-705 / IC-7610):
  - Mode & Filter: USB-D, FIL1 = 3.0 kHz (>= 2.4 kHz), PROC / NB / NR / NOTCH
    OFF.
  - Menu (SET -> Connectors): MOD Input -> DATA MOD = USB (or LAN on
    IC-7300MK2 over Icom Network); MOD Input -> USB MOD Level = 50% (starting
    point); USB AF/IF Output -> Output Select = AF, AF Output Level = 25-50%
    (target -20 to -15 dBFS on Radio RX); USB Serial Function / USB (B)
    Function (MK2) = CI-V; CI-V -> CI-V Baud Rate = 19200 or 115200 (avoid
    Auto), CI-V USB Echo Back = ON.
  - Audio: Radio RX/TX = USB Audio CODEC.
  - PTT: SET -> Connectors -> USB SEND = RTS (or DTR) and pick Serial COM
    RTS/DTR in Mondrian, or Hamlib rigctld TCP (supports Follow Radio PTT).
    Trim TX Drive + USB MOD Level for 0 dB ALC.
  - Default CI-V Addresses:
      IC-7300: 94h | IC-7300MK2: B6h | IC-705: A4h | IC-7610: 98h

3. Yaesu Modern SDRs (FT-710 / FT-DX10 / FT-DX101):
  - Driver & Ports: Install Yaesu Silicon Labs CP210x driver -> creates
    Enhanced COM (CAT), Standard COM (PTT), and USB Audio Device.
  - Mode: DATA-U (or front-panel PRESET).
  - Menu (FUNC -> RADIO SETTING -> MODE PSK/DATA): TX BPF SEL = 50-3050 Hz
    (or 100-2900 Hz); MOD SOURCE = USB (or AUTO); USB MOD GAIN = 50 (starting
    point); RPTT SELECT = RTS. (FUNC -> OPERATION SETTING -> GENERAL ->
    CAT-1 RATE = 38400 bps default.)
  - Audio: Radio RX/TX = USB Audio Device.
  - PTT: Serial COM RTS on the Standard COM port (zero extra software), or
    Hamlib rigctld TCP on Enhanced COM (38400 bps). Trim TX Drive + USB MOD
    GAIN for 0 dB ALC.

4. Yaesu FT-DX3000 / FT-DX5000:
  FT-DX3000 (built-in USB):
  - Driver & Ports: Install Yaesu's Silicon Labs CP210x USB driver first.
    Connecting USB creates two virtual COM ports (Enhanced COM for CAT,
    Standard COM for PTT) plus USB Audio CODEC in Windows.
  - Radio Mode: Set the FT-DX3000 to DATA-USB (keeps normal SSB voice settings
    untouched). Set front-panel WIDTH >= 2.4 kHz (3.0 kHz recommended).
  - FT-DX3000 Menu Settings:
      * 037 CAT SELECT = USB
      * 038 CAT RATE = 38400 bps
      * 040 CAT RTS = DISABLE (when using CAT/rigctld)
      * 067 DATA MODE = OTHERS
      * 069 OTHER DISP (SSB) = 1500 Hz and 070 OTHER SHIFT (SSB) = 1500 Hz
        (keep 069 and 070 matched so TX and RX stay on the same frequency)
      * 071 DATA LCUT FREQ = OFF (or 100 Hz) and 073 DATA HCUT FREQ = OFF
        (or 3000+ Hz)
      * 075 DATA IN SELECT = USB
      * 076 DATA MIC GAIN = start around 30-50
      * 077 DATA OUT LEVEL = adjust for roughly -20 to -15 dBFS on Mondrian's
        Radio RX meter
  - Mondrian Audio: Operator Mic / Speaker = PC mic & headphones; Radio RX In /
    Radio TX Out = USB Audio CODEC.
  - PTT Options:
      * Hamlib rigctld TCP (recommended, supports Follow Radio PTT): run
        rigctld -m 1037 -r <Enhanced COM> -s 38400 and connect Mondrian to
        127.0.0.1:4532.
      * Serial COM RTS/DTR (no extra software): select the FT-DX3000 Standard
        COM port with RTS.
      * Manual / VOX: select None / Manual if using rig DATA VOX or manual PTT.
  - TX Level / ALC: Start at low RF power into a dummy load and trim Mondrian's
    TX Drive (dB) and menu 076 so the FT-DX3000 ALC meter stays at 0 dB.

  FT-DX5000 (external SCU-17 / rear PKT):
  - Interface: No built-in USB soundcard - connect an external USB audio/CAT
    interface (Yaesu SCU-17, Digirig, SignaLink, microHAM) to the rear
    PKT/DATA DIN jack + rear RS-232C CAT port.
  - Mode & Filter: USB (recommended over PKT-U to avoid PKT RX bandwidth
    limits; set width >= 2.4 kHz, 2.8-3.0 kHz ideal, Processor/EQ OFF). If
    using PKT-U, set 083 PKT LCUT = OFF, 085 PKT HCUT = OFF, and match
    087 PKT DISP / 088 PKT SHIFT.
  - Menu Settings: 032 CAT RATE = 38400; 069 DATA IN SELECT = DATA;
    070 DATA TX GAIN = start 30-50; 072 DATA OUT LEVEL = adjust for -20 to
    -15 dBFS in Mondrian; 103 A3J MIC SEL = DATA (when running in plain USB
    via rear DATA; return to FRONT for voice mic).
  - PTT: Interface Standard COM RTS (separate from CAT COM), or Hamlib
    rigctld TCP on the CAT COM port, or None / Manual with DATA VOX (073/074).
    Trim TX Drive for 0 dB ALC.

5. Yaesu FT-991A / FT-891:
  FT-991A (3-digit menus):
  - Single USB cable (CP210x driver -> Enhanced COM + Standard COM + USB Audio
    CODEC). Mode DATA-USB, width >= 2.4 kHz.
  - Menus: 031 CAT RATE = 38400, 033 CAT RTS = DISABLE, 062 DATA MODE = OTHERS,
    064/065 OTHER DISP/SHIFT = 1500 Hz, 066/068 DATA LCUT/HCUT = OFF,
    070 DATA IN SELECT = REAR, 071 DATA PTT SELECT = RTS,
    072 DATA PORT SELECT = USB, 073 DATA OUT LEVEL = 20-50.
  - PTT: Standard COM RTS or rigctld on Enhanced COM. Trim for 0 dB ALC.

  FT-891 (05-06 / 08-xx menus):
  - External audio/PTT interface (Digirig, SignaLink, SCU-17) on rear DATA
    jack + USB CAT. Mode DATA, width >= 2.4 kHz.
  - Menus: 05-06 CAT RATE = 38400, 08-01 DATA MODE = OTHERS,
    08-03/08-04 OTHERS DISP/SHIFT = 1500 Hz, 08-11 DATA OUT LEVEL = 50,
    08-12 DAT BFO = USB.
  - PTT: Interface COM RTS/DTR, rigctld, or VOX. Trim for 0 dB ALC.

6. Kenwood USB Rigs (TS-590S / TS-590SG / TS-890S):
  - Install CP210x driver BEFORE plugging USB. Mode USB (3.4 kHz max) or
    USB-DATA (2.5 kHz max), PROC/EQ OFF.
  - TS-590SG menus: 68 baud (115200 or 19200), 69 = USB (audio input),
    70 = REAR, 71/72 USB audio levels 1-4 (on TS-590S: 63 = USB, 64/65 levels;
    on TS-890S: USB Audio input/output in Data settings).
  - PTT: rigctld CAT PTT or DATA VOX (76). Trim for minimal/0 ALC.

7. Elecraft (K3 / K3S / K4):
  - Mode DATA, sub-mode DATA A, width >= 2.4 kHz.
  - K3/K3S: MIC SEL = LINE IN, CONFIG: PTT-KEY = RTS-OFF (or DTR-OFF),
    LINE OUT ~010.
  - K4: USB-B USB AUDIO CODEC + TX -> Line IN = Sound Card, COM RTS or rigctld.
  - Elecraft ALC note: In DATA A, Elecraft's meter shows drive level - adjust
    for 4 solid bars with the 5th flickering (normal for Elecraft, not
    overdrive).

8. Xiegu (G90 / X6100):
  - Mode U-D (digital USB), filter >= 2.4 kHz.
  - X6100 uses built-in USB audio + CI-V (A4h @ 19200); G90 uses Digirig/CE-19
    on rear ACC + CI-V (19200).
  - PTT: rigctld or COM RTS/DTR. Trim TX Drive for 0 dB ALC.

9. Other / Generic SSB Radio:
  - Radio RX In / Radio TX Out = the soundcard / interface audio device.
  - Mode USB / DATA-U, filter at least 2.4 kHz wide, processor and EQ off.
  - PTT Control: Hamlib rigctld TCP, Serial COM RTS/DTR, or None / Manual
    (VOX).
  - Adjust TX Drive (dB) for 0 dB ALC.


4. Generic HF Radio Setup (USB Audio Codec)
-------------------------------------------
  - Operator Mic In      : Your PC microphone / headset
  - Operator Speaker Out : Your PC speakers / headphones
  - Radio RX In          : Your radio's USB Audio Codec (Capture)
  - Radio TX Out         : Your radio's USB Audio Codec (Playback)
  - PTT Control          :
      * Hamlib rigctld TCP : Default 127.0.0.1:4532
      * Serial COM RTS/DTR : Select your radio's CAT/PTT COM port, choose
                             RTS or DTR, and check Invert if needed.
      * None / Manual      : Use with radio VOX or manual keying.
  - Radio Mode           : USB / DATA-U, filter >= 2.4 kHz, speech processor,
                           EQ, NR, and NB turned OFF. Adjust TX Drive so ALC
                           does not move.


5. Local Loopback Test (No Radio Required)
------------------------------------------
You can test Mondrian end-to-end using only your PC mic and headphones:
  1. Select your Operator Mic and Operator Speaker (or leave as Default).
  2. Click "Start Audio".
  3. Check "Local Loopback".
  4. Hold the PTT button (or hold Spacebar) and speak into your mic.
  5. Your voice is encoded to 8 kHz modem audio, fed directly into the
     receiver (without keying PTT or sending to Radio TX), and played back
     through your speaker with live waterfall, constellation, carrier SNR,
     and impulse displays.


6. Finding Activity
-------------------
  - Live Map : Check Pieter N4IP's live map, "HF Digital Voice Reporter"
    (https://hamdv.rfcake.com), to see who is on Mondrian, Escher, NORA, and
    FreeDV right now and on what frequency.
  - Opt-in Reporting : Check "Report to hamdv.rfcake.com" in the left panel
    (off by default) to report your station to the public map (shows your
    callsign, grid, frequency, and heard stations). Requires a valid callsign
    and 4- or 6-character grid, and only connects while Hamlib rigctld or
    SmartSDR CAT is connected, audio is running, and Local Loopback is off.
  - Sideband : Use USB on all HF bands (per Mondrian's waveform spec, matching
    FreeDV RADEV2).
  - Common US / Region 2 HF digital voice watering holes (USB, +/- QRM):
      * 3.850 MHz
      * 7.177 / 7.197 MHz
      * 14.236 MHz
      * 28.330 MHz
  - Notes    : These are shared HF DV calling frequencies (there are no
    official Mondrian-only frequencies yet). Stay off 60m in the US (Part 97
    restricts 60m phone to J3E).


7. Operating Tips
-----------------
  - Spacebar PTT : Hold Spacebar to transmit (automatically disabled while
    typing in Callsign, Grid, or other text boxes).
  - Follow Radio PTT (Footswitch) : Available for Hamlib rigctld and SmartSDR
    CAT TCP backends. When enabled (with audio running and Local Loopback off),
    Mondrian polls the radio's live PTT state on a separate TCP connection and
    automatically encodes/transmits when you key the radio via footswitch or
    front-panel PTT (showing "[TX - EXT]" in the status bar), without sending
    key/unkey commands back to the radio.
  - Grid Square  : 6-character Maidenhead grids (e.g. EM26VL) are accepted and
    automatically shortened to 4 characters (EM26) for the on-air station ID
    while preserving your full text in settings.json.
  - TX Timeout   : Hard safety watchdog (default 180 seconds, configurable)
    that forces end-of-transmission and unkeys PTT.
  - RX Recording : Check "Record RX Speech" to save decoded 16 kHz mono
    16-bit PCM WAV files (Mondrian-RX-YYYYMMDD-HHMMSS.wav) to your chosen
    folder (defaults to Downloads).
  - Heard Log    : Decoded stations are logged automatically and can be
    exported to CSV.


8. License & Attributions
-------------------------
Mondrian is licensed under the MIT License:
  Copyright (c) 2026 Pieter Ibelings
See the included LICENSE file (or Help -> About / Licenses in the app) for the
full license text.

Third-party libraries statically linked into Mondrian.exe:
  - GLFW (zlib/libpng license)
  - Dear ImGui (MIT license)
  - miniaudio (MIT-0 / Public Domain)

App icon: official Mondrian icon by Pieter Ibelings (N4IP),
https://github.com/ibelinp/mondrian-vocoder-demo (icon.png).
