#define _GNU_SOURCE
#include <gio/gio.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <termios.h>
#include <errno.h>
#include <pthread.h>
#include <sys/select.h>

#define MM_BUS_NAME "org.freedesktop.ModemManager1"
#define MM_ROOT_PATH "/org/freedesktop/ModemManager1"
#define MM_MODEM_PATH "/org/freedesktop/ModemManager1/Modem/0"
#define MM_SIM_PATH "/org/freedesktop/ModemManager1/SIM/0"
#define MM_BEARER_PATH "/org/freedesktop/ModemManager1/Bearer/0"

static const char *g_at_dev = "/dev/radio/pttycmd1";
static const char *g_urc_dev = "/dev/radio/pttynoti";
static guint g_sim_slot = 1; /* 1=SIM1 (pttycmd1), 2=SIM2 (ptty2cmd1) */

#define AT_DEV g_at_dev
#define URC_DEV g_urc_dev

/* MM_MODEM_STATE */
enum {
    MM_STATE_FAILED = -1,
    MM_STATE_UNKNOWN = 0,
    MM_STATE_INITIALIZING = 1,
    MM_STATE_LOCKED = 2,
    MM_STATE_DISABLED = 3,
    MM_STATE_DISABLING = 4,
    MM_STATE_ENABLING = 5,
    MM_STATE_ENABLED = 6,
    MM_STATE_SEARCHING = 7,
    MM_STATE_REGISTERED = 8,
    MM_STATE_DISCONNECTING = 9,
    MM_STATE_CONNECTING = 10,
    MM_STATE_CONNECTED = 11
};

/* MM_CALL_STATE */
enum {
    CALL_STATE_UNKNOWN = 0,
    CALL_STATE_DIALING = 1,
    CALL_STATE_RINGING_OUT = 2,
    CALL_STATE_RINGING_IN = 3,
    CALL_STATE_ACTIVE = 4,
    CALL_STATE_HELD = 5,
    CALL_STATE_WAITING = 6,
    CALL_STATE_TERMINATED = 7
};

/* MM_SMS_STATE */
enum {
    SMS_STATE_UNKNOWN = 0,
    SMS_STATE_STORED = 1,
    SMS_STATE_RECEIVING = 2,
    SMS_STATE_RECEIVED = 3,
    SMS_STATE_SENDING = 4,
    SMS_STATE_SENT = 5
};

typedef struct {
    int id;
    char *path;
    char *number;
    int state;
    int direction; /* 1=incoming, 2=outgoing */
    guint reg_id;
} CallObj;

typedef struct {
    int id;
    char *path;
    char *number;
    char *text;
    char *timestamp;
    guint state;
    guint pdu_type; /* 1=deliver, 2=submit */
    guint reg_id;
} SmsObj;

static GDBusConnection *g_conn = NULL;
static pthread_mutex_t g_at_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;

static int g_modem_state = MM_STATE_ENABLED;
static gboolean g_sim_present = FALSE;
static guint g_signal_pct = 0;
static guint g_reg_state = 0; /* 0=idle, 1=home, 5=roaming */
static char g_operator[64] = "";
static char g_revision[128] = "MOLY.LR12A.R3.MP";
static char g_imei[32] = "";
static char g_imsi[32] = "";
static gboolean g_bearer_connected = FALSE;
static char g_bearer_ip[64] = "";

static GPtrArray *g_calls = NULL;
static GPtrArray *g_sms = NULL;
static int g_next_call_id = 1;
static int g_next_sms_id = 1;

static GDBusNodeInfo *g_intro_root = NULL;
static GDBusNodeInfo *g_intro_modem = NULL;
static GDBusNodeInfo *g_intro_call = NULL;
static GDBusNodeInfo *g_intro_sms = NULL;
static GDBusNodeInfo *g_intro_sim = NULL;
static GDBusNodeInfo *g_intro_bearer = NULL;

static const char *XML_ROOT =
"<node>"
"  <interface name='org.freedesktop.DBus.ObjectManager'>"
"    <method name='GetManagedObjects'>"
"      <arg name='objects' type='a{oa{sa{sv}}}' direction='out'/>"
"    </method>"
"    <signal name='InterfacesAdded'>"
"      <arg name='object_path' type='o'/>"
"      <arg name='interfaces_and_properties' type='a{sa{sv}}'/>"
"    </signal>"
"    <signal name='InterfacesRemoved'>"
"      <arg name='object_path' type='o'/>"
"      <arg name='interfaces' type='as'/>"
"    </signal>"
"  </interface>"
"</node>";

