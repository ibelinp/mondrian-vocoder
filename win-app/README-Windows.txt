Mondrian for Windows (Portable)
===============================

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
     Your settings are saved in settings.json next to Mondrian.exe.


2. Audio Device Setup (4 Independent Channels)
----------------------------------------------
Mondrian uses four independent WASAPI audio streams:
  - Operator Mic In (16 kHz)      : Your headset or desktop microphone
  - Operator Speaker Out (16 kHz) : Your headphones or PC speakers
  - Radio RX In (8 kHz)           : Audio coming FROM your transceiver
  - Radio TX Out (8 kHz)          : Modem audio going TO your transceiver

Select your devices in the left panel and click "Start Audio".


3. FlexRadio Setup (SmartSDR DAX + CAT)
---------------------------------------
  - Operator Mic In      : Your PC microphone / headset
  - Operator Speaker Out : Your PC speakers / headphones
  - Radio RX In          : DAX Audio RX 1
  - Radio TX Out         : DAX Audio TX
  - PTT Control          : SmartSDR CAT TCP, Host 127.0.0.1, Port 5002
  - Radio Mode           : USB or DIGU (filter at least 2.4 kHz wide,
                           e.g. 300-2700 Hz)
  - Important            : Turn OFF speech processor, TX/RX EQ, noise
                           reduction (NR), noise blanker (NB), and notch.
  - TX Drive             : Adjust the TX Drive slider (dB) while transmitting
                           so that FlexRadio ALC stays at 0 dB.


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


6. Operating Tips
-----------------
  - Spacebar PTT : Hold Spacebar to transmit (automatically disabled while
    typing in Callsign, Grid, or other text boxes).
  - TX Timeout   : Hard safety watchdog (default 180 seconds, configurable)
    that forces end-of-transmission and unkeys PTT.
  - RX Recording : Check "Record RX Speech" to save decoded 16 kHz mono
    16-bit PCM WAV files (Mondrian-RX-YYYYMMDD-HHMMSS.wav) to your chosen
    folder (defaults to Downloads).
  - Heard Log    : Decoded stations are logged automatically and can be
    exported to CSV.


7. License & Attributions
-------------------------
Mondrian is licensed under the MIT License:
  Copyright (c) 2026 Pieter Ibelings
See the included LICENSE file (or Help -> About / Licenses in the app) for the
full license text.

Third-party libraries statically linked into Mondrian.exe:
  - GLFW (zlib/libpng license)
  - Dear ImGui (MIT license)
  - miniaudio (MIT-0 / Public Domain)
