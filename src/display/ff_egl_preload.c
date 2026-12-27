#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>

/*
 * Firefox preload shim for PowerVR GE8320 + MediaCodec (libhybris):
 * - Blocks dlopen("libGL.so*") so Firefox falls back to libGLESv2.so.2.
 * - Redirects dlopen("libEGL.so*") to /usr/local/lib/libff_egl_wrap.so.
 * - Redirects dlopen("libavcodec.so.62") to /usr/local/lib/libff_avcodec_wrap.so.
 */
void* dlopen(const char *filename, int flags) {
    static void* (*real)(const char*, int) = NULL;
    if (!real) real = dlsym(RTLD_NEXT, "dlopen");
    if (filename && (strncmp(filename, "libGL.so", 8) == 0 || strstr(filename, "/libGL.so"))) {
        return NULL;
    }
    if (filename && (strcmp(filename, "libEGL.so") == 0 || strcmp(filename, "libEGL.so.1") == 0)) {
        return real("/usr/local/lib/libff_egl_wrap.so", flags);
    }
    if (filename && strcmp(filename, "libavcodec.so.62") == 0) {
        return real("/usr/local/lib/libff_avcodec_wrap.so", flags);
    }
    return real(filename, flags);
}
