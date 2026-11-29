#!/bin/sh
# Cross-build the libhybris Xorg GLX stack for Alpine aarch64/musl.
#
# This builds the three modules required by the accelerated desktop path:
#   drihybris            - DRI3-style Android buffer sharing extension
#   glamor-hybris        - glamor modified to render through libhybris GLES2
#   xf86-video-hwcomposer - Xorg DDX driver using Android HWComposer
#   hybris-dri           - DRI2 driver loaded by Xorg AIGLX for the :9 GLX path
#   hybris-glx           - standalone PVR-backed client libGL (validation image)
#
# The build uses the in-workspace ZyC clang toolchain plus an Alpine aarch64
# sysroot prepared by apk.  It does not modify the phone or the running image.
set -eu

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
WORKSPACE_DIR="$(cd "$REPO_DIR/.." && pwd)"

SRC_DIR="${GLX_SRC_DIR:-$WORKSPACE_DIR/alpine-rootfs/src}"
SYSROOT_DIR="${GPU_SYSROOT:-$WORKSPACE_DIR/alpine-rootfs/target-sysroot}"
HYBRIS_DEV_DIR="${HYBRIS_DEV_DIR:-$WORKSPACE_DIR/alpine-rootfs/hybris-dev}"
TOOLCHAIN_BIN="${TOOLCHAIN_BIN:-$WORKSPACE_DIR/zyc_clang/bin}"
HOST_LIBS_DIR="${HOST_LIBS_DIR:-$WORKSPACE_DIR/alpine-rootfs/host-libs}"
CLANG="${CLANG:-$TOOLCHAIN_BIN/clang}"
CLANGXX="${CLANGXX:-$TOOLCHAIN_BIN/clang++}"
TARGET_TRIPLE="${GLX_TARGET:-aarch64-alpine-linux-musl}"
BUILD_DIR="${GLX_BUILD_DIR:-$WORKSPACE_DIR/alpine-rootfs/glx-hybris-build}"
STAGE_DIR="${GLX_STAGE_DIR:-$WORKSPACE_DIR/alpine-rootfs/glx-hybris-stage}"
KEEP_BUILD="${KEEP_BUILD:-0}"

log() {
	printf '%s\n' "$*"
}

die() {
	printf 'ERROR: %s\n' "$*" >&2
	exit 1
}

for package in drihybris glamor-hybris xf86-video-hwcomposer hybris-dri; do
	[ -d "$SRC_DIR/$package" ] || die "Missing source tree: $SRC_DIR/$package"
done
[ -x "$CLANG" ] || die "clang not found: $CLANG"
if [ ! -f "$SYSROOT_DIR/usr/include/X11/xorg-server.h" ] && \
	[ ! -f "$SYSROOT_DIR/usr/include/xorg/xorg-server.h" ]; then
	die "Alpine target sysroot is not prepared: $SYSROOT_DIR"
fi
[ -d "$HYBRIS_DEV_DIR/lib" ] || die "Missing captured libhybris dev files: $HYBRIS_DEV_DIR"

export PATH="$TOOLCHAIN_BIN:$PATH"
if [ -d "$HOST_LIBS_DIR" ]; then
	export LD_LIBRARY_PATH="$HOST_LIBS_DIR${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
fi
export CC="$CLANG --target=$TARGET_TRIPLE --sysroot=$SYSROOT_DIR --gcc-toolchain=$SYSROOT_DIR/usr -fuse-ld=lld"
export CXX="$CLANGXX --target=$TARGET_TRIPLE --sysroot=$SYSROOT_DIR --gcc-toolchain=$SYSROOT_DIR/usr -fuse-ld=lld"
export AR="${AR:-$TOOLCHAIN_BIN/llvm-ar}"
export RANLIB="${RANLIB:-$TOOLCHAIN_BIN/llvm-ranlib}"
export STRIP="${STRIP:-$TOOLCHAIN_BIN/llvm-strip}"
export PKG_CONFIG="${PKG_CONFIG:-pkg-config}"
export PKG_CONFIG_SYSROOT_DIR="$SYSROOT_DIR"
export PKG_CONFIG_LIBDIR="$SYSROOT_DIR/usr/lib/pkgconfig:$SYSROOT_DIR/usr/share/pkgconfig"
export ACLOCAL_PATH="$SYSROOT_DIR/usr/share/aclocal${ACLOCAL_PATH:+:$ACLOCAL_PATH}"

COMMON_CFLAGS="-O2 -fPIC -D_GNU_SOURCE -DMESA_EGL_NO_X11_HEADERS"
COMMON_CFLAGS="$COMMON_CFLAGS -I$SYSROOT_DIR/usr/include"
COMMON_CFLAGS="$COMMON_CFLAGS -I$SYSROOT_DIR/usr/include/android"
COMMON_CFLAGS="$COMMON_CFLAGS -I$SYSROOT_DIR/usr/include/drm"
COMMON_CFLAGS="$COMMON_CFLAGS -I$SYSROOT_DIR/usr/include/xorg"
COMMON_CFLAGS="$COMMON_CFLAGS -I$SYSROOT_DIR/usr/lib/xorg/modules/include"
export CFLAGS="${CFLAGS:-$COMMON_CFLAGS}"
export CXXFLAGS="${CXXFLAGS:-$COMMON_CFLAGS}"
export LDFLAGS="${LDFLAGS:---sysroot=$SYSROOT_DIR -L$SYSROOT_DIR/usr/lib -fuse-ld=lld -Wl,-z,lazy}"

