# PowerVR GE8320 / libhybris GPU environment for Alpine aarch64 (musl).
# These values are intentionally explicit: vendor build.props on the
# Android 16 dump report ro.hardware.egl=meow and ro.hardware.vulkan=mali.

: "${EGL_PLATFORM:=hwcomposer}"; export EGL_PLATFORM
: "${HYBRIS_EGLPLATFORM:=hwcomposer}"; export HYBRIS_EGLPLATFORM
: "${HYBRIS_EGLPLATFORM_DIR:=/usr/lib/libhybris}"; export HYBRIS_EGLPLATFORM_DIR

: "${LIBEGL:=libEGL_mtk.so}"; export LIBEGL
: "${LIBGLESV2:=libGLESv2_mtk.so}"; export LIBGLESV2
: "${HYBRIS_LIBGLESV1:=libGLESv1_CM_mtk.so}"; export HYBRIS_LIBGLESV1
: "${HYBRIS_LIBGLESV2:=libGLESv2_mtk.so}"; export HYBRIS_LIBGLESV2

: "${HYBRIS_LD_LIBRARY_PATH:=/vendor/lib64/egl:/vendor/lib64/hw:/vendor/lib64:/system/lib64:/apex/com.android.runtime/lib64/bionic}"; export HYBRIS_LD_LIBRARY_PATH

# libhybris Vulkan bridge.  The vendor HAL is an ICD implementation and does
# not export vkGetInstanceProcAddr(), so LIBVULKAN must point at the Android
# system loader.  The null window-system platform is the only one enabled in
# this build; headless vulkaninfo and compute workloads do not need Wayland.
if [ -f /usr/share/vulkan/icd.d/redmi9a-pvr.json ]; then
    : "${LIBVULKAN:=/system/lib64/libvulkan.so}"; export LIBVULKAN
    : "${HYBRIS_VULKANPLATFORM:=null}"; export HYBRIS_VULKANPLATFORM
    : "${HYBRIS_VULKANPLATFORM_DIR:=/usr/lib/libhybris}"; export HYBRIS_VULKANPLATFORM_DIR
    : "${VK_ICD_FILENAMES:=/usr/share/vulkan/icd.d/redmi9a-pvr.json}"; export VK_ICD_FILENAMES
fi

# Xorg AIGLX needs the GEM-backed DRI2 endpoint exposed by the hwcomposer DDX.
# The real Mesa DRI3/Zink path is unsupported on this PowerVR DDK.
: "${HWC_ENABLE_DRI2:=1}"; export HWC_ENABLE_DRI2
: "${HWC_DRI2_DRIVER:=hybris}"; export HWC_DRI2_DRIVER
: "${HWC_ENABLE_DRI3:=0}"; export HWC_ENABLE_DRI3
: "${LIBGL_DRIVERS_PATH:=/usr/lib/dri}"; export LIBGL_DRIVERS_PATH

# Point libhybris at the staged Android property file so HAL variant discovery
# selects mt6765 instead of the generic AOSP defaults.
: "${HYBRIS_BUILD_PROP:=/system/build.prop}"; export HYBRIS_BUILD_PROP
: "${HYBRIS_ANDROID_SDK_VERSION:=36}"; export HYBRIS_ANDROID_SDK_VERSION

# Android 16 exposes a GraphicBufferAllocator compatibility symbol whose libui
# singleton requires hwservicemanager infrastructure that is not present in the
# Alpine namespace.  Force libhybris onto the validated MediaTek gralloc1 HAL
# instead; the Rogue HAL allocates the DRI2 virtual display with stride 736.
: "${HYBRIS_GRALLOC_VERSION:=1}"; export HYBRIS_GRALLOC_VERSION
