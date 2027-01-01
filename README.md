# Alpine Linux on Xiaomi Redmi 9A (`dandelion` / `blossom`)

Complete native Linux port for the **Xiaomi Redmi 9A** (MediaTek Helio G25 / MT6765) running **Alpine Linux** with **Sxmo** (Sway Wayland compositor).

Boots directly from an external MicroSD card via native Android fastboot. **Internal eMMC storage (`/dev/mmcblk0*`) remains 100% untouched and safe.**

---

## 📱 Hardware Support Matrix

| Hardware Component | Status | Details |
| :--- | :---: | :--- |
| **SoC / CPU** | ✅ Working | MediaTek Helio G25 (8x Cortex-A53 up to 2.0 GHz) |
| **Display** | ✅ Working | HD+ 720x1600 @ 60Hz, Sway (`1.12-rc3` / `wlroots 0.20.2`) on `vkms` zero-copy `DISP_OVL` + PowerVR `gles2` compositing (`WLR_RENDERER=gles2`), touch-enabled `wofi` menus |
| **GPU / 3D Graphics** | ✅ Working | PowerVR Rogue GE8320 (DDK 1.13 via `libhybris`), EGL/GLES 3.2 (`zwp_linux_dmabuf_v1`), Vulkan ICD (`libhybris-pvr-icd.so`), 650 MHz DVFS |
| **Web Browser (Firefox)** | ✅ Working | Firefox `160.0` Wayland + PowerVR GE8320 Hardware WebRender (`libff_egl_preload.so` / `libff_egl_wrap.so`), tuned `blossom.js` |
| **Hardware Video Decode** | ✅ Working | `droidvdec` + vendor HIDL OMX (`H.264`, `H.265/HEVC`, `VP8`, `VP9`), native C Wayland player (`hwvideo-player-wl` via `waylandsink`), `mpv --vo=wlshm` fallback |
| **Touchscreen** | ✅ Working | Novatek NT36572 / DJN multi-touch capacitive panel |
| **Backlight Control** | ✅ Working | PWM brightness (`/sys/class/leds/lcd-backlight/brightness`) |
| **Hardware Keys** | ✅ Working | PMIC Power button + Volume Up/Down with Bonsai debounce |
| **Audio (Speaker, Jack & Mic)**| ✅ Working | Built-in speaker, 3.5mm jack & headset mic auto-detection (`sxmo_jackmon`), built-in mic (`ADC1`/`IN_ADC1`), PipeWire `alsa_input.mtk-mic` |
| **Camera (Rear & Front)** | ✅ Working | Rear 13MP (`hynix_hi1337_i`) & Front 5MP (`gc_gc5035_i`) via MTK Camera3 HIDL, zero-copy Wayland EGL viewfinder (`EGL_NATIVE_BUFFER_ANDROID` + `GL_TEXTURE_EXTERNAL_OES`), tap-to-focus (`CN3927AF`), PNG capture & H.264/AAC MP4 video recording (`camera-app`), Gallery photo/video viewer (`gallery-app`) |
| **Flashlight / Torch** | ✅ Working | Rear `torch-light0` LED (`sy7803`), non-root `video` permissions, Sxmo Context Menu toggle (`sxmo_flashtoggle.sh`) |
| **GPS / GNSS & Navigation** | ✅ Working | MT6765 `mnld` + GNSS HIDL 2.0 (`0x6765`), `gnss-bridge` (`/dev/ttyGNSS`), `gpsd`, Sxmo Config toggle, touch OSM + OSRM navigation (`nav-app`) |
| **Haptics / Vibrator** | ✅ Working | MT6357 `regulator_vibrator` (`/sys/class/leds/vibrator`), non-root udev permissions, Sxmo `sxmo_vibrate` integration |
| **Music Player** | ✅ Working | Amberol touch music player (`amberol`), MPRIS lockscreen media controls (`playerctl`), PipeWire S16LE |
| **FM Radio** | ✅ Working | Built-in MT6631 FM receiver, loudspeaker & headphone routing, native Rust GTK3 touch GUI (`fm_radio_gui`), seek/scan |
| **Sensors** | ✅ Working | Native Rust proxy (`mtk-sensor-proxy`), FreeDesktop `net.hadess.SensorProxy`, Accelerometer (orientation/tilt), Ambient Light (lux), Proximity (near/far) |
| **Wi-Fi & Networking** | ✅ Working | MediaTek WMT SDIO Wi-Fi (`wlan0`), Android-style `wifi-manager` & `hotspot-manager` GUIs, per-SSID smart static IP (`wifi-static.conf` + DHCP fallback), concurrent SoftAP Hotspot (`ap0`), Wi-Fi Direct (`p2p0`), live signal bars |
| **Bluetooth** | ✅ Working | Bluetooth 5.0 (MT6631), native Rust bridge (`mtk-bt-bridge` with H4 framing), BlueZ 5.86, `bluetooth-manager` GUI, PipeWire A2DP/HFP (`pipewire-spa-bluez`) |
| **Cellular Modem** | ✅ Working | MT6765 `MD1` LTE (`ccci_fsd`/`rpcd`/`mdinit` + `gsm0710muxd`), `mtk-mm-bridge` (`org.freedesktop.ModemManager1` D-Bus bridge for `mmcli`/Sxmo calls, SMS, Dual-SIM `sim1`/`sim2`, & `ccmni0` data), `modem-at` CLI, Sxmo Config RF toggle (`AT+CFUN=1/0`) |
| **Battery & Charging** | ✅ Working | True OCV fuelgauge, monotonic rate limiting, status bar glyph (`󰂉`) & percentage |
| **USB Networking & Storage** | ✅ Working | USB RNDIS Ethernet (`rndis0` @ `172.16.42.1` + `dnsmasq`), MTP File Transfer (`umtprd` + FunctionFS), USB OTG Host Mode, ACM console, Sxmo Config toggles |
| **Power Management** | ✅ Working | Runtime CPU hotplug (7 cores off on screenoff, 900 MHz clamp, instant 8-core wake), autosuspend/s2idle disabled, display/touchscreen sleep |
| **Clock & Timezone** | ✅ Working | Asia/Kolkata (IST) with 12-hour AM/PM status bar & Wayland `wlr-layer-shell` desktop clock (`sxmo-clock`) |
| **Internal Storage** | 🛡️ Protected | Never touched; system runs entirely from MicroSD (`/dev/mmcblk1p1`) |