log "======================================================================"
log " libhybris Xorg GLX cross-build"
log " Sources : $SRC_DIR"
log " Sysroot : $SYSROOT_DIR"
log " Toolchain: $CLANG ($TARGET_TRIPLE)"
log " Stage   : $STAGE_DIR"
log "======================================================================"

# Install the dev-side pieces captured from the working phone into the target
# sysroot.  These are headers and unversioned linker symlinks only; runtime
# libraries are staged separately by stage-gpu-assets.sh.
mkdir -p "$SYSROOT_DIR/usr/include" "$SYSROOT_DIR/usr/lib/pkgconfig"

# The hwcomposer DDX includes Android hardware/hardware.h, which in turn needs
# Bionic's sys/cdefs.h.  musl has no such header; use the minimal copy from the
# patched libhybris fork.
BIONIC_CDEFS="$WORKSPACE_DIR/libhybris/hybris/common/q/bionic/libc/include/sys/cdefs.h"
[ -f "$BIONIC_CDEFS" ] || die "Missing Bionic cdefs header: $BIONIC_CDEFS"
mkdir -p "$SYSROOT_DIR/usr/include/sys"
cp -a "$BIONIC_CDEFS" "$SYSROOT_DIR/usr/include/sys/cdefs.h"

if [ -d "$HYBRIS_DEV_DIR/android" ]; then
	cp -a "$HYBRIS_DEV_DIR/android" "$SYSROOT_DIR/usr/include/"
fi
if [ -d "$HYBRIS_DEV_DIR/hybris" ]; then
	cp -a "$HYBRIS_DEV_DIR/hybris" "$SYSROOT_DIR/usr/include/"