static const char *XML_MODEM =
"<node>"
"  <interface name='org.freedesktop.ModemManager1.Modem'>"
"    <method name='Enable'><arg name='enable' type='b' direction='in'/></method>"
"    <method name='ListBearers'><arg name='bearers' type='ao' direction='out'/></method>"
"    <method name='CreateBearer'><arg name='properties' type='a{sv}' direction='in'/><arg name='path' type='o' direction='out'/></method>"
"    <method name='DeleteBearer'><arg name='bearer' type='o' direction='in'/></method>"
"    <method name='Reset'/>"
"    <method name='SetPowerState'><arg name='state' type='u' direction='in'/></method>"
"    <method name='SetPrimarySimSlot'><arg name='sim_slot' type='u' direction='in'/></method>"
"    <signal name='StateChanged'><arg name='old' type='i'/><arg name='new' type='i'/><arg name='reason' type='u'/></signal>"
"    <property name='Sim' type='o' access='read'/>"
"    <property name='SimSlots' type='ao' access='read'/>"
"    <property name='PrimarySimSlot' type='u' access='read'/>"
"    <property name='Bearers' type='ao' access='read'/>"
"    <property name='SupportedCapabilities' type='au' access='read'/>"
"    <property name='CurrentCapabilities' type='u' access='read'/>"
"    <property name='MaxBearers' type='u' access='read'/>"
"    <property name='MaxActiveBearers' type='u' access='read'/>"
"    <property name='Manufacturer' type='s' access='read'/>"
"    <property name='Model' type='s' access='read'/>"
"    <property name='Revision' type='s' access='read'/>"
"    <property name='DeviceIdentifier' type='s' access='read'/>"
"    <property name='Device' type='s' access='read'/>"
"    <property name='Drivers' type='as' access='read'/>"
"    <property name='Plugin' type='s' access='read'/>"
"    <property name='PrimaryPort' type='s' access='read'/>"
"    <property name='EquipmentIdentifier' type='s' access='read'/>"
"    <property name='UnlockRequired' type='u' access='read'/>"
"    <property name='State' type='i' access='read'/>"
"    <property name='StateFailedReason' type='u' access='read'/>"
"    <property name='AccessTechnologies' type='u' access='read'/>"
"    <property name='SignalQuality' type='(ub)' access='read'/>"
"    <property name='PowerState' type='u' access='read'/>"
"    <property name='OwnNumbers' type='as' access='read'/>"
"    <property name='Ports' type='a(su)' access='read'/>"
"    <property name='SupportedModes' type='a(uu)' access='read'/>"
"    <property name='CurrentModes' type='(uu)' access='read'/>"
"    <property name='SupportedBands' type='au' access='read'/>"
"    <property name='CurrentBands' type='au' access='read'/>"
"    <property name='SupportedIpFamilies' type='u' access='read'/>"
"    <property name='UnlockRetries' type='a{uu}' access='read'/>"
"  </interface>"
"  <interface name='org.freedesktop.ModemManager1.Modem.Modem3gpp'>"
"    <property name='Imei' type='s' access='read'/>"
"    <property name='RegistrationState' type='u' access='read'/>"
"    <property name='OperatorCode' type='s' access='read'/>"
"    <property name='OperatorName' type='s' access='read'/>"
"    <property name='EnabledFacilityLocks' type='u' access='read'/>"
"    <property name='Pco' type='a(ubay)' access='read'/>"
"  </interface>"
"  <interface name='org.freedesktop.ModemManager1.Modem.Simple'>"
"    <method name='Connect'><arg name='properties' type='a{sv}' direction='in'/><arg name='bearer' type='o' direction='out'/></method>"
"    <method name='Disconnect'><arg name='bearer' type='o' direction='in'/></method>"
"    <method name='GetStatus'><arg name='properties' type='a{sv}' direction='out'/></method>"
"  </interface>"
"  <interface name='org.freedesktop.ModemManager1.Modem.Voice'>"
"    <method name='ListCalls'><arg name='result' type='ao' direction='out'/></method>"
"    <method name='DeleteCall'><arg name='path' type='o' direction='in'/></method>"
"    <method name='CreateCall'><arg name='properties' type='a{sv}' direction='in'/><arg name='path' type='o' direction='out'/></method>"
"    <signal name='CallAdded'><arg name='path' type='o'/></signal>"
"    <signal name='CallDeleted'><arg name='path' type='o'/></signal>"
"    <property name='Calls' type='ao' access='read'/>"
"    <property name='EmergencyOnly' type='b' access='read'/>"
"  </interface>"
"  <interface name='org.freedesktop.ModemManager1.Modem.Messaging'>"
"    <method name='List'><arg name='result' type='ao' direction='out'/></method>"
"    <method name='Delete'><arg name='path' type='o' direction='in'/></method>"
"    <method name='Create'><arg name='properties' type='a{sv}' direction='in'/><arg name='path' type='o' direction='out'/></method>"
"    <signal name='Added'><arg name='path' type='o'/><arg name='received' type='b'/></signal>"
"    <signal name='Deleted'><arg name='path' type='o'/></signal>"
"    <property name='Messages' type='ao' access='read'/>"
"    <property name='SupportedStorages' type='au' access='read'/>"
"    <property name='DefaultStorage' type='u' access='read'/>"
"  </interface>"
"</node>";

static const char *XML_CALL =
"<node>"
"  <interface name='org.freedesktop.ModemManager1.Call'>"
"    <method name='Start'/>"
"    <method name='Accept'/>"
"    <method name='Hangup'/>"
"    <signal name='StateChanged'><arg name='old' type='i'/><arg name='new' type='i'/><arg name='reason' type='u'/></signal>"
"    <property name='State' type='i' access='read'/>"
"    <property name='StateReason' type='i' access='read'/>"
"    <property name='Direction' type='i' access='read'/>"
"    <property name='Number' type='s' access='read'/>"
"    <property name='AudioPort' type='s' access='read'/>"
"    <property name='AudioFormat' type='a{sv}' access='read'/>"
"  </interface>"
"</node>";

static const char *XML_SMS =
"<node>"
"  <interface name='org.freedesktop.ModemManager1.Sms'>"
"    <method name='Send'/>"
"    <property name='State' type='u' access='read'/>"
"    <property name='PduType' type='u' access='read'/>"
"    <property name='Number' type='s' access='read'/>"
"    <property name='Text' type='s' access='read'/>"
"    <property name='Timestamp' type='s' access='read'/>"
"  </interface>"
"</node>";

static const char *XML_SIM =
"<node>"
"  <interface name='org.freedesktop.ModemManager1.Sim'>"
"    <property name='SimIdentifier' type='s' access='read'/>"
"    <property name='Imsi' type='s' access='read'/>"
"    <property name='OperatorIdentifier' type='s' access='read'/>"
"    <property name='OperatorName' type='s' access='read'/>"
"  </interface>"
"</node>";

static const char *XML_BEARER =
"<node>"
"  <interface name='org.freedesktop.ModemManager1.Bearer'>"
"    <property name='Interface' type='s' access='read'/>"
"    <property name='Connected' type='b' access='read'/>"
"    <property name='Suspended' type='b' access='read'/>"
"    <property name='Ip4Config' type='a{sv}' access='read'/>"
"  </interface>"
"</node>";

/* --- AT serial helper --- */
static int open_raw_tty(const char *dev) {
    int fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (fd < 0) return -1;
    struct termios tio;
    if (tcgetattr(fd, &tio) == 0) {
        cfmakeraw(&tio);
        cfsetispeed(&tio, B115200);
        cfsetospeed(&tio, B115200);
        tio.c_cflag |= (CLOCAL | CREAD);
        tcsetattr(fd, TCSANOW, &tio);
    }
    return fd;
}

static int send_at(const char *cmd, char *out, size_t out_sz, int timeout_ms) {
    pthread_mutex_lock(&g_at_lock);
    int fd = open_raw_tty(AT_DEV);
    if (fd < 0) {
        pthread_mutex_unlock(&g_at_lock);
        if (out && out_sz) out[0] = '\0';
        return -1;
    }
    char drain[256];
    while (read(fd, drain, sizeof(drain)) > 0) {}

    char *buf = g_strdup_printf("%s\r", cmd);
    ssize_t w = write(fd, buf, strlen(buf));
    g_free(buf);
    if (w < 0) {
        close(fd);
        pthread_mutex_unlock(&g_at_lock);
        return -1;
    }

    size_t pos = 0;
    if (out && out_sz) out[0] = '\0';
    int elapsed = 0;
    while (elapsed < timeout_ms) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = { 0, 100000 };
        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        elapsed += 100;
        if (r > 0) {
            char tmp[512];
            ssize_t n = read(fd, tmp, sizeof(tmp) - 1);
            if (n > 0) {
                tmp[n] = '\0';
                if (out && pos + (size_t)n < out_sz) {
                    memcpy(out + pos, tmp, (size_t)n);
                    pos += (size_t)n;
                    out[pos] = '\0';
                }
                if (out && (strstr(out, "\nOK") || strstr(out, "\rOK") ||
                            strstr(out, "ERROR") || strstr(out, "+CME ERROR") ||
                            strstr(out, "> "))) {
                    break;
                }
            }
        }
    }
    close(fd);
    pthread_mutex_unlock(&g_at_lock);
    return (out && strstr(out, "OK")) ? 0 : -1;
}

