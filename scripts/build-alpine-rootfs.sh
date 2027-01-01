#!/bin/bash
# ==============================================================================
# build-alpine-rootfs.sh - Build 5 GiB ext4 rootfs image for Xiaomi Redmi 9A
# Compatible with loopback boot (/dev/loop0) on microSD external storage
# ==============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

# Load declarative package list before sourcing gpu-common.sh (which sets a fallback default)
PACKAGES_CONF="${PACKAGES_CONF:-$SCRIPT_DIR/packages.conf}"
SERVICES_CONF="${SERVICES_CONF:-$SCRIPT_DIR/services.conf}"
if [ -z "${GPU_ALPINE_PACKAGES:-}" ] && [ -f "$PACKAGES_CONF" ]; then
    GPU_ALPINE_PACKAGES="$(grep -vE '^\s*(#|$)' "$PACKAGES_CONF" | tr '\n' ' ')"
    export GPU_ALPINE_PACKAGES
fi

. "$SCRIPT_DIR/gpu-common.sh"

# Configuration & Defaults
OUT_DIR="${OUT_DIR:-${REPO_DIR}/out}"
IMAGE="${1:-${OUT_IMAGE:-${OUT_DIR}/linux-rootfs.ext4}}"
IMAGE_SIZE="${IMAGE_SIZE:-14G}"
IMAGE_LABEL="${IMAGE_LABEL:-alpine-rootfs}"
ALPINE_VERSION="${ALPINE_VERSION:-3.24.0}"
ALPINE_BRANCH="v${ALPINE_VERSION%.*}"
ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/${ALPINE_BRANCH}/releases/aarch64}"
ALPINE_TAR="alpine-minirootfs-${ALPINE_VERSION}-aarch64.tar.gz"
DOWNLOAD_URL="${ALPINE_MIRROR}/${ALPINE_TAR}"
CACHE_DIR="${CACHE_DIR:-/tmp/alpine_blossom_cache}"

# Auto-fetch static apk binary for host architecture if apk is not installed
ensure_host_apk() {
    if [ -n "${APK:-}" ] && [ -x "$APK" ]; then
        return 0
    fi
    if command -v apk >/dev/null 2>&1; then
        export APK="$(command -v apk)"
        return 0
    fi
    mkdir -p "$CACHE_DIR"
    if [ -x "$CACHE_DIR/apk.static" ]; then
        export APK="$CACHE_DIR/apk.static"
        return 0
    fi
    host_arch="$(uname -m)"
    echo "       Fetching static apk-tools (${host_arch}) into $CACHE_DIR..."
    main_repo="https://dl-cdn.alpinelinux.org/alpine/${ALPINE_BRANCH}/main/${host_arch}"
    wget -q "${main_repo}/APKINDEX.tar.gz" -O "$CACHE_DIR/APKINDEX.tar.gz" || true
    apk_pkg="$(tar -xzO -f "$CACHE_DIR/APKINDEX.tar.gz" APKINDEX 2>/dev/null | awk '/^P:apk-tools-static$/{f=1} f && /^V:/{v=substr($0,3); print "apk-tools-static-" v ".apk"; f=0}' | head -n 1)"
    rm -f "$CACHE_DIR/APKINDEX.tar.gz"
    if [ -n "$apk_pkg" ]; then
        wget -q "${main_repo}/${apk_pkg}" -O "$CACHE_DIR/${apk_pkg}" && \
            tar -xzf "$CACHE_DIR/${apk_pkg}" -C "$CACHE_DIR" sbin/apk.static 2>/dev/null || true
        [ -f "$CACHE_DIR/sbin/apk.static" ] && mv "$CACHE_DIR/sbin/apk.static" "$CACHE_DIR/apk.static" && rmdir "$CACHE_DIR/sbin" 2>/dev/null || true
        if [ -x "$CACHE_DIR/apk.static" ]; then
            chmod +x "$CACHE_DIR/apk.static"
            export APK="$CACHE_DIR/apk.static"
            return 0
        fi
    fi
    echo "WARNING: Could not auto-fetch apk.static; package provisioning may be skipped." >&2
}

SRC_ROOT="${BASE_ROOT:-}"

BUILD_DIR="${BUILD_DIR:-${OUT_DIR}/.blossom_rootfs_build_$$}"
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
for grp in wheel audio video input dialout plugdev disk seat; do
    if grep -q "^${grp}:" "$BUILD_DIR/etc/group" 2>/dev/null; then
        sed -i "s/^${grp}:.*/&,user/" "$BUILD_DIR/etc/group"
        sed -i "s/,user,user/,user/" "$BUILD_DIR/etc/group"
    else
        echo "${grp}:x:999:user" >> "$BUILD_DIR/etc/group"
    fi
