## Custom Additions (`password_protection` branch)

This fork extends HID Remapper with password protection, a paired Bluetooth device manager, a Pro Micro RP2040 3-port wired USB co-processor for the `nice!nano` build, and an **ESP32-S3 port** for the **LILYGO T-Dongle-S3**.

### 1. Optional Configuration Password Protection
- Protects device configuration writes (`Save to device`), Bluetooth pairing/unpairing, and firmware flashing behind an optional user-defined password stored in non-volatile flash (`remapper/auth` on nRF52840, NVS `remapper/auth` on ESP32-S3).
- **Read-Only Access While Locked:** Loading existing mappings (`Load from device`), monitoring live HID inputs, and viewing paired Bluetooth devices remain accessible without unlocking.
- **Session Unlock & Locking:** Entering the password in the web configurator unlocks write operations for the current USB connection. The device automatically re-locks when unplugged or reset, or you can manually re-lock it anytime using the **Lock device** button in the **Actions** tab.
- Supports setting, changing, manually locking, and removing the password directly from the **Actions** tab in the web configurator.

### 2. Paired Bluetooth Devices Manager
- Displays all bonded Bluetooth LE HID devices (`index`, `MAC address`, `address type`, and live `Connected` / `Disconnected` status) in the **Actions** tab.
- Automatically refreshes when devices pair, connect, disconnect, or are forgotten, as well as when the web configurator is opened or the remapper is plugged in.
- Supports forgetting individual paired devices (`Forget`) or clearing all bonds (`Forget all devices`).

### 3. Wired USB Ports via Pro Micro RP2040 UART Co-Processor (`nice!nano`)
Adds **3 wired USB-A host ports** (`Hub port` 1, 2, and 3) to the `nice!nano` Bluetooth build using a **Pro Micro RP2040** running `remapper_uart_bridge.uf2` over a `921,600` baud UART link (`UART0`), allowing wired USB and Bluetooth devices to share a single configuration, layer state, expressions, and password lock. On boot or USB reconnect, `nice!nano` requests a `SYNC_DEVICES` descriptor replay so pre-connected wired devices work immediately without replugging.

#### Microcontroller Wiring (`nice!nano` <-> `Pro Micro RP2040`)

| `nice!nano` Pin | `Pro Micro RP2040` Pin | Function |
| :--- | :--- | :--- |
| `VBUS` / `RAW` (5V) | `RAW` (5V) | 5V supply from USB-C *(tap pre-diode `VBUS` if `RAW` drops below `4.6V`)* |
| `GND` | `GND` | Common ground |
| `TX` (`P0.06`) | `RX` (`GP1`) | UART0 (`nice!nano` -> `RP2040` for `SYNC_DEVICES`, LED / `OUT` & `FEATURE` reports) |
| `RX` (`P0.08`) | `TX` (`GP0`) | UART0 (`RP2040` -> `nice!nano` for HID descriptors & input reports) |

#### Hand-Wired USB-A Sockets (`Pro Micro RP2040`)
Each USB-A female socket requires a **`15 kOhm` pull-down resistor** (`10 kOhm`–`22 kOhm`) from both `D+` and `D-` to `GND` (6 resistors total):

| USB-A Socket | Pin 1 (`5V`) | Pin 2 (`D-`) | Pin 3 (`D+`) | Pin 4 (`GND`) | Pull-Down Resistors |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Socket 1** (`Hub port 1`) | `5V` (`VBUS`) | `GP3` | `GP2` | `GND` | `15 kOhm` on `GP2` & `GP3` to `GND` |
| **Socket 2** (`Hub port 2`) | `5V` (`VBUS`) | `GP5` | `GP4` | `GND` | `15 kOhm` on `GP4` & `GP5` to `GND` |
| **Socket 3** (`Hub port 3`) | `5V` (`VBUS`) | `GP7` | `GP6` | `GND` | `15 kOhm` on `GP6` & `GP7` to `GND` |

- **Status LED (`GP17`):** Blinks 3 times on boot, pulses `150 ms` when a wired USB device connects or disconnects, and pulses `20 ms` on HID report traffic.

### 4. LILYGO T-Dongle-S3 (ESP32-S3) Standalone Bluetooth Dongle
Ported to ESP-IDF (`firmware-esp32s3/`) to run as a self-contained USB-A Bluetooth LE HID remapper dongle with full support for simultaneous multi-device BLE connections, NVS config/password persistence, and live status display on the built-in **0.96" ST7735 IPS LCD**:
- **Green Screen (`Operational`):** Shows the number of actively connected Bluetooth LE devices (`BT: N`) and parsed HID report map size (`D: ...`), or any pairing error code if a connection attempt fails.
- **Blue Screen (`BT Pairing`):** Displays live pairing stages (`Scanning...`, `Opening HID...`, `Connecting...`, `Encrypting...`) along with discovered BLE advertisement (`A:`) and HID device (`H:`) counters.

### Building & Flashing

#### A. `nice!nano` + Pro Micro RP2040 (`.github/workflows/build-nice-nano.yml`)
1. **`remapper_nice_nano.uf2`:** Double-tap reset on the `nice!nano` and copy onto the `NICENANO` drive.
2. **`remapper_uart_bridge.uf2`:** Enter bootloader mode on the `Pro Micro RP2040` and copy onto the `RPI-RP2` drive.

#### B. LILYGO T-Dongle-S3 (`.github/workflows/build-esp32s3.yml`)
1. Download the **`remapper-esp32s3-bin`** artifact from GitHub Actions (or build locally inside `firmware-esp32s3/` with `idf.py set-target esp32s3 && idf.py build`).
2. Hold the **BOOT** button (`GPIO 0`) on the T-Dongle-S3 while plugging it into USB, then release.
3. Flash **`hid_remapper_esp32s3_merged.bin`** at offset **`0x0`** using [ESP Web Tool](https://esptool.spacehuhn.com/) in Chrome/Edge or via `esptool.py`:
   ```bash
   esptool.py --chip esp32s3 write_flash 0x0 hid_remapper_esp32s3_merged.bin
   ```
4. Unplug and replug the dongle to start normal operation.
