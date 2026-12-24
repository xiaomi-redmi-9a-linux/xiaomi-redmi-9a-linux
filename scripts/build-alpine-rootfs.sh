#!/bin/bash
# ==============================================================================
# build-alpine-rootfs.sh - Build 5 GiB ext4 rootfs image for Xiaomi Redmi 9A
# Compatible with loopback boot (/dev/loop0) on microSD external storage
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

# Use the in-workspace build tools by default so a fresh image can be rebuilt
# without relying on host-installed apk or an aarch64 cross gcc.
if [ -z "${APK:-}" ] && [ -x "$WORKSPACE_DIR/alpine-rootfs/host-tools/bin/apk" ]; then
    export APK="$WORKSPACE_DIR/alpine-rootfs/host-tools/bin/apk"
fi
if [ -z "${GPU_SYSROOT:-}" ] && [ -d "$WORKSPACE_DIR/alpine-rootfs/target-sysroot" ]; then
    export GPU_SYSROOT="$WORKSPACE_DIR/alpine-rootfs/target-sysroot"
fi
if [ -z "${CC:-}" ] && [ -x "$WORKSPACE_DIR/zyc_clang/bin/clang" ] && [ -n "${GPU_SYSROOT:-}" ]; then
    export CC="$WORKSPACE_DIR/zyc_clang/bin/clang --target=aarch64-alpine-linux-musl --gcc-toolchain=${GPU_SYSROOT}/usr -fuse-ld=lld"
fi
if [ -d "$WORKSPACE_DIR/alpine-rootfs/host-libs" ]; then
    export LD_LIBRARY_PATH="$WORKSPACE_DIR/alpine-rootfs/host-libs${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi

. "$SCRIPT_DIR/gpu-common.sh"

# Configuration & Defaults
OUT_DIR="${OUT_DIR:-${REPO_DIR}/out}"
IMAGE="${1:-${OUT_IMAGE:-${OUT_DIR}/linux-rootfs.ext4}}"
IMAGE_SIZE="${IMAGE_SIZE:-14G}"
IMAGE_LABEL="${IMAGE_LABEL:-alpine-rootfs}"
ALPINE_VERSION="${ALPINE_VERSION:-3.24.0}"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/v3.24/releases/aarch64}"
ALPINE_TAR="alpine-minirootfs-${ALPINE_VERSION}-aarch64.tar.gz"
DOWNLOAD_URL="${ALPINE_MIRROR}/${ALPINE_TAR}"
CACHE_DIR="${CACHE_DIR:-/tmp/alpine_blossom_cache}"

# Detect base root: prefer existing pre-configured root if available, otherwise temp dir
LOCAL_TEST_ROOT="${REPO_DIR}/../alpine-rootfs/test_root"
if [ -n "${BASE_ROOT:-}" ] && [ -d "$BASE_ROOT" ]; then
    SRC_ROOT="$BASE_ROOT"
elif [ -d "$LOCAL_TEST_ROOT" ] && [ "${FRESH_BOOTSTRAP:-0}" != "1" ]; then
    SRC_ROOT="$LOCAL_TEST_ROOT"
else
    SRC_ROOT=""
fi

BUILD_DIR="/tmp/blossom_rootfs_build_$$"
cleanup() {
    if [ -d "$BUILD_DIR" ]; then
        rm -rf "$BUILD_DIR"
    fi
}
trap cleanup EXIT

echo "======================================================================"
echo " Xiaomi Redmi 9A (blossom / dandelion) Rootfs Image Builder"
echo " Target Output : $IMAGE"
echo " Target Size   : $IMAGE_SIZE"
echo " Source Base   : ${SRC_ROOT:-Fresh Alpine ${ALPINE_VERSION} Minirootfs}"
echo "======================================================================"

# Verify host dependencies
for tool in fakeroot mkfs.ext4 fallocate; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "Error: Required host tool '$tool' is not installed." >&2
        exit 1
    fi
done

mkdir -p "$OUT_DIR"
mkdir -p "$BUILD_DIR"

