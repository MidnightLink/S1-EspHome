# S1 Plus local-only ESPHome firmware

Replacement firmware for the InfinityFlow S1 Plus automatic filament loader. It runs entirely on your network: Home Assistant plus a web page served by the S1 itself, with no cloud connection.

This is an unofficial project, reverse engineered from the stock firmware. It is not affiliated with or supported by InfinityFlow.

> [!IMPORTANT]
> **This code was made with help from Claude**, Anthropic's AI assistant. Claude helped reverse engineer the stock firmware and wrote the replacement code and this documentation. Review it before you rely on it.

> [!WARNING]
> **Not yet verified on hardware.** The configuration compiles with ESPHome 2026.12.2 and the control logic was checked in a PC simulation. Pins and behaviour come from reading the stock firmware. Flashing is at your own risk and may void your warranty. Back up the stock firmware first and follow the [first-run checks](#4-first-run-checks) before feeding filament into a printer.

## Features

- Automatic loading and feeding for both channels, with switchover when one runs out
- Adjustable preload force
- Web page on the device and native Home Assistant integration, kept in sync
- Lever calibration, jam detection and status LEDs
- Restarts a motor driver after a short circuit
- Works out which filament is already in the extruder
- Keeps feeding if Home Assistant or Wi-Fi drops

## What you need

- Home Assistant with ESPHome Device Builder, up to date
- A 2.4 GHz Wi-Fi network
- A computer with Python and a USB data cable, for the backup and first flash
- Chrome or Edge, for [web.esphome.io](https://web.esphome.io)

## 1. Back up the stock firmware

Do this before anything else. The backup is your only way back to stock, and it holds your factory calibration.

Connect the S1 to your computer by USB and replace `COM3` with your port (`/dev/ttyACM0` or similar on Linux and macOS):

```sh
pip install esptool
esptool --chip esp32s3 --port COM3 get-security-info
esptool --chip esp32s3 --port COM3 read-flash 0 ALL s1plus_full_backup.bin
```

**Stop if the first command shows Secure Boot or Flash Encryption enabled.**

Keep the backup private. It contains your Wi-Fi details and the device's certificate and key, so never commit it to this repository.

If your computer doesn't detect the S1, don't wire anything to the board until you have identified its programming pins. How to reach the USB port and enter download mode on this board hasn't been documented yet.

## 2. Add it to ESPHome

1. In ESPHome Device Builder, create a device and replace its YAML with [`s1plus-local.yaml`](s1plus-local.yaml). You don't need to copy the `.h` file: ESPHome downloads it from this repository when it builds.
2. Open **Secrets** and add these entries. [`secrets.yaml.example`](secrets.yaml.example) has the same list.

| Secret | What to put |
|---|---|
| `wifi_ssid` | Your 2.4 GHz network name |
| `wifi_password` | Your Wi-Fi password |
| `s1plus_api_key` | A key from the [ESPHome API page](https://esphome.io/components/api/) |
| `s1plus_ota_password` | Password for wireless updates |
| `s1plus_ap_password` | Password for the fallback hotspot, at least 8 characters |
| `s1plus_web_password` | Password for the web page |

3. Choose **Validate**.

## 3. Flash

1. Choose **Install → Manual download** and pick the factory format. The first build can take several minutes.
2. Open [web.esphome.io](https://web.esphome.io), connect to the S1 and install the downloaded file.
3. In Home Assistant, add the discovered ESPHome device and enter your API key if asked.

Later updates can use **Install → Wirelessly**.

If the S1 can't join your Wi-Fi, it starts a hotspot called **S1Plus Setup**. Connect to it and open `http://192.168.4.1` to enter your network details.

## 4. First-run checks

**Feeding enabled** is off on first boot. Do these in order.

1. **Motor drivers.** Under Diagnostics, both driver versions should read `33` (TMC2209) or `32` (TMC2208). `0` means the driver isn't replying: stop here.
2. **Filament switches.** Trigger each one by hand and check that the matching entry under Status changes. See [Board revisions](#board-revisions) if the outlets don't match.
3. **Calibration.** Follow [Calibration](#calibration).
4. **Motors.** With the output tubes disconnected, turn on **Feeding enabled** and insert filament into one inlet. The motor should pull it forward for 2 seconds. Then check the other channel.

If both inlets already hold filament, motor B may move briefly when you turn feeding on. That is the [startup check](#startup-check).

If a motor runs backwards, invert its direction pin in the YAML and install again:

```yaml
  - platform: gpio
    id: dir_a
    pin: {number: GPIO21, inverted: true}   # for channel B: id dir_b, GPIO11
```

## Calibration

1. Turn on **Calibration mode**. Motors stop and the LEDs turn white.
2. Move each lever fully both ways until its LED turns green.
3. Turn **Calibration mode** off. The four Hall min/max values are saved.

A channel does nothing until its lever is calibrated.

### Reuse your factory calibration

The stock firmware has no built-in calibration values. Each unit's values are saved in its own flash, so they are in [your backup](#1-back-up-the-stock-firmware). To read them, download [`tools/read_calibration.py`](tools/read_calibration.py) and run it on your computer:

```sh
python read_calibration.py s1plus_full_backup.bin
```

It prints the four Hall values and your preload force, and nothing else from the backup. Type them into the matching fields on the web page instead of using Calibration mode.

## Daily use

Open `http://s1plus-local.local` (or the S1's IP address) and log in as `admin` with your web password. The same controls appear in Home Assistant.

**Preload force** sets where the feeder holds the lever, as a percentage of its calibrated travel. The range is 25–95% and the default is 50%. The stock levels 1–4 were 25, 50, 75 and 95%. Change it in small steps and watch the extruder.

| LED | Meaning |
|---|---|
| Red | Empty |
| Yellow | Loading or loaded, waiting |
| Green | Active |
| Blue | Sleeping (after about 10 seconds idle) |
| White | Needs calibration |
| Blinking red | Jam error |

**Jam error** means the lever stayed slack for 125 seconds. Fix the cause, then press **Clear errors** or hold the S1's button for 1 to 10 seconds.

**Driver fault** means a motor driver reported a short circuit and still did after three restarts within a minute. Unplug the S1 and check that motor and its wiring, then power it up again. **Clear errors** also resets the fault.

### Startup check

At power-up, filament already at an inlet counts as loaded. When feeding is switched on, including at power-up, the S1 may need to work out which filament is in the extruder. It uses the outlet switches first. If they can't tell, it pushes filament B forward 500 motor steps and watches the lever:

- **Lever backs up:** B is in the extruder and stays active.
- **Lever doesn't move:** the motor winds B back, and channel A is used.

The check runs only when filament is at inlet A and B's lever is calibrated.

## Board revisions

The stock firmware detects two board versions from the voltage on GPIO15 at boot. The default settings are for the newer board.

If GPIO15 sits at 1.5–1.8 V, you have the older board. Set these at the top of the YAML:

```yaml
substitutions:
  outlet_a_pin: GPIO6
  outlet_b_pin: GPIO7
  has_common_sensor: "false"
```

A likely sign of the older board is that the two outlet entries appear swapped and **Filament common outlet** never responds.

## Pin map

| Function | Channel A | Channel B |
|---|---|---|
| Motor step | GPIO14 | GPIO10 |
| Motor direction (forward level) | GPIO21 (low) | GPIO11 (high) |
| Driver UART TX / RX | GPIO13 / GPIO12 | GPIO3 / GPIO46 |
| Lever Hall sensor | GPIO5 | GPIO4 |
| Inlet switch | GPIO47 | GPIO9 |
| Outlet switch (newer board) | GPIO7 | GPIO6 |
| Status LED | GPIO1 | GPIO16 |

Shared: GPIO15 is the common outlet switch and board detect, and GPIO8 is the button. Switches and button are active low. The motor drivers are TMC22xx stepper drivers at 115200 baud.

## Differences from stock

- No cloud, hub or app connection
- Short-circuit recovery follows the driver's datasheet (turn the driver off, clear the flag, turn it on) and gives up after three tries. The stock code polls the drivers at the same rate, but as compiled it rarely acts on a short.
- The startup check also runs each time you switch feeding on, which stock has no equivalent of
- Loop timing may differ, so following could feel slightly different

## Updating

Each build downloads the latest control logic from `main`. The YAML in Home Assistant does **not** update itself: when [`s1plus-local.yaml`](s1plus-local.yaml) changes here, copy it in again and keep your own edits.

## Going back to stock

```sh
esptool --chip esp32s3 --port COM3 write-flash 0 s1plus_full_backup.bin
```

## Repository layout

| Path | Contents |
|---|---|
| `s1plus-local.yaml` | ESPHome device configuration |
| `components/s1plus/` | Control logic, loaded as an external component |
| `tools/read_calibration.py` | Reads your stock calibration from a flash backup |
| `secrets.yaml.example` | Template for your secrets |
