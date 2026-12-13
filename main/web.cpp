// Wi-Fi station, mDNS and the phone web app with its small JSON API.
// The web layer only edits plain data under the CHIP stack lock; all Matter
// traffic still happens on the CHIP thread in hub.cpp / lamps.cpp.
#include "web.h"
#include "lamps.h"
#include "slots.h"
#include "store.h"
#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_matter.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <mdns.h>
#include <sdkconfig.h>
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#include <esp_coexist.h>
#endif

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");
extern const uint8_t icon_png_start[] asm("_binary_icon_png_start");
extern const uint8_t icon_png_end[] asm("_binary_icon_png_end");

namespace {
const char *TAG = "web";
esp_netif_t *sta = nullptr;
bool wifiStarted = false;
volatile bool wifiConnected = false;
esp_ip4_addr_t address{};
int retries = 0;
esp_timer_handle_t reconnectTimer = nullptr;
httpd_handle_t server = nullptr;

// ---------------------------------------------------------------- Wi-Fi

void reconnect(void *) {
    if (wifiStarted && !wifiConnected) esp_wifi_connect();
}
void onEvent(void *, esp_event_base_t base, int32_t id, void *data) {
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifiConnected = false;
        const auto *d = static_cast<wifi_event_sta_disconnected_t *>(data);
        // Retry forever with a capped backoff: a router reboot must never strand the hub.
        const int64_t delay = std::min<int64_t>(60, int64_t(1) << std::min(retries, 6));
        ++retries;
        ESP_LOGW(TAG, "Wi-Fi disconnected (reason %u); retry in %llds", unsigned(d->reason), (long long)delay);
        esp_timer_stop(reconnectTimer);
        esp_timer_start_once(reconnectTimer, delay * 1000000);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        address = static_cast<ip_event_got_ip_t *>(data)->ip_info.ip;
        wifiConnected = true;
        retries = 0;
        ESP_LOGI(TAG, "Wi-Fi connected. App: http://" IPSTR "/  or  http://" HUB_HOSTNAME ".local/", IP2STR(&address));
    }
}

bool startWifi(const char *ssid, const char *pass) {
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
    err = esp_event_loop_create_default(); // The Matter stack normally created it already.
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return false;
    sta = esp_netif_create_default_wifi_sta();
    if (!sta) return false;
    esp_netif_set_hostname(sta, HUB_HOSTNAME);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    if ((err = esp_wifi_init(&init)) != ESP_OK) { ESP_LOGE(TAG, "esp_wifi_init: %s", esp_err_to_name(err)); return false; }
    esp_wifi_set_storage(WIFI_STORAGE_RAM); // Credentials live in the hub's own NVS.
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, onEvent, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, onEvent, nullptr, nullptr);
    esp_timer_create_args_t timerArgs{};
    timerArgs.callback = reconnect;
    timerArgs.name = "wifi_retry";
    esp_timer_create(&timerArgs, &reconnectTimer);
    wifi_config_t config{};
    strlcpy(reinterpret_cast<char *>(config.sta.ssid), ssid, sizeof(config.sta.ssid));
    strlcpy(reinterpret_cast<char *>(config.sta.password), pass, sizeof(config.sta.password));
    config.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    config.sta.pmf_cfg.capable = true;
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK) return false;
    if ((err = esp_wifi_start()) != ESP_OK) { ESP_LOGE(TAG, "esp_wifi_start: %s", esp_err_to_name(err)); return false; }
    // Modem sleep is required for Wi-Fi + Bluetooth coexistence (BLE is used for pairing).
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE && CONFIG_SOC_IEEE802154_SUPPORTED
    // Time-slice the single 2.4 GHz radio between Wi-Fi and Thread.
    if ((err = esp_coex_wifi_i154_enable()) != ESP_OK) ESP_LOGW(TAG, "Wi-Fi/Thread coexistence: %s", esp_err_to_name(err));
#endif
    wifiStarted = true;
    err = mdns_init(); // ESP_ERR_INVALID_STATE: already started by another component.
    if (err == ESP_OK || err == ESP_ERR_INVALID_STATE) {
        mdns_hostname_set(HUB_HOSTNAME);
        mdns_instance_name_set("Light hub");
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    } else {
        ESP_LOGW(TAG, "mDNS unavailable; use the IP address");
    }
    return true;
}

// ---------------------------------------------------------------- helpers