done

# 3. OpenRC Runlevels helper (called after packages + overlay are installed)
setup_openrc_runlevels() {
    echo "[3/9] Setting up OpenRC service links..."
    mkdir -p "$BUILD_DIR/etc/runlevels/sysinit" "$BUILD_DIR/etc/runlevels/boot" "$BUILD_DIR/etc/runlevels/default"

    if [ -f "$SERVICES_CONF" ]; then
        while read -r runlevel svc; do
            case "$runlevel" in
                ""|\#*) continue ;;
            esac
            [ -f "$BUILD_DIR/etc/init.d/$svc" ] && ln -sf "/etc/init.d/$svc" "$BUILD_DIR/etc/runlevels/$runlevel/$svc"
        done < "$SERVICES_CONF"
    fi
}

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

# 5. Network & Sanitized Wi-Fi (applied after overlay/ so env overrides are never clobbered)
write_network_config() {
    echo "[5/9] Configuring networking and Wi-Fi..."
    mkdir -p "$BUILD_DIR/etc/network" "$BUILD_DIR/etc/conf.d" "$BUILD_DIR/etc/wpa_supplicant"

    if [ -n "${WIFI_IP:-}" ] && [ -n "${WIFI_SSID:-}" ]; then
        # Smart per-SSID static IP: only this SSID uses static IP, other Wi-Fi networks use DHCP
        cat << NETEOF > "$BUILD_DIR/etc/network/interfaces"
auto lo
iface lo inet loopback

auto wlan0
iface wlan0 inet dhcp
NETEOF
        cat << WSEOF > "$BUILD_DIR/etc/network/wifi-static.conf"
# Per-SSID static IP overrides (all other SSIDs use DHCP)
${WIFI_SSID} ${WIFI_IP}/24 ${WIFI_GATEWAY:-192.168.1.1} ${WIFI_DNS:-1.1.1.1}
WSEOF
    elif [ -n "${WIFI_IP:-}" ]; then
        cat << NETEOF > "$BUILD_DIR/etc/network/interfaces"
auto lo
iface lo inet loopback

auto wlan0
iface wlan0 inet static
	address ${WIFI_IP}
	netmask ${WIFI_NETMASK:-255.255.255.0}
	gateway ${WIFI_GATEWAY:-192.168.1.1}
NETEOF
    else
        cat << 'NETEOF' > "$BUILD_DIR/etc/network/interfaces"
auto lo
iface lo inet loopback

auto wlan0
iface wlan0 inet dhcp
NETEOF
    fi

    if [ -n "${WIFI_DNS:-}" ]; then
        : > "$BUILD_DIR/etc/resolv.conf"
        for ns in $WIFI_DNS; do
            echo "nameserver $ns" >> "$BUILD_DIR/etc/resolv.conf"
        done
    fi
}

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

# Keep wpa_cli.sh from overlay/ (supports per-SSID static IP + DHCP fallback)

# 6. Pre-create SSH directories & Optional Authorized Key
echo "[6/9] Preparing SSH authorized_keys..."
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

# 7. Provision Alpine packages
echo "[7/9] Provisioning Alpine packages..."
ensure_host_apk
gpu_provision_alpine_packages "$BUILD_DIR"

# Configure sshd after openssh package is installed
if [ -f "$BUILD_DIR/etc/ssh/sshd_config" ]; then
    sed -i 's/^#PermitRootLogin.*/PermitRootLogin yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    sed -i 's/^#PubkeyAuthentication.*/PubkeyAuthentication yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    sed -i 's/^#PasswordAuthentication.*/PasswordAuthentication yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    sed -i 's/^#PermitEmptyPasswords.*/PermitEmptyPasswords yes/' "$BUILD_DIR/etc/ssh/sshd_config"
    grep -q "^PermitEmptyPasswords yes" "$BUILD_DIR/etc/ssh/sshd_config" || echo "PermitEmptyPasswords yes" >> "$BUILD_DIR/etc/ssh/sshd_config"
fi

