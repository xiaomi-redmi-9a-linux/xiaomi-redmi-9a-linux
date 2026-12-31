#!/bin/sh
# Shared GPU provisioning helpers for the Redmi 9A Alpine/Sxmo image.
# Source this file from a shell script, then call gpu_provision_alpine_packages()
# or gpu_stage_assets() with the target rootfs directory as the first argument.

GPU_ALPINE_PACKAGES="${GPU_ALPINE_PACKAGES:-alpine-base openrc eudev dbus openssh wpa_supplicant xorg-server xf86-video-fbdev xf86-input-libinput mesa-egl mesa-gles mesa-gl mesa-dri-gallium mesa-gbm mesa-utils mesa-demos vulkan-loader vulkan-tools picom e2fsprogs-extra webkit2gtk-4.1 gstreamer gst-plugins-good font-noto-cjk}"
GPU_ALPINE_REPO_VERSION="${GPU_ALPINE_REPO_VERSION:-}"
GPU_STAGE_DIR_NAME="${GPU_STAGE_DIR_NAME:-libhybris-stage}"

gpu_log() {
	printf '%s\n' "$*"
}

gpu_warn() {
	printf 'WARNING: %s\n' "$*" >&2
}

gpu_die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

gpu_provision_alpine_packages() {
	root_dir="$1"

	[ "${PROVISION_GPU_PACKAGES:-1}" = "1" ] || {
		gpu_log "Skipping Alpine GPU package provisioning (PROVISION_GPU_PACKAGES=0)."
		return 0
	}

	APK_BIN="${APK:-apk}"
	if [ ! -x "$APK_BIN" ] && ! command -v "$APK_BIN" >/dev/null 2>&1; then
		gpu_warn "Host '$APK_BIN' not found; install these packages on the device manually: $GPU_ALPINE_PACKAGES"
		return 0
	fi

	if [ -z "$GPU_ALPINE_REPO_VERSION" ]; then
		alpine_version="${ALPINE_VERSION:-3.24.0}"
		GPU_ALPINE_REPO_VERSION="v${alpine_version%.*}"
	fi

	if [ ! -f "$root_dir/etc/apk/repositories" ]; then
		mkdir -p "$root_dir/etc/apk"
		cat > "$root_dir/etc/apk/repositories" <<EOF
https://dl-cdn.alpinelinux.org/alpine/${GPU_ALPINE_REPO_VERSION}/main
https://dl-cdn.alpinelinux.org/alpine/${GPU_ALPINE_REPO_VERSION}/community
EOF
	fi

	gpu_log "Installing Alpine GPU/X11 packages into $root_dir..."

	set -- "$APK_BIN" --root "$root_dir" --arch "${APK_ARCH:-aarch64}"
	if [ -n "${APK_KEYS_DIR:-}" ]; then
		set -- "$@" --keys-dir "$APK_KEYS_DIR"
	fi
	if [ -n "${CACHE_DIR:-}" ]; then
		mkdir -p "$CACHE_DIR"
		set -- "$@" --cache-dir "$CACHE_DIR"
	fi
	if [ "${APK_ALLOW_UNTRUSTED:-0}" = "1" ]; then
		set -- "$@" --allow-untrusted
	fi
	# A cross-root install cannot execute aarch64 package triggers on an
	# x86_64 host.  They will be replayed by apk on first boot; allow an
	# explicit override for native installs.
	if [ "${APK_RUN_SCRIPTS:-0}" = "1" ]; then
		# shellcheck disable=SC2086
		set -- "$@" add $GPU_ALPINE_PACKAGES
	else
		# shellcheck disable=SC2086
		set -- "$@" add --no-scripts $GPU_ALPINE_PACKAGES
	fi
	"$@"
}

gpu_copy_file() {
	src="$1"
	dst="$2"
	required="$3"

	if [ -f "$src" ]; then
		mkdir -p "$(dirname "$dst")"
		cp -a "$src" "$dst"
		return 0
	fi

	if [ "$required" = "1" ]; then
		gpu_die "Required GPU asset missing: $src"
	fi
	gpu_warn "Optional GPU asset not found: $src"
	return 0
}

gpu_ensure_prop() {
	prop_file="$1"
	prop_key="$2"
	prop_value="$3"

	mkdir -p "$(dirname "$prop_file")"
	[ -f "$prop_file" ] || : > "$prop_file"
	if grep -q "^${prop_key}=" "$prop_file"; then
		sed -i "s|^${prop_key}=.*|${prop_key}=${prop_value}|" "$prop_file"
	else
		printf '%s=%s\n' "$prop_key" "$prop_value" >> "$prop_file"
	fi
}

