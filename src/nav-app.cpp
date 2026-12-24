/*
 * nav-app.cpp — Touch-friendly Android-style GPS Navigation App for Alpine/Sxmo
 *
 * Features:
 *   - Direct gpsd JSON client (127.0.0.1:2947) for live 2D/3D fix, speed, heading, satellites
 *   - Asynchronous OpenStreetMap slippy tile renderer with disk + RAM LRU cache
 *   - Touch drag to pan, +/- zoom FABs, Recenter/Follow-Me toggle
 *   - Long-press on map or Search bar (dmenu + Nominatim) -> OSRM turn-by-turn routing
 *   - Android-style turn banner, blue location puck + accuracy halo, bottom telemetry bar
 *
 * Compile on target (Alpine aarch64):
 *   g++ -O2 nav-app.cpp -lX11 -lcairo -lpthread -lm -o nav-app
 */

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/keysym.h>
#include <arpa/inet.h>
#include <cairo/cairo.h>
#include <errno.h>
#include <netinet/in.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---------- Geometry & Web Mercator Helpers ----------

static double clamp_lat(double lat) {
    return std::max(-85.05112878, std::min(85.05112878, lat));
}

static double wrap_lon(double lon) {
    while (lon < -180.0) lon += 360.0;
    while (lon >= 180.0) lon -= 360.0;
    return lon;
}

static void latlon_to_world_px(double lat, double lon, int zoom, double &wx, double &wy) {
    double scale = 256.0 * (1 << zoom);
    double siny = std::sin(clamp_lat(lat) * M_PI / 180.0);
    wx = (lon + 180.0) / 360.0 * scale;
    wy = (0.5 - std::log((1.0 + siny) / (1.0 - siny)) / (4.0 * M_PI)) * scale;
}

static void world_px_to_latlon(double wx, double wy, int zoom, double &lat, double &lon) {
    double scale = 256.0 * (1 << zoom);
    lon = wrap_lon(wx / scale * 360.0 - 180.0);
    double n = M_PI - 2.0 * M_PI * wy / scale;
    lat = 180.0 / M_PI * std::atan(0.5 * (std::exp(n) - std::exp(-n)));
}

static double haversine_m(double lat1, double lon1, double lat2, double lon2) {
    double R = 6371000.0;
    double dlat = (lat2 - lat1) * M_PI / 180.0;
    double dlon = (lon2 - lon1) * M_PI / 180.0;
    double a = std::sin(dlat / 2) * std::sin(dlat / 2) +
               std::cos(lat1 * M_PI / 180.0) * std::cos(lat2 * M_PI / 180.0) *
               std::sin(dlon / 2) * std::sin(dlon / 2);
    return R * 2.0 * std::atan2(std::sqrt(a), std::sqrt(1.0 - a));
}

static std::string format_dist(double meters) {
    char buf[64];
    if (meters >= 1000.0) {
        snprintf(buf, sizeof(buf), "%.1f km", meters / 1000.0);
    } else {
        int m = (int)(std::round(meters / 10.0) * 10.0);
        snprintf(buf, sizeof(buf), "%d m", std::max(0, m));
    }
    return buf;
}

static std::string format_eta(double seconds) {
    int mins = (int)std::ceil(seconds / 60.0);
    char buf[64];
    if (mins >= 60) {
        snprintf(buf, sizeof(buf), "%dh %dm", mins / 60, mins % 60);
    } else {
        snprintf(buf, sizeof(buf), "%d min", std::max(1, mins));
    }
    return buf;
}

// ---------- Minimal JSON Helpers ----------

static bool json_get_double(const std::string &s, const char *key, double &out) {
    std::string pat = std::string("\"") + key + "\":";
    size_t pos = s.find(pat);
    if (pos == std::string::npos) return false;
    pos += pat.size();
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t')) pos++;
    if (pos >= s.size()) return false;
    char *endp = nullptr;
    double v = std::strtod(s.c_str() + pos, &endp);
    if (endp == s.c_str() + pos) return false;
    out = v;
    return true;
}

static bool json_get_int(const std::string &s, const char *key, int &out) {
    double v = 0;
    if (!json_get_double(s, key, v)) return false;
    out = (int)v;
    return true;
}

static bool json_get_string(const std::string &s, const char *key, std::string &out) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t pos = s.find(pat);
    if (pos == std::string::npos) return false;
    pos += pat.size();
    size_t end = s.find('"', pos);
    if (end == std::string::npos) return false;
    out = s.substr(pos, end - pos);
    return true;
}

// ---------- GPS State & gpsd Client ----------

struct GpsState {
    std::mutex mtx;
    bool connected = false;
    int mode = 0; // 0/1=no fix, 2=2D, 3=3D
    double lat = 0.0;
    double lon = 0.0;
    bool has_fix = false;
    double alt = 0.0;
    double speed_mps = 0.0;
    double track_deg = 0.0;
    double eph_m = 0.0;
    int n_sat = 0;
    int u_sat = 0;
};

static GpsState g_gps;
static std::atomic<bool> g_quit{false};
static std::atomic<bool> g_need_redraw{true};
static std::atomic<bool> g_searching{false};
static std::atomic<int> g_gps_fd{-1};

