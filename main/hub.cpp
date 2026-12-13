// Local ESP32-C6 Matter-over-Thread hub for up to five lamps and two remotes,
// with a Wi-Fi web app. Derived from hub.cpp in PostmanB/c6-ikea-matter-hub
// (Apache-2.0). Changes: five lamp slots and two remote slots, group-based
// remote actions, migration of PostmanB pairings, Wi-Fi/web/console commands.
#include "credentials.h"
#include "lamps.h"
#include "slots.h"
#include "store.h"
#include "web.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_matter.h>
#include <esp_matter_console.h>
#include <esp_matter_controller_client.h>
#include <esp_matter_controller_pairing_command.h>
#include <esp_openthread.h>
#include <esp_openthread_lock.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <driver/usb_serial_jtag.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <openthread/dataset.h>
#include <openthread/dataset_ftd.h>
#include <openthread/ip6.h>
#include <openthread/link.h>
#include <openthread/srp_server.h>
#include <openthread/thread.h>
#include <openthread/thread_ftd.h>
#include <app/BufferedReadCallback.h>
#include <app/InteractionModelEngine.h>
#include <app/data-model/Decode.h>
#include <app-common/zap-generated/cluster-objects.h>
#include <controller/InvokeInteraction.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/ESP32/OpenthreadLauncher.h>

using namespace chip;
using namespace chip::app;
namespace ctrl = esp_matter::controller;
static const char *TAG = "hub";
static constexpr ClusterId kSwitch = 0x003b, kDescriptor = 0x001d, kOnOff = 6;
const char *const kSlotNames[kSlots] = {"lamp1", "lamp2", "lamp3", "lamp4", "lamp5", "remote1", "remote2"};
static int64_t seconds() { return esp_timer_get_time() / 1000000; }
static auto &commissioner() { return *ctrl::matter_controller_client::get_instance().get_commissioner(); }

// Same layout as PostmanB's record, so migrated blobs stay valid.
struct Record {
    uint32_t version = 1;
    uint8_t paired = 0;
    uint8_t reserved = 0;
    EndpointId on = kInvalidEndpointId, off = kInvalidEndpointId;
};
static std::array<Record, kSlots> records;
static nvs_handle_t store;
static bool storageHealthy = true;
static int pairingSlot = -1;
static int64_t discoveryDeadline = 0;

static bool save(int slot) {
    esp_err_t err = nvs_set_blob(store, kSlotNames[slot], &records[slot], sizeof(Record));
    if (err == ESP_OK) err = nvs_commit(store);
    if (err != ESP_OK) {
        storageHealthy = false;
        ESP_LOGE(TAG, "Cannot persist %s: %s; pairing disabled", kSlotNames[slot], esp_err_to_name(err));
    }
    return err == ESP_OK;
}

uint8_t hub_paired_lamp_mask() {
    uint8_t mask = 0;
    for (int i = 0; i < kLamps; ++i)
        if (records[i].paired && records[i].on != kInvalidEndpointId) mask |= 1u << i;
    return mask;
}
bool hub_slot_paired(int slot) { return slot >= 0 && slot < kSlots && records[slot].paired; }
bool hub_pairing_active() { return pairingSlot >= 0; }

// The lamps a remote controls: its assigned group, or every paired lamp.
static uint8_t remoteMask(int slot) {
    const Config &c = store_config();
    const uint8_t g = c.remoteGroup[slot - kLamps];
    const uint8_t members = g < kGroups && c.groups[g].used ? c.groups[g].members : 0xff;
    return members & hub_paired_lamp_mask();
}
static void remoteSwitch(int slot, bool on) {
    LampTarget t;
    t.on = on ? 1 : 0;
    lamps_apply(remoteMask(slot), t);
}

class Peer final : public ReadClient::Callback {
public:
    explicit Peer(int index) : slot(index), buffered(*this), connected(onConnected, this), failed(onFailed, this) {}
    int slot;
    bool busy = false, live = false, discovery = false, finished = false, restart = false;
    bool discoveryFailed = false;
    int64_t due = 0;
    std::unique_ptr<ReadClient> client;
    BufferedReadCallback buffered;
    AttributePathParams attribute;
    EventPathParams event;
    std::array<EndpointId, 8> endpoints{};
    size_t count = 0;
    std::array<EventNumber, 2> last{};
    std::array<bool, 2> seen{};
    std::array<uint32_t, 2> switchFeatures{};
    chip::Callback::Callback<OnDeviceConnected> connected;
    chip::Callback::Callback<OnDeviceConnectionFailure> failed;

