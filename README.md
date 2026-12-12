# G25 S3 Pedal Controller

<p align="center">
<img width="1200" alt="Web UI — Calibrate &amp; Tune" src="docs/screenshots/webui-tuning-v2.png" />
</p>

<p align="center">
<img width="1200" alt="Web UI — Profiles &amp; Firmware" src="docs/screenshots/webui-device-v2.png" />
</p>

<p align="center">
<img width="470" alt="G25 pedals wired to the controller" src="https://github.com/user-attachments/assets/4f3992d7-f7ac-43d9-b6e1-bf7186fe9088" />
<img width="595" alt="3D printed pedal housing" src="https://github.com/user-attachments/assets/06aa892e-f1c2-439f-9f6a-fa150e62a83e" />
<img width="595" alt="3D printed pedal housing, rear" src="https://github.com/user-attachments/assets/0b2446cd-74ad-4ed7-947c-3331dbdc2633" />
</p>

A modern ESP32-S3 based USB game controller for Logitech G25 pedals featuring web-based configuration, custom response curves, and profile management.

## ✨ Features

- **USB HID Game Controller** - Works as a native joystick with 3 axes (Gas/Brake/Clutch) with full 12-bit (0-4095) resolution
- **Atomic USB Reports** - All axes bundled in single synchronized USB HID reports with zero inter-axis skew
- **Dedicated Dual-Core Processing** - Sensor loop pinned to Core 0 at high priority for uninterrupted 1000Hz polling
- **Web-Based Configuration** - Modern, responsive interface accessible via WiFi
- **100% Offline Capable** - Self-contained Chart.js bundled in LittleFS for reliable AP-mode tuning without internet
- **mDNS Hostname** - Reach the UI at `http://g25-s3-pedals.local/` instead of hunting for a changing IP
- **Wireless OTA Updates** - Flash new firmware or filesystem images directly from your browser or PlatformIO, protected by a password
- **NVS Storage** - Active calibration and device profiles live in Non-Volatile Storage, so updating the Web UI never wipes your setup
- **Auto Calibration** - Press Start, work all three pedals through their travel, press Stop; min/max write themselves
- **Real-Time Monitoring** - Live pedal position visualization with raw and processed values
- **Live Configuration** - All settings (deadzones, curves, smoothing) are applied instantly in RAM via mutex
- **Custom Response Curves** - 11-point adjustable curves with visual editor
- **Pre-Curve Signal Filtering** - Exponential moving average filter applied before non-linear curves to eliminate noise amplification
- **Curve Presets** - Linear, Progressive, S-Shape, and Aggressive profiles, applied live
- **Custom Curve Slots** - Save up to 4 custom curves per pedal, stored in NVS
- **Profile Management** - Save/load complete configurations with device storage
- **Profile Import/Export** - Backup configurations to PC as JSON files
- **Advanced Calibration** - Min/max calibration, deadzone control, axis inversion
- **Auto-Zero Drift Compensation** - Optional per-pedal rest baseline tracking to prevent pedal drag from thermal or spring drift
- **Smoothing & Limiting** - Configurable output smoothing and ceiling adjustments
- **WiFiManager with Offline Guard** - Easy captive portal setup with automatic timeout so pedals boot offline immediately
- **WebSocket Live Data** - 20Hz real-time pedal data streaming with zero heap allocation

## 🛠️ Hardware Requirements

### ESP32-S3 Board
- **Board**: ESP32-S3-DevKitC-1 (or compatible)
- **Flash**: 8MB minimum (N8 or N16 variants) with the included custom partition table
- **PSRAM**: Optional (not required for this project)
- **USB**: Native USB support required

### Hall Effect Sensors
- **Type**: **Analog** hall effect sensors with a linear output — SS49E, SS495A, Honeywell 49E or similar
- **Do not use**: A3144, US5881 and other `-44` style parts. They are digital switches (open collector, on/off), not analog sensors, and cannot report pedal travel
- **Quantity**: 3 sensors (one per pedal)
- **Output**: Analog voltage output (0-3.3V)

The G25 pedals already contain analog hall sensors, so in most builds you reuse the originals and only add the ESP32-S3.

### Wiring
Connect the hall sensors to the following GPIO pins:

| Pedal   | GPIO Pin | Color Code (Typical) |
|---------|----------|----------------------|
| Throttle| GPIO 4   | Green                |
| Brake   | GPIO 5   | Red                  |
| Clutch  | GPIO 6   | Blue                 |

**Power Supply:**
- Sensor VCC → 3.3V
- Sensor GND → GND
- Sensor OUT → GPIO pins above