static void gpsd_thread_fn() {
    while (!g_quit) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) { sleep(1); continue; }

        struct timeval tv{0, 400000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

        struct sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(2947);
        inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

        if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
            close(fd);
            {
                std::lock_guard<std::mutex> lk(g_gps.mtx);
                g_gps.connected = false;
            }
            g_need_redraw = true;
            for (int i = 0; i < 10 && !g_quit; i++) usleep(100000);
            continue;
        }

        g_gps_fd = fd;
        const char *watch = "?WATCH={\"enable\":true,\"json\":true}\n";
        ssize_t wr = send(fd, watch, strlen(watch), 0);
        (void)wr;
        {
            std::lock_guard<std::mutex> lk(g_gps.mtx);
            g_gps.connected = true;
        }

        std::string buf;
        char tmp[2048];
        while (!g_quit) {
            ssize_t n = recv(fd, tmp, sizeof(tmp) - 1, 0);
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            tmp[n] = '\0';
            buf.append(tmp, n);

            size_t nl;
            while ((nl = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, nl);
                buf.erase(0, nl + 1);

                std::string cls;
                if (!json_get_string(line, "class", cls)) continue;

                std::lock_guard<std::mutex> lk(g_gps.mtx);
                if (cls == "TPV") {
                    int mode = 0;
                    if (json_get_int(line, "mode", mode)) g_gps.mode = mode;
                    double lat = 0, lon = 0;
                    if (mode >= 2 && json_get_double(line, "lat", lat) && json_get_double(line, "lon", lon)) {
                        g_gps.lat = lat;
                        g_gps.lon = lon;
                        g_gps.has_fix = true;
                    }
                    json_get_double(line, "alt", g_gps.alt);
                    json_get_double(line, "speed", g_gps.speed_mps);
                    json_get_double(line, "track", g_gps.track_deg);
                    json_get_double(line, "eph", g_gps.eph_m);
                    g_need_redraw = true;
                } else if (cls == "SKY") {
                    int ns = 0, us = 0;
                    if (json_get_int(line, "nSat", ns)) g_gps.n_sat = ns;
                    if (json_get_int(line, "uSat", us)) g_gps.u_sat = us;
                    g_need_redraw = true;
                }
            }
        }
        g_gps_fd = -1;
        close(fd);
        {
            std::lock_guard<std::mutex> lk(g_gps.mtx);
            g_gps.connected = false;
        }
        g_need_redraw = true;
        if (!g_quit) sleep(1);
    }
}

// ---------- OSM Tile Cache & Async Downloader ----------

struct TileKey {
    int z, x, y;
    bool operator==(const TileKey &o) const { return z == o.z && x == o.x && y == o.y; }
};

struct TileKeyHash {
    size_t operator()(const TileKey &k) const {
        return ((size_t)k.z << 40) ^ ((size_t)k.x << 20) ^ (size_t)k.y;
    }
};

static std::string g_cache_dir;
static std::mutex g_tile_mtx;
static std::condition_variable g_tile_cv;
static std::unordered_map<TileKey, cairo_surface_t *, TileKeyHash> g_ram_tiles;
static std::deque<TileKey> g_ram_lru;
static std::unordered_set<TileKey, TileKeyHash> g_pending_tiles;
static std::deque<TileKey> g_tile_queue;

static void mkdir_p(const std::string &path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); i++) {
        cur += path[i];
        if (path[i] == '/' || i + 1 == path.size()) {
            mkdir(cur.c_str(), 0755);
        }
    }
}

static std::string tile_path(const TileKey &k) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s/%d/%d/%d.png", g_cache_dir.c_str(), k.z, k.x, k.y);
    return buf;
}

static void cache_insert_locked(const TileKey &k, cairo_surface_t *surf) {
    if (g_ram_tiles.count(k)) {
        if (surf) cairo_surface_destroy(surf);
        return;
    }
    g_ram_tiles[k] = surf;
    g_ram_lru.push_back(k);
    while (g_ram_lru.size() > 160) {
        TileKey old = g_ram_lru.front();
        g_ram_lru.pop_front();
        auto it = g_ram_tiles.find(old);
        if (it != g_ram_tiles.end()) {
            if (it->second) cairo_surface_destroy(it->second);
            g_ram_tiles.erase(it);
        }
    }
}

static void tile_worker_fn() {
    while (!g_quit) {
        TileKey k{};
        {
            std::unique_lock<std::mutex> lk(g_tile_mtx);
            g_tile_cv.wait(lk, [] { return g_quit || !g_tile_queue.empty(); });
            if (g_quit) break;
            k = g_tile_queue.front();
            g_tile_queue.pop_front();
        }

        std::string p = tile_path(k);
        cairo_surface_t *surf = cairo_image_surface_create_from_png(p.c_str());
        if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(surf);
            surf = nullptr;

            char dir[512];
            snprintf(dir, sizeof(dir), "%s/%d/%d", g_cache_dir.c_str(), k.z, k.x);
            mkdir_p(dir);

            std::string tmp = p + ".tmp";
            char cmd[1024];
            snprintf(cmd, sizeof(cmd),
                     "curl -s -L --max-time 8 -A 'Redmi9A-NavApp/1.0' "
                     "'https://tile.openstreetmap.org/%d/%d/%d.png' -o '%s'",
                     k.z, k.x, k.y, tmp.c_str());
            int rc = system(cmd);
            if (rc == 0) {
                cairo_surface_t *dl = cairo_image_surface_create_from_png(tmp.c_str());
                if (cairo_surface_status(dl) == CAIRO_STATUS_SUCCESS) {
                    rename(tmp.c_str(), p.c_str());
                    surf = dl;
                } else {
                    cairo_surface_destroy(dl);
                    unlink(tmp.c_str());
                }
            } else {
                unlink(tmp.c_str());
            }
        }

        {
            std::lock_guard<std::mutex> lk(g_tile_mtx);
            g_pending_tiles.erase(k);
            if (surf) cache_insert_locked(k, surf);
        }
        g_need_redraw = true;
    }
}

static cairo_surface_t *get_tile_or_enqueue(int z, int x, int y) {
    int max_xy = 1 << z;
    x = ((x % max_xy) + max_xy) % max_xy;
    if (y < 0 || y >= max_xy) return nullptr;

    TileKey k{z, x, y};
    std::lock_guard<std::mutex> lk(g_tile_mtx);
    auto it = g_ram_tiles.find(k);
    if (it != g_ram_tiles.end()) return it->second;

    if (!g_pending_tiles.count(k)) {
        g_pending_tiles.insert(k);
        g_tile_queue.push_back(k);
        g_tile_cv.notify_one();
    }
    return nullptr;
}

// ---------- Routing (OSRM) & Search (Nominatim) ----------

struct RouteStep {
    std::string instruction;
    std::string name;
    double distance_m = 0;
    double lat = 0;
    double lon = 0;
};

struct RouteState {
    std::mutex mtx;
    bool active = false;
    bool loading = false;
    std::string dest_name;
    double dest_lat = 0;
    double dest_lon = 0;
    double total_dist_m = 0;
    double total_dur_s = 0;
    std::vector<std::pair<double, double>> polyline;
    std::vector<RouteStep> steps;
    std::string error_msg;
};

static RouteState g_route;