gpu_stage_assets() {
	root_dir="$1"
	script_dir="$2"
	repo_dir="$3"

	workspace_dir="$(cd "$repo_dir/.." && pwd)"
	android_dump="${ANDROID_DUMP_DIR:-$workspace_dir/CR-Droid-Android16}"
	require_assets="${REQUIRE_GPU_ASSETS:-1}"

	gpu_log "Staging GPU blobs and libhybris artifacts into $root_dir..."

	# Android 16 PowerVR DDK 1.13@5776728 userspace blobs.
	gpu_copy_file "$android_dump/vendor/lib64/egl/libEGL_mtk.so" "$root_dir/vendor/lib64/egl/libEGL_mtk.so" "$require_assets"
	gpu_copy_file "$android_dump/vendor/lib64/egl/libGLESv2_mtk.so" "$root_dir/vendor/lib64/egl/libGLESv2_mtk.so" "$require_assets"
	gpu_copy_file "$android_dump/vendor/lib64/egl/libGLESv1_CM_mtk.so" "$root_dir/vendor/lib64/egl/libGLESv1_CM_mtk.so" "0"
	gpu_copy_file "$android_dump/vendor/lib64/hw/gralloc.rogue.so" "$root_dir/vendor/lib64/hw/gralloc.rogue.so" "$require_assets"
	gpu_copy_file "$android_dump/vendor/lib64/hw/hwcomposer.mt6765.so" "$root_dir/vendor/lib64/hw/hwcomposer.mt6765.so" "0"
	gpu_copy_file "$android_dump/vendor/lib64/hw/vulkan.mt6765.so" "$root_dir/vendor/lib64/hw/vulkan.mt6765.so" "0"

	# The HWC DDX and libhybris HAL loader pull in additional Android vendor
	# libraries beyond the EGL/gralloc blobs above. Mirror the complete 64-bit
	# vendor tree so the image gets the same dependency closure that was used
	# during secondary-display validation.
	if [ -d "$android_dump/vendor/lib64" ]; then
		gpu_log "  Android vendor lib64: $android_dump/vendor/lib64"
		mkdir -p "$root_dir/vendor/lib64"
		cp -a "$android_dump/vendor/lib64/." "$root_dir/vendor/lib64/"
	fi

	# Android 16 moved the real bionic runtime into bootstrap/. libhybris must
	# see these names at /system/lib64 and needs build.prop for HAL discovery.
	# Mirror the whole Android system lib64 tree because the Vulkan loader and
	# its native-loader/native-bridge dependencies must match the validated
	# secondary-display image.  The real bionic runtime is copied over the
	# zero-length placeholders immediately below.
	mkdir -p "$root_dir/system/lib64"
	if [ -d "$android_dump/system/system/lib64" ]; then
		gpu_log "  Android system lib64: $android_dump/system/system/lib64"
		cp -a "$android_dump/system/system/lib64/." "$root_dir/system/lib64/"
	fi
	gpu_copy_file "$android_dump/system/system/build.prop" "$root_dir/system/build.prop" "$require_assets"
	for lib in libc.so libm.so libdl.so libdl_android.so; do
		gpu_copy_file "$android_dump/system/system/lib64/bootstrap/$lib" \
			"$root_dir/system/lib64/$lib" "$require_assets"
	done
	for prop in ro.hardware=mt6765 ro.board.platform=mt6765 \
		ro.product.board=mt6765 ro.hardware.vulkan=mt6765; do
		gpu_ensure_prop "$root_dir/system/build.prop" "${prop%%=*}" "${prop#*=}"
	done

	# Default libEGL/libGLESv2 names must resolve to the PowerVR blobs even
	# for processes that do not inherit the profile.d exports.
	mkdir -p "$root_dir/vendor/lib64/egl" "$root_dir/vendor/lib64/hw" "$root_dir/system/lib64/hw"
	ln -sfn libEGL_mtk.so "$root_dir/vendor/lib64/egl/libEGL.so"
	ln -sfn libGLESv2_mtk.so "$root_dir/vendor/lib64/egl/libGLESv2.so"
	ln -sfn libGLESv1_CM_mtk.so "$root_dir/vendor/lib64/egl/libGLESv1_CM.so"
	ln -sfn /vendor "$root_dir/system/vendor"
	ln -sfn gralloc.rogue.so "$root_dir/vendor/lib64/hw/gralloc.default.so"
	ln -sfn gralloc.rogue.so "$root_dir/vendor/lib64/hw/gralloc.mt6765.so"
	ln -sfn /vendor/lib64/hw/gralloc.rogue.so "$root_dir/system/lib64/hw/gralloc.default.so"
	ln -sfn /vendor/lib64/hw/hwcomposer.mt6765.so "$root_dir/system/lib64/hw/hwcomposer.mt6765.so"
	ln -sfn /vendor/lib64/hw/hwcomposer.mt6765.so "$root_dir/system/lib64/hw/hwcomposer.default.so"
	ln -sfn /vendor/lib64/hw/vulkan.mt6765.so "$root_dir/vendor/lib64/hw/vulkan.default.so"
	# libpq_prot probes for an optional customer PQ library.  The extracted
	# Android tree ships only its base implementation, so advertise that as the
	# fallback instead of leaving a noisy dlopen failure.
	ln -sfn libpq_cust_base.so "$root_dir/vendor/lib64/libpq_cust.so"

	# Cross-built libhybris is the authoritative artifact set because it
	# contains the Android 16 HAL loader fixes. The golden device-captured
	# stage remains a fallback for hosts that have not built libhybris.
	vulkan_stage="${LIBHYBRIS_VULKAN_STAGE_DIR:-$workspace_dir/alpine-rootfs/libhybris-vulkan-stage}"
	stage_dir=""
	if [ -n "${LIBHYBRIS_STAGE_DIR:-}" ]; then
		stage_dir="$LIBHYBRIS_STAGE_DIR"
	elif [ -d "$vulkan_stage" ]; then
		stage_dir="$vulkan_stage"
	else
		for candidate in \
			"$workspace_dir/alpine-rootfs/$GPU_STAGE_DIR_NAME" \
			"$workspace_dir/out/$GPU_STAGE_DIR_NAME" \
			"$workspace_dir/libhybris/$GPU_STAGE_DIR_NAME"; do
			if [ -d "$candidate" ]; then
				stage_dir="$candidate"
				break
			fi
		done
	fi

	if [ -n "$stage_dir" ] && [ -d "$stage_dir/usr/lib" ]; then
		gpu_log "  libhybris stage: $stage_dir"
		mkdir -p "$root_dir/usr/lib"
		cp -a "$stage_dir/usr/lib/." "$root_dir/usr/lib/"

		# 2026-12-20 validated runtime subset.  The generic libhybris stage
		# also carries an Android 16 libui rebuild plus a compat shim; on the
		# Dec 1 backup base that combination hangs Xorg before dwm.  Its
		# libEGL also lacks eglDestroySyncKHR.  Pin only the binaries that
		# were validated in the working SD image.
		validated_stage="${WORKING_HYBRIS_STAGE_DIR:-$workspace_dir/alpine-rootfs/working-hybris-stage}"
		if [ -d "$validated_stage/usr/lib" ]; then
			gpu_log "  validated hybris override: $validated_stage"
			for rel in \
				libui.so.1.0.0 libui.so libui.so.1 \
				libhybris/linker/q.so \
				libdroidmedia.so; do
				src="$validated_stage/usr/lib/$rel"
				dst="$root_dir/usr/lib/$rel"
				[ -e "$src" ] || continue
				mkdir -p "$(dirname "$dst")"
				rm -f "$dst"
				cp -a "$src" "$dst"
			done
		else
			gpu_warn "No validated hybris override stage found: $validated_stage"
		fi

		# The native OMX backend replaces the old stagefright-based library.
		# Both copies must match because /usr/local/lib wins in the
		# gst-droid loader path.
		for dest in "$root_dir/usr/lib/libdroidmedia.so" \
			"$root_dir/usr/local/lib/libdroidmedia.so"; do
			if [ -f "$validated_stage/usr/lib/libdroidmedia.so" ]; then
				mkdir -p "$(dirname "$dest")"
				cp -a "$validated_stage/usr/lib/libdroidmedia.so" "$dest"
				chmod 755 "$dest"
			fi
		done

		# Never install the Android 16 UI compat shim: on this base it breaks
		# Xorg/hwcomposer startup before dwm.
		rm -f "$root_dir/usr/lib/libui_compat_layer.so" \
			"$root_dir/system/lib64/libui_compat_layer.so"

		for src in "$stage_dir"/usr/local/bin/gpu_fps_benchmark; do
			[ -f "$src" ] || continue
			mkdir -p "$root_dir/usr/local/bin"
			cp -a "$src" "$root_dir/usr/local/bin/"
			chmod 755 "$root_dir/usr/local/bin/gpu_fps_benchmark"
		done
	else
		if [ -e "$repo_dir/overlay/usr/lib/libEGL.so.1.0.0" ]; then
			gpu_log "  using production libhybris artifacts from overlay/usr/lib"
		else
			gpu_warn "No libhybris stage directory found; set LIBHYBRIS_STAGE_DIR or run scripts/fetch-gpu-from-device.sh."
		fi
	fi

	# The overlay copy may not include a freshly built benchmark binary.
	if [ -x "$repo_dir/overlay/usr/local/bin/gpu_fps_benchmark" ]; then
		mkdir -p "$root_dir/usr/local/bin"
		cp -a "$repo_dir/overlay/usr/local/bin/gpu_fps_benchmark" "$root_dir/usr/local/bin/"
		chmod 755 "$root_dir/usr/local/bin/gpu_fps_benchmark"
	fi

	# Stage GL4ES in /usr/lib/gl4es (keep /usr/lib/libGL.so* as hybris-gl for Xorg).
	if [ -d "$repo_dir/overlay/usr/lib/gl4es" ]; then
		mkdir -p "$root_dir/usr/lib/gl4es"
		cp -a "$repo_dir/overlay/usr/lib/gl4es/." "$root_dir/usr/lib/gl4es/"
	fi
	if [ -e "$repo_dir/overlay/usr/lib/libEGL.so.1.0.0" ]; then
		cp -a "$repo_dir/overlay/usr/lib/libEGL.so.1.0.0" "$root_dir/usr/lib/libEGL.so.1.0.0"
		ln -sfn libEGL.so.1.0.0 "$root_dir/usr/lib/libEGL.so.1"
		ln -sfn libEGL.so.1.0.0 "$root_dir/usr/lib/libEGL.so"
	fi
	if [ -e "$repo_dir/overlay/usr/lib/libvulkan.so.1.2.183" ]; then
		mkdir -p "$root_dir/usr/lib/libhybris"
		cp -a "$repo_dir/overlay/usr/lib/libvulkan.so.1.2.183" "$root_dir/usr/lib/"
		# Keep Alpine's vulkan-loader 1.4.x as libvulkan.so.1 for wlroots-0.20 when present
		vk14="$(find "$root_dir/usr/lib" -maxdepth 1 -name 'libvulkan.so.1.4.*' | head -n 1)"
		if [ -n "$vk14" ]; then
			vk14_base="$(basename "$vk14")"
			ln -sfn "$vk14_base" "$root_dir/usr/lib/libvulkan.so.1"
			ln -sfn "$vk14_base" "$root_dir/usr/lib/libvulkan.so"
		else
			ln -sfn libvulkan.so.1.2.183 "$root_dir/usr/lib/libvulkan.so.1"
			ln -sfn libvulkan.so.1.2.183 "$root_dir/usr/lib/libvulkan.so"
		fi
		[ -e "$repo_dir/overlay/usr/lib/libhybris/vulkanplatform_x11.so" ] && \
			cp -a "$repo_dir/overlay/usr/lib/libhybris/vulkanplatform_x11.so" "$root_dir/usr/lib/libhybris/"
		[ -e "$repo_dir/overlay/usr/lib/libhybris/vulkanplatform_null.so" ] && \
			cp -a "$repo_dir/overlay/usr/lib/libhybris/vulkanplatform_null.so" "$root_dir/usr/lib/libhybris/"
	fi

	# Ensure vendor VINTF manifest advertises Gralloc mapper@2.1 and allocator@2.0
	# matching 32-bit android.hardware.graphics.mapper@2.0-impl-2.1.so (required by camerahalserver).
	if [ -f "$root_dir/vendor/etc/vintf/manifest.xml" ]; then
		sed -i '/android\.hardware\.graphics\.mapper/,/<\/hal>/ s|<version>4\.0</version>|<version>2.1</version>|g; s|@4\.0::IMapper/default|@2.1::IMapper/default|g' \
			"$root_dir/vendor/etc/vintf/manifest.xml"
		if ! grep -q '@2\.0::IAllocator/default' "$root_dir/vendor/etc/vintf/manifest.xml"; then
			sed -i 's|</manifest>|    <hal format="hidl">\n        <name>android.hardware.graphics.allocator</name>\n        <transport>hwbinder</transport>\n        <version>2.0</version>\n        <interface><name>IAllocator</name><instance>default</instance></interface>\n        <fqname>@2.0::IAllocator/default</fqname>\n    </hal>\n</manifest>|' \
				"$root_dir/vendor/etc/vintf/manifest.xml"
		fi
	fi

	gpu_log "GPU asset staging complete."
}