    void begin(bool scan) {
        // Destruction is deferred until outside ReadClient callback execution.
        client.reset();
        discovery = scan;
        discoveryFailed = finished = live = false;
        count = 0;
        seen.fill(false);
        busy = true;
        CHIP_ERROR err = commissioner().GetConnectedDevice(nodeFor(slot), &connected, &failed);
        if (err != CHIP_NO_ERROR) connectionError(err);
    }
    void connectionError(CHIP_ERROR error) {
        ESP_LOGW(TAG, "%s connection: %s; %s", kSlotNames[slot], ErrorStr(error),
                 isLamp(slot) ? "is it powered?" : "wake remote to retry");
        busy = false;
        live = false;
        due = seconds() + 15;
    }
    static void onFailed(void *ctx, const ScopedNodeId &, CHIP_ERROR error) { static_cast<Peer *>(ctx)->connectionError(error); }
    static void onConnected(void *ctx, Messaging::ExchangeManager &mgr, const SessionHandle &session) {
        auto &p = *static_cast<Peer *>(ctx);
        p.client.reset(new (std::nothrow) ReadClient(InteractionModelEngine::GetInstance(), &mgr, p.buffered,
            p.discovery ? ReadClient::InteractionType::Read : ReadClient::InteractionType::Subscribe));
        if (!p.client) { p.connectionError(CHIP_ERROR_NO_MEMORY); return; }
        ReadPrepareParams params(session);
        if (p.discovery) {
            // Read ServerList on every endpoint. No guessed endpoint numbers.
            p.attribute = AttributePathParams(kInvalidEndpointId, kDescriptor, 1);
            params.mpAttributePathParamsList = &p.attribute;
            params.mAttributePathParamsListSize = 1;
        } else {
            p.event = EventPathParams(kInvalidEndpointId, kSwitch, kInvalidEventId);
            p.event.mIsUrgentEvent = true;
            p.attribute = AttributePathParams(kInvalidEndpointId, kSwitch, 0xfffc);
            params.mpAttributePathParamsList = &p.attribute;
            params.mAttributePathParamsListSize = 1;
            params.mpEventPathParamsList = &p.event;
            params.mEventPathParamsListSize = 1;
            params.mMinIntervalFloorSeconds = 0;
            params.mMaxIntervalCeilingSeconds = 300;
            params.mKeepSubscriptions = false;
        }
        CHIP_ERROR err = p.client->SendRequest(params);
        if (err != CHIP_NO_ERROR) p.connectionError(err);
    }
    void OnAttributeData(const ConcreteDataAttributePath &path, TLV::TLVReader *reader, const StatusIB &status) override {
        if (!discovery) {
            if (reader && status.ToChipError() == CHIP_NO_ERROR && path.mClusterId == kSwitch && path.mAttributeId == 0xfffc) {
                int button = path.mEndpointId == records[slot].on ? 0 : path.mEndpointId == records[slot].off ? 1 : -1;
                uint32_t features;
                if (button >= 0 && reader->Get(features) == CHIP_NO_ERROR) {
                    switchFeatures[button] = features;
                    ESP_LOGI(TAG, "%s ep=%u Switch features=0x%lx", kSlotNames[slot], path.mEndpointId, (unsigned long)features);
                }
            }
            return;
        }
        if (!reader || status.ToChipError() != CHIP_NO_ERROR) { discoveryFailed = true; return; }
        if (path.mClusterId != kDescriptor || path.mAttributeId != 1) return;
        DataModel::DecodableList<ClusterId> clusters;
        if (DataModel::Decode(*reader, clusters) != CHIP_NO_ERROR) { discoveryFailed = true; return; }
        auto it = clusters.begin();
        bool match = false;
        while (it.Next()) {
            ESP_LOGI(TAG, "%s ep=%u server=0x%lx", kSlotNames[slot], path.mEndpointId, static_cast<unsigned long>(it.GetValue()));
            match |= it.GetValue() == (isLamp(slot) ? kOnOff : kSwitch);
        }
        if (it.GetStatus() != CHIP_NO_ERROR) { discoveryFailed = true; return; }
        if (match && std::find(endpoints.begin(), endpoints.begin() + count, path.mEndpointId) == endpoints.begin() + count) {
            if (count < endpoints.size()) endpoints[count++] = path.mEndpointId;
            else discoveryFailed = true;
        }
    }
    void OnEventData(const EventHeader &header, TLV::TLVReader *reader, const StatusIB *status) override {
        if (!reader || (status && status->ToChipError() != CHIP_NO_ERROR)) return;
        if (header.mPath.mClusterId != kSwitch || header.mPath.mEventId > 6) return;
        const auto &record = records[slot];
        const EndpointId ep = header.mPath.mEndpointId;
        int button = ep == record.on ? 0 : ep == record.off ? 1 : -1;
        if (button < 0) return;
        const EventId eventId = header.mPath.mEventId;
        unsigned presses = 0;
        CHIP_ERROR decoded = CHIP_ERROR_INVALID_ARGUMENT;
        switch (eventId) {
        case 1: { Clusters::Switch::Events::InitialPress::DecodableType v; decoded = DataModel::Decode(*reader, v); break; }
        case 2: { Clusters::Switch::Events::LongPress::DecodableType v; decoded = DataModel::Decode(*reader, v); break; }
        case 3: { Clusters::Switch::Events::ShortRelease::DecodableType v; decoded = DataModel::Decode(*reader, v); break; }
        case 4: { Clusters::Switch::Events::LongRelease::DecodableType v; decoded = DataModel::Decode(*reader, v); break; }
        case 5: { Clusters::Switch::Events::MultiPressOngoing::DecodableType v; decoded = DataModel::Decode(*reader, v); presses = v.currentNumberOfPressesCounted; break; }
        case 6: { Clusters::Switch::Events::MultiPressComplete::DecodableType v; decoded = DataModel::Decode(*reader, v); presses = v.totalNumberOfPressesCounted; break; }
        default: break;
        }
        if (decoded != CHIP_NO_ERROR) return;
        // Initial reports are history. Start a fresh baseline on every session
        // so a remote reboot (reset event counter) cannot disable its buttons.
        if (seen[button] && header.mEventNumber <= last[button]) return;
        seen[button] = true;
        last[button] = header.mEventNumber;
        if (!live) return;
        ESP_LOGI(TAG, "%s button ep=%u type=%lu count=%u event=%llu", kSlotNames[slot], ep, (unsigned long)eventId,
                 presses, static_cast<unsigned long long>(header.mEventNumber));
        const int source = slot - kLamps;
        if (eventId == 1) {
            // MultiPressComplete distinguishes a click from double press/hold.
            if (!(switchFeatures[button] & 0x1c)) remoteSwitch(slot, button == 0);
        } else if (eventId == 2) {
            lamps_hold(remoteMask(slot), source, button == 0 ? 1 : -1, true);
        } else if (eventId == 3 || eventId == 4) {
            lamps_release(source);
            if (eventId == 3 && !(switchFeatures[button] & 0x10)) remoteSwitch(slot, button == 0);
        } else if (eventId == 6 && presses == 1) {
            remoteSwitch(slot, button == 0);
        } else if (eventId == 6 && presses == 2) {
            lamps_cycle_color(remoteMask(slot), source, button == 0 ? 1 : -1);
        }
    }
    void OnSubscriptionEstablished(SubscriptionId id) override {
        live = true;
        ESP_LOGI(TAG, "%s listening (subscription=%lu)", kSlotNames[slot], static_cast<unsigned long>(id));
    }
    void OnError(CHIP_ERROR error) override {
        if (!isLamp(slot)) lamps_release(slot - kLamps);
        discoveryFailed = true;
        live = false;
        ESP_LOGW(TAG, "%s interaction: %s", kSlotNames[slot], ErrorStr(error));
    }
    void OnDone(ReadClient *) override {
        if (!isLamp(slot)) lamps_release(slot - kLamps);
        live = busy = false;
        finished = true;
        due = seconds() + 2;
    }
    void tick() {
        if (restart) {
            restart = false;
            client.reset();
            finished = busy = live = false;
            due = seconds();
        }
        if (busy || seconds() < due || !records[slot].paired || pairingSlot >= 0) return;
        client.reset();
        if (finished && discovery && !discoveryFailed) {
            std::sort(endpoints.begin(), endpoints.begin() + count);
            auto &r = records[slot];
            // Only choose automatically when the descriptor is unambiguous.
            if (isLamp(slot) && count == 1) {
                r.on = endpoints[0];
                save(slot);
                ESP_LOGI(TAG, "%s endpoint %u", kSlotNames[slot], r.on);
            } else if (!isLamp(slot) && count == 2) {
                r.on = endpoints[0]; r.off = endpoints[1];
                save(slot);
                ESP_LOGI(TAG, "%s endpoints %u/%u; use map if buttons are reversed", kSlotNames[slot], r.on, r.off);
            } else {
                ESP_LOGW(TAG, "%s: %u matching endpoints; use map to select endpoints", kSlotNames[slot], unsigned(count));
                due = seconds() + 30;
                finished = false;
                return;
            }
        }
        finished = false;
        // Lamps only need endpoint discovery here; lamps.cpp owns their state.
        if (isLamp(slot) && records[slot].on != kInvalidEndpointId) return;
        begin(records[slot].on == kInvalidEndpointId || (!isLamp(slot) && records[slot].off == kInvalidEndpointId));
    }
};
static Peer peerStore[kSlots] = {Peer(0), Peer(1), Peer(2), Peer(3), Peer(4), Peer(5), Peer(6)};