static std::string run_curl_capture(const std::string &url) {
    std::string cmd = "curl -s -L --max-time 10 -A 'Redmi9A-NavApp/1.0' '" + url + "'";
    FILE *fp = popen(cmd.c_str(), "r");
    if (!fp) return "";
    std::string out;
    char buf[4096];
    while (size_t n = fread(buf, 1, sizeof(buf), fp)) {
        out.append(buf, n);
    }
    pclose(fp);
    return out;
}

static std::string url_encode(const std::string &s) {
    std::string out;
    char hex[4];
    for (unsigned char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out += (char)c;
        } else if (c == ' ') {
            out += '+';
        } else {
            snprintf(hex, sizeof(hex), "%%%02X", c);
            out += hex;
        }
    }
    return out;
}

static void parse_osrm_route(const std::string &json, double dlat, double dlon, const std::string &dname) {
    std::vector<std::pair<double, double>> poly;
    std::vector<RouteStep> steps;

    // Parse geometry.coordinates: [[lon,lat],[lon,lat],...]
    size_t gpos = json.find("\"coordinates\":[[");
    if (gpos != std::string::npos) {
        size_t p = gpos + 15;
        size_t end = json.find("]]", p);
        if (end != std::string::npos) {
            std::string coords = json.substr(p, end - p + 1);
            size_t i = 0;
            while ((i = coords.find('[', i)) != std::string::npos) {
                size_t j = coords.find(']', i);
                if (j == std::string::npos) break;
                double lon = 0, lat = 0;
                if (sscanf(coords.c_str() + i + 1, "%lf,%lf", &lon, &lat) == 2) {
                    poly.push_back({lat, lon});
                }
                i = j + 1;
            }
        }
    }

    // Parse steps array for turn-by-turn banners
    size_t spos = json.find("\"steps\":[");
    if (spos != std::string::npos) {
        size_t cur = spos;
        while ((cur = json.find("\"maneuver\":{", cur)) != std::string::npos) {
            size_t block_end = json.find("},\"mode\"", cur);
            if (block_end == std::string::npos) block_end = std::min(json.size(), cur + 500);
            std::string seg = json.substr(cur, block_end - cur + 60);

            RouteStep st;
            std::string mtype, mmod;
            json_get_string(seg, "type", mtype);
            json_get_string(seg, "modifier", mmod);
            json_get_string(seg, "name", st.name);
            json_get_double(seg, "distance", st.distance_m);

            size_t locp = seg.find("\"location\":[");
            if (locp != std::string::npos) {
                sscanf(seg.c_str() + locp + 12, "%lf,%lf", &st.lon, &st.lat);
            }

            if (mtype == "depart") st.instruction = "Head out";
            else if (mtype == "arrive") st.instruction = "Arrive at destination";
            else if (!mmod.empty()) st.instruction = "Turn " + mmod;
            else st.instruction = "Continue";

            steps.push_back(st);
            cur += 12;
        }
    }

    double tot_dist = 0, tot_dur = 0;
    size_t legs = json.find("\"legs\":[");
    if (legs != std::string::npos) {
        std::string tail = json.substr(legs);
        json_get_double(tail, "distance", tot_dist);
        json_get_double(tail, "duration", tot_dur);
    }

    std::lock_guard<std::mutex> lk(g_route.mtx);
    g_route.loading = false;
    if (poly.empty()) {
        g_route.active = false;
        g_route.error_msg = "No route found";
    } else {
        g_route.active = true;
        g_route.dest_name = dname;
        g_route.dest_lat = dlat;
        g_route.dest_lon = dlon;
        g_route.total_dist_m = tot_dist;
        g_route.total_dur_s = tot_dur;
        g_route.polyline = std::move(poly);
        g_route.steps = std::move(steps);
        g_route.error_msg.clear();
    }
    g_need_redraw = true;
}

static void start_route_async(double slat, double slon, double dlat, double dlon, std::string dname) {
    {
        std::lock_guard<std::mutex> lk(g_route.mtx);
        g_route.loading = true;
        g_route.error_msg.clear();
    }
    g_need_redraw = true;

    std::thread([=]() {
        char url[512];
        snprintf(url, sizeof(url),
                 "https://router.project-osrm.org/route/v1/driving/%.6f,%.6f;%.6f,%.6f"
                 "?overview=full&geometries=geojson&steps=true",
                 slon, slat, dlon, dlat);
        std::string resp = run_curl_capture(url);
        parse_osrm_route(resp, dlat, dlon, dname);
    }).detach();
}

struct SearchSuggestion {
    std::string title;
    std::string subtitle;
    double lat = 0;
    double lon = 0;
};

static std::mutex g_sugg_mtx;
static std::vector<SearchSuggestion> g_suggestions;
static std::atomic<uint64_t> g_sugg_seq{0};

static void fetch_suggestions_debounced(std::string query, double bias_lat, double bias_lon) {
    uint64_t seq = ++g_sugg_seq;
    while (!query.empty() && query.back() == ' ') query.pop_back();
    if (query.size() < 3) {
        std::lock_guard<std::mutex> lk(g_sugg_mtx);
        g_suggestions.clear();
        g_need_redraw = true;
        return;
    }

    std::thread([=]() {
        usleep(350000);
        if (g_sugg_seq.load() != seq || g_quit) return;

        char vbox[128];
        snprintf(vbox, sizeof(vbox), "&viewbox=%.4f,%.4f,%.4f,%.4f",
                 bias_lon - 0.5, bias_lat + 0.5, bias_lon + 0.5, bias_lat - 0.5);
        std::string url = "https://nominatim.openstreetmap.org/search?format=json&limit=5" +
                          std::string(vbox) + "&q=" + url_encode(query);
        std::string resp = run_curl_capture(url);
        if (g_sugg_seq.load() != seq || g_quit) return;

        std::vector<SearchSuggestion> list;
        size_t pos = 0;
        while (list.size() < 5 && (pos = resp.find("\"place_id\":", pos)) != std::string::npos) {
            size_t next = resp.find("\"place_id\":", pos + 11);
            std::string obj = (next == std::string::npos) ? resp.substr(pos) : resp.substr(pos, next - pos);
            std::string lat_s, lon_s, dname;
            if (json_get_string(obj, "lat", lat_s) && json_get_string(obj, "lon", lon_s) &&
                json_get_string(obj, "display_name", dname)) {
                SearchSuggestion s;
                s.lat = std::atof(lat_s.c_str());
                s.lon = std::atof(lon_s.c_str());
                size_t comma = dname.find(',');
                if (comma != std::string::npos) {
                    s.title = dname.substr(0, comma);
                    size_t sub_start = comma + 1;
                    while (sub_start < dname.size() && dname[sub_start] == ' ') sub_start++;
                    s.subtitle = dname.substr(sub_start);
                } else {
                    s.title = dname;
                }
                if (s.title.size() > 36) s.title = s.title.substr(0, 33) + "...";
                if (s.subtitle.size() > 50) s.subtitle = s.subtitle.substr(0, 47) + "...";
                list.push_back(std::move(s));
            }
            pos += 11;
        }

        {
            std::lock_guard<std::mutex> lk(g_sugg_mtx);
            g_suggestions = std::move(list);
        }
        g_need_redraw = true;
    }).detach();
}

