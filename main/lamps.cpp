// Five-lamp Matter controller. Derived from lighting.cpp in
// PostmanB/c6-ikea-matter-hub (Apache-2.0): same subscription, retry and
// absolute-target approach, generalized from one bulb to an array of lamps.
#include "lamps.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <memory>
#include <new>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_matter_controller_client.h>
#include <app/BufferedReadCallback.h>
#include <app/InteractionModelEngine.h>
#include <app-common/zap-generated/cluster-objects.h>
#include <controller/InvokeInteraction.h>

using namespace chip;
using namespace chip::app;

namespace {
const char *TAG = "lamps";
constexpr ClusterId kOnOffCluster = 6, kLevelCluster = 8, kColorCluster = 0x300;
constexpr int kMaxInFlight = 2;        // Commands in the air at once, across all lamps.
constexpr uint16_t kTransition = 4;    // Tenths of a second.
constexpr int kHoldSources = 4;

int64_t now() { return esp_timer_get_time(); }
auto &controller() {
    return *esp_matter::controller::matter_controller_client::get_instance().get_commissioner();
}
int inFlight = 0;

uint16_t kelvinToMired(int kelvin) {
    kelvin = std::clamp(kelvin, 1000, 10000);
    return uint16_t((1000000 + kelvin / 2) / kelvin);
}
uint16_t miredToKelvin(int mired) { return mired > 0 ? uint16_t((1000000 + mired / 2) / mired) : 0; }

// Full-brightness HSV to CIE 1931 xy through linear sRGB, for XY-only bulbs.
void hsToXy(int hueDeg, int satPct, uint16_t &outX, uint16_t &outY) {
    const float h = float(((hueDeg % 360) + 360) % 360) / 60.0f, s = std::clamp(satPct, 0, 100) / 100.0f;
    const float c = s, xx = c * (1 - std::fabs(std::fmod(h, 2.0f) - 1)), m = 1 - c;
    float r = m, g = m, b = m;
    switch (int(h)) {
    case 0: r += c; g += xx; break;
    case 1: r += xx; g += c; break;
    case 2: g += c; b += xx; break;
    case 3: g += xx; b += c; break;
    case 4: r += xx; b += c; break;
    default: r += c; b += xx; break;
    }
    auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    r = linear(r); g = linear(g); b = linear(b);
    const float X = 0.4124f * r + 0.3576f * g + 0.1805f * b;
    const float Y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
    const float Z = 0.0193f * r + 0.1192f * g + 0.9505f * b;
    const float sum = X + Y + Z;
    const float x = sum > 0 ? X / sum : 0.3127f, y = sum > 0 ? Y / sum : 0.3290f;
    outX = uint16_t(std::clamp(x * 65536.0f, 0.0f, 65279.0f));
    outY = uint16_t(std::clamp(y * 65536.0f, 0.0f, 65279.0f));
}

enum class Kind : uint8_t { None, On, Off, Level, White, HueSat, Xy };
const char *kindName(Kind k) {
    switch (k) {
    case Kind::On: return "on";
    case Kind::Off: return "off";
    case Kind::Level: return "level";
    case Kind::White: return "white";
    case Kind::HueSat: return "hue/sat";
    case Kind::Xy: return "xy";
    default: return "none";
    }
}

class Lamp;

class StateReader final : public ReadClient::Callback {
public:
    explicit StateReader(Lamp &l) : lamp(l) {}
    Lamp &lamp;
    bool busy = false, live = false, done = false;
    int64_t due = 0, backoff = 15000000;
    std::unique_ptr<ReadClient> client;
    BufferedReadCallback buffered{*this};
    std::array<AttributePathParams, 14> paths;
    chip::Callback::Callback<OnDeviceConnected> connected{onConnected, this};
    chip::Callback::Callback<OnDeviceConnectionFailure> failed{onFailed, this};

    static void onFailed(void *ctx, const ScopedNodeId &, CHIP_ERROR err);
    static void onConnected(void *ctx, Messaging::ExchangeManager &mgr, const SessionHandle &session);
    void OnAttributeData(const ConcreteDataAttributePath &path, TLV::TLVReader *reader, const StatusIB &status) override;
    void OnSubscriptionEstablished(SubscriptionId) override;
    void OnError(CHIP_ERROR err) override;
    void OnDone(ReadClient *) override { busy = live = false; done = true; due = now() + 2000000; }
    void reset() { client.reset(); busy = live = done = false; due = 0; backoff = 15000000; }
    void tick();
};

class Lamp {
public:
    explicit Lamp(int i) : index(i) {}
    const int index;
    EndpointId endpoint = kInvalidEndpointId;