static int send_sms_pdu_text(const char *number, const char *text) {
    pthread_mutex_lock(&g_at_lock);
    int fd = open_raw_tty(AT_DEV);
    if (fd < 0) {
        pthread_mutex_unlock(&g_at_lock);
        return -1;
    }
    char drain[256];
    while (read(fd, drain, sizeof(drain)) > 0) {}

    const char *cmgf = "AT+CMGF=1\r";
    write(fd, cmgf, strlen(cmgf));
    usleep(150000);
    while (read(fd, drain, sizeof(drain)) > 0) {}

    char *hdr = g_strdup_printf("AT+CMGS=\"%s\"\r", number);
    write(fd, hdr, strlen(hdr));
    g_free(hdr);

    char resp[512] = "";
    int got_prompt = 0;
    for (int i = 0; i < 30; i++) {
        usleep(100000);
        ssize_t n = read(fd, resp + strlen(resp), sizeof(resp) - strlen(resp) - 1);
        if (n > 0 && strstr(resp, ">")) {
            got_prompt = 1;
            break;
        }
    }
    if (!got_prompt) {
        close(fd);
        pthread_mutex_unlock(&g_at_lock);
        return -1;
    }

    write(fd, text, strlen(text));
    char ctrlz = 0x1A;
    write(fd, &ctrlz, 1);

    memset(resp, 0, sizeof(resp));
    int ok = -1;
    for (int i = 0; i < 100; i++) {
        usleep(100000);
        ssize_t n = read(fd, resp + strlen(resp), sizeof(resp) - strlen(resp) - 1);
        if (n > 0) {
            if (strstr(resp, "OK")) { ok = 0; break; }
            if (strstr(resp, "ERROR")) { ok = -1; break; }
        }
    }
    close(fd);
    pthread_mutex_unlock(&g_at_lock);
    return ok;
}

/* --- Property builders --- */
static GVariant* build_modem_props(void) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    pthread_mutex_lock(&g_state_lock);

    g_variant_builder_add(&b, "{sv}", "Sim",
        g_variant_new_object_path(g_sim_present ? MM_SIM_PATH : "/"));

    GVariantBuilder sslots;
    g_variant_builder_init(&sslots, G_VARIANT_TYPE("ao"));
    g_variant_builder_add(&sslots, "o", g_sim_slot == 1 && g_sim_present ? MM_SIM_PATH : "/");
    g_variant_builder_add(&sslots, "o", g_sim_slot == 2 && g_sim_present ? MM_SIM_PATH : "/");
    g_variant_builder_add(&b, "{sv}", "SimSlots", g_variant_builder_end(&sslots));
    g_variant_builder_add(&b, "{sv}", "PrimarySimSlot", g_variant_new_uint32(g_sim_slot));

    GVariantBuilder bearers;
    g_variant_builder_init(&bearers, G_VARIANT_TYPE("ao"));
    if (g_bearer_connected) g_variant_builder_add(&bearers, "o", MM_BEARER_PATH);
    g_variant_builder_add(&b, "{sv}", "Bearers", g_variant_builder_end(&bearers));

    GVariantBuilder caps;
    g_variant_builder_init(&caps, G_VARIANT_TYPE("au"));
    g_variant_builder_add(&caps, "u", 8);
    g_variant_builder_add(&b, "{sv}", "SupportedCapabilities", g_variant_builder_end(&caps));
    g_variant_builder_add(&b, "{sv}", "CurrentCapabilities", g_variant_new_uint32(8));
    g_variant_builder_add(&b, "{sv}", "MaxBearers", g_variant_new_uint32(1));
    g_variant_builder_add(&b, "{sv}", "MaxActiveBearers", g_variant_new_uint32(1));
    g_variant_builder_add(&b, "{sv}", "Manufacturer", g_variant_new_string("MediaTek"));
    g_variant_builder_add(&b, "{sv}", "Model", g_variant_new_string("MT6765 (Helio G25)"));
    g_variant_builder_add(&b, "{sv}", "Revision", g_variant_new_string(g_revision));
    g_variant_builder_add(&b, "{sv}", "DeviceIdentifier", g_variant_new_string("mtk-md1"));
    g_variant_builder_add(&b, "{sv}", "Device", g_variant_new_string(AT_DEV));

    const char *drvs[] = { "ccci", NULL };
    g_variant_builder_add(&b, "{sv}", "Drivers", g_variant_new_strv(drvs, 1));
    g_variant_builder_add(&b, "{sv}", "Plugin", g_variant_new_string("MediaTek"));
    g_variant_builder_add(&b, "{sv}", "PrimaryPort", g_variant_new_string("pttycmd1"));
    g_variant_builder_add(&b, "{sv}", "EquipmentIdentifier", g_variant_new_string(g_imei));
    g_variant_builder_add(&b, "{sv}", "UnlockRequired", g_variant_new_uint32(1));
    g_variant_builder_add(&b, "{sv}", "State", g_variant_new_int32(g_modem_state));
    g_variant_builder_add(&b, "{sv}", "StateFailedReason", g_variant_new_uint32(0));
    g_variant_builder_add(&b, "{sv}", "AccessTechnologies", g_variant_new_uint32(16384));
    g_variant_builder_add(&b, "{sv}", "SignalQuality", g_variant_new("(ub)", g_signal_pct, TRUE));
    g_variant_builder_add(&b, "{sv}", "PowerState", g_variant_new_uint32(3));

    const char *own[] = { NULL };
    g_variant_builder_add(&b, "{sv}", "OwnNumbers", g_variant_new_strv(own, 0));

    GVariantBuilder ports;
    g_variant_builder_init(&ports, G_VARIANT_TYPE("a(su)"));
    g_variant_builder_add(&ports, "(su)", "pttycmd1", 3);
    g_variant_builder_add(&ports, "(su)", "ccmni0", 2);
    g_variant_builder_add(&b, "{sv}", "Ports", g_variant_builder_end(&ports));

    GVariantBuilder smodes;
    g_variant_builder_init(&smodes, G_VARIANT_TYPE("a(uu)"));
    g_variant_builder_add(&smodes, "(uu)", 14, 0);
    g_variant_builder_add(&b, "{sv}", "SupportedModes", g_variant_builder_end(&smodes));
    g_variant_builder_add(&b, "{sv}", "CurrentModes", g_variant_new("(uu)", 14, 0));

    GVariantBuilder sbands, cbands;
    g_variant_builder_init(&sbands, G_VARIANT_TYPE("au"));
    g_variant_builder_add(&sbands, "u", 0);
    g_variant_builder_add(&b, "{sv}", "SupportedBands", g_variant_builder_end(&sbands));
    g_variant_builder_init(&cbands, G_VARIANT_TYPE("au"));
    g_variant_builder_add(&cbands, "u", 0);
    g_variant_builder_add(&b, "{sv}", "CurrentBands", g_variant_builder_end(&cbands));

    g_variant_builder_add(&b, "{sv}", "SupportedIpFamilies", g_variant_new_uint32(1));
    GVariantBuilder uret;
    g_variant_builder_init(&uret, G_VARIANT_TYPE("a{uu}"));
    g_variant_builder_add(&b, "{sv}", "UnlockRetries", g_variant_builder_end(&uret));

    pthread_mutex_unlock(&g_state_lock);
    return g_variant_builder_end(&b);
}