static void geocode_and_route_async(std::string query, double slat, double slon) {
    while (!query.empty() && (query.back() == ' ' || query.back() == '\n' || query.back() == '\r')) query.pop_back();
    if (query.empty()) return;

    {
        std::lock_guard<std::mutex> lk(g_route.mtx);
        g_route.loading = true;
        g_route.error_msg.clear();
    }
    g_need_redraw = true;

    std::thread([=]() {
        std::string url = "https://nominatim.openstreetmap.org/search?format=json&limit=1&q=" + url_encode(query);
        std::string resp = run_curl_capture(url);

        std::string dlat_s, dlon_s, dname;
        if (json_get_string(resp, "lat", dlat_s) && json_get_string(resp, "lon", dlon_s)) {
            if (!json_get_string(resp, "display_name", dname)) dname = query;
            if (dname.size() > 36) dname = dname.substr(0, 33) + "...";
            start_route_async(slat, slon, std::atof(dlat_s.c_str()), std::atof(dlon_s.c_str()), dname);
        } else {
            std::lock_guard<std::mutex> lk(g_route.mtx);
            g_route.loading = false;
            g_route.error_msg = "Place not found";
            g_need_redraw = true;
        }
    }).detach();
}

// ---------- UI Drawing Helpers ----------

static void draw_round_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

struct Rect { double x, y, w, h; };
static bool hit(const Rect &r, int px, int py) {
    return px >= r.x && px <= r.x + r.w && py >= r.y && py <= r.y + r.h;
}

struct UiLayout {
    Rect search_bar;
    Rect close_btn;
    Rect banner;
    Rect clear_btn;
    Rect zoom_in;
    Rect zoom_out;
    Rect recenter;
    Rect telemetry;
};

static UiLayout compute_layout(int W, int H) {
    UiLayout L{};
    L.close_btn  = {(double)W - 76, 16, 60, 60};
    L.search_bar = {16, 16, (double)W - 104, 60};
    L.banner     = {16, 86, (double)W - 32, 98};
    L.telemetry  = {16, (double)H - 86, (double)W - 32, 68};
    L.recenter   = {(double)W - 84, L.telemetry.y - 82, 68, 68};
    L.zoom_out   = {(double)W - 84, L.recenter.y - 80, 68, 68};
    L.zoom_in    = {(double)W - 84, L.zoom_out.y - 80, 68, 68};
    L.clear_btn  = {16, L.telemetry.y - 74, 156, 60};
    return L;
}

static void draw_centered_text(cairo_t *cr, const Rect &r, const char *txt, double font_sz, bool bold) {
    cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, font_sz);
    cairo_text_extents_t ext{};
    cairo_text_extents(cr, txt, &ext);
    cairo_move_to(cr, r.x + (r.w - ext.width) / 2.0 - ext.x_bearing,
                  r.y + (r.h + ext.height) / 2.0);
    cairo_show_text(cr, txt);
}

// ---------- Main Application ----------

