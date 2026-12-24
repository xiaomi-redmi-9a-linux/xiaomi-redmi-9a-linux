/*
 * gnss-bridge.cpp — 64-bit musl HIDL GNSS client & NMEA PTY bridge
 *
 * Connects to android.hardware.gnss@1.0::IGnss/default via libhybris,
 * starts GNSS tracking, and either prints live NMEA/SV/fix data to stdout
 * (CLI test mode) or streams standard NMEA-0183 sentences to a PTY symlink
 * (e.g. /dev/ttyGNSS for gpsd / geoclue / navigation apps).
 *
 * Compile on target (Alpine aarch64):
 *   g++ -O2 gnss-bridge.cpp -ldl -o gnss-bridge
 */

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <signal.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

struct hidl_string { const char *mBuffer; uint32_t mSize; bool mOwnsBuffer; };
template <typename T> struct hidl_vec { T *mBuffer; uint32_t mSize; bool mOwnsBuffer; };
struct ReturnBase { uint8_t opaque[0x28]; };
struct ReturnBool { uint8_t base[0x28]; bool val; };

struct GnssLocation {
    uint16_t gnssLocationFlags;
    uint8_t pad[6];
    double latitudeDegrees;
    double longitudeDegrees;
    double altitudeMeters;
    float speedMetersPerSec;
    float bearingDegrees;
    float horizontalAccuracyMeters;
    float verticalAccuracyMeters;
    float speedAccuracyMetersPerSecond;
    float bearingAccuracyDegrees;
    int64_t timestamp;
};

struct GnssSvInfo {
    int16_t svid;
    uint8_t constellation;
    uint8_t pad0;
    float cN0Dbhz;
    float elevationDegrees;
    float azimuthDegrees;
    float carrierFrequencyHz;
    uint8_t svFlag;
    uint8_t pad1[3];
};

struct GnssSvStatus {
    uint32_t numSvs;
    GnssSvInfo gnssSvList[64];
};

struct FakeCallback { void **vptr; uint8_t pad[0x38]; uint8_t refbase[0x20]; };
static void (*g_refbase_ctor)(void *) = nullptr;

static volatile sig_atomic_t g_running = 1;
static int g_pty_master = -1;
static const char *g_pty_link = nullptr;
static bool g_raw_nmea = false;
static bool g_quiet = false;

static void on_signal(int) { g_running = 0; }

static int cb_ret_false(void *) { return 0; }
static void cb_ret_void(void *) {}
static ReturnBase cb_ret_ok(void *) { return ReturnBase{}; }

static void invoke_stdfunc_1arg(void *fn_ptr, const void *arg1) {
    void *impl = *(void **)((uint8_t *)fn_ptr + 0x20);
    if (!impl) return;
    void **vptr = *(void ***)impl;
    ((void (*)(void *, const void *))vptr[6])(impl, arg1);
}

static ReturnBase cb_interfaceChain(void *, void *fn_ptr) {
    static hidl_string names[2] = {
        {"android.hardware.gnss@1.0::IGnssCallback", 40, false},
        {"android.hidl.base@1.0::IBase", 28, false},
    };
    static hidl_vec<hidl_string> chain{names, 2, false};
    invoke_stdfunc_1arg(fn_ptr, &chain);
    return ReturnBase{};
}

static ReturnBase cb_interfaceDescriptor(void *, void *fn_ptr) {
    static hidl_string desc{"android.hardware.gnss@1.0::IGnssCallback", 40, false};
    invoke_stdfunc_1arg(fn_ptr, &desc);
    return ReturnBase{};
}

static ReturnBase cb_loc(void *, const GnssLocation *l) {
    if (l && !g_quiet) {
        printf("[FIX] lat=%.6f lon=%.6f alt=%.1fm acc=%.1fm speed=%.2fm/s\n",
               l->latitudeDegrees, l->longitudeDegrees, l->altitudeMeters,
               l->horizontalAccuracyMeters, l->speedMetersPerSec);
    }
    return ReturnBase{};
}

static ReturnBase cb_status(void *, uint8_t status) {
    if (!g_quiet) printf("[STATUS] %u\n", status);
    return ReturnBase{};
}

