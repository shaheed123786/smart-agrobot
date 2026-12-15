# Smart Agrobot — AI-Driven Hexapod for Automated Weed Control

Split-compute robotics platform combining **edge computer vision (YOLO11n on Raspberry Pi 3B+)** with **real-time embedded actuation (ESP32 + PCA9685 + TB6612FNG over TCP)**, hysteresis-debounced detection, a live MJPEG camera dashboard, and multi-layer failsafe interlocks.

<!-- Replace with your unlisted YouTube / Google Drive demo link once recorded -->
🎥 **Demo Video:** `[Add 30–60s video showing weed detection, HALT confirmation, and arm/cutter actuation]`

---

## System Architecture

```mermaid
flowchart LR
    Cam["Pi Camera (Picamera2 640x480 RGB888)"] --> Pi["Raspberry Pi 3B+ (pi/weed_event_esp32.py)"]
    Pi -->|"YOLO11n (imgsz=320, conf>=0.50)"| State["Hysteresis State Machine (3 frames trigger / 6 frames clear)"]
    Pi -->|"MJPEG /video_feed (:8080)"| Dash["Live Camera Web Dashboard"]
    State <-->|"TCP :80 (F / HALT / WEED_DETECTED / PING)"| ESP["ESP32 Controller (esp32/hexapod_controller)"]
    ESP -->|"I2C (GPIO 21/22) @ 50Hz"| PCA["PCA9685 16-Ch PWM (Ch 0-11 Legs, Ch 12-13 Arm)"]
    ESP -->|"GPIO 25/26/27/33"| TB["TB6612FNG Cutter Motor Driver"]
```

### Why Split Compute?
- **Raspberry Pi 3B+ (`pi/weed_event_esp32.py`):** Captures `640×480` frames via `Picamera2`, runs custom-trained **YOLO11n** inference (`imgsz=320`, `conf=0.50`, `classes=[3]` for `weed`), serves an annotated live MJPEG dashboard on port `8080`, and runs a debounced TCP command state machine.
- **ESP32 Real-Time Controller (`esp32/hexapod_controller/hexapod_controller.ino`):** Generates smooth interpolated tripod gaits (`move3Servos` polling Serial + TCP every `2 ms` so stop/halt interrupts mid-step), executes timed cutting-arm sequences, and enforces hardware safety limits.

---

## Hardware Pinout & Channel Map

### ESP32 ↔ Peripherals
| Peripheral | Signal / Channel | ESP32 Pin / Address | Notes |
| :--- | :--- | :--- | :--- |
| **PCA9685** | `SDA` / `SCL` | `GPIO 21` / `GPIO 22` | I2C address `0x40`, `50 Hz`, `SERVOMIN=150`, `SERVOMAX=600` |
| **TB6612FNG** | `STBY` | `GPIO 33` | Kept `LOW` on boot; armed only during cut window |
| **TB6612FNG** | `PWMA` | `GPIO 25` | `CUTTER_PWM_VALUE = 200` (`0–255`) |
| **TB6612FNG** | `AIN1` / `AIN2` | `GPIO 26` / `GPIO 27` | Forward drive direction |

### PCA9685 14-Channel Servo Allocation
- **Tripod A:** Femurs `Ch 1, 5, 9` | Coxas `Ch 0, 4, 8`
- **Tripod B:** Femurs `Ch 3, 7, 11` | Coxas `Ch 2, 6, 10`
- **Cutting Arm:** Base `Ch 12` (`125°` home → `55°` cut) | Shoulder `Ch 13` (`55°` fixed)

---

## Detection State Machine, TCP Protocol & Safety Interlocks

### 1. Pi Hysteresis & Order of Operations
1. **Confirm (`REQUIRED_FRAMES = 3`):** Confirms `WEED_EVENT_CONFIRMED` only after 3 consecutive frames detect class `3` (`weed`) at confidence $\ge 0.50$.
2. **Halt Before Cut:** Sends `HALT` to hold current servo positions before triggering `WEED_DETECTED`.
3. **Rearm (`REARM_FRAMES = 6`):** Waits for 6 consecutive non-weed frames before resuming forward gait (`F`).

