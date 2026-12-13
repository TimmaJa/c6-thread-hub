#include "store.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <esp_log.h>

namespace {
const char *TAG = "store";
constexpr uint32_t kVersion = 1;
nvs_handle_t storage;
Config config;
SavedColor colors[kSavedColors];

void defaults() {
    config = Config{};
    config.version = kVersion;
    for (int i = 0; i < kLamps; ++i) snprintf(config.lampName[i], kNameLength, "Lamp %d", i + 1);
    for (auto &r : config.remoteGroup) r = kGroupAll;
    config.wifiEnabled = 1;
    // Two starter scenes so the app is useful before anything is configured.
    Scene &cosy = config.scenes[0];
    store_copy_name(cosy.name, "Cosy");
    cosy.used = 1;
    Scene &bright = config.scenes[1];
    store_copy_name(bright.name, "Bright");
    bright.used = 1;
    for (int i = 0; i < kLamps; ++i) {
        cosy.lamps[i] = {uint8_t(kSceneIncluded | kSceneOn | kSceneWhite), 35, 2200, 0, 0, 0};
        bright.lamps[i] = {uint8_t(kSceneIncluded | kSceneOn | kSceneWhite), 100, 4000, 0, 0, 0};
    }
}
bool parseIndex(const char *text, const char *word, int count, int &out) {
    const size_t n = strlen(word);
    if (strncmp(text, word, n)) return false;
    text += n;
    bool zeroBased = false;
    if (*text == ':') { zeroBased = true; ++text; }
    char *end;
    long v = strtol(text, &end, 10);
    if (!*text || *end) return false;
    if (!zeroBased) --v;
    if (v < 0 || v >= count) return false;
    out = int(v);
    return true;
}
} // namespace

void store_copy_name(char *dest, const char *src) {
    size_t i = 0;
    for (; src && src[i] && i + 1 < size_t(kNameLength); ++i) {
        const unsigned char c = src[i];
        dest[i] = c < 0x20 ? ' ' : char(c);
    }
    // Never leave a truncated UTF-8 sequence at the end.
    size_t lead = i;
    while (lead > 0 && (static_cast<unsigned char>(dest[lead - 1]) & 0xc0) == 0x80) --lead;
    if (lead > 0 && (static_cast<unsigned char>(dest[lead - 1]) & 0x80)) {
        const unsigned char c = dest[lead - 1];
        const size_t need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
        if (i - (lead - 1) < need) i = lead - 1;
    }
    dest[i] = 0;
}

void store_init(nvs_handle_t handle) {
    storage = handle;
    size_t size = sizeof(config);
    esp_err_t err = nvs_get_blob(storage, "config", &config, &size);
    if (err != ESP_OK || size != sizeof(config) || config.version != kVersion) {
        if (err != ESP_ERR_NVS_NOT_FOUND) ESP_LOGW(TAG, "Config unreadable (%s); using defaults", esp_err_to_name(err));
        defaults();
        store_save();
    }
    for (auto &n : config.lampName) n[kNameLength - 1] = 0;
    for (auto &g : config.groups) g.name[kNameLength - 1] = 0;
    for (auto &s : config.scenes) s.name[kNameLength - 1] = 0;
    size = sizeof(colors);
    if (nvs_get_blob(storage, "colors", colors, &size) != ESP_OK || size != sizeof(colors)) {
        for (auto &c : colors) c = SavedColor{};
    }
}

SavedColor *store_colors() { return colors; }

bool store_save_colors() {
    esp_err_t err = nvs_set_blob(storage, "colors", colors, sizeof(colors));
    if (err == ESP_OK) err = nvs_commit(storage);
    if (err != ESP_OK) ESP_LOGE(TAG, "Colour save failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

Config &store_config() { return config; }

bool store_save() {
    esp_err_t err = nvs_set_blob(storage, "config", &config, sizeof(config));
    if (err == ESP_OK) err = nvs_commit(storage);
    if (err != ESP_OK) ESP_LOGE(TAG, "Config save failed: %s", esp_err_to_name(err));
    return err == ESP_OK;
}

bool store_wifi_credentials(char *ssid, size_t ssidSize, char *pass, size_t passSize) {
    size_t a = ssidSize, b = passSize;
    if (nvs_get_str(storage, "wifi_ssid", ssid, &a) != ESP_OK || !ssid[0]) return false;
    if (nvs_get_str(storage, "wifi_pass", pass, &b) != ESP_OK) pass[0] = 0;
    return true;
}

bool store_set_wifi(const char *ssid, const char *pass) {
    esp_err_t err = nvs_set_str(storage, "wifi_ssid", ssid);
    if (err == ESP_OK) err = nvs_set_str(storage, "wifi_pass", pass);
    if (err == ESP_OK) err = nvs_commit(storage);
    return err == ESP_OK;
}

bool store_parse_target(const char *text, uint8_t &mask) {
    const uint8_t paired = hub_paired_lamp_mask();
    int i;
    if (!strcmp(text, "all")) { mask = paired; return true; }
    if (parseIndex(text, "lamp", kLamps, i)) { mask = uint8_t(1u << i) & paired; return true; }
    if (parseIndex(text, "group", kGroups, i) && config.groups[i].used) {
        mask = config.groups[i].members & paired;
        return true;
    }
    return false;
}
