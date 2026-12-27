#define _GNU_SOURCE
#include <stddef.h>
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

/*
 * Firefox EGL wrapper for PowerVR GE8320 (libhybris):
 * - Strips unimplemented EGL_EXT_device_* client extensions so Firefox
 *   does not dereference NULL eglQueryDevicesEXT function pointers.
 * - Strips EGL_KHR_partial_update and stubs eglSetDamageRegionKHR.
 * - Forwards eglSwapBuffersWithDamageKHR to eglSwapBuffers.
 */
static void *real_egl = NULL;
__attribute__((constructor)) static void init(void) {
    real_egl = dlopen("/usr/lib/libEGL.so.1.0.0", RTLD_LAZY | RTLD_GLOBAL);
}

int eglGetError(void);

#define FWD(ret, name, args, call) \
    ret name args { \
        static ret (*fn) args = NULL; \
        if (!fn) fn = dlsym(real_egl, #name); \
        return fn call; \
    }

FWD(void*, eglGetDisplay, (void* d), (d))
FWD(int, eglTerminate, (void* d), (d))
FWD(void*, eglGetCurrentSurface, (int r), (r))
FWD(void*, eglGetCurrentContext, (void), ())
FWD(int, eglMakeCurrent, (void* d, void* s1, void* s2, void* c), (d, s1, s2, c))
FWD(int, eglDestroyContext, (void* d, void* c), (d, c))
FWD(int, eglDestroySurface, (void* d, void* s), (d, s))
FWD(void*, eglCreateWindowSurface, (void* d, void* c, void* w, const int* a), (d, c, w, a))
FWD(void*, eglCreatePbufferSurface, (void* d, void* c, const int* a), (d, c, a))
FWD(void*, eglCreatePbufferFromClientBuffer, (void* d, unsigned int t, void* b, void* c, const int* a), (d, t, b, c, a))
FWD(void*, eglCreatePixmapSurface, (void* d, void* c, void* p, const int* a), (d, c, p, a))
FWD(int, eglInitialize, (void* d, int* maj, int* min), (d, maj, min))
FWD(int, eglChooseConfig, (void* d, const int* a, void** c, int s, int* n), (d, a, c, s, n))
FWD(int, eglGetError, (void), ())
FWD(int, eglGetConfigs, (void* d, void** c, int s, int* n), (d, c, s, n))
FWD(int, eglGetConfigAttrib, (void* d, void* c, int a, int* v), (d, c, a, v))
FWD(int, eglWaitNative, (int e), (e))
FWD(int, eglSwapBuffers, (void* d, void* s), (d, s))
FWD(int, eglCopyBuffers, (void* d, void* s, void* p), (d, s, p))
FWD(int, eglQueryContext, (void* d, void* c, int a, int* v), (d, c, a, v))
FWD(int, eglBindTexImage, (void* d, void* s, int b), (d, s, b))
FWD(int, eglReleaseTexImage, (void* d, void* s, int b), (d, s, b))
int eglSwapInterval(void* d, int i) {
    static int (*fn)(void*, int) = NULL;
    if (!fn) fn = dlsym(real_egl, "eglSwapInterval");
    return fn(d, 0);
}
FWD(int, eglQuerySurface, (void* d, void* s, int a, int* v), (d, s, a, v))
FWD(int, eglBindAPI, (unsigned int api), (api))
FWD(void*, eglCreateContext, (void* d, void* c, void* s, const int* a), (d, c, s, a))

const char* eglQueryString(void* d, int n) {
    static const char* (*fn)(void*, int) = NULL;
    static char ext_buf[4096];
    if (!fn) fn = dlsym(real_egl, "eglQueryString");
    if (d == NULL && n == 0x3055) {
        return "EGL_EXT_client_extensions EGL_EXT_platform_base EGL_EXT_platform_wayland EGL_KHR_platform_wayland";
    }
    const char* r = fn(d, n);
    if (d != NULL && n == 0x3055 && r) {
        snprintf(ext_buf, sizeof(ext_buf), "%s", r);
        char *p = strstr(ext_buf, "EGL_KHR_partial_update");
        if (p) memset(p, 0x20, strlen("EGL_KHR_partial_update"));
        return ext_buf;
    }
    return r;
}

static int noop_damage(void* d, void* s, const int* r, int n) {
    return 1;
}

static int my_swap_dmg_khr(void* d, void* s, const int* r, int n) {
    return eglSwapBuffers(d, s);
}

void* eglGetProcAddress(const char *name) {
    static void* (*fn)(const char*) = NULL;
    if (!fn) fn = dlsym(real_egl, "eglGetProcAddress");
    void *p = fn(name);
    if (strcmp(name, "eglSetDamageRegionKHR") == 0) return (void*)noop_damage;
    if (!p && strcmp(name, "eglSwapBuffersWithDamageKHR") == 0) return (void*)my_swap_dmg_khr;
    return p;
}