fi
for src in "$HYBRIS_DEV_DIR"/lib/*.so*; do
	[ -e "$src" ] || continue
	cp -a "$src" "$SYSROOT_DIR/usr/lib/"
done

cat > "$SYSROOT_DIR/usr/lib/pkgconfig/android-headers.pc" <<EOF
prefix=/usr
includedir=\${prefix}/include

Name: android-headers
Description: Android 10+ headers used by libhybris
Version: 10
Cflags: -I\${includedir}/android
EOF

cat > "$SYSROOT_DIR/usr/lib/pkgconfig/hwcomposer-egl.pc" <<EOF
prefix=/usr
exec_prefix=\${prefix}
libdir=\${exec_prefix}/lib
includedir=\${prefix}/include

Name: hwcomposer-egl
Description: libhybris EGL platform library
Version: 0.1.0
Libs: -L\${libdir} -lhybris-hwcomposerwindow
Cflags: -I\${includedir} -I\${includedir}/hybris/hwcomposerwindow
EOF

cat > "$SYSROOT_DIR/usr/lib/pkgconfig/hybris-egl-platform.pc" <<EOF
prefix=/usr
exec_prefix=\${prefix}
libdir=\${exec_prefix}/lib
includedir=\${prefix}/include

Name: hybris-egl-platform
Description: libhybris EGL platform library
Version: 0.1.0
Requires: android-headers
Libs: -L\${libdir} -lhybris-common -lhybris-eglplatformcommon -lhybris-platformcommon
Cflags: -I\${includedir} -I\${includedir}/hybris/eglplatformcommon -I\${includedir}/hybris/platformcommon
EOF

if [ "$KEEP_BUILD" != "1" ]; then
	rm -rf "$BUILD_DIR"
fi
mkdir -p "$BUILD_DIR" "$STAGE_DIR"

build_package() {
	package="$1"
	shift

	log "[build] $package"
	rm -rf "$BUILD_DIR/$package"
	cp -a "$SRC_DIR/$package" "$BUILD_DIR/$package"
	cd "$BUILD_DIR/$package"

	NOCONFIGURE=1 ./autogen.sh
	./configure \
		--build=x86_64-pc-linux-gnu \
		--host="$TARGET_TRIPLE" \
		--prefix=/usr \
		--sysconfdir=/etc \
		--includedir=/usr/include \
		--with-xorg-module-dir=/usr/lib/xorg/modules \
		"$@"
	make -j"${JOBS:-2}"
	make DESTDIR="$STAGE_DIR" install

	# Make headers available to later packages in the same build.
	cp -a "$STAGE_DIR/usr/." "$SYSROOT_DIR/usr/" 2>/dev/null || true
	for header in "$SYSROOT_DIR"/usr/lib/xorg/modules/include/glamor.h \
		"$SYSROOT_DIR"/usr/include/xorg/glamor.h; do
		if [ -f "$header" ] && [ ! -f "${header%.h}-hybris.h" ]; then
			cp -a "$header" "${header%.h}-hybris.h"
		fi
	done
}

build_package drihybris

# xorg-server.pc carries an absolute sysroot path into the generated install
# rules, so drihybris headers land in a nested DESTDIR path.  Put them where
# glamor-hybris actually includes them from as well.
mkdir -p "$SYSROOT_DIR/usr/include/xorg"
cp -a "$SRC_DIR/drihybris/src/drihybris.h" \
	"$SRC_DIR/drihybris/src/drihybrisproto.h" \
	"$SYSROOT_DIR/usr/include/xorg/"

build_package glamor-hybris --enable-glamor-gles2

# The automake install rule puts glamor.h in a nested DESTDIR path because
# xorg-server.pc contains an absolute sysroot prefix.  Install the patched
# header explicitly so the hwcomposer DDX sees hwc_glamor_egl_init() and
# GLAMOR_EGLHYBRIS_MODULE_NAME instead of a stale upstream glamor.h.
mkdir -p "$SYSROOT_DIR/usr/include/xorg"
cp -a "$SRC_DIR/glamor-hybris/src/glamor.h" \
	"$SYSROOT_DIR/usr/include/xorg/glamor.h"
cp -a "$SRC_DIR/glamor-hybris/src/glamor.h" \
	"$SYSROOT_DIR/usr/include/xorg/glamor-hybris.h"

# Copy the DDX into the build tree like build_package() does for the first two
# packages.  Upstream configure.ac exposes --enable-glamor-hybris but checks
# the wrong shell variable for the Automake conditional; patch the copied tree
# rather than the tracked source so the source clone stays pristine.
rm -rf "$BUILD_DIR/xf86-video-hwcomposer"
cp -a "$SRC_DIR/xf86-video-hwcomposer" "$BUILD_DIR/xf86-video-hwcomposer"
# The build tree is generated and patched below; keeping the copied .git makes
# editors report it as a second repository with uncommitted changes.
rm -rf "$BUILD_DIR/xf86-video-hwcomposer/.git"
cd "$BUILD_DIR/xf86-video-hwcomposer"
sed -i 's/test x\$enable_glamor = xyes/test x$enable_glamor_hybris = xyes/' configure.ac
NOCONFIGURE=1 ./autogen.sh
./configure \
	--build=x86_64-pc-linux-gnu \
	--host="$TARGET_TRIPLE" \
	--prefix=/usr \
	--sysconfdir=/etc \
	--includedir=/usr/include \
	--with-xorg-module-dir=/usr/lib/xorg/modules \
	--enable-drihybris \
	--enable-glamor-hybris
make -j"${JOBS:-2}"
make DESTDIR="$STAGE_DIR" install

# The DRI2 driver is a standalone shared object, not an autotools package.
# Xorg AIGLX dlopens it by the HWC_DRI2_DRIVER name (hybris) from
# LIBGL_DRIVERS_PATH, so stage it beside Mesa's swrast_dri.so.
log "[build] hybris-dri"
rm -rf "$BUILD_DIR/hybris-dri"
cp -a "$SRC_DIR/hybris-dri" "$BUILD_DIR/hybris-dri"
make -C "$BUILD_DIR/hybris-dri" \
	CC="$CC" CFLAGS="$CFLAGS" LDFLAGS="$LDFLAGS"
mkdir -p "$STAGE_DIR/usr/lib/dri"
cp -a "$BUILD_DIR/hybris-dri/hybris_dri.so" "$STAGE_DIR/usr/lib/dri/"

# The GLX bridge is a client-side libGL replacement.  It is staged in its own
# directory so validation can prepend it to LD_LIBRARY_PATH without replacing
# Mesa's libGL in the live rootfs.
log "[build] hybris-glx"
rm -rf "$BUILD_DIR/hybris-glx"
cp -a "$SRC_DIR/hybris-glx" "$BUILD_DIR/hybris-glx"
make -C "$BUILD_DIR/hybris-glx" \
	CC="$CC" CFLAGS="$CFLAGS" LDFLAGS="$LDFLAGS"
mkdir -p "$STAGE_DIR/usr/lib/hybris-gl"
cp -a "$BUILD_DIR/hybris-glx/libGL.so.1.2.0" \
	"$STAGE_DIR/usr/lib/hybris-gl/"
ln -sfn libGL.so.1.2.0 "$STAGE_DIR/usr/lib/hybris-gl/libGL.so.1"
ln -sfn libGL.so.1.2.0 "$STAGE_DIR/usr/lib/hybris-gl/libGL.so"

log ""
log "Built modules:"
find "$STAGE_DIR/usr/lib/xorg/modules" -type f \( -name '*.so' -o -name '*.la' \) | sort
log "Built DRI drivers:"
find "$STAGE_DIR/usr/lib/dri" -type f -name '*.so' | sort
log ""
log "Stage directory: $STAGE_DIR"