### 2. ESP32 TCP / Serial Commands (`port 80`, newline-terminated)
| Command | Action |
| :--- | :--- |
| `PING` | Heartbeat (`PONG`) |
| `STATUS` | Health check (`ESP32 ONLINE`) |
| `F` / `FORWARD`, `B`, `L`, `R` | Tripod gait motion (queued if cutting arm is returning home) |
| `STEP_ONCE` | Executes one complete Tripod A + Tripod B cycle then stops |
| `HALT` | Stops gait and cutter while holding current leg servo commands |
| `S` / `STOP` | Stops cutter and resets leg servos (`Ch 0–11`) to `0°` |
| `WEED_DETECTED` / `CUT_SEQUENCE` | Halts gait, moves arm base to `55°`, runs cutter `1500 ms`, returns home (`125°`) |
| `CUT_ON` / `CUT_OFF` | Manual cutter control (accepted only while stopped) |

### 3. Failsafes Built Into Firmware
- **3-Second Heartbeat Watchdog:** Automatically calls `haltGait()` + `cutterOff()` if no Pi message/heartbeat arrives within `3000 ms` during motion.
- **Wi-Fi / TCP Disconnect Failsafe:** Halts gait and disables TB6612FNG immediately on Wi-Fi loss or Pi socket disconnect.
- **Hard 2-Second Cutter Cutoff (`CUTTER_MAX_RUN_MS = 2000`):** Automatically shuts off the cutter motor after `2000 ms` regardless of command source.
- **Non-Blocking Interruptible Stepping:** `waitWithCommandCheck()` and `move3Servos()` check incoming TCP/Serial commands every `2 ms` mid-gait.

---

## Repository Structure

```text
smart-agrobot/
├── pi/
│   ├── weed_event_esp32.py              # Main Pi vision + MJPEG dashboard + ESP32 TCP controller
│   └── tests/
│       ├── live_detect.py               # Base yolo11n.pt camera inference smoke test
│       ├── live_detect_best.py          # Trained best.pt confidence test (no motion)
│       ├── weed_event_test.py           # Local hysteresis/re-arm test (no ESP32)
│       ├── esp32_test.py                # Standalone ESP32 TCP PING/PONG heartbeat test
│       └── forward_heartbeat_test.py    # 5-second bounded gait + heartbeat + HALT test
├── esp32/
│   └── hexapod_controller/
│       └── hexapod_controller.ino       # ESP32 gait, arm sequence, TB6612FNG & failsafe firmware
├── .gitignore
├── requirements.txt
└── README.md
```

---

## Setup & Running

### 1. ESP32 Firmware (`esp32/hexapod_controller/hexapod_controller.ino`)
1. Install `Adafruit PWM Servo Driver Library` in Arduino IDE / PlatformIO.
2. Set `WIFI_SSID` and `WIFI_PASSWORD` in `hexapod_controller.ino`.
3. Flash to ESP32 and note the local IP printed on Serial (`115200` baud).

### 2. Raspberry Pi 3B+ (`pi/`)
1. Install system camera/OpenCV packages and Ultralytics:
   ```bash
   sudo apt update && sudo apt install -y python3-picamera2 python3-opencv
   pip install -r requirements.txt
   ```
2. Update `MODEL_PATH` and `ESP32_IP` in `pi/weed_event_esp32.py`.
3. Run component tests first (`pi/tests/live_detect_best.py`, `pi/tests/weed_event_test.py`, `pi/tests/esp32_test.py`), then launch:
   ```bash
   python3 pi/weed_event_esp32.py
   ```
   Open `http://<pi-ip>:8080` for the live annotated feed.