    // Last reported state.
    bool haveOnOff = false, on = false, haveLevel = false;
    int level = 254, minLevel = 1, maxLevel = 254;
    bool haveFeatures = false, haveCaps = false;
    uint32_t features = 0, caps = 0;
    int minMired = 153, maxMired = 555, mired = 370, hue = 0, sat = 0, mode = 2;

    // Requested state. Each field has its own generation so a newer request
    // is never cleared by the acknowledgement of an older command.
    struct Want {
        bool on = false, level = false, color = false;
        bool onValue = false, white = true;
        uint8_t levelValue = 0;
        int kelvin = 2700, hueDeg = 0, satPct = 0;
        uint32_t onGen = 0, levelGen = 0, colorGen = 0;
    } want;
    uint32_t generation = 0;

    // Command engine.
    bool sending = false;
    Kind sentKind = Kind::None;
    uint32_t sentGen = 0;
    unsigned attempts = 0;
    int64_t due = 0;
    uint8_t sentLevel = 0, sentHue = 0, sentSat = 0;
    uint16_t sentMired = 0, sentX = 0, sentY = 0;

    StateReader reader{*this};
    chip::Callback::Callback<OnDeviceConnected> cmdConnected{onCmdConnected, this};
    chip::Callback::Callback<OnDeviceConnectionFailure> cmdFailed{onCmdFailed, this};

    uint32_t colorSupport() const {
        return haveFeatures && haveCaps ? features & caps : haveFeatures ? features : haveCaps ? caps : 0;
    }
    bool supportsWhite() const { return colorSupport() & 0x10; }
    bool supportsColor() const { return colorSupport() & 0x9; }
    bool known() const { return haveFeatures || haveCaps; }
    bool pending() const { return want.on || want.level || want.color; }
    bool effectiveOn() const { return want.on ? want.onValue : want.level ? true : on; }
    int effectiveLevel() const { return want.level ? want.levelValue : level; }

    void clearState() {
        haveOnOff = haveLevel = haveFeatures = haveCaps = false;
        features = caps = 0;
        want = Want{};
        attempts = 0;
    }
    void requestOn(bool value) {
        want.on = true; want.onValue = value; want.onGen = ++generation;
        if (!value) { want.level = false; want.color = false; } // Off wins over pending brightness/colour.
        attempts = 0; due = now();
    }
    void requestLevel(int raw) {
        want.level = true;
        want.levelValue = uint8_t(std::clamp(raw, minLevel, std::max(minLevel, maxLevel)));
        want.levelGen = ++generation;
        want.on = false; // MoveToLevelWithOnOff switches the lamp on.
        attempts = 0; due = now();
    }
    void requestWhite(int kelvin) {
        want.color = true; want.white = true; want.kelvin = kelvin; want.colorGen = ++generation;
        attempts = 0; due = now();
    }
    void requestColor(int hueDeg, int satPct) {
        want.color = true; want.white = false; want.hueDeg = hueDeg; want.satPct = satPct;
        want.colorGen = ++generation;
        attempts = 0; due = now();
    }

    // Decide what to send next, or Kind::None to wait.
    Kind next() {
        if (want.color) {
            if (!known()) {
                // Features are unknown until the state subscription reports them.
                // A live subscription without a colour cluster means a dimmable-only lamp.
                if (reader.live) want.color = false;
                else if (!want.level && !want.on) return Kind::None;
            } else if (want.white) {
                if (supportsWhite()) return Kind::White;
                want.color = false;
            } else {
                const uint32_t s = colorSupport();
                if (s & 1) return Kind::HueSat;
                if (s & 8) return Kind::Xy;
                want.color = false;
            }
        }
        if (want.level) return Kind::Level;
        if (want.on) return want.onValue ? Kind::On : Kind::Off;
        return Kind::None;
    }