static ReturnBase cb_sv(void *, const GnssSvStatus *sv) {
    if (sv && !g_quiet) {
        printf("[SV] numSvs=%u", sv->numSvs);
        for (uint32_t i = 0; i < sv->numSvs && i < 8; i++) {
            printf(" (id=%d c=%u snr=%.1f)",
                   sv->gnssSvList[i].svid, sv->gnssSvList[i].constellation,
                   sv->gnssSvList[i].cN0Dbhz);
        }
        printf("\n");
    }
    return ReturnBase{};
}

static ReturnBase cb_nmea(void *, int64_t ts, const hidl_string *nmea) {
    (void)ts;
    if (!nmea || !nmea->mBuffer || nmea->mSize == 0) return ReturnBase{};
    bool is_pmtk = (nmea->mSize >= 5 && strncmp(nmea->mBuffer, "$PMTK", 5) == 0);

    if (g_pty_master >= 0 && !is_pmtk) {
        ssize_t r = write(g_pty_master, nmea->mBuffer, nmea->mSize);
        (void)r;
        if (nmea->mBuffer[nmea->mSize - 1] != '\n') {
            r = write(g_pty_master, "\r\n", 2);
            (void)r;
        }
    }

    if (!g_quiet && (g_raw_nmea || !is_pmtk)) {
        printf("[NMEA] %.*s", (int)nmea->mSize, nmea->mBuffer);
        if (nmea->mBuffer[nmea->mSize - 1] != '\n') printf("\n");
    }
    return ReturnBase{};
}

static ReturnBase cb_caps(void *, uint32_t caps) {
    if (!g_quiet) printf("[CAPS] 0x%x\n", caps);
    return ReturnBase{};
}

static void *cb_vtable_raw[26] = {};
static FakeCallback g_cb;

static int setup_pty(const char *link_path) {
    int master = -1, slave = -1;
    char slave_name[128] = {0};
    struct termios tio;
    memset(&tio, 0, sizeof(tio));
    cfmakeraw(&tio);

    if (openpty(&master, &slave, slave_name, &tio, nullptr) < 0) {
        perror("openpty");
        return -1;
    }
    fcntl(master, F_SETFL, O_NONBLOCK);
    chmod(slave_name, 0666);
    close(slave);

    unlink(link_path);
    if (symlink(slave_name, link_path) < 0) {
        perror("symlink");
        close(master);
        return -1;
    }
    if (!g_quiet) printf("PTY bridge active: %s -> %s\n", link_path, slave_name);
    return master;
}

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --seconds N   Run for N seconds (default: until Ctrl-C)\n"
            "  --pty PATH    Stream NMEA to PTY symlink (e.g. /dev/ttyGNSS)\n"
            "  --raw         Include vendor $PMTK sentences in stdout\n"
            "  --quiet       Suppress stdout NMEA/SV logs (for PTY daemon)\n",
            prog);
}

