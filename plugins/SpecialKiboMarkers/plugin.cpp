#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/services/game_lifecycle.h"
#include "cabbird/sdk/services/unity_metadata.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>

namespace {
using namespace cabbird::sdk;
using namespace cabbird::plugins;
using Object = CabbirdIl2CppObjectV1;
using Method = CabbirdMethodInfoV1;
using Runtime = il2cpp::Context;

constexpr auto kManager = "Lens.Gameplay.Modules.Azur.WorldHud.SpecialMonsterHudManager";
constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
// Metadata identities: no game addresses or field offsets are embedded here.
constexpr std::array kFields{"m_MainScreenOuterDistanceSqr", "m_MainScreenHudDistanceSqr"};

constexpr float kMinimumDistance = 0.0f;
constexpr float kMaximumDistance = 10000.0f;
constexpr float kDefaultDistance = 1000.0f;

struct Settings {
    int enabled{1};
    float distanceMeters{kDefaultDistance};
    bool operator==(const Settings&) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Settings, enabled, distanceMeters)

Json Schema() {
    return ObjectSchema({
        {"enabled", ToggleSchema()},
        {"distanceMeters", NumberSchema(kMinimumDistance, kMaximumDistance)},
    });
}
bool Valid(const Settings& s) noexcept {
    return Toggle(s.enabled) && Range(s.distanceMeters, kMinimumDistance, kMaximumDistance);
}

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    Localizer text;
    ConfigStore config;
    const CabbirdCoreServiceV1* core{};
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdUnityMetadataServiceV1* metadata{};
    const CabbirdGameLifecycleServiceV1* lifecycle{};
    CabbirdGenerationHandleV1 window{}, cleanup{};
    Settings settings;
    std::atomic_bool enabled{true};
    std::atomic<float> distanceMeters{kDefaultDistance};
    std::atomic_bool refresh{false};
    std::atomic<std::uint32_t> reported{};
    const Method *getManager{}, *refreshMethod{};
    CabbirdIl2CppClassV1* managerClass{};
    std::array<std::uint32_t, kFields.size()> offsets{};
    bool bound{};
    std::uint32_t bindMisses_{};
    std::string bindDetail_;
    CabbirdIl2CppGCHandleV1 owner{};
    bool applied{};
    float appliedDistance{-1.0f};
    std::array<float, kFields.size()> original{};
    std::chrono::steady_clock::time_point nextUpdate{};
};

void LogOnce(Context& c, std::uint32_t bit, std::string_view key, std::string_view english) noexcept {
    if (!c.core || !c.core->log || (c.reported.fetch_or(bit) & bit)) return;
    try { c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(c.text.Text(key, english))); }
    catch (...) {}
}

const Method* ResolveMethod(Context& c, const Runtime& runtime, const char* type,
                            const char* ns, const char* cls, const char* name,
                            const char* result, bool isStatic) {
    CabbirdUnityMethodRequestV1 request{sizeof(request)};
    request.method_kind = isStatic ? CABBIRD_UNITY_METHOD_V1_STATIC : CABBIRD_UNITY_METHOD_V1_INSTANCE;
    request.module_name = StringView("GameAssembly.dll");
    request.type_name = StringView(type);
    request.method_name = StringView(name);
    request.return_type = StringView(result);
    CabbirdUnityMethodResultV1 resolved{sizeof(resolved)};
    const auto status = c.metadata->resolve_method(c.metadata->user, &request, &resolved);
    if (!Succeeded(status)) {
        c.bindDetail_ = std::string(type) + "." + name + " status=" + std::to_string(status.code);
        if (status.message.data && status.message.size) {
            c.bindDetail_ += " ";
            c.bindDetail_.append(status.message.data, status.message.size);
        }
        return nullptr;
    }
    return runtime.FindMethodBySignature(runtime.FindClassAnyImage(ns, cls), name, {});
}

bool Bind(Context& c, const Runtime& runtime) {
    if (c.bound) return true;
    c.bindDetail_.clear();
    for (std::size_t i{}; i < kFields.size(); ++i) {
        const CabbirdUnityFieldRequestV1 request{sizeof(request), sizeof(float),
            StringView(kManager), StringView(kFields[i]), StringView("System.Single")};
        CabbirdUnityFieldResultV1 result{sizeof(result)};
        const auto status = c.metadata->resolve_instance_field(c.metadata->user, &request, &result);
        if (!Succeeded(status)) {
            c.bindDetail_ = std::string(kManager) + "." + kFields[i] + " status=" + std::to_string(status.code);
            if (status.message.data && status.message.size) {
                c.bindDetail_ += " ";
                c.bindDetail_.append(status.message.data, status.message.size);
            }
            return false;
        }
        c.offsets[i] = result.offset;
    }
    c.getManager = ResolveMethod(c, runtime, kWorld, "Lens.Gameplay.Modules.Azur", "AzurWorld",
        "get_SpecialMonsterHudManager", kManager, true);
    c.refreshMethod = ResolveMethod(c, runtime, kManager, "Lens.Gameplay.Modules.Azur.WorldHud",
        "SpecialMonsterHudManager", "UpdateMainScreenTips", "System.Void", false);
    c.managerClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur.WorldHud", "SpecialMonsterHudManager");
    if (!c.managerClass && c.bindDetail_.empty()) c.bindDetail_ = "SpecialMonsterHudManager class missing";
    c.bound = c.getManager && c.refreshMethod && c.managerClass;
    return c.bound;
}