bool hub_remote_live(int remote) { return remote >= 0 && remote < kRemotes && peerStore[kLamps + remote].live; }

static void tick(intptr_t) {
    if (pairingSlot >= 0 && discoveryDeadline && seconds() >= discoveryDeadline) {
        // Upstream discovery timeout can occur before a PASE proxy exists and
        // then omit the pairing callback. Explicitly clear its discovery state.
        const int slot = pairingSlot;
        discoveryDeadline = 0;
        CHIP_ERROR err = commissioner().StopPairing(nodeFor(slot));
        if (err == CHIP_NO_ERROR) {
            pairingSlot = -1;
            ESP_LOGW(TAG, "%s not found in pairing mode; ready to retry", kSlotNames[slot]);
        } else {
            ESP_LOGE(TAG, "Cannot stop discovery: %s; restart hub before retry", ErrorStr(err));
        }
    }
    for (auto &p : peerStore) p.tick();
    for (int i = 0; i < kLamps; ++i)
        lamps_set_endpoint(i, records[i].paired ? records[i].on : kInvalidEndpointId);
    lamps_tick(pairingSlot < 0);
}
static std::atomic<bool> kickQueued{false};
static void timerCallback(void *) {
    if (kickQueued.exchange(true)) return;
    CHIP_ERROR err = DeviceLayer::PlatformMgr().ScheduleWork([](intptr_t arg) { kickQueued = false; tick(arg); }, 0);
    if (err != CHIP_NO_ERROR) { kickQueued = false; ESP_LOGW(TAG, "Work queue busy: %s", ErrorStr(err)); }
}
void hub_kick() { timerCallback(nullptr); }