    void send(Kind kind) {
        sentKind = kind;
        switch (kind) {
        case Kind::On: case Kind::Off: sentGen = want.onGen; break;
        case Kind::Level: sentGen = want.levelGen; sentLevel = want.levelValue; break;
        case Kind::White:
            sentGen = want.colorGen;
            sentMired = uint16_t(std::clamp<int>(kelvinToMired(want.kelvin), minMired, std::max(minMired, maxMired)));
            break;
        case Kind::HueSat:
            sentGen = want.colorGen;
            sentHue = uint8_t(std::clamp((((want.hueDeg % 360) + 360) % 360) * 254 / 360, 0, 254));
            sentSat = uint8_t(std::clamp(want.satPct * 254 / 100, 0, 254));
            break;
        case Kind::Xy: sentGen = want.colorGen; hsToXy(want.hueDeg, want.satPct, sentX, sentY); break;
        default: return;
        }
        sending = true;
        ++inFlight;
        CHIP_ERROR err = controller().GetConnectedDevice(nodeFor(index), &cmdConnected, &cmdFailed);
        if (err != CHIP_NO_ERROR) result(err);
    }

    void result(CHIP_ERROR error) {
        if (!sending) return;
        sending = false;
        --inFlight;
        const bool ok = error == CHIP_NO_ERROR;
        bool *flag = nullptr;
        uint32_t gen = 0;
        switch (sentKind) {
        case Kind::On: case Kind::Off: flag = &want.on; gen = want.onGen; break;
        case Kind::Level: flag = &want.level; gen = want.levelGen; break;
        default: flag = &want.color; gen = want.colorGen; break;
        }
        if (ok) {
            // Optimistic local state; the subscription confirms it shortly.
            if (sentKind == Kind::On) { on = true; haveOnOff = true; }
            if (sentKind == Kind::Off) { on = false; haveOnOff = true; }
            if (sentKind == Kind::Level) { level = sentLevel; on = true; haveLevel = true; }
            if (sentKind == Kind::White) { mired = sentMired; mode = 2; }
            if (sentKind == Kind::HueSat) { hue = sentHue; sat = sentSat; mode = 0; }
            if (sentKind == Kind::Xy) mode = 1;
            if (gen == sentGen) *flag = false;
            attempts = 0;
            due = now();
            ESP_LOGI(TAG, "%s acknowledged %s", kSlotNames[index], kindName(sentKind));
        } else {
            ESP_LOGW(TAG, "%s %s: %s", kSlotNames[index], kindName(sentKind), ErrorStr(error));
            if (gen == sentGen && ++attempts >= 3) {
                *flag = false;
                attempts = 0;
                ESP_LOGE(TAG, "%s: %s dropped after three attempts", kSlotNames[index], kindName(sentKind));
            }
            due = now() + 2000000;
        }
    }