class Json {
public:
    Json(char *buffer, size_t size) : b(buffer), cap(size) { b[0] = 0; }
    void f(const char *fmt, ...) __attribute__((format(printf, 2, 3))) {
        if (over) return;
        va_list args;
        va_start(args, fmt);
        int w = vsnprintf(b + n, cap - n, fmt, args);
        va_end(args);
        if (w < 0 || size_t(w) >= cap - n) { over = true; return; }
        n += w;
    }
    void str(const char *s) {
        f("\"");
        for (; *s && !over; ++s) {
            const unsigned char c = *s;
            if (c == '"' || c == '\\') f("\\%c", c);
            else if (c < 0x20) f("\\u%04x", c);
            else f("%c", c);
        }
        f("\"");
    }
    const char *c_str() const { return b; }
    bool overflow() const { return over; }

private:
    char *b;
    size_t cap, n = 0;
    bool over = false;
};

char jsonBuffer[6144]; // One httpd task: handlers never run concurrently.
char queryBuffer[512];

void urlDecode(char *s) {
    char *out = s;
    for (; *s; ++s) {
        if (*s == '+') *out++ = ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char hex[3] = {s[1], s[2], 0};
            *out++ = char(strtol(hex, nullptr, 16));
            s += 2;
        } else *out++ = *s;
    }
    *out = 0;
}
const char *query(httpd_req_t *req) {
    queryBuffer[0] = 0;
    const size_t len = httpd_req_get_url_query_len(req);
    if (len && len < sizeof(queryBuffer)) httpd_req_get_url_query_str(req, queryBuffer, sizeof(queryBuffer));
    return queryBuffer;
}
bool param(const char *q, const char *key, char *out, size_t size) {
    if (httpd_query_key_value(q, key, out, size) != ESP_OK) return false;
    urlDecode(out);
    return true;
}
bool intParam(const char *q, const char *key, int &out) {
    char v[16];
    if (!param(q, key, v, sizeof(v)) || !v[0]) return false;
    char *end;
    long value = strtol(v, &end, 10);
    if (*end) return false;
    out = int(value);
    return true;
}
esp_err_t sendJson(httpd_req_t *req, const Json &j) {
    if (j.overflow()) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "response too large");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, j.c_str());
}
esp_err_t ok(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}
esp_err_t bad(httpd_req_t *req, const char *why) {
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    char body[128];
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", why);
    return httpd_resp_sendstr(req, body);
}

// ---------------------------------------------------------------- handlers

esp_err_t handleIndex(httpd_req_t *req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    return httpd_resp_send(req, index_html_start, index_html_end - index_html_start - 1); // EMBED_TXTFILES adds a NUL.
}
esp_err_t handleIcon(httpd_req_t *req) {
    httpd_resp_set_type(req, "image/png");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=604800");
    return httpd_resp_send(req, reinterpret_cast<const char *>(icon_png_start), icon_png_end - icon_png_start);
}
esp_err_t handleManifest(httpd_req_t *req) {
    httpd_resp_set_type(req, "application/manifest+json");
    return httpd_resp_sendstr(req,
        "{\"name\":\"Lights\",\"short_name\":\"Lights\",\"start_url\":\"/\",\"display\":\"standalone\","
        "\"background_color\":\"#141210\",\"theme_color\":\"#141210\","
        "\"icons\":[{\"src\":\"/icon.png\",\"sizes\":\"180x180\",\"type\":\"image/png\"}]}");
}

