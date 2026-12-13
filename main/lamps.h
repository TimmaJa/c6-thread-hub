// Five-lamp Matter controller: state subscriptions plus serialized, latest-wins commands.
// Derived from lighting.cpp in PostmanB/c6-ikea-matter-hub (Apache-2.0).
#pragma once
#include "slots.h"
#include <cstdint>

struct LampView {
    bool paired = false, online = false, on = false;
    bool color = false, white = false; // supported features
    uint8_t level = 0;                 // percent 1..100 (last known)
    uint16_t kelvin = 0, kelvinMin = 0, kelvinMax = 0;
    uint16_t hue = 0;                  // degrees
    uint8_t sat = 0;                   // percent
    uint8_t mode = 2;                  // 0 hue/sat, 1 xy, 2 white temperature
    bool pending = false;              // a command is still on its way
};

// Unset fields are negative.
struct LampTarget {
    int on = -1;        // 0 / 1
    bool toggle = false;
    int level = -1;     // percent, 0 switches off
    int kelvin = -1;
    int hue = -1;       // degrees
    int sat = -1;       // percent
};

// All functions run on the CHIP thread or with the CHIP stack lock held.
void lamps_set_endpoint(int lamp, chip::EndpointId endpoint);
void lamps_tick(bool canSend);
bool lamps_busy();
void lamps_cancel();
void lamps_status();
void lamps_view(int lamp, LampView &out);
bool lamps_any_on(uint8_t mask);
void lamps_apply(uint8_t mask, const LampTarget &target);
void lamps_hold(uint8_t mask, int source, int direction, bool pressed);
void lamps_release(int source);
void lamps_cycle_color(uint8_t mask, int source, int direction);

// key=value words (on, off, toggle, level=, kelvin=, hue=, sat=). Implemented in hub.cpp.
bool hub_parse_target_args(int argc, char **argv, LampTarget &target);
