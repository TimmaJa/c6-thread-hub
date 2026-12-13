// Device slots shared by the hub, lamp controller, store and web API.
// Derived from PostmanB/c6-ikea-matter-hub (Apache-2.0); extended to five lamps.
#pragma once
#include <cstdint>
#include <lib/core/DataModelTypes.h>
#include <lib/core/NodeId.h>

constexpr int kLamps = 5;
constexpr int kRemotes = 2;
constexpr int kSlots = kLamps + kRemotes;

// Node IDs on the hub's own fabric. lamp1/remote1/remote2 deliberately reuse the
// node IDs of PostmanB's bulb/door/desk slots, so devices paired with the
// unmodified baseline firmware are migrated instead of needing a re-pair.
inline constexpr chip::NodeId kNodes[kSlots] = {0x100, 0x110, 0x111, 0x112, 0x113, 0x101, 0x102};
inline constexpr chip::NodeId nodeFor(int slot) { return kNodes[slot]; }
inline constexpr bool isLamp(int slot) { return slot >= 0 && slot < kLamps; }

extern const char *const kSlotNames[kSlots];

// Implemented in hub.cpp. Call only with the CHIP stack lock held.
uint8_t hub_paired_lamp_mask();
bool hub_slot_paired(int slot);
bool hub_remote_live(int remote);
bool hub_pairing_active();
void hub_kick(); // Run the control loop soon (thread-safe).
void hub_thread_info(unsigned &role, unsigned &channel);