static GVariant* build_3gpp_props(void) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    pthread_mutex_lock(&g_state_lock);
    g_variant_builder_add(&b, "{sv}", "Imei", g_variant_new_string(g_imei));
    g_variant_builder_add(&b, "{sv}", "RegistrationState", g_variant_new_uint32(g_reg_state));
    g_variant_builder_add(&b, "{sv}", "OperatorCode", g_variant_new_string(""));
    g_variant_builder_add(&b, "{sv}", "OperatorName", g_variant_new_string(g_operator));
    g_variant_builder_add(&b, "{sv}", "EnabledFacilityLocks", g_variant_new_uint32(0));
    GVariantBuilder pco;
    g_variant_builder_init(&pco, G_VARIANT_TYPE("a(ubay)"));
    g_variant_builder_add(&b, "{sv}", "Pco", g_variant_builder_end(&pco));
    pthread_mutex_unlock(&g_state_lock);
    return g_variant_builder_end(&b);
}

static GVariant* build_voice_props(void) {
    GVariantBuilder b, arr;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_init(&arr, G_VARIANT_TYPE("ao"));
    pthread_mutex_lock(&g_state_lock);
    for (guint i = 0; g_calls && i < g_calls->len; i++) {
        CallObj *c = (CallObj*)g_ptr_array_index(g_calls, i);
        g_variant_builder_add(&arr, "o", c->path);
    }
    pthread_mutex_unlock(&g_state_lock);
    g_variant_builder_add(&b, "{sv}", "Calls", g_variant_builder_end(&arr));
    g_variant_builder_add(&b, "{sv}", "EmergencyOnly", g_variant_new_boolean(FALSE));
    return g_variant_builder_end(&b);
}

static GVariant* build_msg_props(void) {
    GVariantBuilder b, arr, st;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_init(&arr, G_VARIANT_TYPE("ao"));
    pthread_mutex_lock(&g_state_lock);
    for (guint i = 0; g_sms && i < g_sms->len; i++) {
        SmsObj *s = (SmsObj*)g_ptr_array_index(g_sms, i);
        g_variant_builder_add(&arr, "o", s->path);
    }
    pthread_mutex_unlock(&g_state_lock);
    g_variant_builder_add(&b, "{sv}", "Messages", g_variant_builder_end(&arr));
    g_variant_builder_init(&st, G_VARIANT_TYPE("au"));
    g_variant_builder_add(&st, "u", 2);
    g_variant_builder_add(&b, "{sv}", "SupportedStorages", g_variant_builder_end(&st));
    g_variant_builder_add(&b, "{sv}", "DefaultStorage", g_variant_new_uint32(2));
    return g_variant_builder_end(&b);
}

/* --- Call & SMS D-Bus handlers --- */
static CallObj* find_call(const char *path) {
    for (guint i = 0; g_calls && i < g_calls->len; i++) {
        CallObj *c = (CallObj*)g_ptr_array_index(g_calls, i);
        if (strcmp(c->path, path) == 0) return c;
    }
    return NULL;
}

static SmsObj* find_sms(const char *path) {
    for (guint i = 0; g_sms && i < g_sms->len; i++) {
        SmsObj *s = (SmsObj*)g_ptr_array_index(g_sms, i);
        if (strcmp(s->path, path) == 0) return s;
    }
    return NULL;
}

static void set_call_state(CallObj *c, int new_state) {
    int old = c->state;
    if (old == new_state) return;
    c->state = new_state;
    if (g_conn) {
        g_dbus_connection_emit_signal(g_conn, NULL, c->path,
            "org.freedesktop.ModemManager1.Call", "StateChanged",
            g_variant_new("(iiu)", old, new_state, 0), NULL);
    }
}