# 1. Populate base root
if [ -n "$SRC_ROOT" ]; then
    echo "[1/9] Syncing base rootfs from $SRC_ROOT..."
    cp -a "$SRC_ROOT"/* "$BUILD_DIR/"
else
    mkdir -p "$CACHE_DIR"
    if [ ! -f "$CACHE_DIR/$ALPINE_TAR" ]; then
        echo "[1/9] Downloading Alpine Linux ${ALPINE_VERSION} aarch64 minirootfs..."
        wget -c "$DOWNLOAD_URL" -O "$CACHE_DIR/$ALPINE_TAR"
    else
        echo "[1/9] Using cached Alpine minirootfs: $CACHE_DIR/$ALPINE_TAR"
    fi
    echo "       Extracting minirootfs into build tree..."
    tar -xpf "$CACHE_DIR/$ALPINE_TAR" --numeric-owner -C "$BUILD_DIR"
fi

# 2. Configure Users & Inittab Autologin
echo "[2/9] Configuring users and inittab autologin..."
# Allow root login without password for headless debug
if [ -f "$BUILD_DIR/etc/shadow" ]; then
    sed -i 's|^root:[^:]*:|root::|' "$BUILD_DIR/etc/shadow"
fi

# Configure inittab for emergency console autologin
cat << 'INITTAB' > "$BUILD_DIR/etc/inittab"
::sysinit:/sbin/openrc sysinit
::wait:/sbin/openrc boot
::wait:/sbin/openrc default

tty1::respawn:/bin/sh -l
ttyGS0::respawn:/bin/sh -l
tty0::respawn:/bin/sh -l

::ctrlaltdel:/sbin/reboot
::shutdown:/sbin/openrc shutdown
INITTAB

# Ensure non-root 'user' exists with UID 1000
if ! grep -q "^user:" "$BUILD_DIR/etc/passwd" 2>/dev/null; then
    echo "user:x:1000:1000:User:/home/user:/bin/sh" >> "$BUILD_DIR/etc/passwd"
    echo "user::19000:0:99999:7:::" >> "$BUILD_DIR/etc/shadow"
    echo "user:x:1000:" >> "$BUILD_DIR/etc/group"
fi
for grp in wheel audio video input dialout plugdev disk; do
    if grep -q "^${grp}:" "$BUILD_DIR/etc/group" 2>/dev/null; then
        sed -i "s/^${grp}:.*/&,user/" "$BUILD_DIR/etc/group"
        sed -i "s/,user,user/,user/" "$BUILD_DIR/etc/group"
    else
        echo "${grp}:x:999:user" >> "$BUILD_DIR/etc/group"
    fi
done

# 3. Setup OpenRC Runlevels
echo "[3/9] Setting up OpenRC service links..."
mkdir -p "$BUILD_DIR/etc/runlevels/sysinit" "$BUILD_DIR/etc/runlevels/boot" "$BUILD_DIR/etc/runlevels/default"

for s in devfs dmesg udev udev-trigger udev-settle; do
    [ -f "$BUILD_DIR/etc/init.d/$s" ] && ln -sf "/etc/init.d/$s" "$BUILD_DIR/etc/runlevels/sysinit/$s"
done

for s in bootmisc hostname modules sysctl syslog wpa_supplicant wpa_cli networking urandom mtk-wmt-loader; do
    [ -f "$BUILD_DIR/etc/init.d/$s" ] && ln -sf "/etc/init.d/$s" "$BUILD_DIR/etc/runlevels/boot/$s"
done

for s in local dbus bluetooth mtk-bt-bridge mtk-sensor-proxy brightnessctl sshd tinydm hwservicemanager vndservicemanager rd-configstore android-omx mtk-power-hal android-graphics-allocator mtk-camera-hal mtk-mnld android-gnss-hal gnss-bridge gpsd; do
    [ -f "$BUILD_DIR/etc/init.d/$s" ] && ln -sf "/etc/init.d/$s" "$BUILD_DIR/etc/runlevels/default/$s"
done

# 4. Hostname, DNS, and FSTAB
echo "[4/9] Configuring hostname, DNS, and fstab..."
echo "alpine-blossom" > "$BUILD_DIR/etc/hostname"

cat << 'RESOLV' > "$BUILD_DIR/etc/resolv.conf"
nameserver 1.1.1.1
nameserver 8.8.8.8
RESOLV

cat << 'FSTAB' > "$BUILD_DIR/etc/fstab"
/dev/loop0      /       ext4    defaults,noatime,errors=remount-ro 0 1
/dev/mmcblk1p1  /boot   auto    defaults,noatime 0 0
FSTAB

# 5. Network & Sanitized Wi-Fi
echo "[5/9] Configuring networking and Wi-Fi..."
cat << 'INTERFACES' > "$BUILD_DIR/etc/network/interfaces"
auto lo
iface lo inet loopback

auto wlan0
iface wlan0 inet dhcp
INTERFACES

mkdir -p "$BUILD_DIR/etc/conf.d"
cat << 'WPACONF_D' > "$BUILD_DIR/etc/conf.d/wpa_supplicant"
wpa_supplicant_if="wlan0"
wpa_supplicant_args="-Dnl80211"
wpa_supplicant_conf="/etc/wpa_supplicant/wpa_supplicant.conf"
wpa_supplicant_dbus=no
WPACONF_D

cat << 'WPACLI_D' > "$BUILD_DIR/etc/conf.d/wpa_cli"
WPACLI_OPTS="-a /etc/wpa_supplicant/wpa_cli.sh"
WPACLI_D