esp_err_t handleState(httpd_req_t *req) {
    Json j(jsonBuffer, sizeof(jsonBuffer));
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    const Config &c = store_config();
    unsigned role = 0, channel = 0;
    hub_thread_info(role, channel);
    wifi_ap_record_t ap{};
    const bool haveAp = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    j.f("{\"hub\":{\"thread\":%u,\"threadChannel\":%u,\"wifiChannel\":%u,\"rssi\":%d,\"heap\":%u,\"pairing\":%s},",
        role, channel, haveAp ? ap.primary : 0, haveAp ? ap.rssi : 0,
        unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)), hub_pairing_active() ? "true" : "false");
    j.f("\"lamps\":[");
    LampView v;
    for (int i = 0; i < kLamps; ++i) {
        lamps_view(i, v);
        j.f("%s{\"id\":%d,\"name\":", i ? "," : "", i);
        j.str(c.lampName[i]);
        j.f(",\"paired\":%d,\"online\":%d,\"on\":%d,\"level\":%u,\"color\":%d,\"white\":%d,\"mode\":%u,"
            "\"kelvin\":%u,\"kmin\":%u,\"kmax\":%u,\"hue\":%u,\"sat\":%u,\"pending\":%d}",
            v.paired, v.online, v.on, v.level, v.color, v.white, v.mode, v.kelvin, v.kelvinMin, v.kelvinMax,
            v.hue, v.sat, v.pending);
    }
    j.f("],\"groups\":[");
    bool first = true;
    for (int i = 0; i < kGroups; ++i) {
        if (!c.groups[i].used) continue;
        j.f("%s{\"id\":%d,\"name\":", first ? "" : ",", i);
        j.str(c.groups[i].name);
        j.f(",\"members\":%u,\"on\":%d}", c.groups[i].members, lamps_any_on(c.groups[i].members & hub_paired_lamp_mask()));
        first = false;
    }
    j.f("],\"scenes\":[");
    first = true;
    for (int i = 0; i < kScenes; ++i) {
        if (!c.scenes[i].used) continue;
        j.f("%s{\"id\":%d,\"name\":", first ? "" : ",", i);
        j.str(c.scenes[i].name);
        j.f("}");
        first = false;
    }
    j.f("],\"colors\":[");
    first = true;
    const SavedColor *colors = store_colors();
    for (int i = 0; i < kSavedColors; ++i) {
        const SavedColor &s = colors[i];
        if (!s.used) continue;
        if (s.white) j.f("%s{\"id\":%d,\"k\":%u}", first ? "" : ",", i, s.kelvin);
        else j.f("%s{\"id\":%d,\"h\":%u,\"s\":%u}", first ? "" : ",", i, s.hue, s.sat);
        first = false;
    }
    j.f("],\"remotes\":[");
    for (int i = 0; i < kRemotes; ++i)
        j.f("%s{\"id\":%d,\"paired\":%d,\"online\":%d,\"group\":%d}", i ? "," : "", i, hub_slot_paired(kLamps + i),
            hub_remote_live(i), c.remoteGroup[i] == kGroupAll ? -1 : int(c.remoteGroup[i]));
    j.f("],\"allOn\":%d}", lamps_any_on(hub_paired_lamp_mask()));
    return sendJson(req, j);
}

// /api/set?target=all|lamp:0|group:2&on=1&level=50&kelvin=2700&hue=200&sat=80&toggle=1
esp_err_t handleSet(httpd_req_t *req) {
    const char *q = query(req);
    char target[16] = "all";
    param(q, "target", target, sizeof(target));
    LampTarget t;
    int v;
    if (intParam(q, "on", v)) t.on = v ? 1 : 0;
    if (intParam(q, "toggle", v) && v) t.toggle = true;
    if (intParam(q, "level", v)) t.level = std::clamp(v, 0, 100);
    if (intParam(q, "kelvin", v)) t.kelvin = std::clamp(v, 1000, 10000);
    if (intParam(q, "hue", v)) t.hue = ((v % 360) + 360) % 360;
    if (intParam(q, "sat", v)) t.sat = std::clamp(v, 0, 100);
    {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        uint8_t mask;
        if (!store_parse_target(target, mask)) return bad(req, "unknown target");
        lamps_apply(mask, t);
    }
    hub_kick();
    return ok(req);
}

esp_err_t handleSceneApply(httpd_req_t *req) {
    int id;
    if (!intParam(query(req), "id", id) || id < 0 || id >= kScenes) return bad(req, "id");
    {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        const Scene &s = store_config().scenes[id];
        if (!s.used) return bad(req, "empty scene");
        const uint8_t paired = hub_paired_lamp_mask();
        for (int i = 0; i < kLamps; ++i) {
            const SceneLamp &l = s.lamps[i];
            if (!(l.flags & kSceneIncluded) || !(paired & (1u << i))) continue;
            LampTarget t;
            if (!(l.flags & kSceneOn)) t.on = 0;
            else {
                t.level = std::max<int>(1, l.level);
                if (l.flags & kSceneColor) { t.hue = l.hue; t.sat = l.sat; }
                else if (l.flags & kSceneWhite) t.kelvin = l.kelvin;
            }
            lamps_apply(uint8_t(1u << i), t);
        }
    }
    hub_kick();
    return ok(req);
}