## 📋 Software Requirements

### PlatformIO
This project uses PlatformIO for building and uploading firmware.

**Install PlatformIO:**
```bash
# VS Code Extension (recommended)
# Install PlatformIO IDE extension from VS Code marketplace

# Or CLI
pip install platformio
```

### Dependencies
All dependencies are managed automatically via `platformio.ini`:
- ArduinoJson 6.21.3
- WebSockets 2.4.1
- WiFiManager 2.0.17
- Joystick_ESP32S2 0.9.4

## 🚀 Installation

### 1. Clone Repository
```bash
git clone https://github.com/siklosi/G25-S3-Pedal-Controller.git
cd G25-S3-Pedal-Controller
```

### 2. Upload Filesystem (Web Interface)
```bash
# Upload LittleFS filesystem containing the web interface
pio run --target uploadfs
```

### 3. Build and Upload Firmware
```bash
# Build and upload firmware
pio run --target upload
```

### 4. Monitor Serial Output
```bash
# View serial output for debugging
pio device monitor
```

## 📡 WiFi Setup

### First-Time Setup
1. **Power on the ESP32-S3** - It creates a WiFi access point
2. **Connect to the AP** - Network name: `G25_S3_Pedals`
3. **Configure WiFi** - Your device should open a captive portal automatically
   - If not, navigate to `192.168.4.1`
4. **Enter credentials** - Select your WiFi network and enter its password
5. **Connect** - The device restarts and joins your network

Wi-Fi credentials are stored by WiFiManager in NVS, so they survive every firmware and filesystem update.

### Reaching the Web Interface

**Use the hostname — it never changes:**
```
http://g25-s3-pedals.local/
```

The device advertises itself over mDNS (`_http._tcp` on port 80 and `_ws._tcp` on port 81), so the name keeps working even when the router hands out a different IP.

If mDNS does not resolve on your network (some routers block multicast, and Windows may need Bonjour), fall back to the IP:
```bash
# Serial monitor after boot:
WiFi Connected!
IP: 192.168.1.xxx
```
Or check your router's DHCP client list for `g25-s3-pedals`.

## 🎮 Usage

### Accessing Web Interface

1. Open `http://g25-s3-pedals.local/`
2. You should see the G25 S3 configuration interface
3. The WebSocket indicator should read **Live 20 Hz** (green)

### Auto Calibration (recommended)

This is the fastest way to get a usable pedal, and it also copes with sensors mounted the "wrong" way round:

1. **Take your feet off the pedals**
2. Click **Auto-calibrate** — the button turns into **Stop & apply** and the device starts tracking
3. **Press throttle, brake and clutch a few times, all the way down**
4. Click **Stop & apply**

Min and max are written from what was actually seen and saved to NVS immediately. A pedal that moved less than ~1200 ADC counts (about 30% of the range) is left untouched, so a disconnected or floating sensor cannot calibrate itself to noise.

Rest position is inferred from where each pedal was sitting when you pressed Start, so a reversed sensor is handled without touching the invert checkbox.

### Manual Calibration

1. **Release the pedal** completely
2. Click **Set 0%** for that pedal (captures the current resting reading)
3. **Press the pedal fully**
4. Click **Set 100%**
5. **IMPORTANT:** Click **Save to Flash** in the top bar to make it permanent. Live edits stay in RAM only.

### Advanced Options
- **Inverted** - Reverse pedal direction if the sensor is mounted backwards
- **Deadzones** - Set start/end deadzones to eliminate jitter
  - *Start*: Adds margin to Min value (ignores initial press)
  - *End*: Subtracts margin from Max value (reaches 100% earlier)
- **Smoothing** - Apply exponential smoothing (0-95%)
- **Output Limit** - Cap maximum output (useful for brake pedal)
- **Auto-Zero Drift Compensation** - Enable/disable automatic rest baseline tracking (within ±80 ADC counts) to prevent phantom pedal drag without increasing deadzones

### Response Curves

#### Curve Editor
- Click directly on the chart to adjust curve points
- 11 adjustable points from 0% to 100% input
- Real-time preview with a live pedal position indicator that follows the curve

Presets (Linear, Progressive, S-Shape, Aggressive) apply to the controller immediately — you can feel the change in-game without saving anything.

#### Custom Curves
1. Adjust the curve to your preference
2. **Either** click **Save to slot** and then pick a slot, **or** **Shift + Click** a slot button (desktop)
3. Click a slot button (without Shift) to load it back