mkdir -p "$BUILD_DIR/etc/wpa_supplicant"
if [ -n "${WIFI_SSID:-}" ] && [ -n "${WIFI_PSK:-}" ]; then
    cat << WPAEOF > "$BUILD_DIR/etc/wpa_supplicant/wpa_supplicant.conf"
ctrl_interface=/var/run/wpa_supplicant
update_config=1

network={
	ssid="${WIFI_SSID}"
	psk="${WIFI_PSK}"
}
WPAEOF
else
    cat << 'WPAEOF' > "$BUILD_DIR/etc/wpa_supplicant/wpa_supplicant.conf"
ctrl_interface=/var/run/wpa_supplicant
update_config=1

# Configure Wi-Fi via:
#   wpa_passphrase "SSID" "PASSWORD" >> /etc/wpa_supplicant/wpa_supplicant.conf
#   rc-service wpa_supplicant restart
WPAEOF
fi

cat << 'WPACLISH' > "$BUILD_DIR/etc/wpa_supplicant/wpa_cli.sh"
#!/bin/sh
# Event hook for wpa_supplicant -> udhcpc on Alpine Linux
IFNAME="${1}"
ACTION="${2}"
DHCPIDFILE="/var/run/udhcpc.${IFNAME}.pid"

case "${ACTION}" in
	CONNECTED)
		logger -t wpa_cli "Interface ${IFNAME} CONNECTED: acquiring DHCP lease..."
		if [ -e "${DHCPIDFILE}" ]; then
			read -r DHCPID < "${DHCPIDFILE}"
			kill -USR1 "${DHCPID}" 2>/dev/null || udhcpc -b -R -p "${DHCPIDFILE}" -i "${IFNAME}"
		else
			udhcpc -b -R -p "${DHCPIDFILE}" -i "${IFNAME}"
		fi
		;;
	DISCONNECTED)
		logger -t wpa_cli "Interface ${IFNAME} DISCONNECTED"
		if [ -e "${DHCPIDFILE}" ]; then
			read -r DHCPID < "${DHCPIDFILE}"
			kill -USR2 "${DHCPID}" 2>/dev/null
		fi
		;;
esac
WPACLISH
chmod +x "$BUILD_DIR/etc/wpa_supplicant/wpa_cli.sh"

# 6. SSH Configuration & Optional Authorized Key
echo "[6/9] Configuring SSH server..."
if [ -f "$BUILD_DIR/etc/ssh/sshd_config" ]; then
    sed -i 's/^#PermitRootLogin.*/PermitRootLogin yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    sed -i 's/^#PubkeyAuthentication.*/PubkeyAuthentication yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    sed -i 's/^#PasswordAuthentication.*/PasswordAuthentication yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    grep -q "PermitEmptyPasswords yes" "$BUILD_DIR/etc/ssh/sshd_config" || echo "PermitEmptyPasswords yes" >> "$BUILD_DIR/etc/ssh/sshd_config"
fi

mkdir -p "$BUILD_DIR/root/.ssh" "$BUILD_DIR/home/user/.ssh"
chmod 0700 "$BUILD_DIR/root/.ssh" "$BUILD_DIR/home/user/.ssh"

# Install host SSH key if provided or detected
HOST_KEY=""
if [ -n "${SSH_PUBKEY_FILE:-}" ] && [ -f "$SSH_PUBKEY_FILE" ]; then
    HOST_KEY="$SSH_PUBKEY_FILE"
elif [ -f "$HOME/.ssh/id_ed25519.pub" ]; then
    HOST_KEY="$HOME/.ssh/id_ed25519.pub"
elif [ -f "$HOME/.ssh/id_rsa.pub" ]; then
    HOST_KEY="$HOME/.ssh/id_rsa.pub"
fi
if [ -n "$HOST_KEY" ]; then
    echo "       Pre-authorizing SSH public key from $HOST_KEY"
    cat "$HOST_KEY" > "$BUILD_DIR/root/.ssh/authorized_keys"
    cat "$HOST_KEY" > "$BUILD_DIR/home/user/.ssh/authorized_keys"
    chmod 0600 "$BUILD_DIR/root/.ssh/authorized_keys" "$BUILD_DIR/home/user/.ssh/authorized_keys"
fi

# 7. Provision Alpine GPU/X11 packages
echo "[7/9] Provisioning Alpine GPU/X11 packages..."
gpu_provision_alpine_packages "$BUILD_DIR"

if [ -x "$BUILD_DIR/sbin/openrc" ] && [ ! -e "$BUILD_DIR/bin/openrc" ]; then
    mkdir -p "$BUILD_DIR/bin"
    ln -sf /sbin/openrc "$BUILD_DIR/bin/openrc"
fi

if [ "${BUILD_GPU_BENCHMARK:-0}" = "1" ]; then
    echo "       Building gpu_fps_benchmark for the target..."
    "$SCRIPT_DIR/build-gpu-benchmark.sh"