static void paired(ScopedNodeId node) {
    discoveryDeadline = 0;
    int slot = pairingSlot;
    pairingSlot = -1;
    if (slot < 0 || node.GetNodeId() != nodeFor(slot)) { ESP_LOGE(TAG, "Unexpected commissioning result"); return; }
    records[slot] = Record{};
    records[slot].paired = 1;
    if (save(slot)) ESP_LOGI(TAG, "%s commissioned and persisted; discovering endpoints", kSlotNames[slot]);
    peerStore[slot].due = seconds() + 2;
}
static void pairingFailed(ScopedNodeId, CHIP_ERROR error, Controller::CommissioningStage,
                          std::optional<Credentials::AttestationVerificationResult>) {
    ESP_LOGE(TAG, "Commissioning failed: %s; correct cause then retry", ErrorStr(error));
    discoveryDeadline = 0;
    pairingSlot = -1;
}
static void paseResult(CHIP_ERROR error) {
    discoveryDeadline = 0;
    if (error != CHIP_NO_ERROR) {
        ESP_LOGE(TAG, "Pairing session failed: %s; ready to retry", ErrorStr(error));
        pairingSlot = -1;
    }
}
static int findSlot(const char *name) {
    for (int i = 0; i < kSlots; ++i) if (!strcmp(name, kSlotNames[i])) return i;
    return -1;
}
static void removed(NodeId node, CHIP_ERROR error) {
    int slot = pairingSlot;
    pairingSlot = -1;
    if (slot < 0 || node != nodeFor(slot)) return;
    if (error != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "Remove %s failed: %s; saved pairing retained", kSlotNames[slot], ErrorStr(error));
        peerStore[slot].due = seconds() + 2;
        return;
    }
    records[slot] = Record{};
    save(slot);
    ESP_LOGI(TAG, "%s fabric removed; ready to pair again", kSlotNames[slot]);
}
static bool endpointNumber(const char *text, EndpointId &out) {
    char *end;
    unsigned long value = strtoul(text, &end, 0);
    if (!*text || *end || value >= kInvalidEndpointId) return false;
    out = static_cast<EndpointId>(value);
    return true;
}