bool Read(Context& c, Object* object, std::uint32_t offset, float& value) {
    return Succeeded(c.core->read_memory(c.core->user, reinterpret_cast<std::uintptr_t>(object) + offset,
        {reinterpret_cast<std::uint8_t*>(&value), sizeof(value)}));
}

bool Write(Context& c, Object* object, std::uint32_t offset, const float& value) {
    return Succeeded(c.core->write_memory(c.core->user, reinterpret_cast<std::uintptr_t>(object) + offset,
        {reinterpret_cast<const std::uint8_t*>(&value), sizeof(value)}));
}

bool Refresh(Context& c, const Runtime& runtime, Object* manager) {
    Object* ignored{};
    return runtime.Invoke(c.refreshMethod, manager, nullptr, &ignored);
}

bool Restore(Context& c, const Runtime& runtime, Object* current) {
    if (!c.owner) return true;
    c.applied = false;
    c.appliedDistance = -1.0f;
    const auto& api = runtime.Functions();
    auto* owner = api.il2cpp_gchandle_get_target(c.owner);
    if (owner) {
        bool restored = true;
        for (std::size_t i{}; i < kFields.size(); ++i)
            restored = Write(c, owner, c.offsets[i], c.original[i]) && restored;
        if (!restored) return false;
        if (owner == current && !Refresh(c, runtime, owner)) return false;
    }
    api.il2cpp_gchandle_free(c.owner);
    c.owner = {};
    return true;
}

bool Apply(Context& c, const Runtime& runtime, Object* manager) {
    const auto& api = runtime.Functions();
    const float requested = c.distanceMeters.load();
    const bool sameOwner = c.owner && api.il2cpp_gchandle_get_target(c.owner) == manager;
    if (c.applied && sameOwner && c.appliedDistance == requested) return true;
    if (!sameOwner) {
        if (!Restore(c, runtime, manager)) return false;
        if (!manager) return true;
        if (!api.il2cpp_class_is_assignable_from(c.managerClass, api.il2cpp_object_get_class(manager))) return false;
        for (std::size_t i{}; i < kFields.size(); ++i)
            if (!Read(c, manager, c.offsets[i], c.original[i])) return false;
        c.owner = api.il2cpp_gchandle_new(manager, false);
        if (!c.owner) return false;
    }
    // 0 means unlimited; positive values bound the squared outer threshold to
    // prevent the native HUD from scanning the whole map every frame when unwanted.
    const float outerSqr = requested < 1.0f ? std::numeric_limits<float>::max() : requested * requested;
    const std::array<float, kFields.size()> targets{outerSqr, -1.0f};
    for (std::size_t i{}; i < kFields.size(); ++i) {
        if (!Write(c, manager, c.offsets[i], targets[i])) {
            static_cast<void>(Restore(c, runtime, manager));
            return false;
        }
    }
    if (Refresh(c, runtime, manager)) {
        c.applied = true;
        c.appliedDistance = requested;
        return true;
    }
    static_cast<void>(Restore(c, runtime, manager));
    return false;
}

CabbirdStatusV1 CABBIRD_CALL GameWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const Runtime runtime(*api);
        if (!Bind(c, runtime)) {
            if (++c.bindMisses_ >= 8U) {
                if (!(c.reported.fetch_or(1U) & 1U) && c.core && c.core->log) {
                    std::string detail(c.text.Text("log.binding",
                        "Special Kibo Markers: the game's marker metadata is unavailable or incompatible."));
                    if (!c.bindDetail_.empty()) detail += " (" + c.bindDetail_ + ")";
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
                }
            }
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        }
        c.bindMisses_ = 0;
        Object* manager{};
        if (!runtime.Invoke(c.getManager, nullptr, nullptr, &manager)) return Status(CABBIRD_STATUS_V1_FAILED);
        const bool ok = c.enabled.load() ? Apply(c, runtime, manager) : Restore(c, runtime, manager);
        if (!ok) LogOnce(c, 2U, "log.apply", "Special Kibo Markers: the native marker range could not be updated.");
        return ok ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Cleanup(void* user) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        c.enabled.store(false);
        if (!c.owner) return Ok();
        const auto status = c.il2cpp->with_runtime(c.il2cpp->user, GameWork, &c);
        if (!Succeeded(status))
            LogOnce(c, 4U, "log.restore", "Special Kibo Markers: the original native marker range could not be restored.");
        return status;
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