int main(int argc, char **argv) {
    int seconds = -1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--seconds") == 0 && i + 1 < argc) {
            seconds = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--pty") == 0 && i + 1 < argc) {
            g_pty_link = argv[++i];
        } else if (strcmp(argv[i], "--raw") == 0) {
            g_raw_nmea = true;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            g_quiet = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            usage(argv[0]);
            return 1;
        }
    }

    setbuf(stdout, nullptr);
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGPIPE, SIG_IGN);

    if (g_pty_link) {
        g_pty_master = setup_pty(g_pty_link);
        if (g_pty_master < 0) return 1;
    }

    void *hyb = dlopen("libhybris-common.so.1", RTLD_LAZY);
    if (!hyb) {
        fprintf(stderr, "dlopen libhybris-common.so.1 failed: %s\n", dlerror());
        return 1;
    }
    auto android_dlopen = (void *(*)(const char *, int))dlsym(hyb, "android_dlopen");
    auto android_dlsym = (void *(*)(void *, const char *))dlsym(hyb, "android_dlsym");

    android_dlopen("/system/lib64/libc++.so", RTLD_NOW);
    void *utils_mod = android_dlopen("/system/lib64/libutils.so", RTLD_NOW);
    android_dlopen("/system/lib64/libcutils.so", RTLD_NOW);
    void *hidl_mod = android_dlopen("/system/lib64/libhidlbase.so", RTLD_NOW);
    void *gnss_mod = android_dlopen("/vendor/lib64/android.hardware.gnss@1.0.so", RTLD_NOW);
    if (!utils_mod || !hidl_mod || !gnss_mod) {
        fprintf(stderr, "Failed to load Android HIDL GNSS libraries\n");
        return 1;
    }

    g_refbase_ctor = (void (*)(void *))android_dlsym(utils_mod, "_ZN7android7RefBaseC2Ev");
    ((void (*)(size_t, bool))android_dlsym(hidl_mod, "_ZN7android8hardware22configureRpcThreadpoolEmb"))(4, false);

    auto getService = (void *)android_dlsym(gnss_mod, "_ZN7android8hardware4gnss4V1_05IGnss10getServiceERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEEb");
    auto setCallback = (void *)android_dlsym(gnss_mod, "_ZN7android8hardware4gnss4V1_08BpHwGnss11setCallbackERKNS_2spINS2_13IGnssCallbackEEE");
    auto gnssStart = (void *)android_dlsym(gnss_mod, "_ZN7android8hardware4gnss4V1_08BpHwGnss5startEv");
    auto gnssStop = (void *)android_dlsym(gnss_mod, "_ZN7android8hardware4gnss4V1_08BpHwGnss4stopEv");
    auto gnssCleanup = (void *)android_dlsym(gnss_mod, "_ZN7android8hardware4gnss4V1_08BpHwGnss7cleanupEv");

    cb_vtable_raw[0] = (void *)(intptr_t)0x40;
    for (int i = 3; i < 26; i++) cb_vtable_raw[i] = (void *)cb_ret_false;
    cb_vtable_raw[3 + 1] = (void *)cb_interfaceChain;
    cb_vtable_raw[3 + 3] = (void *)cb_interfaceDescriptor;
    cb_vtable_raw[3 + 11] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 12] = (void *)cb_ret_void;
    cb_vtable_raw[3 + 13] = (void *)cb_loc;
    cb_vtable_raw[3 + 14] = (void *)cb_status;
    cb_vtable_raw[3 + 15] = (void *)cb_sv;
    cb_vtable_raw[3 + 16] = (void *)cb_nmea;
    cb_vtable_raw[3 + 17] = (void *)cb_caps;
    cb_vtable_raw[3 + 18] = (void *)cb_ret_ok;
    cb_vtable_raw[3 + 19] = (void *)cb_ret_ok;
    cb_vtable_raw[3 + 20] = (void *)cb_ret_ok;
    cb_vtable_raw[3 + 21] = (void *)cb_ret_ok;
    memset(&g_cb, 0, sizeof(g_cb));
    g_cb.vptr = &cb_vtable_raw[3];
    g_refbase_ctor(g_cb.refbase);

    static uint8_t sso_str[24] = {0};
    sso_str[0] = 14;
    memcpy(&sso_str[1], "default", 8);

    void *gnss = nullptr;
    __asm__ __volatile__("mov x8, %0\nmov x0, %1\nmov x1, #0\nblr %2\n"
                         : : "r"(&gnss), "r"(sso_str), "r"(getService) : "x0", "x1", "x8", "memory", "cc");
    if (!gnss) {
        fprintf(stderr, "IGnss::getService(\"default\") returned null (is android-gnss-hal running?)\n");
        return 1;
    }

    void *cb_sp = &g_cb;
    ReturnBool rb{};
    __asm__ __volatile__("mov x8, %0\nmov x0, %1\nmov x1, %2\nblr %3\n"
                         : : "r"(&rb), "r"(gnss), "r"(&cb_sp), "r"(setCallback) : "x0", "x1", "x8", "memory", "cc");

    ReturnBool rb2{};
    __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n"
                         : : "r"(&rb2), "r"(gnss), "r"(gnssStart) : "x0", "x8", "memory", "cc");

    int elapsed = 0;
    while (g_running && (seconds < 0 || elapsed < seconds)) {
        sleep(1);
        elapsed++;
    }

    ReturnBool rb3{};
    __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n"
                         : : "r"(&rb3), "r"(gnss), "r"(gnssStop) : "x0", "x8", "memory", "cc");
    ReturnBase r4{};
    __asm__ __volatile__("mov x8, %0\nmov x0, %1\nblr %2\n"
                         : : "r"(&r4), "r"(gnss), "r"(gnssCleanup) : "x0", "x8", "memory", "cc");

    if (g_pty_master >= 0) close(g_pty_master);
    if (g_pty_link) unlink(g_pty_link);
    return 0;
}
