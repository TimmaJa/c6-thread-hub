// Persistent user configuration: lamp names, groups, scenes, remote assignment, Wi-Fi.
#pragma once
#include "slots.h"
#include <cstddef>
#include <cstdint>
#include <nvs.h>

constexpr int kGroups = 6;
constexpr int kScenes = 6;
constexpr int kNameLength = 24; // Including the terminating NUL.
constexpr uint8_t kGroupAll = 0xff;

struct SceneLamp {
    uint8_t flags = 0; // bit0 included, bit1 on, bit2 white temperature, bit3 hue/saturation
    uint8_t level = 0; // percent
    uint16_t kelvin = 0;
    uint16_t hue = 0;  // degrees
    uint8_t sat = 0;   // percent
    uint8_t reserved = 0;
};
enum : uint8_t { kSceneIncluded = 1, kSceneOn = 2, kSceneWhite = 4, kSceneColor = 8 };

struct Group { char name[kNameLength]; uint8_t members; uint8_t used; };
struct Scene { char name[kNameLength]; uint8_t used; uint8_t reserved[3]; SceneLamp lamps[kLamps]; };

struct Config {
    uint32_t version;
    char lampName[kLamps][kNameLength];
    Group groups[kGroups];
    Scene scenes[kScenes];
    uint8_t remoteGroup[kRemotes]; // group index or kGroupAll
    uint8_t wifiEnabled;
    uint8_t reserved;
};

// Colours saved from the app ("+" in a lamp panel). Stored under their own NVS key,
// so adding them did not change the Config layout.
constexpr int kSavedColors = 8;
struct SavedColor { uint8_t used; uint8_t white; uint16_t kelvin; uint16_t hue; uint8_t sat; uint8_t reserved; };

void store_init(nvs_handle_t handle);
SavedColor *store_colors(); // kSavedColors entries
bool store_save_colors();
Config &store_config();
bool store_save();

bool store_wifi_credentials(char *ssid, size_t ssidSize, char *pass, size_t passSize);
bool store_set_wifi(const char *ssid, const char *pass);

// "all", "lamp1".."lamp5", "lamp:0".."lamp:4", "group1".., "group:0".. (paired lamps only).
bool store_parse_target(const char *text, uint8_t &mask);
void store_copy_name(char *dest, const char *src);