Saving a slot writes it to NVS, so it survives a reboot. Four slots per pedal, shared across all three pedals.

### Profile Management

#### Device Profiles (stored in NVS)
- **Save** - Enter a name and click **Save Profile**
- **Load** - Select a profile and click **Load Selected** (it also becomes the active config)
- **Delete** - Select a profile and click **Delete**

Profiles include the active pedal settings *and* the four custom curve slots. Up to 16 profiles fit alongside the active config in the 20 KB NVS partition.

#### PC Backup/Restore
- **Export JSON** - Download the current configuration as a JSON file
- **Import JSON** - Upload a previously exported configuration

### Testing in Games

1. **Windows**: The device appears as "Custom Sim - G25 S3 Pedals"
2. **Check Device Manager** → Human Interface Devices
3. **Test in Game Controller Settings**:
   - Search for "Set up USB game controllers"
4. **Verify axes**:
   - X-Axis: Throttle
   - Y-Axis: Brake
   - Z-Axis: Clutch

## 🔧 Configuration Details

### Curve Format
Curves are stored as 11-point arrays representing output values (0-100%) at input positions (0%, 10%, 20%...100%).

Example linear curve:
```json
[0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100]
```

Example progressive curve:
```json
[0, 1, 4, 9, 16, 25, 36, 49, 64, 81, 100]
```

### Configuration Structure
```json
{
  "gas": {
    "min": 0,
    "max": 4085,
    "dzStart": 0,
    "dzEnd": 0,
    "inverted": false,
    "smooth": 10,
    "ceil": 100,
    "autoZero": false,
    "curve": [0, 10, 20, 30, 40, 50, 60, 70, 80, 90, 100]
  },
  "brake": { ... },
  "clutch": { ... },
  "customs": [
    [0, 10, 20, "..."],  // Custom slot 1
    [0, 5, 15, "..."],   // Custom slot 2
    [0, 10, 20, "..."],  // Custom slot 3
    [0, 10, 20, "..."]   // Custom slot 4
  ]
}
```

### Storage Layout

This is what makes the Web UI safe to update: only the UI lives on LittleFS.

| What | Where | Survives a filesystem update? |
|------|-------|-------------------------------|
| Active calibration & curves | NVS namespace `g25_cfg`, key `active` | ✅ Yes |
| Device profiles | NVS namespace `g25_prof` (`p0`…`p15` + `manifest`) | ✅ Yes |
| Wi-Fi credentials | NVS (WiFiManager) | ✅ Yes |
| Web interface (`index.html`, `chart.umd.min.js`) | LittleFS | ❌ Replaced by the update |

Partition table (`partitions.csv`, 8 MB flash):

| Partition | Size | Purpose |
|-----------|------|---------|
| `nvs` | 20 KB | Calibration, profiles, Wi-Fi credentials |
| `app0` / `app1` | 2 × 3.19 MB | Firmware (OTA slots) |
| `spiffs` (LittleFS) | 1.56 MB | Web interface only |

The active config is roughly 600 bytes, so the NVS partition comfortably holds it plus 16 profiles.

**One-time migration:** on the first boot of this firmware, if NVS is empty but `/config.json` or `/profiles/*.json` still exist on LittleFS (from an older build), they are read once and copied into NVS. Nothing is lost when upgrading from the LittleFS-era firmware.

## 🐛 Troubleshooting

### Device Not Recognized by PC
- **Check USB cable** - Ensure data lines are connected (not charge-only cable)
- **Driver issues** - Windows should auto-install HID drivers
- **Serial output** - Check for "USB Initialized" message
- **Try different port** - Some USB ports may have compatibility issues

### WiFi Connection Issues
- **Reset WiFi settings** - Uncomment `wm.resetSettings()` in code, upload, then comment out again
- **Check serial monitor** - Look for IP address assignment
- **AP mode** - If the connection fails, the device creates the `G25_S3_Pedals` AP

### Web Interface Not Loading
- **Filesystem upload** - Ensure you ran `pio run --target uploadfs`
- **Browser cache** - Try a hard refresh (Ctrl+F5) or incognito mode
- **Hostname** - Try `http://g25-s3-pedals.local/` first, then the IP
- **Check LittleFS** - Files should be in the `data/` folder before upload
- **Missing interface** - If `index.html` is gone (erased or formatted partition) the device still serves a minimal page with an upload form, so a new `littlefs.bin` can be flashed over Wi-Fi instead of reaching for a USB cable