// Thread channel and role, for status output and the web API.
void hub_thread_info(unsigned &role, unsigned &channel) {
    esp_openthread_lock_acquire(portMAX_DELAY);
    auto *ot = esp_openthread_get_instance();
    role = unsigned(otThreadGetDeviceRole(ot));
    channel = otLinkGetChannel(ot);
    esp_openthread_lock_release();
}

static bool setThreadChannel(unsigned channel) {
    esp_openthread_lock_acquire(portMAX_DELAY);
    auto *ot = esp_openthread_get_instance();
    otOperationalDataset dataset{};
    otError err = otDatasetCreateNewNetwork(ot, &dataset);
    if (err == OT_ERROR_NONE) {
        strcpy(dataset.mNetworkName.m8, "Lights");
        dataset.mChannel = uint16_t(channel);
        dataset.mComponents.mIsChannelPresent = true;
        otThreadSetEnabled(ot, false);
        err = otDatasetSetActive(ot, &dataset);
        if (otThreadSetEnabled(ot, true) != OT_ERROR_NONE && err == OT_ERROR_NONE) err = OT_ERROR_FAILED;
    }
    esp_openthread_lock_release();
    return err == OT_ERROR_NONE;
}

// key=value pairs → LampTarget, shared by console and web.
bool hub_parse_target_args(int argc, char **argv, LampTarget &t) {
    for (int i = 0; i < argc; ++i) {
        const char *a = argv[i];
        const char *eq = strchr(a, '=');
        if (!strcmp(a, "on")) { t.on = 1; continue; }
        if (!strcmp(a, "off")) { t.on = 0; continue; }
        if (!strcmp(a, "toggle")) { t.toggle = true; continue; }
        if (!eq) return false;
        const int v = atoi(eq + 1);
        const size_t n = eq - a;
        if (n == 5 && !strncmp(a, "level", 5)) t.level = std::clamp(v, 0, 100);
        else if (n == 6 && !strncmp(a, "kelvin", 6)) t.kelvin = std::clamp(v, 1000, 10000);
        else if (n == 3 && !strncmp(a, "hue", 3)) t.hue = ((v % 360) + 360) % 360;
        else if (n == 3 && !strncmp(a, "sat", 3)) t.sat = std::clamp(v, 0, 100);
        else return false;
    }
    return true;
}