# Ensure system users/groups normally created by apk .pre-install/--scripts
# (cross-arch apk add --no-scripts skips them)
ensure_sys_user() {
    local name="$1" uid="$2"
    if ! grep -q "^${name}:" "$BUILD_DIR/etc/group" 2>/dev/null; then
        echo "${name}:x:${uid}:" >> "$BUILD_DIR/etc/group"
    fi
    if ! grep -q "^${name}:" "$BUILD_DIR/etc/passwd" 2>/dev/null; then
        echo "${name}:x:${uid}:${uid}:${name}:/dev/null:/sbin/nologin" >> "$BUILD_DIR/etc/passwd"
        echo "${name}:!:19000:0:99999:7:::" >> "$BUILD_DIR/etc/shadow"
    fi
}
ensure_sys_user messagebus 101
ensure_sys_user klogd 102
ensure_sys_user dnsmasq 103
ensure_sys_user polkitd 104
ensure_sys_user sshd 22
ensure_sys_group() {
    local name="$1" gid="$2"
    if ! grep -q "^${name}:" "$BUILD_DIR/etc/group" 2>/dev/null; then
        echo "${name}:x:${gid}:" >> "$BUILD_DIR/etc/group"
    fi
}
ensure_sys_group pipewire 105
ensure_sys_group seat 106

if [ -x "$BUILD_DIR/sbin/openrc" ] && [ ! -e "$BUILD_DIR/bin/openrc" ]; then
    mkdir -p "$BUILD_DIR/bin"
    ln -sf /sbin/openrc "$BUILD_DIR/bin/openrc"
fi

if [ "${BUILD_GPU_BENCHMARK:-0}" = "1" ]; then
    echo "       Building gpu_fps_benchmark for the target..."
    "$SCRIPT_DIR/build-gpu-benchmark.sh"
fi

# 8. Apply Companion Repository Overlay & Firmwares
echo "[8/9] Applying repository overlay, firmwares, Android HALs, and GPU assets..."
# Stage 32-bit Android 10 HAL binaries/libs (for hwservicemanager, servicemanager,
# android-omx, camerahalserver, modem ccci_*/gsm0710muxd, gnss/mnld) before overlay/
# so overlay shims (libmodem_prop_shim.so, libgnss_prop_shim.so) always win.
STOCK_DUMP="${STOCK_DUMP_DIR:-$WORKSPACE_DIR/Redmi9A-Stock-Android-10}"
if [ -d "$STOCK_DUMP" ]; then
    echo "       Staging 32-bit Android 10 HALs from $STOCK_DUMP..."
    mkdir -p "$BUILD_DIR/system/bin" "$BUILD_DIR/system/lib" "$BUILD_DIR/system/etc" "$BUILD_DIR/vendor/bin" "$BUILD_DIR/vendor/lib" "$BUILD_DIR/vendor/etc"
    for bin in hwservicemanager servicemanager; do
        [ -f "$STOCK_DUMP/system/system/bin/$bin" ] && cp -a "$STOCK_DUMP/system/system/bin/$bin" "$BUILD_DIR/system/bin/$bin"
    done
    if [ -s "$STOCK_DUMP/system/system/bin/bootstrap/linker" ]; then
        cp -a "$STOCK_DUMP/system/system/bin/bootstrap/linker" "$BUILD_DIR/system/bin/linker"
    elif [ -s "$STOCK_DUMP/system/system/bin/linker" ]; then
        cp -a "$STOCK_DUMP/system/system/bin/linker" "$BUILD_DIR/system/bin/linker"
    fi
    [ -d "$STOCK_DUMP/system/system/lib" ] && cp -a "$STOCK_DUMP/system/system/lib/." "$BUILD_DIR/system/lib/"
    for lib in libc.so libdl.so libm.so; do
        [ -s "$STOCK_DUMP/system/system/lib/bootstrap/$lib" ] && cp -a "$STOCK_DUMP/system/system/lib/bootstrap/$lib" "$BUILD_DIR/system/lib/$lib"
    done
    [ -d "$STOCK_DUMP/system/system/etc/vintf" ] && cp -a "$STOCK_DUMP/system/system/etc/vintf" "$BUILD_DIR/system/etc/"
    [ -d "$STOCK_DUMP/system/system/etc/selinux" ] && cp -a "$STOCK_DUMP/system/system/etc/selinux" "$BUILD_DIR/system/etc/"
    [ -f "$STOCK_DUMP/system/system/etc/ld.config.29.txt" ] && cp -a "$STOCK_DUMP/system/system/etc/ld.config.29.txt" "$BUILD_DIR/system/etc/"
    [ -d "$STOCK_DUMP/vendor/bin" ] && cp -a "$STOCK_DUMP/vendor/bin/." "$BUILD_DIR/vendor/bin/"
    [ -d "$STOCK_DUMP/vendor/lib" ] && cp -a "$STOCK_DUMP/vendor/lib/." "$BUILD_DIR/vendor/lib/"
    [ -d "$STOCK_DUMP/vendor/etc" ] && cp -a "$STOCK_DUMP/vendor/etc/." "$BUILD_DIR/vendor/etc/"