// Saves what the lamps show right now as scene `id`.
esp_err_t handleSceneSave(httpd_req_t *req) {
    const char *q = query(req);
    int id;
    char name[kNameLength * 3];
    if (!intParam(q, "id", id) || id < 0 || id >= kScenes) return bad(req, "id");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    Scene &s = store_config().scenes[id];
    if (param(q, "name", name, sizeof(name)) && name[0]) store_copy_name(s.name, name);
    else if (!s.used) snprintf(s.name, kNameLength, "Scene %d", id + 1);
    s.used = 1;
    LampView v;
    for (int i = 0; i < kLamps; ++i) {
        lamps_view(i, v);
        SceneLamp &l = s.lamps[i];
        l = SceneLamp{};
        if (!v.paired) continue;
        l.flags = uint8_t(int(kSceneIncluded) | (v.on ? int(kSceneOn) : 0) | (v.mode == 2 ? int(kSceneWhite) : int(kSceneColor)));
        if (!v.white && !v.color) l.flags = uint8_t(l.flags & ~(int(kSceneWhite) | int(kSceneColor)));
        l.level = v.level;
        l.kelvin = v.kelvin;
        l.hue = v.hue;
        l.sat = v.sat;
    }
    return store_save() ? ok(req) : bad(req, "storage");
}

esp_err_t handleSceneDelete(httpd_req_t *req) {
    int id;
    if (!intParam(query(req), "id", id) || id < 0 || id >= kScenes) return bad(req, "id");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    store_config().scenes[id] = Scene{};
    return store_save() ? ok(req) : bad(req, "storage");
}

// /api/group/save?id=N&name=Living&members=3   (members = bitmask of lamp ids; id=-1 picks a free slot)
esp_err_t handleGroupSave(httpd_req_t *req) {
    const char *q = query(req);
    int id = -1, members = 0;
    char name[kNameLength * 3];
    intParam(q, "id", id);
    if (!intParam(q, "members", members) || !param(q, "name", name, sizeof(name)) || !name[0]) return bad(req, "name/members");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    Config &c = store_config();
    if (id < 0) for (int i = 0; i < kGroups && id < 0; ++i) if (!c.groups[i].used) id = i;
    if (id < 0 || id >= kGroups) return bad(req, "no free group");
    store_copy_name(c.groups[id].name, name);
    c.groups[id].members = uint8_t(members & ((1u << kLamps) - 1));
    c.groups[id].used = 1;
    return store_save() ? ok(req) : bad(req, "storage");
}

esp_err_t handleGroupDelete(httpd_req_t *req) {
    int id;
    if (!intParam(query(req), "id", id) || id < 0 || id >= kGroups) return bad(req, "id");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    Config &c = store_config();
    c.groups[id] = Group{};
    for (auto &r : c.remoteGroup) if (r == id) r = kGroupAll;
    return store_save() ? ok(req) : bad(req, "storage");
}

// /api/color/save?kelvin=2700   or   ?hue=200&sat=60   (adds to the first free slot)
esp_err_t handleColorSave(httpd_req_t *req) {
    const char *q = query(req);
    SavedColor c{};
    int kelvin, hue, sat = 100;
    c.used = 1;
    if (intParam(q, "kelvin", kelvin)) {
        c.white = 1;
        c.kelvin = uint16_t(std::clamp(kelvin, 1000, 10000));
    } else if (intParam(q, "hue", hue)) {
        intParam(q, "sat", sat);
        c.hue = uint16_t(((hue % 360) + 360) % 360);
        c.sat = uint8_t(std::clamp(sat, 0, 100));
    } else {
        return bad(req, "kelvin or hue");
    }
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    SavedColor *colors = store_colors();
    int slot = -1;
    for (int i = 0; i < kSavedColors; ++i) {
        const SavedColor &s = colors[i];
        if (s.used && s.white == c.white && s.kelvin == c.kelvin && s.hue == c.hue && s.sat == c.sat) return ok(req);
        if (!s.used && slot < 0) slot = i;
    }
    if (slot < 0) return bad(req, "full");
    colors[slot] = c;
    return store_save_colors() ? ok(req) : bad(req, "storage");
}

esp_err_t handleColorDelete(httpd_req_t *req) {
    int id;
    if (!intParam(query(req), "id", id) || id < 0 || id >= kSavedColors) return bad(req, "id");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    store_colors()[id] = SavedColor{};
    return store_save_colors() ? ok(req) : bad(req, "storage");
}