static esp_err_t console(int argc, char **argv) {
    esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
    if (argc == 1 && !strcmp(argv[0], "status")) {
        ESP_LOGI(TAG, "Heap free=%u largest=%u min=%u pairing=%s storage=%s",
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)),
                 unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
                 unsigned(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)),
                 pairingSlot < 0 ? "idle" : kSlotNames[pairingSlot], storageHealthy ? "ok" : "ERROR");
        LampView v;
        for (int i = 0; i < kSlots; ++i) {
            bool listening = peerStore[i].live;
            if (isLamp(i)) { lamps_view(i, v); listening = v.online; }
            ESP_LOGI(TAG, "%s node=0x%llx paired=%u onEP=%u offEP=%u listening=%u", kSlotNames[i],
                     static_cast<unsigned long long>(nodeFor(i)), records[i].paired, records[i].on, records[i].off, listening);
        }
        lamps_status();
        unsigned role, channel;
        hub_thread_info(role, channel);
        esp_openthread_lock_acquire(portMAX_DELAY);
        const unsigned srp = unsigned(otSrpServerGetState(esp_openthread_get_instance()));
        esp_openthread_lock_release();
        ESP_LOGI(TAG, "Thread role=%u SRP=%u channel=%u", role, srp, channel);
        web_status();
        return ESP_OK;
    }
    if (argc >= 3 && !strcmp(argv[0], "set")) {
        uint8_t mask;
        LampTarget t;
        if (!store_parse_target(argv[1], mask) || !hub_parse_target_args(argc - 2, argv + 2, t)) return ESP_ERR_INVALID_ARG;
        lamps_apply(mask, t);
        hub_kick();
        return ESP_OK;
    }
    // Shortcuts kept from the single-bulb firmware.
    if (argc == 1 && (!strcmp(argv[0], "on") || !strcmp(argv[0], "off"))) {
        LampTarget t;
        t.on = !strcmp(argv[0], "on");
        lamps_apply(hub_paired_lamp_mask(), t);
        return ESP_OK;
    }
    if (argc == 3 && !strcmp(argv[0], "pair")) {
        int slot = findSlot(argv[1]);
        if (slot < 0 || pairingSlot >= 0 || lamps_busy() || !storageHealthy || records[slot].paired) return ESP_ERR_INVALID_STATE;
        otOperationalDatasetTlvs dataset;
        esp_openthread_lock_acquire(portMAX_DELAY);
        auto *ot = esp_openthread_get_instance();
        otDeviceRole role = otThreadGetDeviceRole(ot);
        otError err = otDatasetGetActiveTlvs(ot, &dataset);
        esp_openthread_lock_release();
        if (err != OT_ERROR_NONE || role < OT_DEVICE_ROLE_CHILD) return ESP_ERR_INVALID_STATE;
        lamps_cancel();
        pairingSlot = slot;
        discoveryDeadline = seconds() + 40;
        esp_err_t result = ctrl::pairing_code_thread(nodeFor(slot), argv[2], dataset.mTlvs, dataset.mLength);
        if (result != ESP_OK) { pairingSlot = -1; discoveryDeadline = 0; }
        else ESP_LOGI(TAG, "Pairing %s: searching over Bluetooth for up to 40 s", kSlotNames[slot]);
        return result;
    }
    if (argc == 2 && !strcmp(argv[0], "remove")) {
        int slot = findSlot(argv[1]);
        if (slot < 0 || pairingSlot >= 0 || lamps_busy() || !records[slot].paired ||
            (peerStore[slot].busy && !peerStore[slot].live)) return ESP_ERR_INVALID_STATE;
        peerStore[slot].client.reset();
        peerStore[slot].busy = peerStore[slot].live = peerStore[slot].finished = false;
        pairingSlot = slot;
        esp_err_t result = ctrl::matter_controller_client::get_instance().unpair(nodeFor(slot), removed);
        if (result != ESP_OK) pairingSlot = -1;
        return result;
    }
    if (argc == 2 && !strcmp(argv[0], "forget")) {
        // For a device that was factory reset and can no longer acknowledge removal.
        int slot = findSlot(argv[1]);
        if (slot < 0 || pairingSlot >= 0 || !records[slot].paired) return ESP_ERR_INVALID_STATE;
        peerStore[slot].client.reset();
        peerStore[slot].busy = peerStore[slot].live = peerStore[slot].finished = false;
        records[slot] = Record{};
        ESP_LOGW(TAG, "%s forgotten locally; the device may keep a stale fabric until it is factory reset", kSlotNames[slot]);
        return save(slot) ? ESP_OK : ESP_FAIL;
    }
    if ((argc == 3 || argc == 4) && !strcmp(argv[0], "map")) {
        int slot = findSlot(argv[1]);
        EndpointId on, off = kInvalidEndpointId;
        if (slot < 0 || !records[slot].paired || pairingSlot >= 0 || (peerStore[slot].busy && !peerStore[slot].live) ||
            !endpointNumber(argv[2], on) || (!isLamp(slot) && (argc != 4 || !endpointNumber(argv[3], off) || off == on)))
            return ESP_ERR_INVALID_ARG;
        records[slot].on = on; records[slot].off = off;
        peerStore[slot].live = false;
        peerStore[slot].restart = true;
        return save(slot) ? ESP_OK : ESP_FAIL;
    }
    if (argc >= 2 && !strcmp(argv[0], "wifi")) {
        if (argc == 2 && !strcmp(argv[1], "status")) { web_status(); return ESP_OK; }
        if (argc == 2 && (!strcmp(argv[1], "off") || !strcmp(argv[1], "on"))) {
            store_config().wifiEnabled = !strcmp(argv[1], "on");
            if (!store_save()) return ESP_FAIL;
            ESP_LOGI(TAG, "Wi-Fi %s; restarting", store_config().wifiEnabled ? "enabled" : "disabled");
            web_restart_soon();
            return ESP_OK;
        }
        if (argc == 3 || argc == 2) {
            const char *pass = argc == 3 ? argv[2] : "";
            if (strlen(argv[1]) > 32 || strlen(pass) > 63) return ESP_ERR_INVALID_ARG;
            if (!store_set_wifi(argv[1], pass)) return ESP_FAIL;
            store_config().wifiEnabled = 1;
            store_save();
            ESP_LOGI(TAG, "Wi-Fi network saved; restarting to connect");
            web_restart_soon();
            return ESP_OK;
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (argc == 2 && !strcmp(argv[0], "channel")) {
        char *end;
        unsigned long channel = strtoul(argv[1], &end, 10);
        if (!*argv[1] || *end || channel < 11 || channel > 26) return ESP_ERR_INVALID_ARG;
        for (const auto &r : records) {
            if (r.paired) {
                ESP_LOGE(TAG, "Change the Thread channel before pairing anything; paired devices would be stranded");
                return ESP_ERR_INVALID_STATE;
            }
        }
        if (!setThreadChannel(channel)) return ESP_FAIL;
        ESP_LOGI(TAG, "New Thread network on channel %lu", channel);
        return ESP_OK;
    }
    ESP_LOGI(TAG, "Commands: matter esp hub status | pair SLOT CODE | remove SLOT | forget SLOT | map SLOT ON_EP [OFF_EP] | "
                  "set TARGET on|off|toggle level=N kelvin=N hue=N sat=N | on | off | wifi SSID [PASSWORD] | wifi on|off|status | channel 11-26");
    ESP_LOGI(TAG, "Slots: lamp1..lamp5, remote1, remote2. Targets: all, lamp1..lamp5, group1..group6");
    return ESP_ERR_INVALID_ARG;
}

static void startThread() {
    esp_openthread_lock_acquire(portMAX_DELAY);
    auto *ot = esp_openthread_get_instance();
    otOperationalDatasetTlvs tlvs;
    otError err = otDatasetGetActiveTlvs(ot, &tlvs);
    if (err == OT_ERROR_NOT_FOUND) {
        otOperationalDataset dataset{};
        err = otDatasetCreateNewNetwork(ot, &dataset);
        if (err == OT_ERROR_NONE) {
            strcpy(dataset.mNetworkName.m8, "Lights");
            err = otDatasetSetActive(ot, &dataset);
        }
    }
    if (err != OT_ERROR_NONE) { ESP_LOGE(TAG, "Thread dataset error %u", unsigned(err)); abort(); }
    otLinkModeConfig mode{};
    mode.mRxOnWhenIdle = mode.mDeviceType = mode.mNetworkData = true;
    if (otThreadSetLinkMode(ot, mode) != OT_ERROR_NONE || otThreadSetRouterEligible(ot, true) != OT_ERROR_NONE ||
        otIp6SetEnabled(ot, true) != OT_ERROR_NONE || otThreadSetEnabled(ot, true) != OT_ERROR_NONE) abort();
    otSrpServerSetEnabled(ot, true);
    esp_openthread_lock_release();
}
static void installFabricIpk() {
    // The SDK example installs a public test IPK. Replace it before pairing
    // with a device-local random value, restoring exactly that value on boot.
    uint8_t ipk[Crypto::CHIP_CRYPTO_SYMMETRIC_KEY_LENGTH_BYTES];
    size_t length = sizeof(ipk);
    esp_err_t err = nvs_get_blob(store, "fabric_ipk", ipk, &length);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        if (Crypto::DRBG_get_bytes(ipk, sizeof(ipk)) != CHIP_NO_ERROR) abort();
        ESP_ERROR_CHECK(nvs_set_blob(store, "fabric_ipk", ipk, sizeof(ipk)));
        ESP_ERROR_CHECK(nvs_commit(store));
    } else if (err != ESP_OK || length != sizeof(ipk)) {
        ESP_LOGE(TAG, "Corrupt fabric IPK; refusing replacement"); abort();
    }
    uint8_t compressed[8];
    MutableByteSpan span(compressed);
    if (commissioner().GetCompressedFabricIdBytes(span) != CHIP_NO_ERROR ||
        Credentials::SetSingleIpkEpochKey(Credentials::GetGroupDataProvider(), commissioner().GetFabricIndex(),
                                         ByteSpan(ipk), span) != CHIP_NO_ERROR) abort();
    set_issuer_ipk(ByteSpan(ipk));
    Crypto::ClearSecretData(ipk);
}