---

## 📦 Repositories

* **Kernel Source:** [`kernel_xiaomi_blossom_linux`](https://github.com/xiaomi-redmi-9a-linux/kernel_xiaomi_blossom_linux.git) (branch `main`)
* **Userspace & Installer:** [`xiaomi-redmi-9a-linux`](https://github.com/xiaomi-redmi-9a-linux/xiaomi-redmi-9a-linux.git) (this repository)
* **Wayland/GPU `libhybris`:** [`libhybris`](https://github.com/xiaomi-redmi-9a-linux/libhybris.git) (branch `main`)
* **MediaTek HIDL OMX / GStreamer:** [`gst-droid`](https://github.com/xiaomi-redmi-9a-linux/gst-droid.git) (branch `master`)

---

## 📱 Sxmo User Interface & Navigation Guide

Sxmo (Simple X Mobile) runs on the **Sway** Wayland compositor (`wlroots`) optimized for touchscreens and mobile physical buttons.

### 1. Interface Layout Overview

```
+-----------------------------------------------------------+
| [3] [M]                 󰥍  󰤨      10:45 PM              |  <- Top Status Bar
+-----------------------------------------------------------+
|                                                           |
|                                                           |
|                         10:45 PM                          |  <- Center Desktop Clock
|                     Mon 16 Nov 2026                       |     (sxmo-clock)
|                                                           |
|                                                           |
|                                                           |
|                                                           |
| [sxmo]                                                    |
+-----------------------------------------------------------+
```

* **Top Status Bar:**
  * **Tag / Workspace Number (`[3]`):** Current active desktop tag.
  * **Window Layout Mode (`[M]` / `[]=`):** Monocle (fullscreen) or Master-Stack tiling.
  * **Cellular / Modem (`󰥍`):** Shows SIM registration or red indicator if no SIM is inserted.
  * **Wi-Fi Indicator (`󰤨`):** Connected state with dynamic signal bars (0–100% quality based on real-time link RSSI).
  * **Headphone Jack Indicator (`󰍬` / ``):** Appears automatically when 3.5mm headphones or headsets are plugged in.
  * **Audio Volume (``):** Current volume level.
  * **Battery & Power (``):** Battery level circle and charging state.
  * **Clock (`10:45 PM`):** 12-hour local time with AM/PM indicator.
* **Center Desktop Widget:**
  * Rendered by native Wayland `sxmo-clock` (`wlr-layer-shell` + `pangocairo`) under Sway with bold 12-hour time, AM/PM, and full date.

---

### 2. Hardware Button Controls

Physical buttons on the Redmi 9A are managed by the Bonsai daemon (`bonsaid`) with custom debounce timings:

| Button | Action | Behavior |
| :--- | :--- | :--- |
| **Power Button** | **Short Tap** | **Screen Lock / Sleep:** If awake, blanks the screen and locks input. If asleep, instantaneously wakes the screen (`sxmo_state.sh set unlock`). Protected by a 1.0s cooldown guard to eliminate key bounce. |
| **Power Button** | **Long Press (>800ms)** | **Power Menu:** Opens system power options (`Lock`, `Screen Off`, `Suspend`, `Reboot`, `Power Off`). |
| **Volume Up** | **Single Tap** | Increases audio volume by 5% (capped at 100% to prevent overflow). Triggers visual `xob` overlay. |
| **Volume Down** | **Single Tap** | Decreases audio volume by 5% (bounded at 0%). Triggers visual `xob` overlay. |

> [!NOTE]
> The **on-screen volume overlay (`xob`)** is configured at `y = 15%`, positioning it cleanly below the Redmi 9A's teardrop camera notch so volume levels are never obscured.

---

### 3. Touchscreen Gestures & Navigation

* **Open Main Application Menu (`dmenu`):**
  * **Tap anywhere on the Top Status Bar**, or swipe down from the top edge.
  * The Sxmo application menu will glide down, offering access to **Applications**, **Settings**, **Audio**, **Networks**, and **System Tools**.
* **Scrolling & Selecting in Menus:**
  * **Scroll:** Swipe vertically up or down through list items.
  * **Select / Launch:** Tap the desired menu entry.
  * **Dismiss / Back:** Tap outside the menu area or swipe right to return to the previous screen.
* **On-Screen Keyboard (`wvkbd`):**
  * `wvkbd-mobintl` (Wayland) can be toggled from the bottom navbar or **Menu -> Toggle Keyboard**.

---

### 4. Audio Routing & Switching (Headphones vs Speaker)

The MT6357 PMIC audio hardware features automatic jack sensing and an interactive routing menu:

* **Automatic Switching (`sxmo_jackmon`):**
  * **Plugging in 3.5mm headphones:** Immediately silences the internal speaker, enables headphone DAC charge-pumps, and shows an on-screen notification (` Audio Output: Switched to Headphones`).
  * **Unplugging headphones:** Reverts audio to the internal speaker (` Audio Output: Switched to Built-in Speaker`).
* **Manual Routing Menu:**
  * Open **Menu -> Audio -> Output Route**.
  * Select between **Headphones**, **Speaker**, or **Both (simultaneous playback)**.
  * The active route is marked with a checkmark (``).

---

### 5. Connecting to Wi-Fi

Wi-Fi is powered by the lightweight `nl80211` netlink bridge:

* **Checking Status:** The status bar Wi-Fi icon dynamically reflects connection state (`󰤮` disconnected, `󰤨` connected with full signal bars).
* **Adding a New Network:**
  ```bash
  # Generate network configuration
  wpa_passphrase "Your_SSID" "Your_Password" | grep -v '^[[:space:]]*#psk=' >> /etc/wpa_supplicant/wpa_supplicant.conf

  # Reload connection
  wpa_cli -i wlan0 reconfigure
  ```
* Once connected, DHCP assigns an IP via `udhcpc` and the status bar updates immediately.

---

## 🚀 Quick Start Guide

### Prerequisites
1. **Xiaomi Redmi 9A** with unlocked bootloader.
2. **MicroSD Card** (8GB or larger, Class 10 / A1 recommended).
3. **Linux Host PC** with `fastboot`, `parted`, `e2fsprogs`, and an SD card reader.

---

### Step 1: Build and Copy `linux-rootfs.ext4` to the MicroSD Card

Build the standalone 14 GiB ext4 loop image (used with loopback boot on `/dev/loop0`):

```bash
git clone https://github.com/xiaomi-redmi-9a-linux/xiaomi-redmi-9a-linux.git
cd xiaomi-redmi-9a-linux

# Generate linux-rootfs.ext4 (override size with e.g. IMAGE_SIZE=5G if needed)
./scripts/build-alpine-rootfs.sh [optional-output-path]
```

The script uses `fakeroot mkfs.ext4` to generate `linux-rootfs.ext4` with the complete repository overlay, OpenRC runlevel links, sanitized Wi-Fi configs, GPU/hybris assets, and embedded firmware symlinks. Copy `linux-rootfs.ext4` to the root of your exFAT-formatted MicroSD card (`/dev/mmcblk1p1`).

---

### Step 2: Get or Build the Kernel

Download the prebuilt `boot-linux.img` from [Releases](https://github.com/xiaomi-redmi-9a-linux/kernel_xiaomi_blossom_linux/releases), or compile it yourself from source:

```bash
git clone https://github.com/xiaomi-redmi-9a-linux/kernel_xiaomi_blossom_linux.git
cd kernel_xiaomi_blossom_linux

# Compile kernel and package boot-linux.img
./build.sh kernel
./build.sh boot
```

The generated boot image will be located at `out/boot-linux.img`.

---

### Step 3: Boot into Linux

1. Insert the prepared MicroSD card into your phone.
2. Power off the phone, then hold **Volume Down + Power** to enter **Fastboot Mode**.
3. Connect the phone to your PC via USB and flash the boot image:
   ```bash
   fastboot flash boot boot-linux.img
   fastboot reboot
   ```
4. Within ~15 seconds, the phone will display the native Linux console, initialize hardware, and launch the **Sxmo mobile desktop**.

---

## ⚙️ Detailed Technical Documentation

For in-depth hardware architecture and driver implementation details, refer to the technical documents in [`docs/`](docs/):

* **[System Architecture](docs/SYSTEM_ARCHITECTURE.md):** End-to-end architecture covering boot/initramfs, `vkms` zero-copy `DISP_OVL` scanout, Sway/Wayland, `libhybris` PowerVR GPU/Vulkan, `droidvdec` media, HAL/HIDL services, and subsystem layout.
* **[Audio Subsystem & Jack Detection](docs/audio.md):** MT6357 PMIC DAC switching, WirePlumber S16LE format locking, ALSA DL2 DMA routing, built-in & headset microphone capture (`50-mtk-mic.conf`), FM radio (`mtk_fm`), and `sxmo_jackmon` daemon.
* **[Display & Power Management](docs/display-power.md):** MediaTek framebuffer blanking (`mtk-fb-blank`), Bonsai button debounce, and kernel LCM suspend handling.
* **[Wi-Fi & Network Tracking](docs/network.md):** `nl80211` netlink `nmcli` bridge, RSSI signal quality math, and `wpa_supplicant` management.
* **[Timezone & 12-Hour Clock Architecture](docs/time-clock.md):** Asia/Kolkata timezone configuration, `sxmobar` periodic runner, and centered `sxmo-clock` Wayland desktop clock.
* **[Wayland Compositor & GPU Acceleration](docs/wayland.md):** Sway (`1.12-rc3` / `wlroots 0.20.2`) on `vkms` zero-copy `DISP_OVL`, PowerVR GE8320 `gles2` compositing, `zwp_linux_dmabuf_v1` clients, `pvr-vk-icd` Vulkan ICD, and `sxmo-clock`.
* **[Hardware Video Decode](docs/HARDWARE_VIDEO_DECODE.md):** `droidvdec` + vendor HIDL OMX service, native C Wayland player (`hwvideo-player-wl`), multi-codec support (`H.264`, `H.265/HEVC`, `VP8`, `VP9`), and `mpv` fallback.
* **[Camera Subsystem & App](docs/camera.md):** MediaTek Camera3 HIDL bring-up (`mtk-power-hal`, `android-graphics-allocator`, `mtk-camera-hal`, `IMapper@2.1` VINTF), `camera-capture` CLI, and `camera-app` live viewfinder GUI.
* **[GPS / GNSS & Navigation](docs/gps.md):** MT6765 `mnld` + GNSS HIDL 2.0 (`0x6765` property shim), `gnss-bridge` PTY (`/dev/ttyGNSS`), `gpsd`, Sxmo Config toggle, and `nav-app` OSM + OSRM touch navigation.
* **[Haptics / Vibrator](docs/haptics.md):** MT6357 `regulator_vibrator` sysfs interface, non-root `video` group udev rule, and `sxmo_vibrate` wrapper.
* **[Cellular Modem Subsystem](docs/modem.md):** MT6765 `MD1` CCCI boot (`ccci_fsd`/`rpcd`/`mdinit`), `gsm0710muxd` AT channels, 32-bit property shim, `mtk-mm-bridge` (`org.freedesktop.ModemManager1` D-Bus bridge for `mmcli`/Sxmo calls, SMS, and `ccmni0` data), `modem-at` CLI, and Sxmo Config toggle.
* **[Rootfs Builder & Scripts Guide](scripts/README.md):** Options, environment variables, proprietary blob staging, and MicroSD deployment for `build-alpine-rootfs.sh`.

---

## 📜 License

* Kernel: [GPL-2.0](https://www.gnu.org/licenses/old-licenses/gpl-2.0.html)
* Sxmo configs & scripts: [AGPL-3.0](https://www.gnu.org/licenses/agpl-3.0.html) / MIT