fi

# 8. Apply Companion Repository Overlay & Firmwares
echo "[8/9] Applying repository overlay, firmwares, and GPU assets..."
if [ -d "$REPO_DIR/overlay" ]; then
    cp -av "$REPO_DIR/overlay/"* "$BUILD_DIR/"
fi

# Fix permissions
find "$BUILD_DIR/usr/bin" -type f -name "sxmo_*" -exec chmod 755 {} + 2>/dev/null || true
find "$BUILD_DIR/usr/local/bin" -type f -exec chmod 755 {} + 2>/dev/null || true
find "$BUILD_DIR/etc/local.d" -type f -name "*.start" -exec chmod 755 {} + 2>/dev/null || true
find "$BUILD_DIR/etc/profile.d" -type f -name "*.sh" -exec chmod 755 {} + 2>/dev/null || true
[ -f "$BUILD_DIR/etc/init.d/mtk-gpu-dvfs" ] && chmod 755 "$BUILD_DIR/etc/init.d/mtk-gpu-dvfs"
[ -f "$BUILD_DIR/usr/local/bin/gpu-dvfs.sh" ] && chmod 755 "$BUILD_DIR/usr/local/bin/gpu-dvfs.sh"
find "$BUILD_DIR/home/user/.config/sxmo/hooks" -type f -name "*.sh" -exec chmod 755 {} + 2>/dev/null || true
[ -f "$BUILD_DIR/home/user/.xinitrc" ] && chmod 755 "$BUILD_DIR/home/user/.xinitrc"
if [ -f "$SCRIPT_DIR/check-gpu.sh" ]; then
    cp -a "$SCRIPT_DIR/check-gpu.sh" "$BUILD_DIR/usr/local/bin/check-gpu"
    chmod 755 "$BUILD_DIR/usr/local/bin/check-gpu"
fi
# Ensure SUID on mtk_fm daemon for non-root audio control
[ -f "$BUILD_DIR/usr/local/bin/mtk_fm" ] && chmod 4755 "$BUILD_DIR/usr/local/bin/mtk_fm"

# Copy kernel firmwares if available
FW_DIR="${FW_DIR:-${REPO_DIR}/../kernel_xiaomi_blossom_linux/firmware}"
if [ -d "$FW_DIR" ]; then
    echo "       Embedding device firmwares from $FW_DIR..."
    mkdir -p "$BUILD_DIR/lib/firmware"
    cp -an "$FW_DIR"/* "$BUILD_DIR/lib/firmware/" 2>/dev/null || true
    mkdir -p "$BUILD_DIR/vendor" "$BUILD_DIR/system/etc"
    ln -sfT /lib/firmware "$BUILD_DIR/vendor/firmware" 2>/dev/null || true
    ln -sfT /lib/firmware "$BUILD_DIR/system/etc/firmware" 2>/dev/null || true
fi

# Stage the validated native HIDL OMX backend if the cross-sysroot is present;
# otherwise overlay/usr/lib/libdroidmedia.so provides the pre-staged binary.
if [ "${BUILD_NATIVE_OMX:-1}" = "1" ] && [ -x "$SCRIPT_DIR/build-native-omx.sh" ] && [ -d "$WORKSPACE_DIR/alpine-rootfs/target-sysroot" ]; then
    echo "       Staging native OMX droidmedia backend..."
    "$SCRIPT_DIR/build-native-omx.sh"
fi

# Stage PowerVR blobs, libhybris outputs, and gralloc symlinks.
if [ "${STAGE_GPU_ASSETS:-1}" = "1" ]; then
    "$SCRIPT_DIR/stage-gpu-assets.sh" "$BUILD_DIR"
else
    echo "       Skipping GPU asset staging (STAGE_GPU_ASSETS=0)."
fi

if [ "${STAGE_GLX_MODULES:-1}" = "1" ] && [ -f "$SCRIPT_DIR/stage-glx-hybris.sh" ]; then
    "$SCRIPT_DIR/stage-glx-hybris.sh" "$BUILD_DIR"
else
    echo "       Skipping libhybris Xorg module staging (STAGE_GLX_MODULES=0)."
fi

# 9. Create ext4 loop image
echo "[9/9] Generating ext4 filesystem image ($IMAGE_SIZE)..."
rm -f "$IMAGE"
fallocate -l "$IMAGE_SIZE" "$IMAGE"
fakeroot mkfs.ext4 -O ^orphan_file -F -L "$IMAGE_LABEL" -d "$BUILD_DIR" "$IMAGE"
chmod 0666 "$IMAGE"

echo "======================================================================"
echo " SUCCESS: Rootfs image created successfully!"
echo " Location: $IMAGE"
ls -lh "$IMAGE"
echo "======================================================================"