// PostmanB's baseline stored bulb/door/desk/bedside records under those names
// with node IDs 0x100..0x103. lamp1/remote1/remote2 use the same node IDs.
static void migrateBaseline() {
    static const struct { const char *from; int to; } moves[] = {{"bulb", 0}, {"door", 5}, {"desk", 6}};
    for (const auto &m : moves) {
        Record old;
        size_t size = sizeof(old);
        if (nvs_get_blob(store, m.from, &old, &size) != ESP_OK || size != sizeof(old) || old.version != 1) continue;
        if (!records[m.to].paired && old.paired) {
            records[m.to] = old;
            if (save(m.to)) ESP_LOGI(TAG, "Migrated baseline %s pairing to %s", m.from, kSlotNames[m.to]);
        }
        nvs_erase_key(store, m.from);
        nvs_commit(store);
    }
    Record bedside;
    size_t size = sizeof(bedside);
    if (nvs_get_blob(store, "bedside", &bedside, &size) == ESP_OK) {
        ESP_LOGW(TAG, "Baseline bedside remote (node 0x103) is not carried over; factory reset it and pair as remote2 if needed");
        nvs_erase_key(store, "bedside");
        nvs_commit(store);
    }
}

static vprintf_like_t consolePrinter = &vprintf;
static int connectedLog(const char *format, va_list args) {
    // A charger has no USB host to drain diagnostic output.
    return usb_serial_jtag_is_connected() ? consolePrinter(format, args) : 0;
}