void CABBIRD_CALL Update(void* user, double) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        if (c.refresh.exchange(false)) c.nextUpdate = {};
        if (!c.enabled.load()) {
            if (!c.owner) return;
            static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, GameWork, &c));
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now < c.nextUpdate) return;
        c.nextUpdate = now + std::chrono::milliseconds(250);
        static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, GameWork, &c));
    } catch (...) {}
}

void DrawContent(Context& c) {
    const auto* ui = c.ui;
    auto& s = c.settings;
    ui->checkbox(ui->user, StringView(c.text.Text("settings.enabled", "Enable special Kibo markers")), &s.enabled);
    ui->slider_float(ui->user, StringView(c.text.Text("settings.distance", "Marker range (m, 0 = unlimited)")),
        &s.distanceMeters, kMinimumDistance, kMaximumDistance);
    if (ui->button(ui->user, StringView(c.text.Text("settings.reset", "Reset to default")), 0.0f, 0.0f)) {
        s.enabled = 1;
        s.distanceMeters = kDefaultDistance;
    }
}

void CABBIRD_CALL Draw(void* user, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        std::int32_t visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct EndWindow { Context& c; ~EndWindow() { static_cast<void>(c.windows->end(c.windows->user, c.window)); } } end{c};
        if (!visible) return;
        const auto before = c.settings;
        DrawContent(c);
        if (c.settings != before && Valid(c.settings)) {
            c.enabled.store(c.settings.enabled != 0);
            c.distanceMeters.store(c.settings.distanceMeters);
            c.refresh.store(true);
            if (!c.config.Queue(Json(c.settings)))
                LogOnce(c, 8U, "log.save_failed", "Special Kibo Markers: settings could not be queued for saving.");
        }
    } catch (...) {
        auto& c = *static_cast<Context*>(user);
        LogOnce(c, 16U, "log.draw_failed", "Special Kibo Markers: window update failed.");
    }
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->il2cpp = Query<CabbirdIl2CppServiceV1>(host, CABBIRD_IL2CPP_SERVICE_V1_ID);
        c->metadata = Query<CabbirdUnityMetadataServiceV1>(host, CABBIRD_UNITY_METADATA_SERVICE_V1_ID);
        c->lifecycle = Query<CabbirdGameLifecycleServiceV1>(host, CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID);
        if (!c->core || !c->core->log || !c->core->read_memory || !c->core->write_memory ||
            !c->ui || !c->ui->checkbox || !c->ui->slider_float || !c->ui->button ||
            !c->windows || !c->windows->register_window || !c->windows->release_window ||
            !c->windows->state || !c->windows->begin || !c->windows->end ||
            !c->il2cpp || !c->il2cpp->with_runtime ||
            !c->metadata || !c->metadata->resolve_method || !c->metadata->resolve_instance_field ||
            !c->lifecycle || !c->lifecycle->register_stop_cleanup || !c->lifecycle->unregister_stop_cleanup)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        const auto configStatus = c->config.Bind(host, "special-kibo-markers-settings", Schema());
        if (!Succeeded(configStatus)) return configStatus;
        try {
            if (const auto json = c->config.Read()) {
                const auto loaded = json->get<Settings>();
                if (Valid(loaded)) c->settings = loaded;
            }
        } catch (...) {}
        c->enabled.store(c->settings.enabled != 0);
        c->distanceMeters.store(c->settings.distanceMeters);
        const auto status = c->lifecycle->register_stop_cleanup(c->lifecycle->user, Cleanup, c.get(), &c->cleanup);
        if (!Succeeded(status)) return status;
        *output = c.release();
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* user) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        const auto title = c.text.Text("window.title", "Special Kibo Markers");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("special-kibo-markers");
        spec.title = StringView(title);
        spec.initial_width = 380;
        spec.initial_height = 170;
        spec.minimum_width = 100;
        spec.minimum_height = 100;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 1;
        return c.windows->register_window(c.windows->user, &spec, &c.window);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* user, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        c.enabled.store(false);
        auto result = c.config.Stop() ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            if (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) c.window = {};
            else if (Succeeded(result)) result = status;
        }
        if (c.owner) return Status(CABBIRD_STATUS_V1_FAILED);
        if (c.cleanup.id) {
            const auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.cleanup);
            if (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) c.cleanup = {};
            else if (Succeeded(result)) result = status;
        }
        return result;
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

void CABBIRD_CALL Unload(void* user) noexcept { try { delete static_cast<Context*>(user); } catch (...) {} }
} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor) || descriptor->api_major != CABBIRD_PLUGIN_API_V1_MAJOR)
        return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    descriptor->id = StringView("cabbird.special-kibo-markers");
    descriptor->name = StringView("Special Kibo Markers");
    descriptor->author = StringView("Cabbird");
    descriptor->version = StringView("1.1.0");
    descriptor->on_load = Load;
    descriptor->on_start = Start;
    descriptor->on_stop = Stop;
    descriptor->on_unload = Unload;
    descriptor->on_update = Update;
    descriptor->on_draw = Draw;
    return Ok();
}