    static void onCmdFailed(void *ctx, const ScopedNodeId &, CHIP_ERROR err) { static_cast<Lamp *>(ctx)->result(err); }
    static void onCmdConnected(void *ctx, Messaging::ExchangeManager &mgr, const SessionHandle &session) {
        auto &l = *static_cast<Lamp *>(ctx);
        auto ok = [&l](const ConcreteCommandPath &, const StatusIB &, const DataModel::NullObjectType &) { l.result(CHIP_NO_ERROR); };
        auto fail = [&l](CHIP_ERROR err) { l.result(err); };
        namespace CC = Clusters::ColorControl;
        CHIP_ERROR err = CHIP_ERROR_INCORRECT_STATE;
        const EndpointId ep = l.endpoint;
        switch (l.sentKind) {
        case Kind::On:
            err = Controller::InvokeCommandRequest(&mgr, session, ep, Clusters::OnOff::Commands::On::Type{}, ok, fail);
            break;
        case Kind::Off:
            err = Controller::InvokeCommandRequest(&mgr, session, ep, Clusters::OnOff::Commands::Off::Type{}, ok, fail);
            break;
        case Kind::Level: {
            Clusters::LevelControl::Commands::MoveToLevelWithOnOff::Type c;
            c.level = l.sentLevel;
            c.transitionTime.SetNonNull(kTransition);
            err = Controller::InvokeCommandRequest(&mgr, session, ep, c, ok, fail);
            break;
        }
        case Kind::White: {
            CC::Commands::MoveToColorTemperature::Type c;
            c.colorTemperatureMireds = l.sentMired;
            c.transitionTime = kTransition;
            c.optionsMask.Set(CC::OptionsBitmap::kExecuteIfOff);
            c.optionsOverride.Set(CC::OptionsBitmap::kExecuteIfOff);
            err = Controller::InvokeCommandRequest(&mgr, session, ep, c, ok, fail);
            break;
        }
        case Kind::HueSat: {
            CC::Commands::MoveToHueAndSaturation::Type c;
            c.hue = l.sentHue;
            c.saturation = l.sentSat;
            c.transitionTime = kTransition;
            c.optionsMask.Set(CC::OptionsBitmap::kExecuteIfOff);
            c.optionsOverride.Set(CC::OptionsBitmap::kExecuteIfOff);
            err = Controller::InvokeCommandRequest(&mgr, session, ep, c, ok, fail);
            break;
        }
        case Kind::Xy: {
            CC::Commands::MoveToColor::Type c;
            c.colorX = l.sentX;
            c.colorY = l.sentY;
            c.transitionTime = kTransition;
            c.optionsMask.Set(CC::OptionsBitmap::kExecuteIfOff);
            c.optionsOverride.Set(CC::OptionsBitmap::kExecuteIfOff);
            err = Controller::InvokeCommandRequest(&mgr, session, ep, c, ok, fail);
            break;
        }
        default: break;
        }
        if (err != CHIP_NO_ERROR) l.result(err);
    }
};

void StateReader::onFailed(void *ctx, const ScopedNodeId &, CHIP_ERROR err) {
    auto &s = *static_cast<StateReader *>(ctx);
    s.busy = s.live = false;
    s.done = true;
    s.due = now() + s.backoff;
    s.backoff = std::min<int64_t>(s.backoff * 2, 120000000);
    ESP_LOGW(TAG, "%s state connection: %s", kSlotNames[s.lamp.index], ErrorStr(err));
}
void StateReader::onConnected(void *ctx, Messaging::ExchangeManager &mgr, const SessionHandle &session) {
    auto &s = *static_cast<StateReader *>(ctx);
    s.client.reset(new (std::nothrow) ReadClient(InteractionModelEngine::GetInstance(), &mgr, s.buffered,
                                                 ReadClient::InteractionType::Subscribe));
    if (!s.client) { onFailed(ctx, {}, CHIP_ERROR_NO_MEMORY); return; }
    const ClusterId clusters[] = {kLevelCluster, kLevelCluster, kLevelCluster, kColorCluster, kColorCluster,
                                  kColorCluster, kColorCluster, kColorCluster, kColorCluster, kColorCluster,
                                  kColorCluster, kColorCluster, kColorCluster, kOnOffCluster};
    const AttributeId attrs[] = {0, 2, 3, 0xfffc, 0x400a, 0x400b, 0x400c, 7, 0, 1, 3, 4, 8, 0};
    for (unsigned i = 0; i < s.paths.size(); ++i) s.paths[i] = AttributePathParams(s.lamp.endpoint, clusters[i], attrs[i]);
    ReadPrepareParams params(session);
    params.mpAttributePathParamsList = s.paths.data();
    params.mAttributePathParamsListSize = s.paths.size();
    params.mMinIntervalFloorSeconds = 0;
    params.mMaxIntervalCeilingSeconds = 60;
    params.mKeepSubscriptions = false;
    CHIP_ERROR err = s.client->SendRequest(params);
    if (err != CHIP_NO_ERROR) onFailed(ctx, {}, err);
}
void StateReader::OnAttributeData(const ConcreteDataAttributePath &path, TLV::TLVReader *reader, const StatusIB &status) {
    if (!reader || status.ToChipError() != CHIP_NO_ERROR || reader->GetType() == TLV::kTLVType_Null) return;
    Lamp &l = lamp;
    if (path.mClusterId == kOnOffCluster && path.mAttributeId == 0) {
        bool value;
        if (reader->Get(value) == CHIP_NO_ERROR) { l.on = value; l.haveOnOff = true; }
        return;
    }
    uint32_t value;
    if (reader->Get(value) != CHIP_NO_ERROR) return;
    if (path.mClusterId == kLevelCluster) {
        if (path.mAttributeId == 0 && value <= 254) { l.level = std::max<int>(1, value); l.haveLevel = true; }
        if (path.mAttributeId == 2 && value <= 254) l.minLevel = std::max<uint32_t>(1, value);
        if (path.mAttributeId == 3 && value >= 1 && value <= 254) l.maxLevel = value;
    } else if (path.mClusterId == kColorCluster) {
        switch (path.mAttributeId) {
        case 0xfffc: l.features = value; l.haveFeatures = true; break;
        case 0x400a: l.caps = value; l.haveCaps = true; break;
        case 0x400b: if (value > 0 && value <= 65535) l.minMired = value; break;
        case 0x400c: if (value > 0 && value <= 65535) l.maxMired = value; break;
        case 7: if (value > 0 && value <= 65535) l.mired = value; break;
        case 0: l.hue = std::min<uint32_t>(value, 254); break;
        case 1: l.sat = std::min<uint32_t>(value, 254); break;
        case 8: l.mode = std::min<uint32_t>(value, 2); break;
        default: break;
        }
    }
}
void StateReader::OnSubscriptionEstablished(SubscriptionId) {
    live = true;
    backoff = 15000000;
    ESP_LOGI(TAG, "%s state subscribed", kSlotNames[lamp.index]);
}
void StateReader::OnError(CHIP_ERROR err) {
    live = false;
    ESP_LOGW(TAG, "%s state subscription: %s", kSlotNames[lamp.index], ErrorStr(err));
}
void StateReader::tick() {
    if (done) { client.reset(); done = false; }
    if (busy || now() < due || lamp.endpoint == kInvalidEndpointId) return;
    busy = true;
    CHIP_ERROR err = controller().GetConnectedDevice(nodeFor(lamp.index), &connected, &failed);
    if (err != CHIP_NO_ERROR) onFailed(this, {}, err);
}

Lamp lampStore[kLamps] = {Lamp(0), Lamp(1), Lamp(2), Lamp(3), Lamp(4)};

struct Hold { uint8_t mask = 0; int direction = 0; int64_t until = 0, next = 0; };
Hold holds[kHoldSources];
unsigned paletteCursor[kHoldSources] = {1, 1, 1, 1};
struct Preset { const char *name; int kelvin, hue, sat; };
constexpr Preset palette[] = {
    {"warm 2200K", 2200, 0, 0}, {"warm 2700K", 2700, 0, 0}, {"neutral 4000K", 4000, 0, 0},
    {"cool 6500K", 6500, 0, 0}, {"red", 0, 0, 100}, {"green", 0, 120, 100},
    {"blue", 0, 240, 100}, {"purple", 0, 290, 100}, {"pink", 0, 330, 70},
};

void holdStep(Hold &h) {
    for (int i = 0; i < kLamps; ++i) {
        if (!(h.mask & (1u << i))) continue;
        Lamp &l = lampStore[i];
        if (l.endpoint == kInvalidEndpointId || l.sending || l.want.level) continue; // Keep targets stable.
        if (!l.reader.live || !l.haveLevel) continue;
        if (!l.effectiveOn() && h.direction < 0) continue;
        const int base = l.effectiveOn() ? l.effectiveLevel() : 0;
        const int target = std::clamp(base + (h.direction > 0 ? 32 : -32), l.minLevel, std::max(l.minLevel, l.maxLevel));
        if (target != base) l.requestLevel(target);
    }
}
} // namespace