int main() {
    const char *home = getenv("HOME");
    g_cache_dir = std::string(home ? home : "/tmp") + "/.cache/nav-app/tiles";
    mkdir_p(g_cache_dir);

    Display *dpy = XOpenDisplay(nullptr);
    if (!dpy) {
        fprintf(stderr, "Cannot open X display\n");
        return 1;
    }

    int scr = DefaultScreen(dpy);
    int W = DisplayWidth(dpy, scr);
    int H = DisplayHeight(dpy, scr);
    Window root = RootWindow(dpy, scr);

    Window win = XCreateSimpleWindow(dpy, root, 0, 0, W, H, 0,
                                     BlackPixel(dpy, scr), BlackPixel(dpy, scr));
    XSelectInput(dpy, win, ExposureMask | StructureNotifyMask | KeyPressMask |
                           ButtonPressMask | ButtonReleaseMask | PointerMotionMask);
    XStoreName(dpy, win, "Navigation");
    XMapRaised(dpy, win);

    Atom wm_del = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(dpy, win, &wm_del, 1);

    GC gc = XCreateGC(dpy, win, 0, nullptr);
    XShmSegmentInfo shminfo{};
    XImage *ximg = nullptr;
    cairo_surface_t *back = nullptr;

    auto create_shm_backbuffer = [&](int w, int h) {
        ximg = XShmCreateImage(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr),
                               ZPixmap, nullptr, &shminfo, w, h);
        shminfo.shmid = shmget(IPC_PRIVATE, (size_t)ximg->bytes_per_line * ximg->height, IPC_CREAT | 0600);
        shminfo.shmaddr = ximg->data = (char *)shmat(shminfo.shmid, nullptr, 0);
        shminfo.readOnly = False;
        XShmAttach(dpy, &shminfo);
        XSync(dpy, False);
        shmctl(shminfo.shmid, IPC_RMID, nullptr);
        back = cairo_image_surface_create_for_data(
            (unsigned char *)ximg->data, CAIRO_FORMAT_RGB24, w, h, ximg->bytes_per_line);
    };

    auto destroy_shm_backbuffer = [&]() {
        if (back) { cairo_surface_destroy(back); back = nullptr; }
        if (ximg) {
            XShmDetach(dpy, &shminfo);
            XSync(dpy, False);
            shmdt(shminfo.shmaddr);
            ximg->data = nullptr;
            XDestroyImage(ximg);
            ximg = nullptr;
        }
    };

    create_shm_backbuffer(W, H);

    std::thread gps_thr(gpsd_thread_fn);
    std::thread w1(tile_worker_fn), w2(tile_worker_fn), w3(tile_worker_fn), w4(tile_worker_fn);

    double center_lat = 0.0, center_lon = 0.0;
    int zoom = 3;
    bool follow_me = true;
    bool zoomed_on_first_fix = false;
    bool search_open = false;
    std::string search_text;

    struct KeyBtn { Rect r; std::string label; char ch; };
    auto build_keyboard = [&](int w, int h) {
        std::vector<KeyBtn> keys;
        const char *rows[4] = {"1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm,"};
        double kb_top = h - 355.0;
        double row_h = 62.0;
        double gap = 6.0;
        for (int row = 0; row < 4; row++) {
            int n = (int)strlen(rows[row]);
            int cols = (row == 3) ? n + 1 : n; // +1 for backspace
            double kw = (w - 20.0 - gap * (cols - 1)) / cols;
            double x0 = 10.0;
            double y = kb_top + row * (row_h + gap);
            for (int c = 0; c < n; c++) {
                std::string lbl(1, (char)toupper(rows[row][c]));
                keys.push_back({{x0 + c * (kw + gap), y, kw, row_h}, lbl, rows[row][c]});
            }
            if (row == 3) {
                keys.push_back({{x0 + n * (kw + gap), y, kw, row_h}, "DEL", '\b'});
            }
        }
        double y4 = kb_top + 4 * (row_h + gap);
        double cancel_w = 130.0, go_w = 130.0;
        double space_w = w - 20.0 - cancel_w - go_w - 2 * gap;
        keys.push_back({{10.0, y4, cancel_w, row_h}, "Cancel", 27});
        keys.push_back({{10.0 + cancel_w + gap, y4, space_w, row_h}, "Space", ' '});
        keys.push_back({{10.0 + cancel_w + gap + space_w + gap, y4, go_w, row_h}, "Go", '\n'});
        return keys;
    };

    bool dragging = false;
    int drag_start_x = 0, drag_start_y = 0;
    int last_x = 0, last_y = 0;
    bool moved = false;
    struct timespec press_ts{};

    while (!g_quit) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == wm_del) {
                g_quit = true;
            } else if (ev.type == ConfigureNotify) {
                if (ev.xconfigure.width != W || ev.xconfigure.height != H) {
                    W = ev.xconfigure.width;
                    H = ev.xconfigure.height;
                    destroy_shm_backbuffer();
                    create_shm_backbuffer(W, H);
                    g_need_redraw = true;
                }
            } else if (ev.type == KeyPress) {
                char kbuf[8] = {0};
                KeySym ks = NoSymbol;
                int kn = XLookupString(&ev.xkey, kbuf, sizeof(kbuf) - 1, &ks, nullptr);
                if (search_open) {
                    if (ks == XK_Escape) { search_open = false; g_need_redraw = true; }
                    else if (ks == XK_BackSpace && !search_text.empty()) {
                        search_text.pop_back();
                        fetch_suggestions_debounced(search_text, center_lat, center_lon);
                        g_need_redraw = true;
                    } else if (ks == XK_Return || ks == XK_KP_Enter) {
                        search_open = false;
                        double slat, slon;
                        {
                            std::lock_guard<std::mutex> lk(g_gps.mtx);
                            slat = g_gps.has_fix ? g_gps.lat : center_lat;
                            slon = g_gps.has_fix ? g_gps.lon : center_lon;
                        }
                        geocode_and_route_async(search_text, slat, slon);
                        g_need_redraw = true;
                    } else if (kn == 1 && kbuf[0] >= 32 && kbuf[0] < 127) {
                        search_text.push_back(kbuf[0]);
                        fetch_suggestions_debounced(search_text, center_lat, center_lon);
                        g_need_redraw = true;
                    }
                } else {
                    if (ks == XK_Escape || ks == XK_q) g_quit = true;
                    else if (ks == XK_plus || ks == XK_equal) { zoom = std::min(19, zoom + 1); g_need_redraw = true; }
                    else if (ks == XK_minus) { zoom = std::max(3, zoom - 1); g_need_redraw = true; }
                }
            } else if (ev.type == ButtonPress && ev.xbutton.button == Button1) {
                dragging = true;
                moved = false;
                drag_start_x = last_x = ev.xbutton.x;
                drag_start_y = last_y = ev.xbutton.y;
                clock_gettime(CLOCK_MONOTONIC, &press_ts);
            } else if (ev.type == MotionNotify && dragging) {
                int dx = ev.xmotion.x - last_x;
                int dy = ev.xmotion.y - last_y;
                if (std::abs(ev.xmotion.x - drag_start_x) > 24 || std::abs(ev.xmotion.y - drag_start_y) > 24) {
                    moved = true;
                    if (!search_open) follow_me = false;
                }
                if (moved && !search_open) {
                    double wx, wy;
                    latlon_to_world_px(center_lat, center_lon, zoom, wx, wy);
                    world_px_to_latlon(wx - dx, wy - dy, zoom, center_lat, center_lon);
                    last_x = ev.xmotion.x;
                    last_y = ev.xmotion.y;
                    g_need_redraw = true;
                }
            } else if (ev.type == ButtonRelease && ev.xbutton.button == Button1 && dragging) {
                dragging = false;
                int bx = ev.xbutton.x, by = ev.xbutton.y;
                struct timespec now_ts{};
                clock_gettime(CLOCK_MONOTONIC, &now_ts);
                double held_ms = (now_ts.tv_sec - press_ts.tv_sec) * 1000.0 +
                                 (now_ts.tv_nsec - press_ts.tv_nsec) / 1e6;

                UiLayout L = compute_layout(W, H);

                if (!moved) {
                    if (hit(L.close_btn, bx, by)) {
                        if (search_open) { search_open = false; g_need_redraw = true; }
                        else g_quit = true;
                    } else if (search_open) {
                        bool handled = false;
                        {
                            std::lock_guard<std::mutex> lk(g_sugg_mtx);
                            for (size_t i = 0; i < g_suggestions.size(); i++) {
                                Rect sr{16, 86.0 + i * 76.0, (double)W - 32, 74};
                                if (hit(sr, bx, by)) {
                                    SearchSuggestion chosen = g_suggestions[i];
                                    g_suggestions.clear();
                                    search_open = false;
                                    double slat, slon;
                                    {
                                        std::lock_guard<std::mutex> glk(g_gps.mtx);
                                        slat = g_gps.has_fix ? g_gps.lat : center_lat;
                                        slon = g_gps.has_fix ? g_gps.lon : center_lon;
                                    }
                                    start_route_async(slat, slon, chosen.lat, chosen.lon, chosen.title);
                                    g_need_redraw = true;
                                    handled = true;
                                    break;
                                }
                            }
                        }
                        if (!handled) {
                            auto keys = build_keyboard(W, H);
                            for (const auto &k : keys) {
                                if (hit(k.r, bx, by)) {
                                    if (k.ch == 27) {
                                        search_open = false;
                                        std::lock_guard<std::mutex> lk(g_sugg_mtx);
                                        g_suggestions.clear();
                                    } else if (k.ch == '\b') {
                                        if (!search_text.empty()) search_text.pop_back();
                                        fetch_suggestions_debounced(search_text, center_lat, center_lon);
                                    } else if (k.ch == '\n') {
                                        search_open = false;
                                        {
                                            std::lock_guard<std::mutex> lk(g_sugg_mtx);
                                            g_suggestions.clear();
                                        }
                                        double slat, slon;
                                        {
                                            std::lock_guard<std::mutex> lk(g_gps.mtx);
                                            slat = g_gps.has_fix ? g_gps.lat : center_lat;
                                            slon = g_gps.has_fix ? g_gps.lon : center_lon;
                                        }
                                        geocode_and_route_async(search_text, slat, slon);
                                    } else if (search_text.size() < 64) {
                                        search_text.push_back(k.ch);
                                        fetch_suggestions_debounced(search_text, center_lat, center_lon);
                                    }
                                    g_need_redraw = true;
                                    break;
                                }
                            }
                        }
                    } else if (hit(L.search_bar, bx, by)) {
                        search_open = true;
                        search_text.clear();
                        {
                            std::lock_guard<std::mutex> lk(g_sugg_mtx);
                            g_suggestions.clear();
                        }
                        g_need_redraw = true;
                    } else if (hit(L.zoom_in, bx, by)) {
                        zoom = std::min(19, zoom + 1);
                        g_need_redraw = true;
                    } else if (hit(L.zoom_out, bx, by)) {
                        zoom = std::max(3, zoom - 1);
                        g_need_redraw = true;
                    } else if (hit(L.recenter, bx, by)) {
                        follow_me = true;
                        g_need_redraw = true;
                    } else if (hit(L.clear_btn, bx, by)) {
                        bool cleared = false;
                        {
                            std::lock_guard<std::mutex> lk(g_route.mtx);
                            if (g_route.active) {
                                g_route.active = false;
                                g_route.polyline.clear();
                                g_route.steps.clear();
                                cleared = true;
                            }
                        }
                        if (cleared) g_need_redraw = true;
                    } else if (held_ms >= 450.0) {
                        // Long-press on map: route to tapped coordinate
                        double wx, wy;
                        latlon_to_world_px(center_lat, center_lon, zoom, wx, wy);
                        double tap_lat, tap_lon;
                        world_px_to_latlon(wx + (bx - W / 2.0), wy + (by - H / 2.0), zoom, tap_lat, tap_lon);
                        double slat, slon;
                        {
                            std::lock_guard<std::mutex> lk(g_gps.mtx);
                            slat = g_gps.has_fix ? g_gps.lat : center_lat;
                            slon = g_gps.has_fix ? g_gps.lon : center_lon;
                        }
                        start_route_async(slat, slon, tap_lat, tap_lon, "Pinned Destination");
                    }
                }
            } else if (ev.type == Expose) {
                g_need_redraw = true;
            }
        }

        if (follow_me) {
            std::lock_guard<std::mutex> lk(g_gps.mtx);
            if (g_gps.has_fix && (center_lat != g_gps.lat || center_lon != g_gps.lon)) {
                center_lat = g_gps.lat;
                center_lon = g_gps.lon;
                if (!zoomed_on_first_fix) {
                    zoom = 16;
                    zoomed_on_first_fix = true;
                }
                g_need_redraw = true;
            }
        }

        if (g_need_redraw.exchange(false)) {
            cairo_t *cr = cairo_create(back);

            // Background
            cairo_set_source_rgb(cr, 0.90, 0.89, 0.86);
            cairo_paint(cr);

            double cwx, cwy;
            latlon_to_world_px(center_lat, center_lon, zoom, cwx, cwy);
            double tlx = cwx - W / 2.0;
            double tly = cwy - H / 2.0;

            int tx0 = (int)std::floor(tlx / 256.0);
            int ty0 = (int)std::floor(tly / 256.0);
            int tx1 = (int)std::floor((tlx + W) / 256.0);
            int ty1 = (int)std::floor((tly + H) / 256.0);

            // Draw OSM tiles
            for (int ty = ty0; ty <= ty1; ty++) {
                for (int tx = tx0; tx <= tx1; tx++) {
                    double sx = tx * 256.0 - tlx;
                    double sy = ty * 256.0 - tly;
                    cairo_surface_t *tile = get_tile_or_enqueue(zoom, tx, ty);
                    if (tile) {
                        cairo_set_source_surface(cr, tile, sx, sy);
                        cairo_paint(cr);
                    } else if (zoom > 3) {
                        // Upscale parent tile while loading
                        cairo_surface_t *p = get_tile_or_enqueue(zoom - 1, tx >> 1, ty >> 1);
                        if (p) {
                            cairo_save(cr);
                            cairo_rectangle(cr, sx, sy, 256, 256);
                            cairo_clip(cr);
                            cairo_translate(cr, sx - (tx & 1) * 256.0, sy - (ty & 1) * 256.0);
                            cairo_scale(cr, 2.0, 2.0);
                            cairo_set_source_surface(cr, p, 0, 0);
                            cairo_paint(cr);
                            cairo_restore(cr);
                        }
                    }
                }
            }

            // Draw active route polyline
            std::string banner_inst, banner_street, banner_meta;
            bool has_route = false, route_loading = false;
            std::string route_err;
            double dlat = 0, dlon = 0;
            {
                std::lock_guard<std::mutex> lk(g_route.mtx);
                has_route = g_route.active;
                route_loading = g_route.loading;
                route_err = g_route.error_msg;
                dlat = g_route.dest_lat;
                dlon = g_route.dest_lon;

                if (has_route && g_route.polyline.size() >= 2) {
                    cairo_save(cr);
                    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
                    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

                    auto trace_poly = [&]() {
                        for (size_t i = 0; i < g_route.polyline.size(); i++) {
                            double px, py;
                            latlon_to_world_px(g_route.polyline[i].first, g_route.polyline[i].second, zoom, px, py);
                            if (i == 0) cairo_move_to(cr, px - tlx, py - tly);
                            else cairo_line_to(cr, px - tlx, py - tly);
                        }
                    };
                    trace_poly();
                    cairo_set_source_rgb(cr, 0.08, 0.34, 0.72);
                    cairo_set_line_width(cr, 11.0);
                    cairo_stroke(cr);

                    trace_poly();
                    cairo_set_source_rgb(cr, 0.26, 0.56, 0.98);
                    cairo_set_line_width(cr, 7.0);
                    cairo_stroke(cr);
                    cairo_restore(cr);

                    // Destination pin
                    double dx, dy;
                    latlon_to_world_px(dlat, dlon, zoom, dx, dy);
                    cairo_arc(cr, dx - tlx, dy - tly, 12, 0, 2 * M_PI);
                    cairo_set_source_rgb(cr, 0.85, 0.18, 0.18);
                    cairo_fill_preserve(cr);
                    cairo_set_source_rgb(cr, 1, 1, 1);
                    cairo_set_line_width(cr, 3);
                    cairo_stroke(cr);

                    if (!g_route.steps.empty()) {
                        size_t idx = (g_route.steps.size() > 1) ? 1 : 0;
                        banner_inst = g_route.steps[idx].instruction + " (" + format_dist(g_route.steps[idx].distance_m) + ")";
                        banner_street = g_route.steps[idx].name.empty() ? g_route.dest_name : g_route.steps[idx].name;
                        banner_meta = format_dist(g_route.total_dist_m) + "  •  " + format_eta(g_route.total_dur_s);
                    }
                }
            }

            // Snapshot GPS
            GpsState gps_snap;
            {
                std::lock_guard<std::mutex> lk(g_gps.mtx);
                gps_snap.connected = g_gps.connected;
                gps_snap.mode = g_gps.mode;
                gps_snap.lat = g_gps.lat;
                gps_snap.lon = g_gps.lon;
                gps_snap.has_fix = g_gps.has_fix;
                gps_snap.alt = g_gps.alt;
                gps_snap.speed_mps = g_gps.speed_mps;
                gps_snap.track_deg = g_gps.track_deg;
                gps_snap.eph_m = g_gps.eph_m;
                gps_snap.n_sat = g_gps.n_sat;
                gps_snap.u_sat = g_gps.u_sat;
            }

            // Draw GPS Blue Location Puck
            if (gps_snap.has_fix) {
                double gx, gy;
                latlon_to_world_px(gps_snap.lat, gps_snap.lon, zoom, gx, gy);
                double px = gx - tlx, py = gy - tly;

                double m_per_px = 156543.03392 * std::cos(gps_snap.lat * M_PI / 180.0) / (1 << zoom);
                double acc_r = std::max(18.0, std::min(120.0, gps_snap.eph_m / std::max(0.1, m_per_px)));
                cairo_arc(cr, px, py, acc_r, 0, 2 * M_PI);
                cairo_set_source_rgba(cr, 0.18, 0.52, 0.96, 0.22);
                cairo_fill(cr);

                cairo_arc(cr, px, py, 13, 0, 2 * M_PI);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_fill(cr);

                cairo_arc(cr, px, py, 9, 0, 2 * M_PI);
                cairo_set_source_rgb(cr, 0.12, 0.48, 0.95);
                cairo_fill(cr);
            }

            UiLayout L = compute_layout(W, H);

            // Top Search Bar
            draw_round_rect(cr, L.search_bar.x, L.search_bar.y, L.search_bar.w, L.search_bar.h, L.search_bar.h / 2.0);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.96);
            cairo_fill(cr);
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 20);
            cairo_set_source_rgb(cr, 0.20, 0.20, 0.24);
            cairo_move_to(cr, L.search_bar.x + 24, L.search_bar.y + 37);
            if (search_open) {
                std::string disp = search_text + "|";
                cairo_show_text(cr, disp.c_str());
            } else if (route_loading) {
                cairo_show_text(cr, "Calculating route...");
            } else if (!route_err.empty()) {
                cairo_show_text(cr, route_err.c_str());
            } else {
                cairo_show_text(cr, "Search destination  (or long-press map)");
            }

            // Top-right Close button
            draw_round_rect(cr, L.close_btn.x, L.close_btn.y, L.close_btn.w, L.close_btn.h, L.close_btn.w / 2.0);
            cairo_set_source_rgba(cr, 0.15, 0.15, 0.18, 0.88);
            cairo_fill(cr);
            cairo_set_source_rgb(cr, 1, 1, 1);
            draw_centered_text(cr, L.close_btn, "X", 22, true);

            // Turn-by-turn banner (if route active)
            if (has_route && !search_open) {
                draw_round_rect(cr, L.banner.x, L.banner.y, L.banner.w, L.banner.h, 16);
                cairo_set_source_rgba(cr, 0.06, 0.48, 0.28, 0.95);
                cairo_fill(cr);

                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, 22);
                cairo_move_to(cr, L.banner.x + 18, L.banner.y + 34);
                cairo_show_text(cr, banner_inst.c_str());

                cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
                cairo_set_font_size(cr, 18);
                cairo_move_to(cr, L.banner.x + 18, L.banner.y + 62);
                cairo_show_text(cr, banner_street.c_str());

                cairo_set_source_rgba(cr, 0.85, 0.97, 0.88, 1.0);
                cairo_set_font_size(cr, 17);
                cairo_move_to(cr, L.banner.x + 18, L.banner.y + 87);
                cairo_show_text(cr, banner_meta.c_str());

                // Clear Route pill
                draw_round_rect(cr, L.clear_btn.x, L.clear_btn.y, L.clear_btn.w, L.clear_btn.h, L.clear_btn.h / 2.0);
                cairo_set_source_rgba(cr, 0.80, 0.18, 0.18, 0.94);
                cairo_fill(cr);
                cairo_set_source_rgb(cr, 1, 1, 1);
                draw_centered_text(cr, L.clear_btn, "End Route", 19, true);
            }

            if (search_open) {
                std::vector<SearchSuggestion> suggs;
                {
                    std::lock_guard<std::mutex> lk(g_sugg_mtx);
                    suggs = g_suggestions;
                }
                if (!suggs.empty()) {
                    double card_h = suggs.size() * 76.0;
                    draw_round_rect(cr, 16, 86, W - 32, card_h, 16);
                    cairo_set_source_rgba(cr, 1, 1, 1, 0.96);
                    cairo_fill(cr);

                    for (size_t i = 0; i < suggs.size(); i++) {
                        double ry = 86.0 + i * 76.0;
                        // Pin circle
                        cairo_arc(cr, 44, ry + 38, 12, 0, 2 * M_PI);
                        cairo_set_source_rgb(cr, 0.88, 0.92, 0.98);
                        cairo_fill(cr);
                        cairo_arc(cr, 44, ry + 38, 5, 0, 2 * M_PI);
                        cairo_set_source_rgb(cr, 0.16, 0.45, 0.90);
                        cairo_fill(cr);

                        cairo_set_source_rgb(cr, 0.12, 0.14, 0.18);
                        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
                        cairo_set_font_size(cr, 19);
                        cairo_move_to(cr, 70, ry + 32);
                        cairo_show_text(cr, suggs[i].title.c_str());

                        cairo_set_source_rgb(cr, 0.45, 0.48, 0.54);
                        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
                        cairo_set_font_size(cr, 15);
                        cairo_move_to(cr, 70, ry + 56);
                        cairo_show_text(cr, suggs[i].subtitle.c_str());

                        if (i + 1 < suggs.size()) {
                            cairo_set_source_rgba(cr, 0.85, 0.87, 0.90, 1.0);
                            cairo_set_line_width(cr, 1.0);
                            cairo_move_to(cr, 70, ry + 75);
                            cairo_line_to(cr, W - 32, ry + 75);
                            cairo_stroke(cr);
                        }
                    }
                }

                cairo_set_source_rgba(cr, 0.08, 0.10, 0.13, 0.94);
                cairo_rectangle(cr, 0, H - 365, W, 365);
                cairo_fill(cr);
                auto keys = build_keyboard(W, H);
                for (const auto &k : keys) {
                    draw_round_rect(cr, k.r.x, k.r.y, k.r.w, k.r.h, 10);
                    if (k.ch == '\n') cairo_set_source_rgb(cr, 0.08, 0.56, 0.30);
                    else if (k.ch == 27) cairo_set_source_rgb(cr, 0.65, 0.20, 0.20);
                    else if (k.ch == '\b') cairo_set_source_rgb(cr, 0.35, 0.37, 0.42);
                    else cairo_set_source_rgb(cr, 0.22, 0.24, 0.28);
                    cairo_fill(cr);

                    cairo_set_source_rgb(cr, 1, 1, 1);
                    draw_centered_text(cr, k.r, k.label.c_str(), k.label.size() > 1 ? 18 : 22, true);
                }
            } else {
            // FABs: Zoom +, Zoom -, Recenter
            auto draw_fab = [&](const Rect &r, const char *lbl, bool active) {
                draw_round_rect(cr, r.x, r.y, r.w, r.h, r.w / 2.0);
                if (active) cairo_set_source_rgba(cr, 0.12, 0.48, 0.95, 0.95);
                else cairo_set_source_rgba(cr, 1, 1, 1, 0.94);
                cairo_fill(cr);
                if (active) cairo_set_source_rgb(cr, 1, 1, 1);
                else cairo_set_source_rgb(cr, 0.2, 0.2, 0.22);
                draw_centered_text(cr, r, lbl, 28, true);
            };
            draw_fab(L.zoom_in, "+", false);
            draw_fab(L.zoom_out, "-", false);
            draw_fab(L.recenter, "◎", follow_me);

            // Bottom Telemetry Card
            draw_round_rect(cr, L.telemetry.x, L.telemetry.y, L.telemetry.w, L.telemetry.h, 18);
            cairo_set_source_rgba(cr, 0.10, 0.12, 0.15, 0.90);
            cairo_fill(cr);

            char fix_txt[128];
            const char *mode_s = (gps_snap.mode == 3) ? "3D FIX" : (gps_snap.mode == 2) ? "2D FIX" : "SEARCHING";
            snprintf(fix_txt, sizeof(fix_txt), "%s  |  Sat %d/%d  |  ±%.1fm",
                     gps_snap.connected ? mode_s : "NO GPSD",
                     gps_snap.u_sat, gps_snap.n_sat, gps_snap.eph_m);

            char spd_txt[128];
            double kmh = gps_snap.speed_mps * 3.6;
            snprintf(spd_txt, sizeof(spd_txt), "%.0f km/h  |  Alt %.0fm  |  %.5f, %.5f",
                     kmh, gps_snap.alt, gps_snap.lat, gps_snap.lon);

            cairo_set_source_rgb(cr, gps_snap.mode >= 2 ? 0.35 : 0.98,
                                 gps_snap.mode >= 2 ? 0.90 : 0.72, 0.45);
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, 18);
            cairo_move_to(cr, L.telemetry.x + 18, L.telemetry.y + 30);
            cairo_show_text(cr, fix_txt);

            cairo_set_source_rgb(cr, 0.90, 0.92, 0.95);
            cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
            cairo_set_font_size(cr, 16);
            cairo_move_to(cr, L.telemetry.x + 18, L.telemetry.y + 54);
            cairo_show_text(cr, spd_txt);
            }

            cairo_destroy(cr);
            cairo_surface_flush(back);

            // Blit SHM backbuffer to X11 window
            XShmPutImage(dpy, win, gc, ximg, 0, 0, 0, 0, W, H, False);
            XSync(dpy, False);
        }

        usleep(8000);
    }

    destroy_shm_backbuffer();
    XFreeGC(dpy, gc);
    XUnmapWindow(dpy, win);
    XDestroyWindow(dpy, win);
    XFlush(dpy);
    XCloseDisplay(dpy);

    g_tile_cv.notify_all();
    int gfd = g_gps_fd.load();
    if (gfd >= 0) shutdown(gfd, SHUT_RDWR);
    gps_thr.detach();
    w1.detach();
    w2.detach();
    w3.detach();
    w4.detach();
    _exit(0);
}