extern "C" void app_main() {
    consolePrinter = esp_log_set_vprintf(connectedLog);
    // Never erase identity automatically on NVS errors.
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_flash_init_partition("matter_nvs"));
    ESP_ERROR_CHECK(nvs_open_from_partition("matter_nvs", "hub", NVS_READWRITE, &store));
    for (int i = 0; i < kSlots; ++i) {
        size_t size = sizeof(Record);
        esp_err_t err = nvs_get_blob(store, kSlotNames[i], &records[i], &size);
        if (err == ESP_ERR_NVS_NOT_FOUND) records[i] = Record{};
        else if (err != ESP_OK || size != sizeof(Record) || records[i].version != 1) {
            ESP_LOGE(TAG, "Invalid saved %s record; refusing identity reset", kSlotNames[i]); abort();
        }
    }
    migrateBaseline();
    store_init(store);
    install_persistent_issuer();
    static esp_openthread_platform_config_t platform{};
    platform.radio_config.radio_mode = RADIO_MODE_NATIVE;
    platform.host_config.host_connection_mode = HOST_CONNECTION_MODE_NONE;
    platform.port_config.storage_partition_name = "nvs";
    platform.port_config.netif_queue_size = 10;
    platform.port_config.task_queue_size = 10;
    ESP_ERROR_CHECK(set_openthread_platform_config(&platform));
    ESP_ERROR_CHECK(esp_matter::start(nullptr));
    {
        esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
        startThread();
        auto &controller = ctrl::matter_controller_client::get_instance();
        ESP_ERROR_CHECK(controller.init(0xc600, 1, 5540));
        ESP_ERROR_CHECK(controller.setup_commissioner());
        installFabricIpk();
        ctrl::pairing_command_callbacks_t callbacks{};
        callbacks.pase_callback = paseResult;
        callbacks.commissioning_success_callback = paired;
        callbacks.commissioning_failure_callback = pairingFailed;
        ctrl::pairing_command::get_instance().set_callbacks(callbacks);
    }
    static const esp_matter::console::command_t commands[] = {
        {"hub", "Local five-lamp controller", console}
    };
    ESP_ERROR_CHECK(esp_matter::console::add_commands(commands, 1));
    esp_timer_create_args_t timerArgs{};
    timerArgs.callback = timerCallback;
    timerArgs.name = "hub_tick";
    static esp_timer_handle_t timer;
    ESP_ERROR_CHECK(esp_timer_create(&timerArgs, &timer));
    // 200 ms keeps slider changes responsive; every deadline inside is time-based.
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 200000));
    ESP_LOGI(TAG, "Local hub started. Wait for Thread leader, then: matter esp hub status");
    // Wi-Fi and the web app start after the Matter stack, and never gate it.
    if (store_config().wifiEnabled) web_start();
    else ESP_LOGW(TAG, "Wi-Fi disabled (matter esp hub wifi on to enable)");
    auto startConsole = [](void *) {
        // Native USB console setup is useful only with an actual USB host.
        // A charger must never enter its driver/terminal initialization path.
        while (!usb_serial_jtag_is_connected()) vTaskDelay(pdMS_TO_TICKS(250));
        esp_err_t err = esp_matter::console::init();
        if (err != ESP_OK) ESP_LOGW(TAG, "Optional console unavailable: %s", esp_err_to_name(err));
        vTaskDelete(nullptr);
    };
    if (xTaskCreate(startConsole, "hub_console_init", 4096, nullptr, 1, nullptr) != pdPASS)
        ESP_LOGW(TAG, "Optional console initialization task unavailable");
}