static void call_method(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer d) {
    pthread_mutex_lock(&g_state_lock);
    CallObj *c = find_call(obj);
    if (!c) {
        pthread_mutex_unlock(&g_state_lock);
        g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.ModemManager1.Error.Core.NotFound", "Call not found");
        return;
    }
    char *num = g_strdup(c->number);
    pthread_mutex_unlock(&g_state_lock);

    char resp[512];
    if (strcmp(method, "Start") == 0) {
        char *cmd = g_strdup_printf("ATD%s;", num);
        int rc = send_at(cmd, resp, sizeof(resp), 4000);
        g_free(cmd);
        if (rc == 0) set_call_state(c, CALL_STATE_DIALING);
        else set_call_state(c, CALL_STATE_TERMINATED);
    } else if (strcmp(method, "Accept") == 0) {
        if (send_at("ATA", resp, sizeof(resp), 3000) == 0)
            set_call_state(c, CALL_STATE_ACTIVE);
    } else if (strcmp(method, "Hangup") == 0) {
        send_at("ATH", resp, sizeof(resp), 3000);
        set_call_state(c, CALL_STATE_TERMINATED);
    }
    g_free(num);
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant* call_get_prop(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *prop, GError **err, gpointer d) {
    pthread_mutex_lock(&g_state_lock);
    CallObj *c = find_call(obj);
    if (!c) { pthread_mutex_unlock(&g_state_lock); return NULL; }
    GVariant *v = NULL;
    if (strcmp(prop, "State") == 0) v = g_variant_new_int32(c->state);
    else if (strcmp(prop, "StateReason") == 0) v = g_variant_new_int32(0);
    else if (strcmp(prop, "Direction") == 0) v = g_variant_new_int32(c->direction);
    else if (strcmp(prop, "Number") == 0) v = g_variant_new_string(c->number);
    else if (strcmp(prop, "AudioPort") == 0) v = g_variant_new_string("");
    else if (strcmp(prop, "AudioFormat") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        v = g_variant_builder_end(&b);
    }
    pthread_mutex_unlock(&g_state_lock);
    return v;
}

static const GDBusInterfaceVTable CALL_VT = { call_method, call_get_prop, NULL };

static void sms_method(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer d) {
    if (strcmp(method, "Send") == 0) {
        pthread_mutex_lock(&g_state_lock);
        SmsObj *s = find_sms(obj);
        if (!s) {
            pthread_mutex_unlock(&g_state_lock);
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.ModemManager1.Error.Core.NotFound", "SMS not found");
            return;
        }
        char *num = g_strdup(s->number);
        char *txt = g_strdup(s->text);
        s->state = SMS_STATE_SENDING;
        pthread_mutex_unlock(&g_state_lock);

        int rc = send_sms_pdu_text(num, txt);
        g_free(num);
        g_free(txt);

        pthread_mutex_lock(&g_state_lock);
        s->state = (rc == 0) ? SMS_STATE_SENT : SMS_STATE_UNKNOWN;
        pthread_mutex_unlock(&g_state_lock);

        if (rc != 0) {
            g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.ModemManager1.Error.Core.Failed", "AT+CMGS failed");
            return;
        }
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant* sms_get_prop(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *prop, GError **err, gpointer d) {
    pthread_mutex_lock(&g_state_lock);
    SmsObj *s = find_sms(obj);
    if (!s) { pthread_mutex_unlock(&g_state_lock); return NULL; }
    GVariant *v = NULL;
    if (strcmp(prop, "State") == 0) v = g_variant_new_uint32(s->state);
    else if (strcmp(prop, "PduType") == 0) v = g_variant_new_uint32(s->pdu_type);
    else if (strcmp(prop, "Number") == 0) v = g_variant_new_string(s->number);
    else if (strcmp(prop, "Text") == 0) v = g_variant_new_string(s->text);
    else if (strcmp(prop, "Timestamp") == 0) v = g_variant_new_string(s->timestamp);
    pthread_mutex_unlock(&g_state_lock);
    return v;
}

static const GDBusInterfaceVTable SMS_VT = { sms_method, sms_get_prop, NULL };

static void free_call_obj(gpointer p) {
    CallObj *c = (CallObj *)p;
    if (!c) return;
    g_free(c->path);
    g_free(c->number);
    g_free(c);
}

static void free_sms_obj(gpointer p) {
    SmsObj *s = (SmsObj *)p;
    if (!s) return;
    g_free(s->path);
    g_free(s->number);
    g_free(s->text);
    g_free(s->timestamp);
    g_free(s);
}

static CallObj* create_call_obj(const char *number, int direction, int state) {
    CallObj *c = g_new0(CallObj, 1);
    c->id = g_next_call_id++;
    c->path = g_strdup_printf("%s/Call/%d", MM_ROOT_PATH, c->id);
    c->number = g_strdup(number ? number : "");
    c->direction = direction;
    c->state = state;
    if (g_conn && g_intro_call) {
        c->reg_id = g_dbus_connection_register_object(g_conn, c->path,
            g_intro_call->interfaces[0], &CALL_VT, NULL, NULL, NULL);
    }
    g_ptr_array_add(g_calls, c);
    if (g_conn) {
        g_dbus_connection_emit_signal(g_conn, NULL, MM_MODEM_PATH,
            "org.freedesktop.ModemManager1.Modem.Voice", "CallAdded",
            g_variant_new("(o)", c->path), NULL);
    }
    return c;
}

static SmsObj* create_sms_obj(const char *number, const char *text, guint state, guint pdu_type, gboolean emit_received) {
    SmsObj *s = g_new0(SmsObj, 1);
    s->id = g_next_sms_id++;
    s->path = g_strdup_printf("%s/SMS/%d", MM_ROOT_PATH, s->id);
    s->number = g_strdup(number ? number : "");
    s->text = g_strdup(text ? text : "");
    s->timestamp = g_strdup("2026-12-31T00:00:00Z");
    s->state = state;
    s->pdu_type = pdu_type;
    if (g_conn && g_intro_sms) {
        s->reg_id = g_dbus_connection_register_object(g_conn, s->path,
            g_intro_sms->interfaces[0], &SMS_VT, NULL, NULL, NULL);
    }
    g_ptr_array_add(g_sms, s);
    if (g_conn) {
        g_dbus_connection_emit_signal(g_conn, NULL, MM_MODEM_PATH,
            "org.freedesktop.ModemManager1.Modem.Messaging", "Added",
            g_variant_new("(ob)", s->path, emit_received), NULL);
    }
    return s;
}

/* --- Mobile Data (Bearer / ccmni0) --- */
static int bring_up_data(const char *apn) {
    char resp[512];
    char *cgd = g_strdup_printf("AT+CGDCONT=1,\"IP\",\"%s\"", (apn && apn[0]) ? apn : "internet");
    send_at(cgd, resp, sizeof(resp), 3000);
    g_free(cgd);

    if (send_at("AT+CGACT=1,1", resp, sizeof(resp), 8000) != 0)
        return -1;

    memset(resp, 0, sizeof(resp));
    if (send_at("AT+CGPADDR=1", resp, sizeof(resp), 3000) == 0) {
        char *q = strchr(resp, '"');
        if (q) {
            q++;
            char *q2 = strchr(q, '"');
            if (q2 && (size_t)(q2 - q) < sizeof(g_bearer_ip)) {
                memcpy(g_bearer_ip, q, (size_t)(q2 - q));
                g_bearer_ip[q2 - q] = '\0';
            }
        }
    }
    if (g_bearer_ip[0]) {
        char *cmd = g_strdup_printf(
            "ip link set ccmni0 up && ip addr flush dev ccmni0 && ip addr add %s/32 dev ccmni0 && ip route replace default dev ccmni0 metric 200",
            g_bearer_ip);
        system(cmd);
        g_free(cmd);
    }
    g_bearer_connected = TRUE;
    g_modem_state = MM_STATE_CONNECTED;
    return 0;
}

static void bring_down_data(void) {
    char resp[256];
    send_at("AT+CGACT=0,1", resp, sizeof(resp), 3000);
    system("ip link set ccmni0 down 2>/dev/null || true");
    g_bearer_connected = FALSE;
    g_bearer_ip[0] = '\0';
    g_modem_state = g_reg_state ? MM_STATE_REGISTERED : MM_STATE_ENABLED;
}

static void poll_modem_status(void);

/* --- Modem methods & properties --- */
static void modem_method(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer d) {
    char resp[512];
    if (strcmp(iface, "org.freedesktop.ModemManager1.Modem") == 0) {
        if (strcmp(method, "Enable") == 0) {
            gboolean en = TRUE;
            g_variant_get(params, "(b)", &en);
            send_at(en ? "AT+CFUN=1" : "AT+CFUN=0", resp, sizeof(resp), 4000);
            g_modem_state = en ? (g_reg_state ? MM_STATE_REGISTERED : MM_STATE_ENABLED) : MM_STATE_DISABLED;
            g_dbus_method_invocation_return_value(inv, NULL);
        } else if (strcmp(method, "ListBearers") == 0) {
            GVariantBuilder arr;
            g_variant_builder_init(&arr, G_VARIANT_TYPE("ao"));
            if (g_bearer_connected) g_variant_builder_add(&arr, "o", MM_BEARER_PATH);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", g_variant_builder_end(&arr)));
        } else if (strcmp(method, "CreateBearer") == 0) {
            g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", MM_BEARER_PATH));
        } else if (strcmp(method, "SetPrimarySimSlot") == 0) {
            guint slot = 1;
            g_variant_get(params, "(u)", &slot);
            if (slot != 1 && slot != 2) {
                g_dbus_method_invocation_return_error(inv, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
                    "Invalid SIM slot %u (expected 1 or 2)", slot);
                return;
            }
            pthread_mutex_lock(&g_state_lock);
            g_sim_slot = slot;
            g_at_dev = (slot == 2) ? "/dev/radio/ptty2cmd1" : "/dev/radio/pttycmd1";
            g_urc_dev = (slot == 2) ? "/dev/radio/ptty2noti" : "/dev/radio/pttynoti";
            pthread_mutex_unlock(&g_state_lock);
            send_at(slot == 2 ? "AT+CSUS=1" : "AT+CSUS=0", resp, sizeof(resp), 2000);
            send_at("ATE0", resp, sizeof(resp), 2000);
            send_at("AT+CLIP=1", resp, sizeof(resp), 2000);
            send_at("AT+CMGF=1", resp, sizeof(resp), 2000);
            send_at("AT+CNMI=2,1,0,0,0", resp, sizeof(resp), 2000);
            poll_modem_status();
            g_dbus_method_invocation_return_value(inv, NULL);
        } else {
            g_dbus_method_invocation_return_value(inv, NULL);
        }
        return;
    }

    if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Simple") == 0) {
        if (strcmp(method, "Connect") == 0) {
            GVariant *dict = NULL;
            g_variant_get(params, "(@a{sv})", &dict);
            const char *apn = "internet";
            g_variant_lookup(dict, "apn", "&s", &apn);
            int rc = bring_up_data(apn);
            g_variant_unref(dict);
            if (rc == 0)
                g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", MM_BEARER_PATH));
            else
                g_dbus_method_invocation_return_dbus_error(inv, "org.freedesktop.ModemManager1.Error.Core.Failed", "Data activation failed");
        } else if (strcmp(method, "Disconnect") == 0) {
            bring_down_data();
            g_dbus_method_invocation_return_value(inv, NULL);
        } else if (strcmp(method, "GetStatus") == 0) {
            g_dbus_method_invocation_return_value(inv, g_variant_new("(@a{sv})", build_modem_props()));
        }
        return;
    }

    if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Voice") == 0) {
        if (strcmp(method, "ListCalls") == 0) {
            GVariantBuilder arr;
            g_variant_builder_init(&arr, G_VARIANT_TYPE("ao"));
            pthread_mutex_lock(&g_state_lock);
            for (guint i = 0; i < g_calls->len; i++) {
                CallObj *c = (CallObj*)g_ptr_array_index(g_calls, i);
                g_variant_builder_add(&arr, "o", c->path);
            }
            pthread_mutex_unlock(&g_state_lock);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", g_variant_builder_end(&arr)));
        } else if (strcmp(method, "CreateCall") == 0) {
            GVariant *dict = NULL;
            g_variant_get(params, "(@a{sv})", &dict);
            const char *num = "";
            g_variant_lookup(dict, "number", "&s", &num);
            pthread_mutex_lock(&g_state_lock);
            CallObj *c = create_call_obj(num, 2, CALL_STATE_UNKNOWN);
            char *path = g_strdup(c->path);
            pthread_mutex_unlock(&g_state_lock);
            g_variant_unref(dict);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", path));
            g_free(path);
        } else if (strcmp(method, "DeleteCall") == 0) {
            const char *p = NULL;
            g_variant_get(params, "(&o)", &p);
            pthread_mutex_lock(&g_state_lock);
            for (guint i = 0; i < g_calls->len; i++) {
                CallObj *c = (CallObj*)g_ptr_array_index(g_calls, i);
                if (strcmp(c->path, p) == 0) {
                    if (c->reg_id && g_conn) g_dbus_connection_unregister_object(g_conn, c->reg_id);
                    g_ptr_array_remove_index(g_calls, i);
                    break;
                }
            }
            pthread_mutex_unlock(&g_state_lock);
            g_dbus_connection_emit_signal(conn, NULL, MM_MODEM_PATH,
                "org.freedesktop.ModemManager1.Modem.Voice", "CallDeleted",
                g_variant_new("(o)", p), NULL);
            g_dbus_method_invocation_return_value(inv, NULL);
        }
        return;
    }

    if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Messaging") == 0) {
        if (strcmp(method, "List") == 0) {
            GVariantBuilder arr;
            g_variant_builder_init(&arr, G_VARIANT_TYPE("ao"));
            pthread_mutex_lock(&g_state_lock);
            for (guint i = 0; i < g_sms->len; i++) {
                SmsObj *s = (SmsObj*)g_ptr_array_index(g_sms, i);
                g_variant_builder_add(&arr, "o", s->path);
            }
            pthread_mutex_unlock(&g_state_lock);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", g_variant_builder_end(&arr)));
        } else if (strcmp(method, "Create") == 0) {
            GVariant *dict = NULL;
            g_variant_get(params, "(@a{sv})", &dict);
            const char *num = "", *txt = "";
            g_variant_lookup(dict, "number", "&s", &num);
            g_variant_lookup(dict, "text", "&s", &txt);
            pthread_mutex_lock(&g_state_lock);
            SmsObj *s = create_sms_obj(num, txt, SMS_STATE_UNKNOWN, 2, FALSE);
            char *path = g_strdup(s->path);
            pthread_mutex_unlock(&g_state_lock);
            g_variant_unref(dict);
            g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", path));
            g_free(path);
        } else if (strcmp(method, "Delete") == 0) {
            const char *p = NULL;
            g_variant_get(params, "(&o)", &p);
            pthread_mutex_lock(&g_state_lock);
            for (guint i = 0; i < g_sms->len; i++) {
                SmsObj *s = (SmsObj*)g_ptr_array_index(g_sms, i);
                if (strcmp(s->path, p) == 0) {
                    if (s->reg_id && g_conn) g_dbus_connection_unregister_object(g_conn, s->reg_id);
                    g_ptr_array_remove_index(g_sms, i);
                    break;
                }
            }
            pthread_mutex_unlock(&g_state_lock);
            g_dbus_connection_emit_signal(conn, NULL, MM_MODEM_PATH,
                "org.freedesktop.ModemManager1.Modem.Messaging", "Deleted",
                g_variant_new("(o)", p), NULL);
            g_dbus_method_invocation_return_value(inv, NULL);
        }
        return;
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant* modem_get_prop(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *prop, GError **err, gpointer d) {
    GVariant *dict = NULL;
    if (strcmp(iface, "org.freedesktop.ModemManager1.Modem") == 0) dict = build_modem_props();
    else if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Modem3gpp") == 0) dict = build_3gpp_props();
    else if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Voice") == 0) dict = build_voice_props();
    else if (strcmp(iface, "org.freedesktop.ModemManager1.Modem.Messaging") == 0) dict = build_msg_props();
    if (!dict) return NULL;
    GVariant *val = g_variant_lookup_value(dict, prop, NULL);
    g_variant_unref(dict);
    return val;
}

static const GDBusInterfaceVTable MODEM_VT = { modem_method, modem_get_prop, NULL };

static GVariant* sim_get_prop(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *prop, GError **err, gpointer d) {
    if (strcmp(prop, "Imsi") == 0) return g_variant_new_string(g_imsi);
    if (strcmp(prop, "OperatorName") == 0) return g_variant_new_string(g_operator);
    return g_variant_new_string("");
}
static const GDBusInterfaceVTable SIM_VT = { NULL, sim_get_prop, NULL };

static GVariant* bearer_get_prop(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *prop, GError **err, gpointer d) {
    if (strcmp(prop, "Interface") == 0) return g_variant_new_string("ccmni0");
    if (strcmp(prop, "Connected") == 0) return g_variant_new_boolean(g_bearer_connected);
    if (strcmp(prop, "Suspended") == 0) return g_variant_new_boolean(FALSE);
    if (strcmp(prop, "Ip4Config") == 0) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
        if (g_bearer_ip[0]) g_variant_builder_add(&b, "{sv}", "address", g_variant_new_string(g_bearer_ip));
        return g_variant_builder_end(&b);
    }
    return NULL;
}
static const GDBusInterfaceVTable BEARER_VT = { NULL, bearer_get_prop, NULL };

static void root_method(GDBusConnection *conn, const char *sender, const char *obj,
    const char *iface, const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer d) {
    if (strcmp(method, "GetManagedObjects") == 0) {
        GVariantBuilder root, ifaces;
        g_variant_builder_init(&root, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
        g_variant_builder_init(&ifaces, G_VARIANT_TYPE("a{sa{sv}}"));
        g_variant_builder_add(&ifaces, "{s@a{sv}}", "org.freedesktop.ModemManager1.Modem", build_modem_props());
        g_variant_builder_add(&ifaces, "{s@a{sv}}", "org.freedesktop.ModemManager1.Modem.Modem3gpp", build_3gpp_props());
        g_variant_builder_add(&ifaces, "{s@a{sv}}", "org.freedesktop.ModemManager1.Modem.Voice", build_voice_props());
        g_variant_builder_add(&ifaces, "{s@a{sv}}", "org.freedesktop.ModemManager1.Modem.Messaging", build_msg_props());
        g_variant_builder_add(&root, "{o@a{sa{sv}}}", MM_MODEM_PATH, g_variant_builder_end(&ifaces));
        g_dbus_method_invocation_return_value(inv, g_variant_new("(@a{oa{sa{sv}}})", g_variant_builder_end(&root)));
        return;
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}
static const GDBusInterfaceVTable ROOT_VT = { root_method, NULL, NULL };

/* --- Background AT poll & URC listener --- */
static void poll_modem_status(void) {
    char resp[512];
    int old_state = g_modem_state;
    gboolean sim_ok = (send_at("AT+CPIN?", resp, sizeof(resp), 2000) == 0 && strstr(resp, "READY"));
    guint pct = 0;
    if (send_at("AT+CSQ", resp, sizeof(resp), 2000) == 0) {
        char *p = strstr(resp, "+CSQ:");
        if (p) {
            int rssi = atoi(p + 5);
            if (rssi >= 0 && rssi <= 31) pct = (guint)(rssi * 100 / 31);
        }
    }
    guint reg = 0;
    if (send_at("AT+CREG?", resp, sizeof(resp), 2000) == 0) {
        char *p = strstr(resp, "+CREG:");
        if (p) {
            int n = 0, st = 0;
            if (sscanf(p + 6, "%d,%d", &n, &st) == 2) {
                if (st == 1) reg = 1;
                else if (st == 5) reg = 5;
            }
        }
    }
    pthread_mutex_lock(&g_state_lock);
    g_sim_present = sim_ok;
    g_signal_pct = pct;
    g_reg_state = reg;
    if (g_bearer_connected) g_modem_state = MM_STATE_CONNECTED;
    else if (reg == 1 || reg == 5) g_modem_state = MM_STATE_REGISTERED;
    else g_modem_state = MM_STATE_ENABLED;
    int new_state = g_modem_state;
    pthread_mutex_unlock(&g_state_lock);

    if (old_state != new_state && g_conn) {
        g_dbus_connection_emit_signal(g_conn, NULL, MM_MODEM_PATH,
            "org.freedesktop.ModemManager1.Modem", "StateChanged",
            g_variant_new("(iiu)", old_state, new_state, 0), NULL);
    }
}

static gboolean urc_ring_idle(gpointer data) {
    char *num = (char *)data;
    CallObj *existing = NULL;
    for (guint i = 0; i < g_calls->len; i++) {
        CallObj *c = g_ptr_array_index(g_calls, i);
        if (c->state == CALL_STATE_RINGING_IN) { existing = c; break; }
    }
    if (!existing) {
        create_call_obj(num && num[0] ? num : "Unknown", 1, CALL_STATE_RINGING_IN);
    } else if (num && num[0] && (strcmp(existing->number, "Unknown") == 0 || existing->number[0] == '\0')) {
        g_free(existing->number);
        existing->number = g_strdup(num);
    }
    g_free(num);
    return G_SOURCE_REMOVE;
}

static gboolean urc_hangup_idle(gpointer data) {
    for (guint i = 0; i < g_calls->len; i++) {
        CallObj *c = g_ptr_array_index(g_calls, i);
        if (c->state == CALL_STATE_RINGING_IN || c->state == CALL_STATE_DIALING ||
            c->state == CALL_STATE_RINGING_OUT || c->state == CALL_STATE_ACTIVE) {
            set_call_state(c, CALL_STATE_TERMINATED);
        }
    }
    return G_SOURCE_REMOVE;
}

static gboolean urc_sms_idle(gpointer data) {
    int idx = GPOINTER_TO_INT(data);
    char cmd[64], resp[2048];
    snprintf(cmd, sizeof(cmd), "AT+CMGR=%d", idx);
    if (send_at(cmd, resp, sizeof(resp), 3000) == 0) {
        char *hdr = strstr(resp, "+CMGR:");
        if (hdr) {
            char number[64] = "Unknown";
            char *q1 = strchr(hdr, '"');
            char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            char *q3 = q2 ? strchr(q2 + 1, '"') : NULL;
            char *q4 = q3 ? strchr(q3 + 1, '"') : NULL;
            if (q3 && q4 && (size_t)(q4 - q3 - 1) < sizeof(number)) {
                memcpy(number, q3 + 1, (size_t)(q4 - q3 - 1));
                number[q4 - q3 - 1] = '\0';
            }
            char *nl = strchr(hdr, '\n');
            if (nl) {
                nl++;
                char *end = strstr(nl, "\nOK");
                if (!end) end = strstr(nl, "\r\nOK");
                if (!end) end = nl + strlen(nl);
                size_t len = (size_t)(end - nl);
                while (len > 0 && (nl[len - 1] == '\r' || nl[len - 1] == '\n')) len--;
                char *body = g_strndup(nl, len);
                create_sms_obj(number, body, SMS_STATE_RECEIVED, 1, TRUE);
                g_free(body);
            }
        }
        snprintf(cmd, sizeof(cmd), "AT+CMGD=%d", idx);
        send_at(cmd, resp, sizeof(resp), 2000);
    }
    return G_SOURCE_REMOVE;
}

static void* urc_thread_fn(void *arg) {
    (void)arg;
    char line[512];
    int pos = 0;
    while (1) {
        int fd = open_raw_tty(URC_DEV);
        if (fd < 0) { sleep(2); continue; }
        pos = 0;
        while (1) {
            char ch;
            ssize_t n = read(fd, &ch, 1);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) continue;
                break;
            }
            if (ch == '\r' || ch == '\n') {
                if (pos > 0) {
                    line[pos] = '\0';
                    if (strncmp(line, "+CLIP:", 6) == 0) {
                        char *q1 = strchr(line, '"');
                        char *q2 = q1 ? strchr(q1 + 1, '"') : NULL;
                        char *num = (q1 && q2) ? g_strndup(q1 + 1, (gsize)(q2 - q1 - 1)) : g_strdup("");
                        g_idle_add(urc_ring_idle, num);
                    } else if (strcmp(line, "RING") == 0 || strncmp(line, "+CRING:", 7) == 0) {
                        g_idle_add(urc_ring_idle, g_strdup(""));
                    } else if (strcmp(line, "NO CARRIER") == 0 || strcmp(line, "BUSY") == 0) {
                        g_idle_add(urc_hangup_idle, NULL);
                    } else if (strncmp(line, "+CMTI:", 6) == 0) {
                        char *comma = strrchr(line, ',');
                        if (comma) {
                            int idx = atoi(comma + 1);
                            if (idx > 0) g_idle_add(urc_sms_idle, GINT_TO_POINTER(idx));
                        }
                    }
                    pos = 0;
                }
            } else if (pos < (int)sizeof(line) - 1) {
                line[pos++] = ch;
            }
        }
        close(fd);
        sleep(1);
    }
    return NULL;
}

static gboolean poll_timer_cb(gpointer d) {
    poll_modem_status();
    return TRUE;
}

static void on_bus_acquired(GDBusConnection *conn, const char *name, gpointer d) {
    g_conn = conn;
    g_intro_root = g_dbus_node_info_new_for_xml(XML_ROOT, NULL);
    g_intro_modem = g_dbus_node_info_new_for_xml(XML_MODEM, NULL);
    g_intro_call = g_dbus_node_info_new_for_xml(XML_CALL, NULL);
    g_intro_sms = g_dbus_node_info_new_for_xml(XML_SMS, NULL);
    g_intro_sim = g_dbus_node_info_new_for_xml(XML_SIM, NULL);
    g_intro_bearer = g_dbus_node_info_new_for_xml(XML_BEARER, NULL);

    g_dbus_connection_register_object(conn, MM_ROOT_PATH, g_intro_root->interfaces[0], &ROOT_VT, NULL, NULL, NULL);
    for (int i = 0; g_intro_modem->interfaces[i]; i++) {
        g_dbus_connection_register_object(conn, MM_MODEM_PATH,
            g_intro_modem->interfaces[i], &MODEM_VT, NULL, NULL, NULL);
    }
    g_dbus_connection_register_object(conn, MM_SIM_PATH, g_intro_sim->interfaces[0], &SIM_VT, NULL, NULL, NULL);
    g_dbus_connection_register_object(conn, MM_BEARER_PATH, g_intro_bearer->interfaces[0], &BEARER_VT, NULL, NULL, NULL);
}

int main(int argc, char **argv) {
    const char *env_slot = getenv("MTK_SIM_SLOT");
    if (env_slot && atoi(env_slot) == 2) {
        g_sim_slot = 2;
        g_at_dev = "/dev/radio/ptty2cmd1";
        g_urc_dev = "/dev/radio/ptty2noti";
    }
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--sim") == 0 && atoi(argv[i + 1]) == 2) {
            g_sim_slot = 2;
            g_at_dev = "/dev/radio/ptty2cmd1";
            g_urc_dev = "/dev/radio/ptty2noti";
        }
    }

    g_calls = g_ptr_array_new_with_free_func(free_call_obj);
    g_sms = g_ptr_array_new_with_free_func(free_sms_obj);

    char resp[512];
    send_at("ATE0", resp, sizeof(resp), 2000);
    send_at("AT+CLIP=1", resp, sizeof(resp), 2000);
    send_at("AT+CMGF=1", resp, sizeof(resp), 2000);
    send_at("AT+CNMI=2,1,0,0,0", resp, sizeof(resp), 2000);
    poll_modem_status();

    pthread_t urc_tid;
    if (pthread_create(&urc_tid, NULL, urc_thread_fn, NULL) == 0) {
        pthread_detach(urc_tid);
    }

    g_bus_own_name(G_BUS_TYPE_SYSTEM, MM_BUS_NAME, G_BUS_NAME_OWNER_FLAGS_ALLOW_REPLACEMENT | G_BUS_NAME_OWNER_FLAGS_REPLACE,
        on_bus_acquired, NULL, NULL, NULL, NULL);

    g_timeout_add_seconds(10, poll_timer_cb, NULL);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    return 0;
}