void lamps_set_endpoint(int index, EndpointId ep) {
    if (!isLamp(index)) return;
    Lamp &l = lampStore[index];
    if (l.endpoint == ep) return;
    l.endpoint = ep;
    l.reader.reset();
    l.clearState();
}

void lamps_tick(bool canSend) {
    for (auto &h : holds) {
        if (!h.mask) continue;
        if (now() >= h.until) { h = Hold{}; continue; } // A lost release cannot dim forever.
        if (now() >= h.next) { h.next += 1000000; holdStep(h); }
    }
    for (auto &l : lampStore) {
        if (l.endpoint == kInvalidEndpointId) continue;
        l.reader.tick();
        if (!canSend || l.sending || inFlight >= kMaxInFlight || now() < l.due) continue;
        const Kind kind = l.next();
        if (kind != Kind::None) l.send(kind);
    }
}

bool lamps_busy() {
    for (auto &l : lampStore) if (l.sending) return true;
    return false;
}

void lamps_cancel() {
    for (auto &h : holds) h = Hold{};
    for (auto &l : lampStore) { l.want.on = l.want.level = l.want.color = false; }
}

void lamps_view(int index, LampView &v) {
    v = LampView{};
    if (!isLamp(index)) return;
    const Lamp &l = lampStore[index];
    v.paired = l.endpoint != kInvalidEndpointId;
    v.online = l.reader.live;
    v.on = l.effectiveOn();
    v.level = uint8_t(std::clamp((l.effectiveLevel() * 100 + 127) / 254, 1, 100));
    v.color = l.supportsColor();
    v.white = l.supportsWhite();
    v.kelvinMin = miredToKelvin(std::max(l.minMired, l.maxMired));
    v.kelvinMax = miredToKelvin(std::min(l.minMired, l.maxMired));
    v.pending = l.pending() || l.sending;
    if (l.want.color) {
        v.mode = l.want.white ? 2 : 0;
        v.kelvin = l.want.white ? uint16_t(l.want.kelvin) : miredToKelvin(l.mired);
        v.hue = l.want.white ? uint16_t(l.hue * 360 / 254) : uint16_t(((l.want.hueDeg % 360) + 360) % 360);
        v.sat = l.want.white ? uint8_t(l.sat * 100 / 254) : uint8_t(std::clamp(l.want.satPct, 0, 100));
    } else {
        v.mode = uint8_t(l.mode);
        v.kelvin = miredToKelvin(l.mired);
        v.hue = uint16_t(l.hue * 360 / 254);
        v.sat = uint8_t(l.sat * 100 / 254);
    }
}