esp_err_t handleLampRename(httpd_req_t *req) {
    const char *q = query(req);
    int id;
    char name[kNameLength * 3];
    if (!intParam(q, "id", id) || id < 0 || id >= kLamps || !param(q, "name", name, sizeof(name)) || !name[0])
        return bad(req, "id/name");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    store_copy_name(store_config().lampName[id], name);
    return store_save() ? ok(req) : bad(req, "storage");
}

// /api/remote/group?id=0&group=-1   (-1 = all lamps)
esp_err_t handleRemoteGroup(httpd_req_t *req) {
    const char *q = query(req);
    int id, group;
    if (!intParam(q, "id", id) || id < 0 || id >= kRemotes || !intParam(q, "group", group) || group < -1 || group >= kGroups)
        return bad(req, "id/group");
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    store_config().remoteGroup[id] = group < 0 ? kGroupAll : uint8_t(group);
    return store_save() ? ok(req) : bad(req, "storage");
}

void startServer() {
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.max_open_sockets = 4;
    config.lru_purge_enable = true;
    config.max_uri_handlers = 20;
    config.core_id = tskNO_AFFINITY;
    if (httpd_start(&server, &config) != ESP_OK) { ESP_LOGE(TAG, "HTTP server failed to start"); return; }
    struct Route { const char *uri; httpd_method_t method; esp_err_t (*handler)(httpd_req_t *); };
    static const Route routes[] = {
        {"/", HTTP_GET, handleIndex},
        {"/icon.png", HTTP_GET, handleIcon},
        {"/apple-touch-icon.png", HTTP_GET, handleIcon},
        {"/manifest.webmanifest", HTTP_GET, handleManifest},
        {"/api/state", HTTP_GET, handleState},
        {"/api/set", HTTP_GET, handleSet}, // GET too, for iOS Shortcuts and bookmarks.
        {"/api/set", HTTP_POST, handleSet},
        {"/api/scene/apply", HTTP_GET, handleSceneApply},
        {"/api/scene/apply", HTTP_POST, handleSceneApply},
        {"/api/scene/save", HTTP_POST, handleSceneSave},
        {"/api/scene/delete", HTTP_POST, handleSceneDelete},
        {"/api/group/save", HTTP_POST, handleGroupSave},
        {"/api/group/delete", HTTP_POST, handleGroupDelete},
        {"/api/color/save", HTTP_POST, handleColorSave},
        {"/api/color/delete", HTTP_POST, handleColorDelete},
        {"/api/lamp/rename", HTTP_POST, handleLampRename},
        {"/api/remote/group", HTTP_POST, handleRemoteGroup},
    };
    for (const auto &r : routes) {
        httpd_uri_t uri{};
        uri.uri = r.uri;
        uri.method = r.method;
        uri.handler = r.handler;
        if (httpd_register_uri_handler(server, &uri) != ESP_OK) ESP_LOGW(TAG, "Route %s not registered", r.uri);
    }
}
} // namespace

void web_start() {
    static char ssid[33], pass[65];
    if (!store_wifi_credentials(ssid, sizeof(ssid), pass, sizeof(pass))) {
        ESP_LOGW(TAG, "No Wi-Fi saved. Set it with: matter esp hub wifi \"NETWORK\" \"PASSWORD\"");
        return;
    }
    if (!startWifi(ssid, pass)) {
        ESP_LOGE(TAG, "Wi-Fi could not start; lamps and remotes keep working over Thread");
        return;
    }
    startServer();
    ESP_LOGI(TAG, "Connecting to Wi-Fi \"%s\"", ssid);
}

void web_status() {
    if (!wifiStarted) { ESP_LOGI(TAG, "Wi-Fi off or not configured"); return; }
    wifi_ap_record_t ap{};
    if (wifiConnected && esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
        ESP_LOGI(TAG, "Wi-Fi connected channel=%u rssi=%d. App: http://" IPSTR "/  or  http://" HUB_HOSTNAME ".local/",
                 ap.primary, ap.rssi, IP2STR(&address));
    else
        ESP_LOGI(TAG, "Wi-Fi connecting (attempt %d)", retries);
}

void web_restart_soon() {
    static esp_timer_handle_t timer = nullptr;
    if (!timer) {
        esp_timer_create_args_t args{};
        args.callback = [](void *) { esp_restart(); };
        args.name = "restart";
        if (esp_timer_create(&args, &timer) != ESP_OK) return;
    }
    esp_timer_start_once(timer, 800000);
}