### A Save Asks for a Password
- The first **Save to Flash**, profile save or auto-calibration asks for the device password (`admin` / `g25ota` by default). Type it once; the browser remembers it.
- To forget it, clear the `g25OtaPass` entry for this site in the browser's site data.

### `g25-s3-pedals.local` Does Not Resolve
- **Windows**: install Apple Bonjour (bundled with iTunes) or use `ping g25-s3-pedals.local`
- **Some routers/APs block multicast DNS** — use the IP address instead
- The name requires the device to be on the same subnet

### Erratic Pedal Readings
- **Calibration** - Run Auto-calibrate again
- **Wiring** - Check for loose connections or electrical noise
- **Smoothing** - Increase the smoothing value (30-50%)
- **Deadzones** - Add small deadzones (5-15) to eliminate jitter
- **Drift** - Enable **Auto-Zero drift compensation**

### Configuration Not Saving
- **Save button** - Live edits are RAM-only; click **Save to Flash** in the top bar
- **Serial output** - Look for `Config saved to NVS.`
- **NVS namespace** - `/api/debug` reports `nvs_config_bytes` so you can confirm something is stored

## 🔄 Updating Firmware

### Wireless Updates (OTA) - Recommended

Once the firmware is flashed you never need a programming cable or to open the pedal housing again.

**Anything that writes flash is password protected** (HTTP Basic auth) — the OTA upload, **Save to Flash**, device profiles and auto-calibration:
- **User**: `admin`
- **Password**: `g25ota`

The browser asks once and remembers it (it is kept in `localStorage`). Reading the page and live tuning are still open, so the sliders keep working without a password.

Change both in `src/main.cpp` (`OTA_USER` / `OTA_PASS`) before you share or publish your own build. Note that the default is written in this public repository, so it keeps an idle neighbour out of your pedals — it is not real security.

1. **Via Web Browser:**
   - Open `http://g25-s3-pedals.local/` → **Profiles & Firmware**
   - Enter the device password (the browser remembers it)
   - Select `.pio/build/esp32-s3-n16r8/firmware.bin` or `littlefs.bin`
   - Click **Upload & Flash** (the device flashes and auto-reboots in ~5 seconds)

2. **Via PlatformIO (ArduinoOTA):**
   ```bash
   pio run --target upload --upload-port g25-s3-pedals.local
   ```

### Updating the Web UI Only

Upload `littlefs.bin` (or just replace `data/index.html` and run `pio run --target uploadfs`). Because calibration and profiles live in NVS, **your tuning survives the flash** — there is nothing to back up first.

### If an Upload Is Interrupted

Cancelling an upload, or losing Wi-Fi halfway, no longer leaves the pedals dead: the firmware aborts the update and restarts the sensor task immediately. Just retry the upload.

## 📊 Technical Specifications

- **ADC Resolution**: 12-bit (0-4095)
- **Output Resolution**: 12-bit (0-4095)
- **Sampling Rate**: ~1000Hz per sensor
- **WebSocket Update Rate**: 20Hz
- **Web Server**: HTTP on port 80
- **WebSocket**: WS on port 81
- **Hostname**: `g25-s3-pedals.local` (mDNS)
- **USB VID**: 0x1209
- **USB PID**: 0xABCD

## 🧪 Testing

The suites run against a live controller over the network and check the things that have actually broken before: settings that were silently not saved, a calibration taken from a stale reading, and a live-data badge that stayed green after the socket died.

```powershell
pwsh ./tests/run-tests.ps1              # both suites
pwsh ./tests/run-tests.ps1 -SkipUi      # HTTP only, no browser needed
```

They are safe on a device in daily use: the configuration is snapshotted and restored, and test profiles are deleted. The exit code is the number of failed checks. See [tests/README.md](tests/README.md) for what is covered and what is not.

## 🤝 Contributing

Contributions welcome! Please:
1. Fork the repository
2. Create a feature branch (`git checkout -b feature/amazing-feature`)
3. Commit changes (`git commit -m 'Add amazing feature'`)
4. Push to the branch (`git push origin feature/amazing-feature`)
5. Open a Pull Request

## 📝 License

This project is licensed under the MIT License - see the [LICENSE](LICENSE) file for details.

## 🙏 Acknowledgments

- **WiFiManager** by tzapu - Simplified WiFi configuration
- **ArduinoJson** by Benoit Blanchon - JSON parsing/serialization
- **WebSockets** by Links2004 - Real-time communication
- **Joystick_ESP32S2** by schnoog - USB HID implementation
- **Chart.js** - Interactive curve visualization

---

**Made with ❤️ for sim racing enthusiasts**