bool lamps_any_on(uint8_t mask) {
    for (int i = 0; i < kLamps; ++i)
        if ((mask & (1u << i)) && lampStore[i].endpoint != kInvalidEndpointId && lampStore[i].effectiveOn()) return true;
    return false;
}

void lamps_apply(uint8_t mask, const LampTarget &t) {
    int on = t.on;
    if (t.toggle) on = lamps_any_on(mask) ? 0 : 1; // A group toggles as one.
    for (int i = 0; i < kLamps; ++i) {
        if (!(mask & (1u << i))) continue;
        Lamp &l = lampStore[i];
        if (l.endpoint == kInvalidEndpointId) continue;
        if (on == 0 || t.level == 0) { l.requestOn(false); continue; }
        if (t.kelvin > 0) l.requestWhite(t.kelvin);
        if (t.hue >= 0 || t.sat >= 0) {
            const int hue = t.hue >= 0 ? t.hue : l.want.color && !l.want.white ? l.want.hueDeg : l.hue * 360 / 254;
            const int sat = t.sat >= 0 ? t.sat : l.want.color && !l.want.white ? l.want.satPct : 100;
            l.requestColor(hue, sat);
        }
        if (t.level > 0) l.requestLevel((std::min(t.level, 100) * 254 + 50) / 100);
        else if (on == 1) l.requestOn(true);
    }
    for (auto &h : holds) h.mask &= ~mask; // Explicit commands end remote dimming.
}

void lamps_hold(uint8_t mask, int source, int direction, bool pressed) {
    if (source < 0 || source >= kHoldSources) return;
    Hold &h = holds[source];
    if (!pressed) { h = Hold{}; return; }
    h.mask = mask;
    h.direction = direction;
    h.until = now() + 15000000;
    h.next = now() + 1000000;
    holdStep(h);
}

void lamps_release(int source) {
    if (source >= 0 && source < kHoldSources) holds[source] = Hold{};
}

void lamps_cycle_color(uint8_t mask, int source, int direction) {
    if (source < 0 || source >= kHoldSources) return;
    bool anyColor = false, anyWhite = false;
    for (int i = 0; i < kLamps; ++i) {
        if (!(mask & (1u << i))) continue;
        anyColor |= lampStore[i].supportsColor();
        anyWhite |= lampStore[i].supportsWhite();
    }
    if (!anyColor && !anyWhite) return;
    unsigned &cursor = paletteCursor[source];
    for (unsigned n = 0; n < std::size(palette); ++n) {
        cursor = (cursor + std::size(palette) + (direction > 0 ? 1 : -1)) % std::size(palette);
        const Preset &p = palette[cursor];
        if (p.kelvin ? anyWhite : anyColor) break;
    }
    const Preset &p = palette[cursor];
    ESP_LOGI(TAG, "Colour preset: %s", p.name);
    LampTarget t;
    t.on = 1;
    if (p.kelvin) t.kelvin = p.kelvin;
    else { t.hue = p.hue; t.sat = p.sat; }
    lamps_apply(mask, t);
}

void lamps_status() {
    for (const auto &l : lampStore) {
        if (l.endpoint == kInvalidEndpointId) continue;
        ESP_LOGI(TAG, "%s live=%u on=%u level=%d range=%d..%d colour=0x%lx RGB=%u white=%u mired=%d..%d pending=%u",
                 kSlotNames[l.index], l.reader.live, l.on, l.level, l.minLevel, l.maxLevel,
                 (unsigned long)l.colorSupport(), l.supportsColor(), l.supportsWhite(), l.minMired, l.maxMired,
                 l.pending() || l.sending);
    }
}