fi
ANDROID16_DUMP="${ANDROID_DUMP_DIR:-$WORKSPACE_DIR/CR-Droid-Android16}"
if [ -f "$ANDROID16_DUMP/system/system/bin/bootstrap/linker64" ]; then
    mkdir -p "$BUILD_DIR/system/bin"
    cp -a "$ANDROID16_DUMP/system/system/bin/bootstrap/linker64" "$BUILD_DIR/system/bin/linker64"
fi

if [ -d "$REPO_DIR/overlay" ]; then
    cp -av "$REPO_DIR/overlay/"* "$BUILD_DIR/"
fi

# Fix permissions
find "$BUILD_DIR/etc/init.d" -type f -exec chmod 755 {} + 2>/dev/null || true
find "$BUILD_DIR/system/bin" -type f -exec chmod 755 {} + 2>/dev/null || true
find "$BUILD_DIR/vendor/bin" -type f -exec chmod 755 {} + 2>/dev/null || true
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

write_network_config
setup_openrc_runlevels

# Ensure tinydm has a default session symlink if an X11/Wayland session is installed
if [ ! -e "$BUILD_DIR/var/lib/tinydm/default-session.desktop" ]; then
    for sess in \
        /usr/share/xsessions/sxmo.desktop \
        /usr/share/wayland-sessions/swmo.desktop \
        /usr/share/wayland-sessions/sxmo.desktop; do
        if [ -f "$BUILD_DIR$sess" ]; then
            mkdir -p "$BUILD_DIR/var/lib/tinydm"
            ln -sf "$sess" "$BUILD_DIR/var/lib/tinydm/default-session.desktop"
            break
        fi
    done
fi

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

# Stage the validated native HIDL OMX backend if a cross-sysroot is explicitly provided;
# otherwise overlay/usr/lib/libdroidmedia.so provides the pre-staged binary.
if [ "${BUILD_NATIVE_OMX:-0}" = "1" ] && [ -x "$SCRIPT_DIR/build-native-omx.sh" ] && [ -n "${GPU_SYSROOT:-}" ] && [ -d "${GPU_SYSROOT:-}" ]; then
    echo "       Staging native OMX droidmedia backend..."
    "$SCRIPT_DIR/build-native-omx.sh"
fi

# Stage PowerVR blobs, libhybris outputs, and gralloc symlinks.
if [ "${STAGE_GPU_ASSETS:-1}" = "1" ]; then
    "$SCRIPT_DIR/stage-gpu-assets.sh" "$BUILD_DIR"
else
    echo "       Skipping GPU asset staging (STAGE_GPU_ASSETS=0)."
fi

if [ "${STAGE_GLX_MODULES:-0}" = "1" ] && [ -f "$SCRIPT_DIR/stage-glx-hybris.sh" ]; then
    "$SCRIPT_DIR/stage-glx-hybris.sh" "$BUILD_DIR"
fi

# 9. Create ext4 loop image
echo "[9/9] Generating ext4 filesystem image ($IMAGE_SIZE)..."
# Ensure non-root mkfs.ext4 can read execute-only binaries (e.g. Alpine bbsuid 4111)
find "$BUILD_DIR" -type f ! -perm -u+r -exec chmod u+r {} + 2>/dev/null || true
rm -f "$IMAGE"
fallocate -l "$IMAGE_SIZE" "$IMAGE"
fakeroot sh -c '
    [ -d "$1/home/user" ] && chown -R 1000:1000 "$1/home/user"
    for suid_bin in "$1/bin/bbsuid" "$1/usr/bin/doas" "$1/usr/bin/sudo" "$1/usr/local/bin/mtk_fm"; do
        [ -f "$suid_bin" ] && chmod 4755 "$suid_bin"
    done
    if [ -f "$1/usr/libexec/dbus-daemon-launch-helper" ]; then
        chown 0:101 "$1/usr/libexec/dbus-daemon-launch-helper"
        chmod 4750 "$1/usr/libexec/dbus-daemon-launch-helper"
    fi
    mkfs.ext4 -O ^orphan_file -F -L "$2" -d "$1" "$3"
' -- "$BUILD_DIR" "$IMAGE_LABEL" "$IMAGE"
chmod 0666 "$IMAGE"

echo "======================================================================"
echo " SUCCESS: Rootfs image created successfully!"
echo " Location: $IMAGE"
ls -lh "$IMAGE"
echo "======================================================================"
