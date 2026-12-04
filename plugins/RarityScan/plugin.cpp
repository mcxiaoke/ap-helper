#include "cabbird/plugin_support/spatial.hpp"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/services/core.h"
#include "cabbird/sdk/services/platform.h"
#include "cabbird/sdk/services/plugin_state.h"
#include "cabbird/sdk/services/ui.h"
#include "cabbird/sdk/services/unity.h"
#include "cabbird/sdk/services/unity_metadata.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace {
using namespace cabbird::sdk;
using namespace cabbird::plugins;
using Runtime = il2cpp::Context;
using Object = CabbirdIl2CppObjectV1;
using Class = CabbirdIl2CppClassV1;
using Method = CabbirdMethodInfoV1;
using Field = CabbirdFieldInfoV1;
using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct Vector3 { float x{}, y{}, z{}; };

constexpr auto kConfig = "settings";
constexpr auto kAppearanceType = "Lens.Gameplay.Modules.BigWorld.EnemyGroupCustomAppearanceData";
constexpr std::int32_t kRarityCount = 6;
constexpr std::uint32_t kWholeMapFrameBudget = 200;

constexpr auto kWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
constexpr auto kScene = "Azur.Gameplay.World.Service.SceneService";
constexpr auto kMapService = "Azur.Gameplay.World.Service.Map.MapService";
constexpr auto kLocalMap = "Azur.Gameplay.World.Service.Map.LocalMap";
constexpr auto kServerMap = "Azur.Gameplay.World.Service.Map.ServerMap";
constexpr auto kMapManager = "Azur.Gameplay.World.WorldMapMgr";
constexpr auto kObjectType = "Lens.Gameplay.Modules.Azur.EWorldObjectType";
constexpr auto kLangString = "Lens.Gameplay.Modules.BigWorld.Config.LangString";
constexpr auto kList = "System.Collections.Generic.List<System.Int32>";

inline const char* const kKindCandidates[] = {
    "FixedEnemies", "RandomEnemies", "ChestEnemies", "Npc", "NpcKiBo",
};

enum class Call : std::size_t {
    World, WorldId, Scene, MapManager, Prepared, Objects, Position, Completion,
    MapRow, MapPosition, MapExpandId, LangValue, ServerData, Count
};

struct Shape {
    const char* namespaze;
    const char* klass;
    const char* method;
    const char* result;
    bool isStatic{};
    std::initializer_list<const char*> parameters;
};

inline const Shape kShapes[] = {
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_Instance", kWorld, true, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_CurWorldId", "System.Int32", false, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_service", kScene, true, {}},
    {"Lens.Gameplay.Modules.Azur", "AzurWorld", "get_WorldMapMgr", kMapManager, true, {}},
    {"Azur.Gameplay.World.Service.Map", "MapService", "get_IsScenePrepared", "System.Boolean", false, {}},
    {"Azur.Gameplay.World.Service.Map", "LocalMap", "GetObjectsIdByType", kList, false, {kObjectType}},
    {"Azur.Gameplay.World", "WorldMapMgr", "GetWorldMapCreatePos", "System.Boolean", false, {"System.Int32", "UnityEngine.Vector3&"}},
    {"Azur.Gameplay.World.Service.Map", "ServerMap", "GetObjectServerCompleteState", "Azur.Gameplay.World.Service.Map.EObjectServerCompleteState", false, {"System.Int32"}},
    {"Azur.Gameplay.Table", "TDWorldmapTable", "GetData", "Azur.Gameplay.Table.TDWorldmap", true, {"System.Int32", "System.Int32"}},
    {"Azur.Gameplay.Table", "TDWorldmap", "get_Position", "UnityEngine.Vector3", false, {}},
    {"Azur.Gameplay.Table", "TDWorldmap", "get_expandId", "System.Int32", false, {}},
    {"Lens.Gameplay.Modules.BigWorld.Config", "LangString", "get_value", "System.String", false, {}},
    {"Azur.Gameplay.World.Service.Map", "MapService", "GetServerData",
        "Azur.Gameplay.World.Service.Map.ObjectServerData", false, {"System.Int32"}},
};
static_assert(std::size(kShapes) == static_cast<std::size_t>(Call::Count));

// ---------------------------------------------------------------------------
// IL2CPP helpers
// ---------------------------------------------------------------------------

inline bool Invoke(const Runtime& runtime, const Method* method, Object* object, void** args, Object*& result) {
    return method && runtime.Invoke(method, object, args, &result);
}

template <class T>
bool Value(const Runtime& runtime, const Method* method, Object* object, void** args, T& value) {
    Object* result{};
    if (!Invoke(runtime, method, object, args, result) || !result) return false;
    const auto* storage = runtime.Functions().il2cpp_object_unbox(result);
    if (!storage) return false;
    std::memcpy(&value, storage, sizeof(value));
    return true;
}

inline const Method* Member(const Runtime& runtime, Object* object, const char* name,
    std::initializer_list<const char*> parameters, std::string_view result = {}) {
    if (!object) return nullptr;
    const auto* method = runtime.FindMethodBySignature(runtime.Functions().il2cpp_object_get_class(object), name, parameters);
    if (!method) return nullptr;
    if (!result.empty() && runtime.TypeName(runtime.Functions().il2cpp_method_get_return_type(method)) != result) return nullptr;
    std::uint32_t implementation{};
    return (runtime.Functions().il2cpp_method_get_flags(method, &implementation) & 0x10u) == 0 ? method : nullptr;
}

inline bool StructInvoke(const Runtime& runtime, const Method* method, Object* boxed, Object*& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Invoke(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

template <class T>
bool StructValue(const Runtime& runtime, const Method* method, Object* boxed, T& output) {
    auto* receiver = boxed ? runtime.Functions().il2cpp_object_unbox(boxed) : nullptr;
    return receiver && Value(runtime, method, reinterpret_cast<Object*>(receiver), nullptr, output);
}

class Root final {
public:
    Root(const Runtime& runtime, Object* object)
        : api_(runtime.Functions()), handle_(object ? api_.il2cpp_gchandle_new(object, false) : nullptr) {}
    ~Root() { if (handle_) api_.il2cpp_gchandle_free(handle_); }
    Root(const Root&) = delete;
    Root& operator=(const Root&) = delete;
    Root(Root&& other) noexcept : api_(other.api_), handle_(other.handle_) { other.handle_ = nullptr; }
    Root& operator=(Root&&) = delete;
    Object* get() const { return handle_ ? api_.il2cpp_gchandle_get_target(handle_) : nullptr; }
private:
    const CabbirdIl2CppApiV1& api_;
    CabbirdIl2CppGCHandleV1 handle_{};
};

// Reads key/value from boxed KeyValuePair<KeyT, Object*>. Never unbox before il2cpp_field_get_value.
template <class KeyT, class Fn>
bool ForEachDictionary(const Runtime& runtime, Object* dictionary, Fn&& visit) {
    if (!dictionary) return false;
    const auto* enumerator = Member(runtime, dictionary, "GetEnumerator", {});
    if (!enumerator) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, enumerator, dictionary, nullptr, enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {});
    if (!moveNext || !current) return false;
    const auto& api = runtime.Functions();
    for (std::uint32_t guard = 0; guard < 200000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        auto* pairClass = const_cast<Class*>(api.il2cpp_object_get_class(pair));
        auto* keyField = pairClass ? runtime.FindField(pairClass, "key") : nullptr;
        auto* valueField = pairClass ? runtime.FindField(pairClass, "value") : nullptr;
        if (!keyField || !valueField) break;
        if ((api.il2cpp_field_get_flags(keyField) & 0x10u) || (api.il2cpp_field_get_flags(valueField) & 0x10u)) break;
        KeyT key{};
        Object* value{};
        api.il2cpp_field_get_value(pair, keyField, &key);
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(key, value)) break;
    }
    return true;
}

template <class Fn>
bool ForEachDictionaryValues(const Runtime& runtime, Object* dictionary, Fn&& visit) {
    if (!dictionary) return false;
    const auto* enumerator = Member(runtime, dictionary, "GetEnumerator", {});
    if (!enumerator) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, enumerator, dictionary, nullptr, enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {});
    if (!moveNext || !current) return false;
    const auto& api = runtime.Functions();
    for (std::uint32_t guard = 0; guard < 200000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        auto* pairClass = const_cast<Class*>(api.il2cpp_object_get_class(pair));
        auto* valueField = pairClass ? runtime.FindField(pairClass, "value") : nullptr;
        if (!valueField || (api.il2cpp_field_get_flags(valueField) & 0x10u) != 0) break;
        Object* value{};
        api.il2cpp_field_get_value(pair, valueField, &value);
        if (!visit(value)) break;
    }
    return true;
}

template <class T>
bool ReadInstanceField(const Runtime& runtime, Object* obj, Class* klass, const char* name,
                       std::string_view expectedType, T& out) {
    if (!obj || !klass) return false;
    const auto& api = runtime.Functions();
    auto* field = runtime.FindField(klass, name);
    if (!field || (api.il2cpp_field_get_flags(field) & 0x10u) != 0) return false;
    if (!expectedType.empty() && runtime.TypeName(api.il2cpp_field_get_type(field)) != expectedType) return false;
    api.il2cpp_field_get_value(obj, field, &out);
    return true;
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------

struct Settings {
    std::uint32_t page{};
    int allCategories{1};
    std::vector<std::int32_t> categories;
    int showTaken{0};
    int currentMapOnly{1};
    int showMarkers{1};
    int allowTeleport{0};
    int onlyUncaughtRarity{0};
    int hideFullProgress{0};
    int preferUnowned{0};
    std::string nameFilter;
    bool operator==(const Settings&) const = default;
};

void to_json(Json& j, const Settings& s) {
    j = {
        {"page", s.page},
        {"allCategories", s.allCategories},
        {"categories", s.categories},
        {"showTaken", s.showTaken},
        {"currentMapOnly", s.currentMapOnly},
        {"showMarkers", s.showMarkers},
        {"allowTeleport", s.allowTeleport},
        {"onlyUncaughtRarity", s.onlyUncaughtRarity},
        {"hideFullProgress", s.hideFullProgress},
        {"preferUnowned", s.preferUnowned},
        {"nameFilter", s.nameFilter},
    };
}

void from_json(const Json& j, Settings& s) {
    s.page = j.value("page", 0u);
    s.showTaken = j.value("showTaken", 0);
    s.currentMapOnly = j.value("currentMapOnly", 1);
    s.showMarkers = j.value("showMarkers", 1);
    s.allowTeleport = j.value("allowTeleport", 0);
    s.onlyUncaughtRarity = j.value("onlyUncaughtRarity", 0);
    s.hideFullProgress = j.value("hideFullProgress", 0);
    s.preferUnowned = j.value("preferUnowned", 0);
    s.nameFilter = j.value("nameFilter", std::string());
    s.categories.clear();
    if (const auto found = j.find("categories"); found != j.end() && found->is_array()) {
        for (const auto& id : *found) {
            if (id.is_number_integer()) {
                const auto value = id.get<std::int32_t>();
                if (value >= 0 && value < kRarityCount) s.categories.push_back(value);
            }
        }
    }
    if (const auto allIt = j.find("allCategories"); allIt != j.end() && allIt->is_number_integer()) {
        s.allCategories = allIt->get<int>();
    } else {
        s.allCategories = s.categories.empty() ? 1 : 0;
    }
}

Json SettingsSchema() {
    return {
        {"type", "object"},
        {"additionalProperties", true},
        {"properties", {
            {"page", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1000000}}},
            {"allCategories", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"categories", {{"type", "array"}, {"items", {{"type", "integer"}, {"minimum", 0}, {"maximum", 5}}}, {"maxItems", 16}}},
            {"showTaken", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"currentMapOnly", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"showMarkers", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"allowTeleport", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"onlyUncaughtRarity", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"hideFullProgress", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"preferUnowned", {{"type", "integer"}, {"minimum", 0}, {"maximum", 1}}},
            {"nameFilter", {{"type", "string"}, {"maxLength", 128}}},
        }},
    };
}

bool Valid(const Settings& s) {
    return s.page <= 1000000 &&
        Toggle(s.allCategories) &&
        s.categories.size() <= 16 &&
        Toggle(s.showTaken) &&
        Toggle(s.currentMapOnly) &&
        Toggle(s.showMarkers) &&
        Toggle(s.allowTeleport) &&
        Toggle(s.onlyUncaughtRarity) &&
        Toggle(s.hideFullProgress) &&
        Toggle(s.preferUnowned) &&
        s.nameFilter.size() <= 128;
}

// ---------------------------------------------------------------------------
// Pinyin search (thread-safe, no function-local static init)
// ---------------------------------------------------------------------------

struct PinyinEntry {
    const char* hanzi;
    char initial;
    const char* full;
};

inline const PinyinEntry kPinyin[] = {
    {"拉", 'l', "la"},  // i18n-data
    {"加", 'j', "jia"},  // i18n-data
    {"野", 'y', "ye"},  // i18n-data
    {"猪", 'z', "zhu"},  // i18n-data
    {"红", 'h', "hong"},  // i18n-data
    {"宝", 'b', "bao"},  // i18n-data
    {"虫", 'c', "chong"},  // i18n-data
    {"小", 'x', "xiao"},  // i18n-data
    {"雪", 'x', "xue"},  // i18n-data
    {"狼", 'l', "lang"},  // i18n-data
    {"蝎", 'x', "xie"},  // i18n-data
    {"螯", 'a', "ao"},  // i18n-data
    {"暴", 'b', "bao"},  // i18n-data
    {"徒", 't', "tu"},  // i18n-data
    {"兔", 't', "tu"},  // i18n-data
    {"耳", 'e', "er"},  // i18n-data
    {"鳐", 'y', "yao"},  // i18n-data
    {"风", 'f', "feng"},  // i18n-data
    {"剪", 'j', "jian"},  // i18n-data
    {"鹰", 'y', "ying"},  // i18n-data
    {"谜", 'm', "mi"},  // i18n-data
    {"蔓", 'm', "man"},  // i18n-data
    {"灵", 'l', "ling"},  // i18n-data
    {"偶", 'o', "ou"},  // i18n-data
    {"滚", 'g', "gun"},  // i18n-data
    {"地", 'd', "di"},  // i18n-data
    {"犰", 'q', "qiu"},  // i18n-data
    {"焰", 'y', "yan"},  // i18n-data
    {"翎", 'l', "ling"},  // i18n-data
    {"龙", 'l', "long"},  // i18n-data
    {"厄", 'e', "e"},  // i18n-data
    {"卒", 'z', "zu"},  // i18n-data
    {"杜", 'd', "du"},  // i18n-data
    {"嘟", 'd', "du"},  // i18n-data
    {"噜", 'l', "lu"},  // i18n-data
    {"尾", 'w', "wei"},  // i18n-data
    {"火", 'h', "huo"},  // i18n-data
    {"羊", 'y', "yang"},  // i18n-data
    {"冰", 'b', "bing"},  // i18n-data
    {"迅", 'x', "xun"},  // i18n-data
    {"黯", 'a', "an"},  // i18n-data
    {"铁", 't', "tie"},  // i18n-data
    {"球", 'q', "qiu"},  // i18n-data
    {"蜥", 'x', "xi"},  // i18n-data
    {"三", 's', "san"},  // i18n-data
    {"角", 'j', "jiao"},  // i18n-data
    {"斗", 'd', "dou"},  // i18n-data
    {"秋", 'q', "qiu"},  // i18n-data
    {"日", 'r', "ri"},  // i18n-data
    {"守", 's', "shou"},  // i18n-data
    {"望", 'w', "wang"},  // i18n-data
    {"者", 'z', "zhe"},  // i18n-data
    {"岩", 'y', "yan"},  // i18n-data
    {"甲", 'j', "jia"},  // i18n-data
    {"雷", 'l', "lei"},  // i18n-data
    {"冠", 'g', "guan"},  // i18n-data
    {"牦", 'm', "mao"},  // i18n-data
    {"电", 'd', "dian"},  // i18n-data
    {"音", 'y', "yin"},  // i18n-data
    {"花", 'h', "hua"},  // i18n-data
    {"嘻", 'x', "xi"},  // i18n-data
    {"哈", 'h', "ha"},  // i18n-data
    {"蝠", 'f', "fu"},  // i18n-data
    {"目", 'm', "mu"},  // i18n-data
    {"绒", 'r', "rong"},  // i18n-data
    {"森", 's', "sen"},  // i18n-data
    {"境", 'j', "jing"},  // i18n-data
    {"鹿", 'l', "lu"},  // i18n-data
    {"钻", 'z', "zuan"},  // i18n-data
    {"山", 's', "shan"},  // i18n-data
    {"环", 'h', "huan"},  // i18n-data
    {"猴", 'h', "hou"},  // i18n-data
    {"岚", 'l', "lan"},  // i18n-data
    {"暮", 'm', "mu"},  // i18n-data
    {"鸮", 'x', "xiao"},  // i18n-data
    {"浮", 'f', "fu"},  // i18n-data
    {"蝶", 'd', "die"},  // i18n-data
    {"爪", 'z', "zhua"},  // i18n-data
    {"掠", 'l', "lue"},  // i18n-data
    {"夺", 'd', "duo"},  // i18n-data
    {"烈", 'l', "lie"},  // i18n-data
    {"豹", 'b', "bao"},  // i18n-data
    {"心", 'x', "xin"},  // i18n-data
    {"布", 'b', "bu"},  // i18n-data
    {"里", 'l', "li"},  // i18n-data
    {"尼", 'n', "ni"},  // i18n-data
    {"炎", 'y', "yan"},  // i18n-data
    {"鬃", 'z', "zong"},  // i18n-data
    {"霸", 'b', "ba"},  // i18n-data
    {"主", 'z', "zhu"},  // i18n-data
    {"柯", 'k', "ke"},  // i18n-data
    {"瑞", 'r', "rui"},  // i18n-data
    {"夏", 'x', "xia"},  // i18n-data
    {"阿", 'a', "a"},  // i18n-data
    {"玛", 'm', "ma"},  // i18n-data
    {"尔", 'e', "er"},  // i18n-data
    {"蒂", 'd', "di"},  // i18n-data
    {"亚", 'y', "ya"},  // i18n-data
    {"蓝", 'l', "lan"},  // i18n-data
    {"羽", 'y', "yu"},  // i18n-data
    {"西", 'x', "xi"},  // i18n-data
    {"格", 'g', "ge"},  // i18n-data
    {"晶", 'j', "jing"},  // i18n-data
    {"刺", 'c', "ci"},  // i18n-data
    {"面", 'm', "mian"},  // i18n-data
    {"悍", 'h', "han"},  // i18n-data
    {"猎", 'l', "lie"},  // i18n-data
    {"燃", 'r', "ran"},  // i18n-data
    {"狂", 'k', "kuang"},  // i18n-data
    {"鲨", 's', "sha"},  // i18n-data
    {"利", 'l', "li"},  // i18n-data
    {"牙", 'y', "ya"},  // i18n-data
    {"虎", 'h', "hu"},  // i18n-data
    {"暗", 'a', "an"},  // i18n-data
    {"夜", 'y', "ye"},  // i18n-data
    {"彩", 'c', "cai"},  // i18n-data
    {"巨", 'j', "ju"},  // i18n-data
    {"凶", 'x', "xiong"},  // i18n-data
    {"鸟", 'n', "niao"},  // i18n-data
    {"星", 'x', "xing"},  // i18n-data
    {"云", 'y', "yun"},  // i18n-data
    {"伊", 'y', "yi"},  // i18n-data
    {"欧", 'o', "ou"},  // i18n-data
    {"宫", 'g', "gong"},  // i18n-data
    {"护", 'h', "hu"},  // i18n-data
    {"哨", 's', "shao"},  // i18n-data
    {"卫", 'w', "wei"},  // i18n-data
    {"怯", 'q', "qie"},  // i18n-data
    {"影", 'y', "ying"},  // i18n-data
    {"之", 'z', "zhi"},  // i18n-data
    {"翼", 'y', "yi"},  // i18n-data
    {"雀", 'q', "que"},  // i18n-data
    {"菇", 'g', "gu"},  // i18n-data
    {"菜", 'c', "cai"},  // i18n-data
    {"鸡", 'j', "ji"},  // i18n-data
    {"黄", 'h', "huang"},  // i18n-data
    {"比", 'b', "bi"},  // i18n-data
    {"蛙", 'w', "wa"},  // i18n-data
    {"萤", 'y', "ying"},  // i18n-data
    {"木", 'm', "mu"},  // i18n-data
    {"苞", 'b', "bao"},  // i18n-data
    {"松", 's', "song"},  // i18n-data
    {"士", 's', "shi"},  // i18n-data
    {"胆", 'd', "dan"},  // i18n-data
    {"的", 'd', "de"},  // i18n-data
    {"赤", 'c', "chi"},  // i18n-data
    {"团", 't', "tuan"},  // i18n-data
    {"成", 'c', "cheng"},  // i18n-data
    {"员", 'y', "yuan"},  // i18n-data
    {"埃", 'a', "ai"},  // i18n-data
    {"奇", 'q', "qi"},  // i18n-data
    {"奥", 'a', "ao"},  // i18n-data
    {"源", 'y', "yuan"},  // i18n-data
    {"千", 'q', "qian"},  // i18n-data
    {"代", 'd', "dai"},  // i18n-data
    {"水", 's', "shui"},  // i18n-data
    {"乐", 'l', "le"},  // i18n-data
    {"辣", 'l', "la"},  // i18n-data
    {"落", 'l', "luo"},  // i18n-data
    {"猫", 'm', "mao"},  // i18n-data
    {"苗", 'm', "miao"},  // i18n-data
    {"伶", 'l', "ling"},  // i18n-data
    {"多", 'd', "duo"},  // i18n-data
    {"朵", 'd', "duo"},  // i18n-data
    {"黑", 'h', "hei"},  // i18n-data
    {"白", 'b', "bai"},  // i18n-data
    {"飞", 'f', "fei"},  // i18n-data
    {"仔", 'z', "zai"},  // i18n-data
    {"耶", 'y', "ye"},  // i18n-data
    {"罗", 'l', "luo"},  // i18n-data
    {"达", 'd', "da"},  // i18n-data
    {"古", 'g', "gu"},  // i18n-data
    {"力", 'l', "li"},  // i18n-data
    {"穿", 'c', "chuan"},  // i18n-data
    {"柔", 'r', "rou"},  // i18n-data
    {"旋", 'x', "xuan"},  // i18n-data
    {"驮", 't', "tuo"},  // i18n-data
    {"蒜", 's', "suan"},  // i18n-data
    {"叶", 'y', "ye"},  // i18n-data
    {"驼", 't', "tuo"},  // i18n-data
    {"充", 'c', "chong"},  // i18n-data
    {"满", 'm', "man"},  // i18n-data
    {"怨", 'y', "yuan"},  // i18n-data
    {"气", 'q', "qi"},  // i18n-data
    {"爆", 'b', "bao"},  // i18n-data
    {"鼠", 's', "shu"},  // i18n-data
    {"笑", 'x', "xiao"},  // i18n-data
    {"汐", 'x', "xi"},  // i18n-data
    {"粒", 'l', "li"},  // i18n-data
    {"扎", 'z', "zha"},  // i18n-data
    {"德", 'd', "de"},  // i18n-data
    {"熔", 'r', "rong"},  // i18n-data
    {"雾", 'w', "wu"},  // i18n-data
    {"进", 'j', "jin"},  // i18n-data
    {"化", 'h', "hua"},  // i18n-data
    {"教", 'j', "jiao"},  // i18n-data
    {"派", 'p', "pai"},  // i18n-data
    {"女", 'n', "nv"},  // i18n-data
    {"祭", 'j', "ji"},  // i18n-data
    {"司", 's', "si"},  // i18n-data
    {"幻", 'h', "huan"},  // i18n-data
    {"断", 'd', "duan"},  // i18n-data
    {"兽", 's', "shou"},  // i18n-data
    {"粘", 'z', "zhan"},  // i18n-data
    {"盾", 'd', "dun"},  // i18n-data
    {"帕", 'p', "pa"},  // i18n-data
    {"莫", 'm', "mo"},  // i18n-data
    {"啵", 'b', "bo"},  // i18n-data
    {"丁", 'd', "ding"},  // i18n-data
    {"信", 'x', "xin"},  // i18n-data
    {"茸", 'r', "rong"},  // i18n-data
    {"摩", 'm', "mo"},  // i18n-data
    {"空", 'k', "kong"},  // i18n-data
    {"呼", 'h', "hu"},  // i18n-data
    {"姆", 'm', "mu"},  // i18n-data
    {"林", 'l', "lin"},  // i18n-data
    {"蓬", 'p', "peng"},  // i18n-data
    {"闪", 's', "shan"},  // i18n-data
    {"喵", 'm', "miao"},  // i18n-data
    {"棕", 'z', "zong"},  // i18n-data
    {"灼", 'z', "zhuo"},  // i18n-data
    {"兜", 'd', "dou"},  // i18n-data
    {"长", 'c', "chang"},  // i18n-data
    {"啾", 'j', "jiu"},  // i18n-data
    {"椒", 'j', "jiao"},  // i18n-data
    {"勇", 'y', "yong"},  // i18n-data
    {"重", 'z', "zhong"},  // i18n-data
    {"蹄", 't', "ti"},  // i18n-data
    {"鲁", 'l', "lu"},  // i18n-data
    {"覆", 'f', "fu"},  // i18n-data
    {"噼", 'p', "pi"},  // i18n-data
    {"啪", 'p', "pa"},  // i18n-data
    {"普", 'p', "pu"},  // i18n-data
    {"隆", 'l', "long"},  // i18n-data
    {"磐", 'p', "pan"},  // i18n-data
    {"库", 'k', "ku"},  // i18n-data
    {"克", 'k', "ke"},  // i18n-data
    {"跳", 't', "tiao"},  // i18n-data
    {"稻", 'd', "dao"},  // i18n-data
    {"草", 'c', "cao"},  // i18n-data
    {"人", 'r', "ren"},  // i18n-data
    {"芽", 'y', "ya"},  // i18n-data
    {"狐", 'h', "hu"},  // i18n-data
    {"咩", 'm', "mie"},  // i18n-data
    {"嗷", 'a', "ao"},  // i18n-data
    {"大", 'd', "da"},  // i18n-data
    {"王", 'w', "wang"},  // i18n-data
    {"咚", 'd', "dong"},  // i18n-data
    {"猛", 'm', "meng"},  // i18n-data
    {"尖", 'j', "jian"},  // i18n-data
    {"稚", 'z', "zhi"},  // i18n-data
    {"迷", 'm', "mi"},  // i18n-data
};

const PinyinEntry* FindPinyin(std::string_view ch) noexcept {
    for (const auto& entry : kPinyin) {
        if (ch == entry.hanzi) return &entry;
    }
    return nullptr;
}

std::string LowerAscii(std::string_view text) {
    std::string out(text);
    for (char& ch : out) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return out;
}

bool PinyinOf(std::string_view name, std::string& full, std::string& initials) {
    bool found = false;
    for (std::size_t index = 0; index < name.size();) {
        const auto byte = static_cast<unsigned char>(name[index]);
        std::size_t length = 1;
        if ((byte & 0xE0u) == 0xC0u) length = 2;
        else if ((byte & 0xF0u) == 0xE0u) length = 3;
        else if ((byte & 0xF8u) == 0xF0u) length = 4;
        if (index + length > name.size()) break;
        const auto piece = name.substr(index, length);
        if (const auto* entry = FindPinyin(piece)) {
            found = true;
            full += entry->full;
            initials += entry->initial;
        } else {
            const auto lowered = LowerAscii(piece);
            full += lowered;
            initials += lowered;
        }
        index += length;
    }
    return found;
}

bool IsLatinSearch(std::string_view filter) {
    if (filter.empty()) return false;
    for (const auto character : filter) {
        const bool letter = (character >= 'a' && character <= 'z') ||
            (character >= 'A' && character <= 'Z');
        if (!letter) return false;
    }
    return true;
}

bool NameMatches(std::string_view filter, std::string_view name) {
    if (filter.empty()) return true;
    if (name.empty()) return false;
    if (name.find(filter) != std::string_view::npos) return true;
    const auto loweredFilter = LowerAscii(filter);
    if (LowerAscii(name).find(loweredFilter) != std::string_view::npos) return true;
    if (!IsLatinSearch(filter)) return false;
    std::string full, initials;
    if (!PinyinOf(name, full, initials)) return false;
    return full.find(loweredFilter) != std::string::npos ||
        initials.find(loweredFilter) != std::string::npos;
}

bool RarityEnabled(const Settings& settings, std::int32_t rarity) {
    if (settings.allCategories) return true;
    return std::find(settings.categories.begin(), settings.categories.end(), rarity) != settings.categories.end();
}

// ---------------------------------------------------------------------------
// Data models
// ---------------------------------------------------------------------------

std::uint8_t ExactRarityBit(std::int32_t specialType) {
    return (specialType >= 1 && specialType <= 5)
        ? static_cast<std::uint8_t>(1u << specialType)
        : std::uint8_t{};
}

struct Target {
    std::int32_t mapId{};
    std::int32_t objectId{};
    std::int32_t petId{};
    std::int32_t groupId{};
    std::int32_t worldId{};
    std::int32_t pointId{};
    std::int32_t specialType{};
    std::int32_t specialValue{};
    std::int32_t colorfulId{};
    std::int32_t caughtCount{};
    std::int32_t caughtLimit{};
    double position[3]{};
    std::string category;
    std::string name;
    std::string petName;
    std::string kind;
    std::string overlayTitle;
    bool rarityCaught{};
    bool taken{};
    bool active{true};
};

int ProgressBucket(const Target& target) {
    if (target.rarityCaught) return 3;
    if (target.caughtLimit > 0 && target.caughtCount >= target.caughtLimit) return 2;
    if (target.caughtCount <= 0) return 0;
    return 1;
}

std::string RarityLabel(const Localizer& text, std::int32_t specialType) {
    switch (specialType) {
        case 1: return text.Text("rarity.1", "Color");
        case 2: return text.Text("rarity.2", "Flash");
        case 3: return text.Text("rarity.3", "Flash & Color");
        case 4: return text.Text("rarity.4", "Star Color");
        case 5: return text.Text("rarity.5", "Flash & Star Color");
        default: return text.Text("rarity.0", "Ordinary");
    }
}

enum class Phase { Stopped, Binding, Scanning, Ready, Unavailable };
enum class Command : std::uint8_t { None, Scan, SweepStart, SweepStop, ClearMap };
enum class Walk { Progress, Retry, Fatal };
enum class Sweep : std::uint8_t { Idle, Teleport, Wait, Scan };

struct CategoryRow {
    std::int32_t id{};
    std::string label;
    std::uint32_t count{};
    bool operator==(const CategoryRow&) const = default;
};

struct NameRow {
    std::string label;
    std::uint32_t count{};
    bool operator==(const NameRow&) const = default;
};

struct AreaRow {
    std::int32_t sceneId{}, type{};
    std::int64_t areaId{};
    std::uint32_t total{}, known{}, unknown{};
    Vector3 center{};
    std::int32_t unknownObject{};
    Vector3 unknownPosition{};
    bool hasUnknown{};
    bool operator==(const AreaRow&) const = default;
};

struct Model {
    Phase phase{Phase::Stopped};
    std::string failure;
    std::vector<Target> targets;
    std::vector<CategoryRow> categories;
    std::vector<NameRow> names;
    std::int32_t worldId{};
    std::string worldName;
    std::map<std::int32_t, std::string> areaNames;
    std::uint32_t rareTotal{}, rareTaken{};
    std::uint32_t petTotal{}, petKnown{};
    bool sweeping{};
    std::size_t sweepDone{}, sweepTotal{};
};

struct MapNode {
    std::string name;
    Vector3 position{};
    bool hasPosition{};
    std::int32_t pointId{};
    std::int32_t entityId{};
    std::int32_t specialType{}, specialIndex{}, color{}, colorful{};
    bool hasAppearance{};
};

struct SweepPoint {
    std::int64_t cellId{};
    double position[3]{};
};

struct PlayerPos {
    double x{}, y{}, z{};
};

struct AppearanceLayout {
    bool checked{};
    bool valid{};
    const Method* getter{};
    std::array<std::uint32_t, 4> offsets{}; // specialIndex, specialType, color, colorful
};

struct MapLocateLayout {
    bool checked{};
    bool valid{};
    Class* optionsClass{};
    Class* bigMapClass{};
    std::uint32_t areaIdOffset{};
    std::uint32_t bigMapAreaIdOffset{};
    std::uint32_t initAllFinishedOffset{};
    const Method* createInstance{};
    const Method* uiOpen{};
    const Method* uiIsPageShowed{};
    const Method* uiGetPage{};
    const Method* focusTargetPoint{};
    const Method* setMapPosition{};
    const Method* getItemAreaId{};
    const Method* getItemAreaIdWithPos{};
};

struct SyncLayout {
    Class* syncClass{};
    const Method* getSpecialType{};
    const Method* getSpecialIndex{};
    const Method* getSpecialValue{};
    const Method* getColorfulId{};
    const Method* getAllEnemies{};
    const Method* getVisibleEnemies{};
    const Method* getIsComplete{};
    Field* completeField{};
    Field* activeField{};
    bool mapChecked{};
    const Method* isObjectComplete{};
};

struct Context {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    Localizer text;
    const CabbirdCoreServiceV1* core{};
    const CabbirdPluginStateServiceV1* state{};
    std::wstring stateDirectory_;
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdConfigServiceV1* config{};
    const CabbirdSchedulerServiceV1* scheduler{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdUnityMetadataServiceV1* metadata{};
    const CabbirdUnityPlayerServiceV1* player{};
    const CabbirdUnityPlayerTeleportServiceV1* teleport{};
    const CabbirdUnityOverlayServiceV1* overlay{};
    ConfigSaveQueue saves;

    std::mutex settingsMutex;
    Settings settings;
    std::array<char, 128> nameBuffer{};
    std::atomic<std::shared_ptr<const Settings>> options;
    std::atomic<std::shared_ptr<const Model>> model;
    std::atomic<std::shared_ptr<const PlayerPos>> playerPos;

    std::atomic<Command> command{Command::None};
    std::atomic_bool publishRequested{false};
    std::atomic_bool faulted{false};
    std::atomic_bool manualRequested{false};
    std::atomic<std::uint64_t> manualKey{0};
    std::atomic_bool locateRequested{false};
    std::atomic<std::uint64_t> locateKey{0};
    std::atomic<std::uint64_t> highlightedKey{0};
    std::atomic_bool hasOverlayTargets{false};
    bool manualPending_{};
    std::uint64_t pendingManualKey_{};
    Clock::time_point manualDeadline_{};
    bool locatePending_{};
    std::uint64_t pendingLocateKey_{};
    bool focusPending_{};
    std::int32_t pendingFocusAreaId_{};
    std::int32_t pendingFocusTargetId_{};
    Vector3 pendingFocusPos_{};
    Clock::time_point focusDeadline_{};
    bool verifyPending_{};
    std::uint32_t verifyBaselineSeq_{};
    Clock::time_point verifyDeadline_{};
    std::uint32_t playerSampleTick_{};
    Clock::time_point nextRareRefresh_{};
    std::atomic_bool exportRequested{false};

    std::mutex ioMutex;
    std::optional<std::string> pendingCacheWrite;
    std::optional<std::string> pendingExportWrite;
    std::atomic_bool ioScheduled{false};

    CabbirdGenerationHandleV1 window{};
    CabbirdGenerationHandleV1 overlaySubscription{};
    std::array<const Method*, static_cast<std::size_t>(Call::Count)> methods_{};
    Field *mapField_{}, *localField_{}, *serverField_{}, *syncField_{}, *bornPositionField_{};
    SyncLayout syncLayout_;
    AppearanceLayout appearanceLayout_;
    MapLocateLayout locateLayout_;

    std::int32_t worldId_{};
    std::int32_t completeState_{}, incompleteState_{};
    std::vector<std::int32_t> kinds_;
    std::vector<std::string> kindNames_;
    std::vector<Target> targets_;
    Phase phase_{Phase::Stopped};
    std::uint32_t tick_{};

    std::map<std::int32_t, std::string> areaNames_;
    std::map<std::int32_t, std::int32_t> sceneDefaultArea_;
    std::string worldName_;

    std::vector<std::size_t> wholeMapKinds_;
    std::vector<std::int32_t> wholeMapIds_;
    std::set<std::int32_t> wholeMapIdsSet_;
    std::size_t wholeMapKindIndex_{}, wholeMapIndex_{};
    bool wholeMapGathering_{true}, wholeMapDone_{};
    bool specialScanned_{}, areasDone_{}, tablesReady_{}, nodesReady_{}, petStoreReady_{};
    std::vector<std::string> wholeMapIdKinds_;
    std::string kindName_;

    std::map<std::int32_t, MapNode> nodes_;
    std::set<std::int32_t> appearanceSeen_;
    std::set<std::int32_t> takenIds_;
    std::set<std::int32_t> mapTargetsSeen_;

    std::map<std::pair<std::int32_t, std::int32_t>, Target> known_;
    std::vector<Target> nodeTargets_;
    std::map<std::int32_t, Vector3> positionCache_;
    std::map<std::int32_t, std::int32_t> objectKind_;
    std::set<std::int32_t> petIds_;
    std::uint32_t petTotal_{}, petKnown_{};
    std::vector<AreaRow> cells_;

    Sweep sweep_{Sweep::Idle};
    std::vector<SweepPoint> sweepPoints_;
    std::map<std::int64_t, std::uint32_t> sweepVisits_;
    std::size_t sweepIndex_{};
    std::uint32_t sweepWait_{};
    Clock::time_point sweepTeleportDeadline_{};
    std::uint32_t sweepLastKnown_{}, sweepIdle_{};

    std::map<std::int32_t, std::string> enemyNames_;
    std::map<std::int32_t, std::vector<std::int32_t>> groupEnemies_;
    std::map<std::int32_t, std::int32_t> enemyBasePet_;
    std::map<std::int32_t, std::int32_t> enemyUnit_;
    std::map<std::int32_t, std::int32_t> enemyPackEnemy_;
    std::map<std::int32_t, std::string> petNames_;
    std::map<std::int32_t, std::int32_t> petReportTimes_;
    std::map<std::int32_t, std::int32_t> caughtCounts_;
    std::map<std::int32_t, std::uint8_t> caughtRarityFlags_;

    std::string detail_;

    bool IsPetKind(std::int32_t type) const {
        for (std::size_t index = 0; index < kindNames_.size(); ++index) {
            if (kinds_[index] == type) {
                const auto& name = kindNames_[index];
                return name == "FixedEnemies" || name == "RandomEnemies" || name == "ChestEnemies";
            }
        }
        return false;
    }

    std::int32_t kindIndexOf(std::int32_t objectId) const {
        const auto found = objectKind_.find(objectId);
        if (found == objectKind_.end()) return -1;
        for (std::size_t index = 0; index < kinds_.size(); ++index)
            if (kinds_[index] == found->second) return static_cast<std::int32_t>(index);
        return -1;
    }
};

std::uint64_t PackTargetKey(std::int32_t worldId, std::int32_t objectId) noexcept {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(worldId)) << 32u) |
        static_cast<std::uint32_t>(objectId);
}

void LogMessage(Context& c, std::uint32_t level, std::string_view message) noexcept {
    if (!c.core || !c.core->log) return;
    try { c.core->log(c.core->user, level, StringView(message)); } catch (...) {}
}

// ---------------------------------------------------------------------------
// Async state file I/O (Lifecycle / Worker only)
// ---------------------------------------------------------------------------

void WriteFileAtomic(const std::wstring& path, const std::string& content) {
    if (path.empty()) return;
    const auto tempPath = path + L".tmp";
    {
        std::ofstream file(tempPath, std::ios::binary | std::ios::trunc);
        if (!file) return;
        file.write(content.data(), static_cast<std::streamsize>(content.size()));
        file.flush();
        if (!file) return;
    }
    MoveFileExW(tempPath.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

void FlushFileWrites(Context& c) {
    std::optional<std::string> cache, exported;
    {
        std::scoped_lock lock(c.ioMutex);
        cache = std::exchange(c.pendingCacheWrite, std::nullopt);
        exported = std::exchange(c.pendingExportWrite, std::nullopt);
        c.ioScheduled.store(false);
    }
    if (c.stateDirectory_.empty()) return;
    try {
        if (cache) WriteFileAtomic(c.stateDirectory_ + L"rarity-scan-cache.json", *cache);
        if (exported) WriteFileAtomic(c.stateDirectory_ + L"rarity-scan-pets.json", *exported);
    } catch (...) {
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan: failed to write cache/export file");
    }
}

void CABBIRD_CALL IoWorkerTask(void* user, CabbirdGenerationHandleV1) noexcept {
    try { FlushFileWrites(*static_cast<Context*>(user)); } catch (...) {}
}

void ScheduleFileWrites(Context& c) noexcept {
    if (!c.scheduler || !c.scheduler->schedule || c.stateDirectory_.empty()) return;
    if (c.ioScheduled.exchange(true)) return;
    CabbirdGenerationHandleV1 task{};
    if (!Succeeded(c.scheduler->schedule(c.scheduler->user, 0, IoWorkerTask, &c, &task)))
        c.ioScheduled.store(false);
}

std::string SerializeKnownJson(const Context& c) {
    Json cache = Json::object();
    Json pets = Json::object();
    for (const auto& entry : c.known_) {
        const auto& target = entry.second;
        pets[std::to_string(target.worldId) + ":" + std::to_string(target.objectId)] = {
            {"objectId", target.objectId}, {"specialType", target.specialType},
            {"specialValue", target.specialValue}, {"colorfulId", target.colorfulId},
            {"groupId", target.groupId}, {"petId", target.petId}, {"kind", target.kind},
            {"name", target.name}, {"petName", target.petName}, {"taken", target.taken},
            {"active", target.active},
            {"caughtCount", target.caughtCount}, {"caughtLimit", target.caughtLimit},
            {"rarityCaught", target.rarityCaught},
            {"worldId", target.worldId}, {"pointId", target.pointId},
            {"position", {target.position[0], target.position[1], target.position[2]}},
        };
    }
    cache["pets"] = std::move(pets);
    return cache.dump(2);
}

// ---------------------------------------------------------------------------
// Runtime binding
// ---------------------------------------------------------------------------

bool ResolveMethods(const Runtime& runtime, Context& c) {
    const auto& api = runtime.Functions();
    for (std::size_t i{}; i < std::size(kShapes); ++i) {
        const auto& shape = kShapes[i];
        auto* klass = runtime.FindClassAnyImage(shape.namespaze, shape.klass);
        const auto* method = klass ? runtime.FindMethodBySignature(klass, shape.method, shape.parameters) : nullptr;
        std::uint32_t implementation{};
        if (!method || runtime.TypeName(api.il2cpp_method_get_return_type(method)) != shape.result ||
            (((api.il2cpp_method_get_flags(method, &implementation) & 0x10u) != 0) != shape.isStatic)) {
            c.detail_ = std::string(shape.namespaze) + '.' + shape.klass + '.' + shape.method + " shape mismatch";
            return false;
        }
        c.methods_[i] = method;
    }
    const auto bind = [&](const char* ns, const char* klass, const char* name, const char* type, Field*& out) {
        auto* k = runtime.FindClassAnyImage(ns, klass);
        auto* f = k ? runtime.FindField(k, name) : nullptr;
        if (!f || runtime.TypeName(api.il2cpp_field_get_type(f)) != type || (api.il2cpp_field_get_flags(f) & 0x10u)) {
            c.detail_ = std::string(ns) + '.' + klass + '.' + name + " field unavailable";
            return false;
        }
        out = f;
        return true;
    };
    return bind("Azur.Gameplay.World.Service", "SceneService", "map", kMapService, c.mapField_) &&
        bind("Azur.Gameplay.World.Service.Map", "MapService", "m_Local", kLocalMap, c.localField_) &&
        bind("Azur.Gameplay.World.Service.Map", "MapService", "m_Server", kServerMap, c.serverField_) &&
        bind("Azur.Gameplay.World.Service.Map", "ObjectServerData", "_syncData",
            "Azur.Gameplay.World.Service.Map.SyncData", c.syncField_) &&
        bind("Azur.Gameplay.World.Service.Map", "ObjectServerData", "bornPosition",
            "UnityEngine.Vector3", c.bornPositionField_);
}

bool ResolveKinds(const Runtime& runtime, Context& c) {
    c.kinds_.clear();
    c.kindNames_.clear();
    auto* kind = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "EWorldObjectType");
    if (!kind) { c.detail_ = "EWorldObjectType class unavailable"; return false; }
    const auto& api = runtime.Functions();
    for (const auto* name : kKindCandidates) {
        auto* field = runtime.FindField(kind, name);
        if (!field || runtime.TypeName(api.il2cpp_field_get_type(field)) != kObjectType ||
            (api.il2cpp_field_get_flags(field) & 0x40u) == 0) continue;
        std::int32_t value{};
        api.il2cpp_field_static_get_value(field, &value);
        c.kinds_.push_back(value);
        c.kindNames_.emplace_back(name);
    }
    if (c.kinds_.empty()) { c.detail_ = "EWorldObjectType has no known literal member"; return false; }
    return true;
}

bool ResolveCompletion(const Runtime& runtime, Context& c) {
    auto* state = runtime.FindClassAnyImage("Azur.Gameplay.World.Service.Map", "EObjectServerCompleteState");
    if (!state) { c.detail_ = "EObjectServerCompleteState class unavailable"; return false; }
    const auto& api = runtime.Functions();
    auto* complete = runtime.FindField(state, "Complete");
    auto* incomplete = runtime.FindField(state, "UnComplete");
    if (!complete || !incomplete || (api.il2cpp_field_get_flags(complete) & 0x40u) == 0 ||
        (api.il2cpp_field_get_flags(incomplete) & 0x40u) == 0) {
        c.detail_ = "EObjectServerCompleteState literals unavailable";
        return false;
    }
    api.il2cpp_field_static_get_value(complete, &c.completeState_);
    api.il2cpp_field_static_get_value(incomplete, &c.incompleteState_);
    return true;
}

bool WorldState(const Runtime& runtime, Context& c, Object*& world, Object*& map, Object*& local, Object*& server, Object*& manager) {
    const auto& api = runtime.Functions();
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::World)], nullptr, nullptr, world) || !world) {
        c.detail_ = "AzurWorld.get_Instance unavailable";
        return false;
    }
    Object* scene{};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Scene)], nullptr, nullptr, scene) || !scene) {
        c.detail_ = "AzurWorld.get_service unavailable";
        return false;
    }
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapManager)], nullptr, nullptr, manager) || !manager) {
        c.detail_ = "AzurWorld.get_WorldMapMgr unavailable";
        return false;
    }
    api.il2cpp_field_get_value(scene, c.mapField_, &map);
    if (!map) { c.detail_ = "SceneService.map is null"; return false; }
    bool prepared{};
    if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::Prepared)], map, nullptr, prepared) || !prepared) {
        c.detail_ = "MapService.get_IsScenePrepared is false";
        return false;
    }
    api.il2cpp_field_get_value(map, c.localField_, &local);
    if (!local) { c.detail_ = "MapService.m_Local is null"; return false; }
    api.il2cpp_field_get_value(map, c.serverField_, &server);
    if (!server) { c.detail_ = "MapService.m_Server is null"; return false; }
    return true;
}

// ---------------------------------------------------------------------------
// Game tables (strictly read-only)
// ---------------------------------------------------------------------------

std::string LocalizedName(const Runtime& runtime, Context& c, Object* row, const Method* getter) {
    Object* lang{};
    if (!getter || !StructInvoke(runtime, getter, row, lang) || !lang) return {};
    Root root(runtime, lang);
    Object* text{};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::LangValue)], root.get(), nullptr, text) || !text)
        return {};
    const auto value = runtime.ReadString(text, 256);
    return value ? *value : std::string{};
}

bool TableReady(const Runtime& runtime, Object* table) {
    const auto& api = runtime.Functions();
    auto* tableClass = api.il2cpp_object_get_class(table);
    auto* columns = runtime.FindField(tableClass, "m_ColOffsets");
    auto* reader = runtime.FindField(tableClass, "m_DataR");
    if (!columns || !reader) return false;
    Object* colVal{};
    Object* readerVal{};
    api.il2cpp_field_get_value(table, columns, &colVal);
    api.il2cpp_field_get_value(table, reader, &readerVal);
    return colVal != nullptr && readerVal != nullptr;
}

template <class Fn>
bool WalkTable(const Runtime& runtime, const char* tableName, const char* rowType, Fn&& visit) {
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", tableName);
    if (!klass) return false;
    const auto& api = runtime.Functions();
    const std::string type = std::string("Azur.Gameplay.Table.") + tableName;
    Object* table{};
    auto* instanceField = runtime.FindField(klass, "s_Instance");
    if (instanceField && runtime.TypeName(api.il2cpp_field_get_type(instanceField)) == type &&
        (api.il2cpp_field_get_flags(instanceField) & 0x10u)) {
        api.il2cpp_field_static_get_value(instanceField, &table);
    }
    if (!table) {
        const auto* get = runtime.FindMethodBySignature(klass, "GetInstance", {"System.Boolean"});
        if (!get) return false;
        bool force{};
        void* args[]{&force};
        if (!Invoke(runtime, get, nullptr, args, table) || !table) return false;
    }
    Root tableRoot(runtime, table);
    if (!TableReady(runtime, tableRoot.get())) return false;
    Object* enumeratorObject{};
    if (!Invoke(runtime, Member(runtime, tableRoot.get(), "GetEnumerator", {}), tableRoot.get(), nullptr,
            enumeratorObject) || !enumeratorObject) return false;
    Root root(runtime, enumeratorObject);
    const auto* moveNext = Member(runtime, root.get(), "MoveNext", {}, "System.Boolean");
    const auto* current = Member(runtime, root.get(), "get_Current", {},
        std::string("System.Collections.Generic.KeyValuePair<System.Int32,") + rowType + '>');
    if (!moveNext || !current) return false;
    std::uint32_t rows = 0;
    for (std::uint32_t guard = 0; guard < 100000; ++guard) {
        bool more{};
        if (!StructValue(runtime, moveNext, root.get(), more) || !more) break;
        Object* pair{};
        if (!StructInvoke(runtime, current, root.get(), pair) || !pair) break;
        Root pairRoot(runtime, pair);
        const auto* value = Member(runtime, pairRoot.get(), "get_Value", {}, rowType);
        if (!value) break;
        Object* row{};
        if (!StructInvoke(runtime, value, pairRoot.get(), row) || !row) break;
        ++rows;
        const auto* idGetter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), "get_id", {});
        std::int32_t id{};
        if (!idGetter || !StructValue(runtime, idGetter, row, id)) continue;
        if (!visit(id, row)) break;
    }
    return rows > 0;
}

std::map<std::int32_t, std::string> BuildAreaNames(const Runtime& runtime, Context& c) {
    std::map<std::int32_t, std::string> names;
    WalkTable(runtime, "TDWorldAreaTable", "Azur.Gameplay.Table.TDWorldArea",
        [&](std::int32_t id, Object* row) -> bool {
            auto* rowClass = runtime.Functions().il2cpp_object_get_class(row);
            const auto* sceneGetter = runtime.FindMethodBySignature(rowClass, "get_sceneId", {});
            std::int32_t sceneId{};
            if (!sceneGetter || !StructValue(runtime, sceneGetter, row, sceneId) || !sceneId) return true;
            if (id > 0 && !c.sceneDefaultArea_.count(sceneId)) c.sceneDefaultArea_[sceneId] = id;
            const auto* nameGetter = runtime.FindMethodBySignature(rowClass, "get_name", {});
            std::string name = LocalizedName(runtime, c, row, nameGetter);
            const auto* cityGetter = runtime.FindMethodBySignature(rowClass, "get_multiPlayerCityName", {});
            std::string city = cityGetter ? LocalizedName(runtime, c, row, cityGetter) : std::string{};
            if (!city.empty()) names[sceneId] = std::move(city);
            else if (!name.empty() && !names.count(sceneId)) names[sceneId] = std::move(name);
            return true;
        });
    return names;
}

void BuildNameTables(const Runtime& runtime, Context& c) {
    if (c.tablesReady_) return;
    c.tablesReady_ = true;
    const auto& api = runtime.Functions();

    WalkTable(runtime, "TDEnemyTable", "Azur.Gameplay.Table.TDEnemy", [&](std::int32_t id, Object* row) -> bool {
        auto* rowClass = api.il2cpp_object_get_class(row);
        const auto* getter = runtime.FindMethodBySignature(rowClass, "get_name", {});
        const auto name = LocalizedName(runtime, c, row, getter);
        if (!name.empty()) c.enemyNames_[id] = name;
        const auto* base = runtime.FindMethodBySignature(rowClass, "GetBasePetId", {});
        std::int32_t petId{};
        if (base && StructValue(runtime, base, row, petId) && petId) c.enemyBasePet_[id] = petId;
        const auto* unit = runtime.FindMethodBySignature(rowClass, "get_unitId", {});
        std::int32_t unitId{};
        if (unit && StructValue(runtime, unit, row, unitId) && unitId) {
            c.enemyUnit_[unitId] = id;
            if (!name.empty()) c.enemyNames_[unitId] = name;
            if (petId) c.enemyBasePet_[unitId] = petId;
        }
        return true;
    });

    WalkTable(runtime, "TDWorldEnemyGroupTable", "Azur.Gameplay.Table.TDWorldEnemyGroup",
        [&](std::int32_t id, Object* row) -> bool {
            const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), "GetEnemyList", {});
            Object* list{};
            if (!getter || !StructInvoke(runtime, getter, row, list) || !list) return true;
            Root listRoot(runtime, list);
            std::int32_t count{};
            if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"),
                    listRoot.get(), nullptr, count) || count <= 0) return true;
            const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
            if (!item) return true;
            std::vector<std::int32_t> enemies;
            enemies.reserve(static_cast<std::size_t>(count));
            for (std::int32_t index = 0; index < count; ++index) {
                std::int32_t enemy{};
                void* indexArgs[]{&index};
                if (Value(runtime, item, listRoot.get(), indexArgs, enemy)) enemies.push_back(enemy);
            }
            c.groupEnemies_[id] = std::move(enemies);
            return true;
        });

    WalkTable(runtime, "TDEnemyPackTable", "Azur.Gameplay.Table.TDEnemyPack",
        [&](std::int32_t id, Object* row) -> bool {
            const auto* getter = runtime.FindMethodBySignature(api.il2cpp_object_get_class(row), "get_enemyId", {});
            std::int32_t enemyId{};
            if (getter && StructValue(runtime, getter, row, enemyId) && enemyId)
                c.enemyPackEnemy_[id] = enemyId;
            return true;
        });

    WalkTable(runtime, "TDPetTable", "Azur.Gameplay.Table.TDPet",
        [&](std::int32_t id, Object* row) -> bool {
            auto* rowClass = api.il2cpp_object_get_class(row);
            if (!rowClass) return true;
            if (const auto* getter = runtime.FindMethodBySignature(rowClass, "get_name", {})) {
                const auto name = LocalizedName(runtime, c, row, getter);
                if (!name.empty()) c.petNames_[id] = name;
            }
            const auto* timesGetter = runtime.FindMethodBySignature(rowClass, "get_iconographyreporttimes", {});
            if (!timesGetter) timesGetter = runtime.FindMethodBySignature(rowClass, "get_reportTimes", {});
            std::int32_t reportTimes{};
            if (timesGetter && StructValue(runtime, timesGetter, row, reportTimes) && reportTimes > 0)
                c.petReportTimes_[id] = reportTimes;
            return true;
        });
}

// ---------------------------------------------------------------------------
// Pet resolution & stores
// ---------------------------------------------------------------------------

std::int32_t ResolveRareEnemy(const Runtime& runtime, Context& c, std::int32_t objectId,
    std::int32_t specialIndex) {
    if (!c.worldId_) return 0;
    Object* row{};
    std::int32_t rowId = objectId;
    std::int32_t world = c.worldId_;
    void* rowArgs[]{&rowId, &world};
    if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapRow)], nullptr, rowArgs, row) || !row)
        return 0;
    Root rowRoot(runtime, row);
    std::int32_t expandId{};
    if (!StructValue(runtime, c.methods_[static_cast<std::size_t>(Call::MapExpandId)], rowRoot.get(), expandId) || !expandId)
        return 0;
    const auto group = c.groupEnemies_.find(expandId);
    if (group == c.groupEnemies_.end() || group->second.empty()) return 0;
    auto index = specialIndex;
    if (index < 0 || index >= static_cast<std::int32_t>(group->second.size())) index = 0;
    const auto listed = group->second[static_cast<std::size_t>(index)];
    const auto pack = c.enemyPackEnemy_.find(listed);
    if (pack != c.enemyPackEnemy_.end()) {
        const auto unit = c.enemyUnit_.find(pack->second);
        return unit != c.enemyUnit_.end() ? unit->second : pack->second;
    }
    if (c.enemyNames_.count(listed) || c.enemyBasePet_.count(listed)) return listed;
    const auto unit = c.enemyUnit_.find(listed);
    return unit != c.enemyUnit_.end() ? unit->second : 0;
}

std::string RarePetName(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex) {
    const auto enemyId = ResolveRareEnemy(runtime, c, objectId, specialIndex);
    if (!enemyId) return {};
    if (const auto enemy = c.enemyNames_.find(enemyId); enemy != c.enemyNames_.end())
        return enemy->second;
    if (const auto base = c.enemyBasePet_.find(enemyId); base != c.enemyBasePet_.end()) {
        if (const auto pet = c.petNames_.find(base->second); pet != c.petNames_.end())
            return pet->second;
    }
    return {};
}

std::int32_t RarePetId(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex) {
    const auto enemyId = ResolveRareEnemy(runtime, c, objectId, specialIndex);
    if (!enemyId) return 0;
    const auto base = c.enemyBasePet_.find(enemyId);
    return base != c.enemyBasePet_.end() ? base->second : 0;
}

std::string PetName(const Runtime& runtime, Context& c, std::int32_t objectId, std::int32_t specialIndex) {
    const auto rare = RarePetName(runtime, c, objectId, specialIndex);
    return !rare.empty() ? rare : RarePetName(runtime, c, objectId, 0);
}

void ApplyPetProgress(const Context& c, Target& target) {
    if (target.petId <= 0) {
        target.caughtCount = 0;
        target.caughtLimit = 0;
        target.rarityCaught = false;
        return;
    }
    const auto countIt = c.caughtCounts_.find(target.petId);
    target.caughtCount = countIt != c.caughtCounts_.end() ? countIt->second : 0;
    const auto limitIt = c.petReportTimes_.find(target.petId);
    target.caughtLimit = limitIt != c.petReportTimes_.end() ? limitIt->second : 0;
    const auto flagsIt = c.caughtRarityFlags_.find(target.petId);
    const auto needed = ExactRarityBit(target.specialType);
    target.rarityCaught = needed != 0 && flagsIt != c.caughtRarityFlags_.end() &&
        (flagsIt->second & needed) != 0;
}

void ProbePetStore(const Runtime& runtime, Context& c) {
    if (c.petStoreReady_) return;
    const auto& api = runtime.Functions();
    auto* storeManagerClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    if (!storeManagerClass) return;

    Object* storeManager{};
    for (const char* methodName : {"get_Instance", "get_instance"}) {
        if (const auto* getter = runtime.FindMethodBySignature(storeManagerClass, methodName, {})) {
            std::uint32_t impl{};
            if ((api.il2cpp_method_get_flags(getter, &impl) & 0x10u) != 0 &&
                Invoke(runtime, getter, nullptr, nullptr, storeManager) && storeManager) {
                break;
            }
        }
    }
    if (!storeManager) {
        for (const char* fieldName : {"m_instance", "s_Instance", "Instance"}) {
            auto* field = runtime.FindField(storeManagerClass, fieldName);
            if (field && (api.il2cpp_field_get_flags(field) & 0x10u) != 0) {
                api.il2cpp_field_static_get_value(field, &storeManager);
                if (storeManager) break;
            }
        }
    }
    if (!storeManager) return;

    Root mgrRoot(runtime, storeManager);
    auto* mgrClass = const_cast<Class*>(api.il2cpp_object_get_class(mgrRoot.get()));
    Object* typeDict{};
    if (!ReadInstanceField(runtime, mgrRoot.get(), mgrClass, "m_typeDict", {}, typeDict) || !typeDict) return;
    Root typeDictRoot(runtime, typeDict);

    auto* petStoreClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "PetStore");
    if (!petStoreClass) return;
    Object* petStoreObj{};
    ForEachDictionaryValues(runtime, typeDictRoot.get(), [&](Object* value) -> bool {
        if (!value) return true;
        for (auto* cls = const_cast<Class*>(api.il2cpp_object_get_class(value)); cls;
             cls = api.il2cpp_class_get_parent(cls)) {
            if (cls == petStoreClass) {
                petStoreObj = value;
                return false;
            }
        }
        return true;
    });
    if (!petStoreObj) return;

    Root petStoreRoot(runtime, petStoreObj);
    const auto* getOwnPetDic = Member(runtime, petStoreRoot.get(), "GetOwnPetDic", {});
    Object* petDic{};
    if (!getOwnPetDic || !Invoke(runtime, getOwnPetDic, petStoreRoot.get(), nullptr, petDic) || !petDic) return;
    Root petDicRoot(runtime, petDic);

    const auto* getIsSpecial = Member(runtime, petStoreRoot.get(), "GetIsSpecial", {"System.UInt64"}, "System.Boolean");
    const auto* getIsFlash = Member(runtime, petStoreRoot.get(), "GetIsFlash", {"System.UInt64"}, "System.Boolean");
    const auto* getIsColor = Member(runtime, petStoreRoot.get(), "GetIsColor", {"System.UInt64"}, "System.Boolean");

    c.caughtCounts_.clear();
    c.caughtRarityFlags_.clear();
    ForEachDictionaryValues(runtime, petDicRoot.get(), [&](Object* petData) -> bool {
        if (!petData) return true;
        auto* dataClass = const_cast<Class*>(api.il2cpp_object_get_class(petData));
        std::int32_t configId{};
        if (!ReadInstanceField(runtime, petData, dataClass, "configId", "System.Int32", configId) || configId <= 0)
            return true;
        ++c.caughtCounts_[configId];
        std::uint64_t guid{};
        if (ReadInstanceField(runtime, petData, dataClass, "guid", "System.UInt64", guid) && guid != 0) {
            bool isSpecial = false, isFlash = false, isColor = false;
            void* guidArgs[]{&guid};
            if (getIsSpecial) Value(runtime, getIsSpecial, petStoreRoot.get(), guidArgs, isSpecial);
            if (getIsFlash) Value(runtime, getIsFlash, petStoreRoot.get(), guidArgs, isFlash);
            if (getIsColor) Value(runtime, getIsColor, petStoreRoot.get(), guidArgs, isColor);
            std::int32_t caughtType = 0;
            if (isFlash && isSpecial) caughtType = 5;
            else if (isFlash && isColor) caughtType = 3;
            else if (isSpecial) caughtType = 4;
            else if (isFlash) caughtType = 2;
            else if (isColor) caughtType = 1;
            if (caughtType > 0) c.caughtRarityFlags_[configId] |= ExactRarityBit(caughtType);
        }
        return true;
    });
    c.petStoreReady_ = true;
}

// ---------------------------------------------------------------------------
// Map & special pet scanning
// ---------------------------------------------------------------------------

void CacheSyncLayout(const Runtime& runtime, Context& c, Class* syncClass, Class* serverDataClass);
bool IsSpecialMemberVisible(const Runtime& runtime, Context& c, Object* sync, std::int32_t specialIndex);
void CheckServerDataSpecialMember(const Runtime& runtime, Context& c, Object* serverData,
                                  std::optional<std::int32_t> fallbackIndex, bool& ioDone,
                                  std::int32_t* outSpecialType = nullptr);
void ReadServerDataStatus(const Runtime& runtime, Context& c, Object* map, Object* server,
                          std::int32_t objectId, Object* serverData, bool& outDone, bool& outActive);
void ReadObjectServerStatus(const Runtime& runtime, Context& c, Object* map, Object* server,
                            std::int32_t objectId, Object*& outServerData, bool& outDone, bool& outActive);

Object* GetMapStore(const Runtime& runtime, Object* mapManager) {
    if (!mapManager) return nullptr;
    auto* managerClass = const_cast<Class*>(runtime.Functions().il2cpp_object_get_class(mapManager));
    Object* mapStore{};
    if (const auto* getStore = runtime.FindMethodBySignature(managerClass, "GetMapStore", {}))
        Invoke(runtime, getStore, mapManager, nullptr, mapStore);
    if (!mapStore) {
        if (const auto* getStoreProp = runtime.FindMethodBySignature(managerClass, "get_mapStore", {}))
            Invoke(runtime, getStoreProp, mapManager, nullptr, mapStore);
    }
    return mapStore;
}

Walk ScanRemoteSpecialPets(const Runtime& runtime, Context& c, Object* mapService, Object* serverMap, Object* mapManager) {
    const auto& api = runtime.Functions();
    auto* serviceClass = const_cast<Class*>(api.il2cpp_object_get_class(mapService));
    Object* cache{};
    if (!ReadInstanceField(runtime, mapService, serviceClass, "m_RemoteServerDataCache", {}, cache) || !cache) {
        c.detail_ = "MapService.m_RemoteServerDataCache unavailable";
        return Walk::Fatal;
    }

    ForEachDictionary<std::int32_t>(runtime, cache, [&](std::int32_t mapId, Object* inner) -> bool {
        if (!inner) return true;
        const std::int32_t targetWorld = mapId > 0 ? mapId : c.worldId_;
        ForEachDictionary<std::int32_t>(runtime, inner, [&](std::int32_t objectId, Object* serverData) -> bool {
            if (!serverData) return true;
            bool done = false, active = true;
            ReadServerDataStatus(runtime, c,
                targetWorld == c.worldId_ ? mapService : nullptr,
                targetWorld == c.worldId_ ? serverMap : nullptr,
                objectId, serverData, done, active);

            Object* sync{};
            api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
            if (!sync) return true;
            auto* syncClass = const_cast<Class*>(api.il2cpp_object_get_class(sync));
            CacheSyncLayout(runtime, c, syncClass, nullptr);
            std::int32_t specialType{};
            if (!c.syncLayout_.getSpecialType ||
                !Value(runtime, c.syncLayout_.getSpecialType, sync, nullptr, specialType) || specialType == 0)
                return true;

            std::int32_t specialIndex{}, specialValue{}, colorfulId{};
            if (c.syncLayout_.getSpecialIndex)
                Value(runtime, c.syncLayout_.getSpecialIndex, sync, nullptr, specialIndex);
            if (c.syncLayout_.getSpecialValue)
                Value(runtime, c.syncLayout_.getSpecialValue, sync, nullptr, specialValue);
            if (c.syncLayout_.getColorfulId)
                Value(runtime, c.syncLayout_.getColorfulId, sync, nullptr, colorfulId);

            const bool memberTaken = !IsSpecialMemberVisible(runtime, c, sync, specialIndex);
            const bool taken = done || !active || memberTaken;
            if (taken && targetWorld == c.worldId_) c.takenIds_.insert(objectId);

            std::int32_t rareId = 0;
            if (const auto* allMethod = runtime.FindMethodBySignature(syncClass, "get_AllEnemies", {})) {
                Object* list{};
                if (Invoke(runtime, allMethod, sync, nullptr, list) && list) {
                    Root listRoot(runtime, list);
                    std::int32_t count{};
                    Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
                    const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                    if (item && specialIndex >= 0 && specialIndex < count) {
                        std::int32_t member{};
                        void* indexArgs[]{&specialIndex};
                        if (Value(runtime, item, listRoot.get(), indexArgs, member)) rareId = member;
                    }
                }
            }
            if (rareId <= 0) return true;

            Vector3 position{};
            bool found{};
            void* positionArgs[]{&rareId, &position};
            if (!Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], mapManager, positionArgs, found) || !found)
                return true;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) return true;

            std::int32_t petId = RarePetId(runtime, c, objectId, specialIndex);
            if (!petId) {
                if (const auto base = c.enemyBasePet_.find(rareId); base != c.enemyBasePet_.end())
                    petId = base->second;
            }
            std::string petName = PetName(runtime, c, objectId, specialIndex);
            if (petName.empty()) {
                if (const auto enemy = c.enemyNames_.find(rareId); enemy != c.enemyNames_.end())
                    petName = enemy->second;
                else if (petId) {
                    if (const auto pet = c.petNames_.find(petId); pet != c.petNames_.end())
                        petName = pet->second;
                }
            }

            Target target;
            target.objectId = rareId;
            target.petId = petId;
            target.groupId = objectId;
            target.worldId = targetWorld;
            target.specialType = specialType;
            target.specialValue = specialValue;
            target.colorfulId = colorfulId;
            target.category = RarityLabel(c.text, specialType);
            target.kind = "map";
            target.petName = petName;
            target.name = petName.empty()
                ? "objId=" + std::to_string(rareId) + " group=" + std::to_string(objectId)
                : petName + "  objId=" + std::to_string(rareId) + " group=" + std::to_string(objectId);
            target.position[0] = position.x;
            target.position[1] = position.y;
            target.position[2] = position.z;
            target.taken = taken;
            target.active = active;
            ApplyPetProgress(c, target);
            c.nodeTargets_.push_back(std::move(target));
            return true;
        });
        return true;
    });
    return Walk::Progress;
}

Walk ReadSpecialPetList(const Runtime& runtime, Context& c, Object* mapService, Object* serverMap) {
    const auto& api = runtime.Functions();
    auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
    Object* manager{};
    if (!getMapMgr || !Invoke(runtime, getMapMgr, nullptr, nullptr, manager) || !manager) return Walk::Progress;

    Object* mapStore = GetMapStore(runtime, manager);
    if (!mapStore) return Walk::Progress;
    auto* mapStoreClass = const_cast<Class*>(api.il2cpp_object_get_class(mapStore));
    Object* list{};
    if (!ReadInstanceField(runtime, mapStore, mapStoreClass, "m_specialPets", {}, list) || !list)
        ReadInstanceField(runtime, mapStore, mapStoreClass, "m_specialPets_sunc", {}, list);
    if (!list) return Walk::Progress;

    Root listRoot(runtime, list);
    std::int32_t count{};
    if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count) || count <= 0)
        return Walk::Progress;
    const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "Protocal.Cs.WorldSpecialMonster");
    if (!item) return Walk::Progress;

    for (std::int32_t index = 0; index < count; ++index) {
        Object* monster{};
        void* indexArgs[]{&index};
        if (!Invoke(runtime, item, listRoot.get(), indexArgs, monster) || !monster) continue;
        auto* monsterClass = const_cast<Class*>(api.il2cpp_object_get_class(monster));
        std::uint32_t objectId{}, specialType{}, petId{}, mapId{}, groupId{}, memberIndex{};
        const auto read = [&](const char* name, std::uint32_t& out) {
            if (const auto* getter = runtime.FindMethodBySignature(monsterClass, name, {}))
                Value(runtime, getter, monster, nullptr, out);
        };
        read("get_objId", objectId);
        read("get_specialType", specialType);
        read("get_petId", petId);
        read("get_mapId", mapId);
        read("get_groupId", groupId);
        read("get_index", memberIndex);
        if (!specialType || !c.mapTargetsSeen_.insert(static_cast<std::int32_t>(objectId)).second) continue;

        Object* listServerData{};
        bool done = false, active = true;
        ReadObjectServerStatus(runtime, c, mapService, serverMap, static_cast<std::int32_t>(objectId),
            listServerData, done, active);
        if (!listServerData && !done && active && groupId > 0) {
            ReadObjectServerStatus(runtime, c, mapService, serverMap, static_cast<std::int32_t>(groupId),
                listServerData, done, active);
        }
        CheckServerDataSpecialMember(runtime, c, listServerData, static_cast<std::int32_t>(memberIndex), done);
        const bool taken = done || !active;
        if (taken) {
            if (objectId > 0) c.takenIds_.insert(static_cast<std::int32_t>(objectId));
            if (groupId > 0) c.takenIds_.insert(static_cast<std::int32_t>(groupId));
        }

        std::string petName;
        if (petId) {
            if (const auto pet = c.petNames_.find(static_cast<std::int32_t>(petId)); pet != c.petNames_.end())
                petName = pet->second;
        }

        Target target;
        target.objectId = static_cast<std::int32_t>(objectId);
        target.petId = static_cast<std::int32_t>(petId);
        target.worldId = c.worldId_;
        target.groupId = static_cast<std::int32_t>(groupId);
        target.specialType = static_cast<std::int32_t>(specialType);
        target.category = RarityLabel(c.text, target.specialType);
        target.kind = "map";
        target.petName = petName;
        target.name = (petName.empty() ? std::string{} : petName + "  ") +
            "petId=" + std::to_string(petId) + " objId=" + std::to_string(objectId) +
            " mapId=" + std::to_string(mapId);
        target.taken = taken;
        target.active = active;
        ApplyPetProgress(c, target);
        c.nodeTargets_.push_back(std::move(target));
    }
    return Walk::Progress;
}

Walk ReadSpecialPetNodes(const Runtime& runtime, Context& c, Object* mapService, Object* serverMap) {
    const auto& api = runtime.Functions();
    auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
    Object* manager{};
    if (!getMapMgr || !Invoke(runtime, getMapMgr, nullptr, nullptr, manager) || !manager) return Walk::Progress;

    auto* managerClass = const_cast<Class*>(api.il2cpp_object_get_class(manager));
    const auto* getNodes = runtime.FindMethodBySignature(managerClass, "GetAllSpecialPetNode",
        {"System.Int32", "System.Boolean"});
    if (!getNodes) return Walk::Progress;

    std::vector<std::int32_t> candidates{0};
    if (c.worldId_ > 0) candidates.push_back(c.worldId_);
    if (Object* mapStore = GetMapStore(runtime, manager)) {
        Object* marks{};
        if (ReadInstanceField(runtime, mapStore, const_cast<Class*>(api.il2cpp_object_get_class(mapStore)),
                "m_markInfoDic", {}, marks) && marks) {
            ForEachDictionary<std::int32_t>(runtime, marks, [&](std::int32_t mapId, Object*) -> bool {
                candidates.push_back(mapId);
                return true;
            });
        }
    }
    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    if (candidates.size() > 64) candidates.resize(64);

    for (const auto candidate : candidates) {
        {
            auto mapId = candidate;
            bool showAll = false;
            void* args[]{&mapId, &showAll};
            Object* specialList{};
            if (!Invoke(runtime, getNodes, manager, args, specialList) || !specialList) continue;
            Root specialRoot(runtime, specialList);
            std::int32_t specialCount = 0;
            if (!Value(runtime, Member(runtime, specialRoot.get(), "get_Count", {}, "System.Int32"),
                    specialRoot.get(), nullptr, specialCount) || specialCount <= 0) continue;
            const auto* item = Member(runtime, specialRoot.get(), "get_Item", {"System.Int32"}, "Lens.Gameplay.UI.MapNodeBase");
            if (!item) continue;

            for (std::int32_t index = 0; index < specialCount; ++index) {
                Object* node{};
                void* indexArgs[]{&index};
                if (!Invoke(runtime, item, specialRoot.get(), indexArgs, node) || !node) continue;
                auto* nodeClass = const_cast<Class*>(api.il2cpp_object_get_class(node));

                const auto readInt = [&](const char* name) -> std::int32_t {
                    std::int32_t value{};
                    ReadInstanceField(runtime, node, nodeClass, name, "System.Int32", value);
                    return value;
                };
                const auto readText = [&](const char* name) -> std::string {
                    Object* textObj{};
                    if (!ReadInstanceField(runtime, node, nodeClass, name, "System.String", textObj) || !textObj) return {};
                    const auto value = runtime.ReadString(textObj, 256);
                    return value ? *value : std::string{};
                };

                const std::int32_t nodeId = readInt("id");
                const std::int32_t entityId = readInt("entityId");
                const std::int32_t targetWorld = candidate > 0 ? candidate : c.worldId_;
                bool done = false, active = true;
                if (targetWorld == c.worldId_) {
                    Object* nodeServerData{};
                    const std::int32_t queryId = entityId > 0 ? entityId : nodeId;
                    ReadObjectServerStatus(runtime, c, mapService, serverMap, queryId, nodeServerData, done, active);
                    if (!nodeServerData && !done && active && entityId > 0 && nodeId > 0 && nodeId != entityId) {
                        ReadObjectServerStatus(runtime, c, mapService, serverMap, nodeId, nodeServerData, done, active);
                    }
                    CheckServerDataSpecialMember(runtime, c, nodeServerData, std::nullopt, done);
                    if (done || !active) {
                        if (nodeId > 0) c.takenIds_.insert(nodeId);
                        if (entityId > 0) c.takenIds_.insert(entityId);
                    }
                }

                Target target;
                target.objectId = nodeId;
                target.petId = readInt("param");
                target.groupId = entityId > 0 ? entityId : 0;
                target.worldId = targetWorld;
                target.specialType = readInt("type");
                target.category = RarityLabel(c.text, target.specialType);
                target.kind = "node";
                target.petName = readText("name");
                if (target.petName.empty()) target.petName = readText("desc");
                const auto extra = "id=" + std::to_string(target.objectId) + " param=" + std::to_string(target.petId);
                target.name = target.petName.empty() ? extra : target.petName + "  " + extra;
                Vector3 position{};
                if (ReadInstanceField(runtime, node, nodeClass, "configPos", "UnityEngine.Vector3", position) &&
                    std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)) {
                    target.position[0] = position.x;
                    target.position[1] = position.y;
                    target.position[2] = position.z;
                }
                target.taken = done || !active;
                target.active = active;
                ApplyPetProgress(c, target);
                c.nodeTargets_.push_back(std::move(target));
            }
        }
    }
    return Walk::Progress;
}

Walk ScanSpecialPets(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *mapManager{};
    if (!WorldState(runtime, c, world, map, local, server, mapManager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    const auto remote = ScanRemoteSpecialPets(runtime, c, map, server, mapManager);
    if (remote == Walk::Fatal) return remote;
    static_cast<void>(ReadSpecialPetList(runtime, c, map, server));
    static_cast<void>(ReadSpecialPetNodes(runtime, c, map, server));
    for (auto& target : c.nodeTargets_) {
        if (!target.objectId || (target.worldId && c.worldId_ && target.worldId != c.worldId_)) continue;
        std::int32_t id = target.objectId;
        Vector3 position{};
        bool found{};
        void* positionArgs[]{&id, &position};
        if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], mapManager, positionArgs, found) && found &&
            std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
            (position.x != 0.0 || position.y != 0.0 || position.z != 0.0)) {
            target.position[0] = position.x;
            target.position[1] = position.y;
            target.position[2] = position.z;
        }
    }
    return Walk::Progress;
}

void ResolveAppearanceLayout(const Runtime& runtime, Context& c) {
    if (c.appearanceLayout_.checked) return;
    c.appearanceLayout_.checked = true;
    auto* appearanceClass = runtime.FindClassAnyImage("Lens.Gameplay.Modules.BigWorld",
        "EnemyGroupCustomAppearanceData");
    const auto* getter = appearanceClass
        ? runtime.FindMethodBySignature(appearanceClass, "GetGroupCustomAppearanceData",
            {"System.Int32", "Lens.Gameplay.Modules.BigWorld.EnemyGroupCustomAppearanceData&"})
        : nullptr;
    if (!getter || !c.metadata) return;

    const std::string_view paramTypes[] = {"System.Int32", "Lens.Gameplay.Modules.BigWorld.EnemyGroupCustomAppearanceData&"};
    const CabbirdStringViewV1 paramViews[] = {StringView(paramTypes[0]), StringView(paramTypes[1])};
    CabbirdUnityMethodRequestV1 methodReq{sizeof(methodReq)};
    methodReq.method_kind = CABBIRD_UNITY_METHOD_V1_STATIC;
    methodReq.module_name = StringView("GameAssembly.dll");
    methodReq.type_name = StringView(kAppearanceType);
    methodReq.method_name = StringView("GetGroupCustomAppearanceData");
    methodReq.return_type = StringView("System.Boolean");
    methodReq.parameter_types = paramViews;
    methodReq.parameter_count = 2;
    CabbirdUnityMethodResultV1 methodRes{sizeof(methodRes)};
    if (!Succeeded(c.metadata->resolve_method(c.metadata->user, &methodReq, &methodRes))) return;

    constexpr std::array<const char*, 4> kFieldNames{"specialIndex", "specialType", "color", "colorful"};
    for (std::size_t i = 0; i < kFieldNames.size(); ++i) {
        const CabbirdUnityFieldRequestV1 req{sizeof(req), sizeof(std::int32_t),
            StringView(kAppearanceType), StringView(kFieldNames[i]), StringView("System.Int32")};
        CabbirdUnityFieldResultV1 res{sizeof(res)};
        if (!Succeeded(c.metadata->resolve_instance_field(c.metadata->user, &req, &res)) ||
            res.storage_size != sizeof(std::int32_t) || res.offset + sizeof(std::int32_t) > 128u) {
            LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                "RarityScan: EnemyGroupCustomAppearanceData metadata mismatch; skipping map node appearance lookup");
            return;
        }
        c.appearanceLayout_.offsets[i] = res.offset;
    }
    c.appearanceLayout_.getter = getter;
    c.appearanceLayout_.valid = true;
}

bool BuildNodeIndex(const Runtime& runtime, Context& c, Object* mapManager, std::int32_t mapId) {
    if (c.nodesReady_) return true;
    c.nodesReady_ = true;
    const auto& api = runtime.Functions();
    auto* managerClass = api.il2cpp_object_get_class(mapManager);
    const auto* getDict = runtime.FindMethodBySignature(managerClass, "GetMapNodeDic", {"System.Int32", "System.Boolean"});
    if (!getDict) return false;

    Object* dict{};
    bool showAll = false;
    void* args[]{&mapId, &showAll};
    std::vector<Root> ownedLists;
    if (!Invoke(runtime, getDict, mapManager, args, dict) || !dict) {
        showAll = true;
        void* other[]{&mapId, &showAll};
        if (!Invoke(runtime, getDict, mapManager, other, dict) || !dict) {
            for (const auto* listName : {"GetAllNpcNode", "GetAllSpecialPetNode", "GetAllMythicalPetNode",
                     "GetAllCollectionNode"}) {
                const auto* getList = runtime.FindMethodBySignature(managerClass, listName, {"System.Int32", "System.Boolean"});
                if (!getList) continue;
                Object* list{};
                void* listArgs[]{&mapId, &showAll};
                if (Invoke(runtime, getList, mapManager, listArgs, list) && list)
                    ownedLists.emplace_back(runtime, list);
            }
            if (ownedLists.empty()) return false;
        }
    }
    Root dictRoot(runtime, dict);

    const auto readNodes = [&](Object* list) {
        if (!list) return;
        Root listRoot(runtime, list);
        std::int32_t count{};
        if (!Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count) || count <= 0)
            return;
        const auto* listItem = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "Lens.Gameplay.UI.MapNodeBase");
        if (!listItem) return;
        for (std::int32_t index = 0; index < count; ++index) {
            Object* node{};
            void* indexArgs[]{&index};
            if (!Invoke(runtime, listItem, listRoot.get(), indexArgs, node) || !node) continue;
            auto* nodeClass = const_cast<Class*>(api.il2cpp_object_get_class(node));
            MapNode entry;
            Object* nameObj{};
            if (ReadInstanceField(runtime, node, nodeClass, "name", "System.String", nameObj) && nameObj) {
                if (const auto value = runtime.ReadString(nameObj, 256)) entry.name = *value;
            }
            if (ReadInstanceField(runtime, node, nodeClass, "configPos", "UnityEngine.Vector3", entry.position)) {
                entry.hasPosition = std::isfinite(entry.position.x) && std::isfinite(entry.position.y) &&
                    std::isfinite(entry.position.z);
            }
            ReadInstanceField(runtime, node, nodeClass, "id", "System.Int32", entry.pointId);
            ReadInstanceField(runtime, node, nodeClass, "entityId", "System.Int32", entry.entityId);
            for (const auto* idName : {"id", "entityId"}) {
                std::int32_t id{};
                if (!ReadInstanceField(runtime, node, nodeClass, idName, "System.Int32", id) || id <= 0) continue;
                auto& slot = c.nodes_[id];
                if (slot.name.empty()) slot.name = entry.name;
                if (!slot.hasPosition && entry.hasPosition) {
                    slot.position = entry.position;
                    slot.hasPosition = true;
                }
                if (!slot.pointId && entry.pointId) slot.pointId = entry.pointId;
                if (!slot.entityId && entry.entityId) slot.entityId = entry.entityId;
            }
        }
    };

    if (dictRoot.get()) {
        ForEachDictionary<std::int32_t>(runtime, dictRoot.get(), [&](std::int32_t, Object* value) -> bool {
            readNodes(value);
            return true;
        });
    }
    for (const auto& listRoot : ownedLists) readNodes(listRoot.get());

    ResolveAppearanceLayout(runtime, c);
    if (c.appearanceLayout_.valid) {
        for (auto& entry : c.nodes_) {
            alignas(16) std::array<std::uint8_t, 128> buffer{};
            auto id = entry.first;
            void* appearanceArgs[]{&id, buffer.data()};
            bool found{};
            if (!Value(runtime, c.appearanceLayout_.getter, nullptr, appearanceArgs, found) || !found) continue;
            auto readIntAt = [&](std::size_t idx) {
                std::int32_t val{};
                std::memcpy(&val, buffer.data() + c.appearanceLayout_.offsets[idx], sizeof(val));
                return val;
            };
            entry.second.hasAppearance = true;
            entry.second.specialIndex = readIntAt(0);
            entry.second.specialType = readIntAt(1);
            entry.second.color = readIntAt(2);
            entry.second.colorful = readIntAt(3);
        }
    }
    return true;
}

void CacheSyncLayout(const Runtime& runtime, Context& c, Class* syncClass, Class* serverDataClass) {
    const auto& api = runtime.Functions();
    if (syncClass && c.syncLayout_.syncClass != syncClass) {
        c.syncLayout_.syncClass = syncClass;
        c.syncLayout_.getSpecialType = runtime.FindMethodBySignature(syncClass, "get_SpecialType", {});
        c.syncLayout_.getSpecialIndex = runtime.FindMethodBySignature(syncClass, "get_SpecialIndex", {});
        c.syncLayout_.getSpecialValue = runtime.FindMethodBySignature(syncClass, "get_SpecialValue", {});
        c.syncLayout_.getColorfulId = runtime.FindMethodBySignature(syncClass, "get_ColorfulId", {});
        c.syncLayout_.getAllEnemies = runtime.FindMethodBySignature(syncClass, "get_AllEnemies", {});
        c.syncLayout_.getVisibleEnemies = runtime.FindMethodBySignature(syncClass, "get_VisibleEnemies", {});
        c.syncLayout_.getIsComplete = runtime.FindMethodBySignature(syncClass, "get_IsComplete", {});
    }
    if (!c.syncLayout_.completeField && serverDataClass) {
        auto* f = runtime.FindField(serverDataClass, "complete");
        if (f && runtime.TypeName(api.il2cpp_field_get_type(f)) == "System.Boolean" &&
            !(api.il2cpp_field_get_flags(f) & 0x10u))
            c.syncLayout_.completeField = f;
    }
    if (!c.syncLayout_.activeField && serverDataClass) {
        auto* f = runtime.FindField(serverDataClass, "active");
        if (f && runtime.TypeName(api.il2cpp_field_get_type(f)) == "System.Boolean" &&
            !(api.il2cpp_field_get_flags(f) & 0x10u))
            c.syncLayout_.activeField = f;
    }
}

void ReadServerDataStatus(const Runtime& runtime, Context& c, Object* map, Object* server,
                          std::int32_t objectId, Object* serverData, bool& outDone, bool& outActive) {
    const auto& api = runtime.Functions();
    outDone = false;
    outActive = true;

    if (server && objectId > 0) {
        Object* state{};
        std::int32_t completionId = objectId;
        void* completionArgs[]{&completionId};
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Completion)], server, completionArgs, state) && state) {
            if (const auto* storage = api.il2cpp_object_unbox(state)) {
                std::int32_t raw{};
                std::memcpy(&raw, storage, sizeof(raw));
                if (raw == c.completeState_) outDone = true;
            }
        }
    }

    if (map && !c.syncLayout_.mapChecked) {
        c.syncLayout_.mapChecked = true;
        c.syncLayout_.isObjectComplete = Member(runtime, map, "IsObjectComplete", {"System.Int32"}, "System.Boolean");
    }
    if (!outDone && map && objectId > 0 && c.syncLayout_.isObjectComplete) {
        bool mapComplete{false};
        std::int32_t queryId = objectId;
        void* mapArgs[]{&queryId};
        if (Value(runtime, c.syncLayout_.isObjectComplete, map, mapArgs, mapComplete) && mapComplete)
            outDone = true;
    }

    if (!serverData) return;
    auto* serverDataClass = const_cast<Class*>(api.il2cpp_object_get_class(serverData));
    CacheSyncLayout(runtime, c, nullptr, serverDataClass);
    if (!outDone && c.syncLayout_.completeField) {
        bool complete{false};
        api.il2cpp_field_get_value(serverData, c.syncLayout_.completeField, &complete);
        if (complete) outDone = true;
    }
    if (c.syncLayout_.activeField) {
        api.il2cpp_field_get_value(serverData, c.syncLayout_.activeField, &outActive);
    }

    Object* sync{};
    api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
    if (!sync) return;
    CacheSyncLayout(runtime, c, api.il2cpp_object_get_class(sync), serverDataClass);
    if (!outDone && c.syncLayout_.getIsComplete) {
        bool syncComplete{false};
        if (Value(runtime, c.syncLayout_.getIsComplete, sync, nullptr, syncComplete) && syncComplete)
            outDone = true;
    }
}

void ReadObjectServerStatus(const Runtime& runtime, Context& c, Object* map, Object* server,
                            std::int32_t objectId, Object*& outServerData, bool& outDone, bool& outActive) {
    outServerData = nullptr;
    if (map && objectId > 0) {
        std::int32_t id = objectId;
        void* serverArgs[]{&id};
        if (!Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::ServerData)], map, serverArgs, outServerData))
            outServerData = nullptr;
    }
    ReadServerDataStatus(runtime, c, map, server, objectId, outServerData, outDone, outActive);
}

bool IsSpecialMemberVisible(const Runtime& runtime, Context& c, Object* sync, std::int32_t specialIndex) {
    if (!sync || specialIndex < 0) return false;
    auto* syncClass = const_cast<Class*>(runtime.Functions().il2cpp_object_get_class(sync));
    CacheSyncLayout(runtime, c, syncClass, nullptr);
    if (!c.syncLayout_.getVisibleEnemies) return true;
    Object* list{};
    if (!Invoke(runtime, c.syncLayout_.getVisibleEnemies, sync, nullptr, list) || !list) return true;
    Root listRoot(runtime, list);
    const auto* getCount = Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32");
    const auto* getItem = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
    std::int32_t count{};
    if (!getCount || !getItem || !Value(runtime, getCount, listRoot.get(), nullptr, count) || count < 0)
        return true;
    for (std::int32_t i = 0; i < count; ++i) {
        std::int32_t visibleIndex{};
        void* indexArgs[]{&i};
        if (Value(runtime, getItem, listRoot.get(), indexArgs, visibleIndex) && visibleIndex == specialIndex)
            return true;
    }
    return false;
}

void CheckServerDataSpecialMember(const Runtime& runtime, Context& c, Object* serverData,
                                  std::optional<std::int32_t> fallbackIndex, bool& ioDone,
                                  std::int32_t* outSpecialType) {
    if (!serverData) return;
    Object* sync{};
    runtime.Functions().il2cpp_field_get_value(serverData, c.syncField_, &sync);
    if (!sync) return;
    auto* syncClass = const_cast<Class*>(runtime.Functions().il2cpp_object_get_class(sync));
    CacheSyncLayout(runtime, c, syncClass, nullptr);
    std::int32_t specialType{};
    if (!c.syncLayout_.getSpecialType ||
        !Value(runtime, c.syncLayout_.getSpecialType, sync, nullptr, specialType))
        return;
    if (outSpecialType) *outSpecialType = specialType;
    if (specialType == 0) return;
    std::int32_t specialIndex = fallbackIndex.value_or(-1);
    if (c.syncLayout_.getSpecialIndex) {
        std::int32_t syncIndex{};
        if (Value(runtime, c.syncLayout_.getSpecialIndex, sync, nullptr, syncIndex))
            specialIndex = syncIndex;
    }
    if (!IsSpecialMemberVisible(runtime, c, sync, specialIndex))
        ioDone = true;
}

Walk ScanWholeMapPets(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    const auto& api = runtime.Functions();

    {
        std::int32_t worldId{};
        if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) &&
            worldId > 0 && worldId != c.worldId_) {
            c.worldId_ = worldId;
            c.worldName_.clear();
            c.wholeMapIds_.clear();
            c.wholeMapIdsSet_.clear();
            c.wholeMapKinds_.clear();
            c.wholeMapIdKinds_.clear();
            c.wholeMapGathering_ = true;
            c.wholeMapDone_ = false;
            c.wholeMapIndex_ = 0;
            c.wholeMapKindIndex_ = 0;
            c.nodes_.clear();
            c.nodesReady_ = false;
            c.appearanceSeen_.clear();
            c.cells_.clear();
            c.areasDone_ = false;
            c.mapTargetsSeen_.clear();
            c.specialScanned_ = false;
            c.takenIds_.clear();
            c.petIds_.clear();
            c.positionCache_.clear();
            c.objectKind_.clear();
            c.petTotal_ = 0;
            c.petKnown_ = 0;
            c.sweep_ = Sweep::Idle;
            c.sweepPoints_.clear();
            c.sweepVisits_.clear();
            c.sweepIndex_ = 0;
            c.sweepLastKnown_ = 0;
            c.sweepIdle_ = 0;
        }
    }

    BuildNameTables(runtime, c);
    ProbePetStore(runtime, c);

    if (c.wholeMapKinds_.empty()) {
        for (std::size_t index = 0; index < c.kindNames_.size(); ++index)
            c.wholeMapKinds_.push_back(index);
        if (c.wholeMapKinds_.empty()) {
            c.detail_ = "no enemy-group object type found";
            return Walk::Fatal;
        }
    }

    if (c.worldId_ > 0 && !c.nodesReady_) {
        auto* azurWorld = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
        const auto* getMapMgr = azurWorld ? runtime.FindMethodBySignature(azurWorld, "get_MapMgr", {}) : nullptr;
        Object* mapMgr{};
        if (getMapMgr && Invoke(runtime, getMapMgr, nullptr, nullptr, mapMgr) && mapMgr)
            BuildNodeIndex(runtime, c, mapMgr, c.worldId_);
    }

    for (const auto& entry : c.nodes_) {
        if (!entry.second.hasAppearance || !entry.second.specialType) continue;
        const auto& node = entry.second;
        if (!c.appearanceSeen_.insert(entry.first).second) continue;
        const auto statusId = node.entityId > 0 ? node.entityId : entry.first;
        Object* nodeServerData{};
        bool nodeDone = false, nodeActive = true;
        ReadObjectServerStatus(runtime, c, map, server, statusId, nodeServerData, nodeDone, nodeActive);
        CheckServerDataSpecialMember(runtime, c, nodeServerData, node.specialIndex, nodeDone);
        if (nodeDone || !nodeActive) {
            c.takenIds_.insert(entry.first);
            if (node.entityId > 0) c.takenIds_.insert(node.entityId);
        }
        auto petId = RarePetId(runtime, c, entry.first, node.specialIndex);
        if (!petId) {
            if (const auto base = c.enemyBasePet_.find(entry.first); base != c.enemyBasePet_.end())
                petId = base->second;
        }
        std::string petName = node.name;
        if (petName.empty()) petName = PetName(runtime, c, entry.first, node.specialIndex);
        if (petName.empty() && petId) {
            if (const auto pet = c.petNames_.find(petId); pet != c.petNames_.end())
                petName = pet->second;
        }
        Target target;
        target.objectId = entry.first;
        target.petId = petId;
        target.worldId = c.worldId_;
        target.groupId = node.entityId;
        target.specialType = node.specialType;
        target.colorfulId = node.colorful;
        target.specialValue = node.color;
        target.category = RarityLabel(c.text, node.specialType);
        target.kind = "node";
        target.petName = petName;
        target.name = petName.empty()
            ? "node=" + std::to_string(entry.first)
            : petName + "  node=" + std::to_string(entry.first);
        target.position[0] = node.position.x;
        target.position[1] = node.position.y;
        target.position[2] = node.position.z;
        target.taken = nodeDone || !nodeActive;
        target.active = nodeActive;
        ApplyPetProgress(c, target);
        c.nodeTargets_.push_back(std::move(target));
    }

    if (c.wholeMapGathering_) {
        const auto kindIndex = c.wholeMapKindIndex_ < c.wholeMapKinds_.size() ? c.wholeMapKinds_[c.wholeMapKindIndex_] : 0;
        std::int32_t kind = kindIndex < c.kinds_.size() ? c.kinds_[kindIndex] : 0;
        void* args[]{&kind};
        Object* ids{};
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::Objects)], local, args, ids) && ids) {
            Root idsRoot(runtime, ids);
            std::int32_t count{};
            if (Value(runtime, Member(runtime, idsRoot.get(), "get_Count", {}, "System.Int32"), idsRoot.get(), nullptr, count) && count > 0) {
                const auto* item = Member(runtime, idsRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
                if (item) {
                    for (std::int32_t index = 0; index < count; ++index) {
                        std::int32_t id{};
                        void* indexArgs[]{&index};
                        if (Value(runtime, item, idsRoot.get(), indexArgs, id) && id > 0 &&
                            c.wholeMapIdsSet_.insert(id).second) {
                            c.wholeMapIds_.push_back(id);
                            c.wholeMapIdKinds_.push_back(kindIndex < c.kindNames_.size()
                                ? c.kindNames_[kindIndex] : std::string("pet"));
                            c.objectKind_[id] = kind;
                        }
                    }
                }
            }
        }
        ++c.wholeMapKindIndex_;
        if (c.wholeMapKindIndex_ >= c.wholeMapKinds_.size()) {
            c.wholeMapGathering_ = false;
            c.wholeMapIndex_ = 0;
        }
        return Walk::Progress;
    }

    std::uint32_t budget = kWholeMapFrameBudget;
    while (budget && c.wholeMapIndex_ < c.wholeMapIds_.size()) {
        --budget;
        const auto objectId = c.wholeMapIds_[c.wholeMapIndex_++];
        c.kindName_ = c.wholeMapIndex_ <= c.wholeMapIdKinds_.size() ? c.wholeMapIdKinds_[c.wholeMapIndex_ - 1]
            : std::string("pet");

        Object* serverData{};
        bool done = false, active = true;
        ReadObjectServerStatus(runtime, c, map, server, objectId, serverData, done, active);

        if (done || !active) {
            c.takenIds_.insert(objectId);
            if (const auto known = c.known_.find(std::make_pair(c.worldId_, objectId)); known != c.known_.end()) {
                known->second.taken = true;
                known->second.active = active;
            }
        } else {
            c.takenIds_.erase(objectId);
        }

        if (!serverData) {
            if (!done && active) {
                c.known_.erase(std::make_pair(c.worldId_, objectId));
            }
            continue;
        }
        Object* sync{};
        api.il2cpp_field_get_value(serverData, c.syncField_, &sync);
        if (!sync) continue;
        if (!c.syncLayout_.getSpecialType) continue;
        std::int32_t specialType{};
        if (!Value(runtime, c.syncLayout_.getSpecialType, sync, nullptr, specialType)) continue;

        std::int32_t specialIndex{}, colorfulId{}, specialValue{};
        if (c.syncLayout_.getSpecialIndex) Value(runtime, c.syncLayout_.getSpecialIndex, sync, nullptr, specialIndex);
        if (c.syncLayout_.getSpecialValue) Value(runtime, c.syncLayout_.getSpecialValue, sync, nullptr, specialValue);
        if (c.syncLayout_.getColorfulId) Value(runtime, c.syncLayout_.getColorfulId, sync, nullptr, colorfulId);

        const bool memberTaken = specialType != 0 && !IsSpecialMemberVisible(runtime, c, sync, specialIndex);
        const bool effectiveTaken = done || !active || memberTaken;
        if (effectiveTaken) c.takenIds_.insert(objectId);
        else c.takenIds_.erase(objectId);

        const auto memberAt = [&](const Method* allMethod) -> std::int32_t {
            Object* list{};
            if (!allMethod || !Invoke(runtime, allMethod, sync, nullptr, list) || !list) return 0;
            Root listRoot(runtime, list);
            std::int32_t count{};
            Value(runtime, Member(runtime, listRoot.get(), "get_Count", {}, "System.Int32"), listRoot.get(), nullptr, count);
            const auto* item = Member(runtime, listRoot.get(), "get_Item", {"System.Int32"}, "System.Int32");
            if (!item || count <= 0) return 0;
            auto index = specialIndex;
            if (index < 0 || index >= count) index = 0;
            std::int32_t member{};
            void* indexArgs[]{&index};
            return Value(runtime, item, listRoot.get(), indexArgs, member) ? member : 0;
        };
        std::int32_t memberId = memberAt(c.syncLayout_.getAllEnemies);
        if (!memberId) memberId = memberAt(c.syncLayout_.getVisibleEnemies);

        Vector3 position{};
        bool hasPos = false;
        api.il2cpp_field_get_value(serverData, c.bornPositionField_, &position);
        if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
            (position.x != 0.0 || position.y != 0.0 || position.z != 0.0)) {
            hasPos = true;
        } else {
            Object* mapRow{};
            std::int32_t rowId = objectId;
            std::int32_t rowWorld = c.worldId_;
            void* rowArgs[]{&rowId, &rowWorld};
            if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapRow)], nullptr, rowArgs, mapRow) && mapRow) {
                Root rowRoot(runtime, mapRow);
                Vector3 mapped{};
                if (StructValue(runtime, c.methods_[static_cast<std::size_t>(Call::MapPosition)], rowRoot.get(), mapped) &&
                    std::isfinite(mapped.x) && std::isfinite(mapped.y) && std::isfinite(mapped.z) &&
                    (mapped.x != 0.0 || mapped.y != 0.0 || mapped.z != 0.0)) {
                    position = mapped;
                    hasPos = true;
                }
            }
            if (!hasPos) {
                for (const auto candidateValue : {memberId, objectId}) {
                    auto candidate = candidateValue;
                    if (!candidate) continue;
                    bool found{};
                    Vector3 spawn{};
                    void* positionArgs[]{&candidate, &spawn};
                    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) &&
                        found && std::isfinite(spawn.x) && std::isfinite(spawn.y) && std::isfinite(spawn.z) &&
                        (spawn.x != 0.0 || spawn.y != 0.0 || spawn.z != 0.0)) {
                        position = spawn;
                        hasPos = true;
                        break;
                    }
                }
            }
        }

        std::int32_t pointId = 0;
        std::string petName;
        for (const auto candidateId : {objectId, memberId}) {
            if (!candidateId) continue;
            const auto found = c.nodes_.find(candidateId);
            if (found == c.nodes_.end()) continue;
            if (!pointId && found->second.pointId) pointId = found->second.pointId;
            if (petName.empty() && !found->second.name.empty()) petName = found->second.name;
            if (!hasPos && found->second.hasPosition) {
                position = found->second.position;
                hasPos = true;
            }
        }
        std::int32_t petId = RarePetId(runtime, c, objectId, specialIndex);
        if (!petId && memberId) {
            if (const auto base = c.enemyBasePet_.find(memberId); base != c.enemyBasePet_.end())
                petId = base->second;
        }
        if (petName.empty()) petName = PetName(runtime, c, objectId, specialIndex);
        if (petName.empty() && petId) {
            if (const auto pet = c.petNames_.find(petId); pet != c.petNames_.end())
                petName = pet->second;
        }

        Target target;
        target.objectId = objectId;
        target.petId = petId;
        target.groupId = specialIndex;
        target.worldId = c.worldId_;
        target.pointId = pointId;
        target.specialType = specialType;
        target.specialValue = specialValue;
        target.colorfulId = colorfulId;
        target.category = RarityLabel(c.text, specialType);
        target.kind = c.kindName_;
        target.petName = petName;
        target.name = petName.empty() ? std::string{} : petName + "  ";
        target.name += "obj=" + std::to_string(objectId) + " idx=" + std::to_string(specialIndex);
        target.position[0] = position.x;
        target.position[1] = position.y;
        target.position[2] = position.z;
        target.taken = effectiveTaken;
        target.active = active;
        ApplyPetProgress(c, target);

        c.known_[std::make_pair(target.worldId, objectId)] = std::move(target);
    }
    if (c.wholeMapIndex_ >= c.wholeMapIds_.size()) {
        for (auto it = c.known_.begin(); it != c.known_.end();) {
            if (it->first.first != c.worldId_ || c.wholeMapIdsSet_.count(it->first.second)) {
                ++it;
                continue;
            }
            Object* missingServerData{};
            bool missingDone = false, missingActive = true;
            ReadObjectServerStatus(runtime, c, map, server, it->first.second, missingServerData, missingDone, missingActive);
            CheckServerDataSpecialMember(runtime, c, missingServerData, std::nullopt, missingDone);
            if (missingDone || !missingActive) {
                it->second.taken = true;
                it->second.active = missingActive;
                c.takenIds_.insert(it->first.second);
                ++it;
            } else if (!missingServerData) {
                it = c.known_.erase(it);
            } else {
                ++it;
            }
        }
        c.wholeMapDone_ = true;
    }
    return Walk::Progress;
}

Walk ScanCoverage(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_ = "map not prepared";
        return Walk::Retry;
    }
    if (c.areaNames_.empty()) c.areaNames_ = BuildAreaNames(runtime, c);
    if (c.worldName_.empty() && c.worldId_ > 0) {
        const auto found = c.areaNames_.find(c.worldId_);
        if (found != c.areaNames_.end()) c.worldName_ = found->second;
    }

    constexpr double kCell = 600.0;
    struct Cell {
        std::int32_t x{}, z{};
        std::uint32_t total{}, known{}, unknown{};
        Vector3 sum{};
        std::int32_t unknownObject{};
        Vector3 unknownPosition{};
        bool hasUnknown{};
    };
    std::map<std::pair<std::int32_t, std::int32_t>, Cell> cells;

    for (const auto objectId : c.wholeMapIds_) {
        const auto kindIndex = c.kindIndexOf(objectId);
        const bool pet = kindIndex >= 0 && c.IsPetKind(c.kinds_[kindIndex]);
        if (!pet) continue;

        Vector3 position{};
        bool found = false;
        const auto cached = c.positionCache_.find(objectId);
        if (cached != c.positionCache_.end()) {
            position = cached->second;
            found = true;
        } else {
            auto id = objectId;
            void* positionArgs[]{&id, &position};
            if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::Position)], manager, positionArgs, found) &&
                found && std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z))
                c.positionCache_[objectId] = position;
            else
                found = false;
        }
        if (!found) continue;

        c.petIds_.insert(objectId);
        const auto cellX = static_cast<std::int32_t>(std::floor(position.x / kCell));
        const auto cellZ = static_cast<std::int32_t>(std::floor(position.z / kCell));
        auto& cell = cells[{cellX, cellZ}];
        cell.x = cellX;
        cell.z = cellZ;
        // Accumulate ONLY pet positions counted in cell.total so cell.sum / cell.total stays inside the map.
        cell.sum.x += position.x;
        cell.sum.y += position.y;
        cell.sum.z += position.z;
        ++cell.total;
        if (c.known_.count(std::make_pair(c.worldId_, objectId))) {
            ++cell.known;
        } else {
            ++cell.unknown;
            if (!cell.hasUnknown) {
                cell.hasUnknown = true;
                cell.unknownObject = objectId;
                cell.unknownPosition = position;
            }
        }
    }

    c.cells_.clear();
    for (const auto& entry : cells) {
        const auto& cell = entry.second;
        if (!cell.total) continue;
        AreaRow row;
        row.areaId = static_cast<std::int64_t>(cell.x) * 100000 + cell.z;
        row.sceneId = cell.x;
        row.type = cell.z;
        row.total = cell.total;
        row.known = cell.known;
        row.unknown = cell.unknown;
        row.center = {cell.sum.x / cell.total, cell.sum.y / cell.total, cell.sum.z / cell.total};
        row.unknownObject = cell.unknownObject;
        row.unknownPosition = cell.unknownPosition;
        row.hasUnknown = cell.hasUnknown;
        c.cells_.push_back(std::move(row));
    }
    std::sort(c.cells_.begin(), c.cells_.end(), [](const AreaRow& left, const AreaRow& right) {
        if (left.unknown != right.unknown) return left.unknown > right.unknown;
        return left.areaId < right.areaId;
    });

    c.petTotal_ = static_cast<std::uint32_t>(c.petIds_.size());
    c.petKnown_ = 0;
    for (const auto id : c.petIds_)
        if (c.known_.count(std::make_pair(c.worldId_, id))) ++c.petKnown_;
    return Walk::Progress;
}

// ---------------------------------------------------------------------------
// Model publishing
// ---------------------------------------------------------------------------

void Publish(Context& c) {
    Settings opts;
    if (const auto loaded = c.options.load()) opts = *loaded;
    else {
        std::scoped_lock lock(c.settingsMutex);
        opts = c.settings;
    }

    Model model;
    model.phase = c.phase_;
    model.failure = c.detail_;
    c.targets_.clear();

    const auto accept = [&](const Target& target) {
        if ((target.taken || !target.active) && !opts.showTaken) return false;
        if (opts.currentMapOnly) {
            if (!target.worldId) return false;
            if (c.worldId_ && target.worldId != c.worldId_) return false;
        }
        if (opts.onlyUncaughtRarity && target.rarityCaught) return false;
        if (opts.hideFullProgress && target.caughtLimit > 0 && target.caughtCount >= target.caughtLimit) return false;
        return true;
    };

    std::uint32_t rareTotal = 0, rareTaken = 0;
    for (const auto& entry : c.known_) {
        Target target = entry.second;
        if (c.petStoreReady_) ApplyPetProgress(c, target);
        if (target.specialType) {
            ++rareTotal;
            if (target.taken || !target.active) ++rareTaken;
        }
        if (!accept(target)) continue;
        c.targets_.push_back(std::move(target));
    }
    std::set<std::pair<std::int32_t, std::int32_t>> nodeSeen;
    for (const auto& entry : c.nodeTargets_) {
        if ((entry.objectId && c.known_.count(std::make_pair(entry.worldId, entry.objectId))) ||
            (entry.groupId && c.known_.count(std::make_pair(entry.worldId, entry.groupId)))) continue;
        if ((entry.objectId && nodeSeen.count(std::make_pair(entry.worldId, entry.objectId))) ||
            (entry.groupId && nodeSeen.count(std::make_pair(entry.worldId, entry.groupId)))) continue;
        if (entry.objectId) nodeSeen.insert(std::make_pair(entry.worldId, entry.objectId));
        if (entry.groupId) nodeSeen.insert(std::make_pair(entry.worldId, entry.groupId));
        Target target = entry;
        if (target.worldId == c.worldId_ &&
            ((target.objectId && c.takenIds_.count(target.objectId)) ||
             (target.groupId && c.takenIds_.count(target.groupId)))) {
            target.taken = true;
        }
        if (c.petStoreReady_) ApplyPetProgress(c, target);
        if (!accept(target)) continue;
        c.targets_.push_back(std::move(target));
    }

    std::map<std::string, std::uint32_t> names;
    for (const auto& target : c.targets_) {
        const auto& name = target.petName;
        if (name.empty() || name.rfind("obj=", 0) == 0 || name.rfind("objId=", 0) == 0) continue;
        ++names[name];
    }

    if (!opts.nameFilter.empty()) {
        std::vector<Target> kept;
        kept.reserve(c.targets_.size());
        for (const auto& target : c.targets_)
            if (NameMatches(opts.nameFilter, target.petName) || NameMatches(opts.nameFilter, target.name))
                kept.push_back(target);
        c.targets_ = std::move(kept);
    }

    std::stable_sort(c.targets_.begin(), c.targets_.end(),
        [&opts](const Target& left, const Target& right) {
            if (opts.preferUnowned) {
                const int lb = ProgressBucket(left), rb = ProgressBucket(right);
                if (lb != rb) return lb < rb;
                if (left.caughtCount != right.caughtCount) return left.caughtCount < right.caughtCount;
            }
            if (left.specialType != right.specialType) return left.specialType > right.specialType;
            return left.objectId < right.objectId;
        });

    std::uint32_t index = 0;
    const auto caughtLabel = c.text.Text("state.caught", "Caught");
    const auto highlight = c.highlightedKey.load();
    bool anyOverlay = false;
    for (auto& target : c.targets_) {
        target.mapId = static_cast<std::int32_t>(++index);
        std::string label = "[" + target.category + "] ";
        if (!target.petName.empty()) label += target.petName;
        else label += "id=" + std::to_string(target.objectId);
        if (target.taken) label += " (" + caughtLabel + ")";
        target.overlayTitle = std::move(label);
        const bool here = !c.worldId_ || !target.worldId || target.worldId == c.worldId_;
        const bool marked = target.specialType != 0 || PackTargetKey(target.worldId, target.objectId) == highlight;
        if (here && marked) anyOverlay = true;
    }
    c.hasOverlayTargets.store(anyOverlay);
    model.targets = c.targets_;

    std::map<std::int32_t, std::uint32_t> counts;
    for (const auto& target : c.targets_) ++counts[target.specialType];
    for (std::int32_t rarity = 0; rarity < kRarityCount; ++rarity) {
        const auto found = counts.find(rarity);
        CategoryRow row;
        row.id = rarity;
        row.label = RarityLabel(c.text, rarity);
        row.count = found != counts.end() ? found->second : 0u;
        model.categories.push_back(std::move(row));
    }

    for (const auto& [name, count] : names) model.names.push_back({name, count});
    std::stable_sort(model.names.begin(), model.names.end(),
        [](const NameRow& left, const NameRow& right) {
            if (left.count != right.count) return left.count > right.count;
            return left.label < right.label;
        });

    model.worldId = c.worldId_;
    model.worldName = c.worldName_;
    model.areaNames = c.areaNames_;
    model.rareTotal = rareTotal;
    model.rareTaken = rareTaken;
    model.petTotal = c.petTotal_;
    model.petKnown = c.petKnown_;
    model.sweeping = c.sweep_ != Sweep::Idle;
    model.sweepDone = c.sweepIndex_;
    model.sweepTotal = c.sweepPoints_.size();
    c.model.store(std::make_shared<Model>(std::move(model)));
}

void Fail(Context& c, const std::string& reason) {
    c.detail_ = reason;
    c.phase_ = Phase::Unavailable;
    LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan: " + reason);
    Publish(c);
}

// ---------------------------------------------------------------------------
// Game step
// ---------------------------------------------------------------------------

std::string PositionText(const Target& target) {
    char buffer[128]{};
    std::snprintf(buffer, sizeof(buffer), "%.1f, %.1f, %.1f", target.position[0], target.position[1], target.position[2]);
    return buffer;
}

void ResetForScan(Context& c);

void RefreshRareTargets(const Runtime& runtime, Context& c) {
    Object *world{}, *map{}, *local{}, *server{}, *manager{};
    if (!WorldState(runtime, c, world, map, local, server, manager)) {
        c.detail_.clear();
        return;
    }
    std::int32_t worldId{};
    if (Value(runtime, c.methods_[static_cast<std::size_t>(Call::WorldId)], world, nullptr, worldId) &&
        worldId > 0 && worldId != c.worldId_) {
        ResetForScan(c);
        return;
    }

    bool changed = false;
    for (auto it = c.known_.begin(); it != c.known_.end();) {
        if (it->first.first != c.worldId_ || it->second.specialType == 0) {
            ++it;
            continue;
        }
        const std::int32_t objectId = it->first.second;
        Object* serverData{};
        bool done = false, active = true;
        ReadObjectServerStatus(runtime, c, map, server, objectId, serverData, done, active);
        if (serverData) {
            std::int32_t liveSpecialType = it->second.specialType;
            CheckServerDataSpecialMember(runtime, c, serverData, it->second.groupId, done, &liveSpecialType);
            const bool newTaken = done || !active;
            if (liveSpecialType != it->second.specialType || newTaken != it->second.taken || active != it->second.active) {
                it->second.specialType = liveSpecialType;
                it->second.category = RarityLabel(c.text, liveSpecialType);
                it->second.taken = newTaken;
                it->second.active = active;
                if (newTaken) c.takenIds_.insert(objectId);
                else c.takenIds_.erase(objectId);
                changed = true;
            }
            ++it;
        } else if (done || !active) {
            if (!it->second.taken || it->second.active != active) {
                it->second.taken = true;
                it->second.active = active;
                c.takenIds_.insert(objectId);
                changed = true;
            }
            ++it;
        } else {
            c.takenIds_.erase(objectId);
            it = c.known_.erase(it);
            changed = true;
        }
    }

    for (auto& target : c.nodeTargets_) {
        if (target.worldId != c.worldId_ || target.specialType == 0) continue;
        const std::int32_t queryId = target.groupId > 0 ? target.groupId : target.objectId;
        if (queryId <= 0) continue;
        Object* serverData{};
        bool done = false, active = true;
        ReadObjectServerStatus(runtime, c, map, server, queryId, serverData, done, active);
        if (!serverData && !done && active && target.groupId > 0 && target.objectId > 0 && target.objectId != target.groupId) {
            ReadObjectServerStatus(runtime, c, map, server, target.objectId, serverData, done, active);
        }
        CheckServerDataSpecialMember(runtime, c, serverData, target.groupId, done);
        const bool newTaken = done || !active;
        if (newTaken != target.taken || active != target.active) {
            target.taken = newTaken;
            target.active = active;
            if (newTaken) {
                if (target.objectId > 0) c.takenIds_.insert(target.objectId);
                if (target.groupId > 0) c.takenIds_.insert(target.groupId);
            }
            changed = true;
        }
    }

    if (changed) {
        c.petStoreReady_ = false;
        ProbePetStore(runtime, c);
        Publish(c);
        {
            std::scoped_lock lock(c.ioMutex);
            c.pendingCacheWrite = SerializeKnownJson(c);
        }
        ScheduleFileWrites(c);
    }
}

struct StepFrame {
    Context* c;
    const Runtime* runtime;
};

void ScanStepBody(void* raw) {
    auto& frame = *static_cast<StepFrame*>(raw);
    auto& c = *frame.c;
    const Runtime& runtime = *frame.runtime;
    switch (c.phase_) {
        case Phase::Binding: {
            if (!ResolveMethods(runtime, c)) { Fail(c, c.detail_); return; }
            if (!ResolveKinds(runtime, c)) { Fail(c, c.detail_); return; }
            if (!ResolveCompletion(runtime, c)) { Fail(c, c.detail_); return; }
            c.phase_ = Phase::Scanning;
            c.targets_.clear();
            Publish(c);
            break;
        }
        case Phase::Scanning: {
            const auto whole = ScanWholeMapPets(runtime, c);
            if (whole == Walk::Fatal) { Fail(c, c.detail_); return; }
            if (!c.specialScanned_) {
                const auto specials = ScanSpecialPets(runtime, c);
                if (specials == Walk::Fatal) { Fail(c, c.detail_); return; }
                c.specialScanned_ = true;
            }
            if (!c.wholeMapDone_) {
                if (++c.tick_ % 10 == 0) Publish(c);
                break;
            }
            if (!c.areasDone_) {
                const auto cells = ScanCoverage(runtime, c);
                if (cells == Walk::Fatal) { Fail(c, c.detail_); return; }
                c.areasDone_ = true;
            }
            c.phase_ = Phase::Ready;
            c.nextRareRefresh_ = Clock::now() + std::chrono::seconds(1);
            Publish(c);
            {
                std::uint32_t rareCount = 0;
                std::uint32_t logged = 0;
                for (const auto& entry : c.known_) {
                    const auto& t = entry.second;
                    if (!t.specialType) continue;
                    ++rareCount;
                    if (t.worldId == c.worldId_ && logged < 20) {
                        ++logged;
                        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                            "RarityScan rare: world=" + std::to_string(t.worldId) +
                            " id=" + std::to_string(t.objectId) +
                            " pet=" + std::to_string(t.petId) +
                            " type=" + std::to_string(t.specialType) +
                            " taken=" + std::to_string(t.taken ? 1 : 0) +
                            " active=" + std::to_string(t.active ? 1 : 0) +
                            " name=" + (!t.petName.empty() ? t.petName : t.name) +
                            " pos=(" + PositionText(t) + ")");
                    }
                }
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                    "RarityScan: scan ready world=" + std::to_string(c.worldId_) +
                    " known=" + std::to_string(c.known_.size()) +
                    " rare=" + std::to_string(rareCount) +
                    " nodeTargets=" + std::to_string(c.nodeTargets_.size()) +
                    " listed=" + std::to_string(c.targets_.size()));
            }
            {
                std::scoped_lock lock(c.ioMutex);
                c.pendingCacheWrite = SerializeKnownJson(c);
            }
            ScheduleFileWrites(c);
            break;
        }
        case Phase::Ready:
            RefreshRareTargets(runtime, c);
            break;
        default: break;
    }
}

bool GuardedStep(void* raw) noexcept {
    auto& frame = *static_cast<StepFrame*>(raw);
    auto& c = *frame.c;
    __try {
        ScanStepBody(raw);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        c.faulted.store(true);
        char message[192]{};
        std::snprintf(message, sizeof(message), "RarityScan: memory access fault at phase %d",
            static_cast<int>(c.phase_));
        if (c.core && c.core->log)
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_ERROR, StringView(message));
        return false;
    }
}

CabbirdStatusV1 CABBIRD_CALL RuntimeWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto& c = *static_cast<Context*>(user);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        if (c.faulted.load()) return Status(CABBIRD_STATUS_V1_FAILED);
        const Runtime runtime(*api);
        StepFrame frame{&c, &runtime};
        if (!GuardedStep(&frame)) {
            Fail(c, "scan stopped due to memory fault");
            return Status(CABBIRD_STATUS_V1_FAILED);
        }
        return Ok();
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

bool ResolveMapLocateLayout(const Runtime& runtime, Context& c) {
    if (c.locateLayout_.checked) return c.locateLayout_.valid;
    c.locateLayout_.checked = true;
    const auto& api = runtime.Functions();
    if (!api.il2cpp_type_get_object || !api.il2cpp_string_new || !c.metadata ||
        !c.metadata->resolve_instance_field)
        return false;

    auto* optionsClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "PageBigMapOptions");
    auto* activatorClass = runtime.FindClassAnyImage("System", "Activator");
    auto* uiManagerClass = runtime.FindClassAnyImage("Azur.Gameplay.UI", "UIManager");
    auto* bigMapClass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "PageBigMap");
    if (!optionsClass || !activatorClass || !uiManagerClass || !bigMapClass) return false;

    const auto* createInstance = runtime.FindMethodBySignature(activatorClass, "CreateInstance", {"System.Type"});
    const auto* uiOpen = runtime.FindMethodBySignature(uiManagerClass, "Open",
        {"System.String", "Azur.Gameplay.UI.UIOptions", "System.Action<System.Boolean>", "System.Boolean"});
    const auto* uiIsPageShowed = runtime.FindMethodBySignature(uiManagerClass, "IsPageShowed", {"System.String"});
    const auto* uiGetPage = runtime.FindMethodBySignature(uiManagerClass, "GetPage", {"System.String"});
    if (!createInstance || !uiOpen) return false;

    CabbirdUnityFieldResultV1 areaIdRes{sizeof(areaIdRes)};
    const CabbirdUnityFieldRequestV1 areaIdReq{sizeof(areaIdReq), sizeof(std::int32_t),
        StringView("Lens.Gameplay.UI.PageBigMapOptions"), StringView("areaId"), StringView("System.Int32")};
    if (!Succeeded(c.metadata->resolve_instance_field(c.metadata->user, &areaIdReq, &areaIdRes)))
        return false;

    CabbirdUnityFieldResultV1 bigMapAreaRes{sizeof(bigMapAreaRes)};
    const CabbirdUnityFieldRequestV1 bigMapAreaReq{sizeof(bigMapAreaReq), sizeof(std::int32_t),
        StringView("Lens.Gameplay.UI.PageBigMap"), StringView("areaId"), StringView("System.Int32")};
    const bool hasBigMapArea = Succeeded(c.metadata->resolve_instance_field(
        c.metadata->user, &bigMapAreaReq, &bigMapAreaRes));

    CabbirdUnityFieldResultV1 initDoneRes{sizeof(initDoneRes)};
    const CabbirdUnityFieldRequestV1 initDoneReq{sizeof(initDoneReq), 1u,
        StringView("Lens.Gameplay.UI.PageBigMap"), StringView("initAllFinished"), StringView("System.Boolean")};
    const bool hasInitDone = Succeeded(c.metadata->resolve_instance_field(
        c.metadata->user, &initDoneReq, &initDoneRes));

    c.locateLayout_.optionsClass = optionsClass;
    c.locateLayout_.bigMapClass = bigMapClass;
    c.locateLayout_.areaIdOffset = areaIdRes.offset;
    c.locateLayout_.bigMapAreaIdOffset = hasBigMapArea ? bigMapAreaRes.offset : 0u;
    c.locateLayout_.initAllFinishedOffset = hasInitDone ? initDoneRes.offset : 0u;
    c.locateLayout_.createInstance = createInstance;
    c.locateLayout_.uiOpen = uiOpen;
    c.locateLayout_.uiIsPageShowed = uiIsPageShowed;
    c.locateLayout_.uiGetPage = uiGetPage;
    c.locateLayout_.focusTargetPoint = runtime.FindMethodBySignature(bigMapClass, "FocusTargetPoint",
        {"UnityEngine.Vector3"});
    c.locateLayout_.setMapPosition = runtime.FindMethodBySignature(bigMapClass, "SetMapPosition",
        {"UnityEngine.Vector3"});
    auto* mapManagerClass = runtime.FindClassAnyImage("Azur.Gameplay.World", "WorldMapMgr");
    if (mapManagerClass) {
        c.locateLayout_.getItemAreaId = runtime.FindMethodBySignature(mapManagerClass, "GetItemAreaId",
            {"System.Int32", "System.Int32"});
        c.locateLayout_.getItemAreaIdWithPos = runtime.FindMethodBySignature(mapManagerClass, "GetItemAreaIdWithPos",
            {"System.Int32", "UnityEngine.Vector3"});
    }
    c.locateLayout_.valid = c.locateLayout_.focusTargetPoint != nullptr || c.locateLayout_.setMapPosition != nullptr;
    return c.locateLayout_.valid;
}

bool TryFocusOpenBigMap(const Runtime& runtime, Context& c, Object* pageKey, std::int32_t areaId,
                        const Vector3& pos, std::int32_t targetId, const char* tag) {
    const auto& api = runtime.Functions();
    if (!c.locateLayout_.uiIsPageShowed || !c.locateLayout_.uiGetPage) return false;
    bool shown = false;
    void* showArgs[]{pageKey};
    if (!Value(runtime, c.locateLayout_.uiIsPageShowed, nullptr, showArgs, shown) || !shown) return false;

    Object* page{};
    void* getArgs[]{pageKey};
    if (!Invoke(runtime, c.locateLayout_.uiGetPage, nullptr, getArgs, page) || !page) return false;
    if (!api.il2cpp_class_is_assignable_from ||
        !api.il2cpp_class_is_assignable_from(c.locateLayout_.bigMapClass, api.il2cpp_object_get_class(page)))
        return false;

    if (c.locateLayout_.bigMapAreaIdOffset) {
        std::int32_t openAreaId = 0;
        std::memcpy(&openAreaId,
            reinterpret_cast<const std::uint8_t*>(page) + c.locateLayout_.bigMapAreaIdOffset,
            sizeof(openAreaId));
        if (openAreaId != areaId) return false;
    }
    if (c.locateLayout_.initAllFinishedOffset) {
        std::uint8_t finished = 0;
        std::memcpy(&finished,
            reinterpret_cast<const std::uint8_t*>(page) + c.locateLayout_.initAllFinishedOffset,
            sizeof(finished));
        if (finished == 0) return false;
    }

    Vector3 focusPos = pos;
    void* focusArgs[]{&focusPos};
    Object* ignored{};
    const auto* method = c.locateLayout_.focusTargetPoint
        ? c.locateLayout_.focusTargetPoint
        : c.locateLayout_.setMapPosition;
    if (!Invoke(runtime, method, page, focusArgs, ignored)) return false;

    char posBuf[96]{};
    std::snprintf(posBuf, sizeof(posBuf), "%.1f, %.1f, %.1f", pos.x, pos.y, pos.z);
    LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
        std::string("RarityScan locate focused (") + tag + "): id=" + std::to_string(targetId) +
        " area=" + std::to_string(areaId) + " pos=(" + posBuf + ")");
    return true;
}

void LocateTargetOnMap(const Runtime& runtime, Context& c, const Target& target) {
    if (!ResolveMapLocateLayout(runtime, c)) {
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan locate failed: PageBigMap API unavailable");
        return;
    }
    const auto& api = runtime.Functions();
    const Vector3 pos{
        static_cast<float>(target.position[0]),
        static_cast<float>(target.position[1]),
        static_cast<float>(target.position[2]),
    };

    if (c.areaNames_.empty()) c.areaNames_ = BuildAreaNames(runtime, c);

    std::int32_t areaId = 0;
    const std::int32_t worldArg = target.worldId > 0 ? target.worldId : c.worldId_;
    if (worldArg > 0 && c.methods_[static_cast<std::size_t>(Call::MapManager)]) {
        Object* mapManager{};
        if (Invoke(runtime, c.methods_[static_cast<std::size_t>(Call::MapManager)], nullptr, nullptr, mapManager) &&
            mapManager) {
            if (target.objectId > 0 && c.locateLayout_.getItemAreaId) {
                std::int32_t w = worldArg, obj = target.objectId;
                void* args[]{&w, &obj};
                Value(runtime, c.locateLayout_.getItemAreaId, mapManager, args, areaId);
            }
            if (areaId <= 0 && c.locateLayout_.getItemAreaIdWithPos) {
                std::int32_t w = worldArg;
                Vector3 p = pos;
                void* args[]{&w, &p};
                Value(runtime, c.locateLayout_.getItemAreaIdWithPos, mapManager, args, areaId);
            }
        }
    }
    if (areaId <= 0 && worldArg > 0) {
        const auto foundArea = c.sceneDefaultArea_.find(worldArg);
        if (foundArea != c.sceneDefaultArea_.end()) areaId = foundArea->second;
    }
    if (areaId <= 0) areaId = worldArg;

    auto* pageKey = api.il2cpp_string_new("pageBigMap");
    if (!pageKey) {
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan locate failed: string allocation failed");
        return;
    }
    Root pageKeyRoot(runtime, pageKey);

    if (TryFocusOpenBigMap(runtime, c, pageKeyRoot.get(), areaId, pos, target.objectId, "immediate")) {
        c.focusPending_ = false;
        return;
    }

    auto* optionsType = api.il2cpp_type_get_object(api.il2cpp_class_get_type(c.locateLayout_.optionsClass));
    Object* optionsObj{};
    void* ctorArgs[]{optionsType};
    if (!optionsType || !Invoke(runtime, c.locateLayout_.createInstance, nullptr, ctorArgs, optionsObj) ||
        !optionsObj) {
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan locate failed: could not create PageBigMapOptions");
        return;
    }
    Root optionsRoot(runtime, optionsObj);
    std::memcpy(reinterpret_cast<std::uint8_t*>(optionsRoot.get()) + c.locateLayout_.areaIdOffset,
        &areaId, sizeof(areaId));

    bool ignoreOpenCheck = false;
    void* openArgs[]{pageKeyRoot.get(), optionsRoot.get(), nullptr, &ignoreOpenCheck};
    Object* ignored{};
    if (!Invoke(runtime, c.locateLayout_.uiOpen, nullptr, openArgs, ignored)) {
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan locate failed: UIManager.Open threw exception");
        return;
    }
    c.focusPending_ = true;
    c.pendingFocusAreaId_ = areaId;
    c.pendingFocusTargetId_ = target.objectId;
    c.pendingFocusPos_ = pos;
    c.focusDeadline_ = Clock::now() + std::chrono::seconds(4);
    LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
        "RarityScan locate opened: id=" + std::to_string(target.objectId) +
        " world=" + std::to_string(worldArg) +
        " area=" + std::to_string(areaId) +
        " pos=(" + PositionText(target) + ")");
}

void PollDeferredFocus(const Runtime& runtime, Context& c) {
    if (!c.focusPending_ || !ResolveMapLocateLayout(runtime, c)) return;
    auto* pageKey = runtime.Functions().il2cpp_string_new("pageBigMap");
    if (!pageKey) return;
    Root pageKeyRoot(runtime, pageKey);
    if (TryFocusOpenBigMap(runtime, c, pageKeyRoot.get(), c.pendingFocusAreaId_,
            c.pendingFocusPos_, c.pendingFocusTargetId_, "deferred")) {
        c.focusPending_ = false;
    }
}

struct FocusFrame {
    Context* c;
    const Runtime* runtime;
};

bool GuardedFocus(void* raw) noexcept {
    auto& frame = *static_cast<FocusFrame*>(raw);
    __try {
        PollDeferredFocus(*frame.runtime, *frame.c);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        frame.c->focusPending_ = false;
        return false;
    }
}

CabbirdStatusV1 CABBIRD_CALL FocusWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto* c = static_cast<Context*>(user);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        if (!c) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        const Runtime runtime(*api);
        FocusFrame frame{c, &runtime};
        return GuardedFocus(&frame) ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

struct LocateFrame {
    Context* c;
    const Runtime* runtime;
    const Target* target;
};

bool GuardedLocate(void* raw) noexcept {
    auto& frame = *static_cast<LocateFrame*>(raw);
    __try {
        LocateTargetOnMap(*frame.runtime, *frame.c, *frame.target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (frame.c->core && frame.c->core->log) {
            frame.c->core->log(frame.c->core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                StringView("RarityScan: locate faulted in game runtime"));
        }
        return false;
    }
}

struct LocateWorkState {
    Context* c;
    const Target* target;
};

CabbirdStatusV1 CABBIRD_CALL LocateWork(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto& work = *static_cast<LocateWorkState*>(user);
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);
        if (!work.c || !work.target) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
        const Runtime runtime(*api);
        LocateFrame frame{work.c, &runtime, work.target};
        return GuardedLocate(&frame) ? Ok() : Status(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Status(CABBIRD_STATUS_V1_FAILED); }
}

// ---------------------------------------------------------------------------
// UI & Overlay
// ---------------------------------------------------------------------------

constexpr std::uint32_t OverlayRgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a) noexcept {
    return (static_cast<std::uint32_t>(r) << 24u) |
           (static_cast<std::uint32_t>(g) << 16u) |
           (static_cast<std::uint32_t>(b) << 8u) |
           static_cast<std::uint32_t>(a);
}

std::uint32_t RarityOverlayColor(std::int32_t specialType, bool taken) noexcept {
    const std::uint8_t alpha = taken ? 150 : 255;
    switch (specialType) {
        case 5: return OverlayRgba(255, 110, 255, alpha);
        case 4: return OverlayRgba(80, 235, 255, alpha);
        case 3: return OverlayRgba(255, 165, 50, alpha);
        case 2: return OverlayRgba(255, 235, 60, alpha);
        case 1: return OverlayRgba(100, 255, 140, alpha);
        default: return OverlayRgba(150, 210, 255, alpha);
    }
}

void CABBIRD_CALL DrawOverlay(void* raw, const CabbirdUnityOverlayFrameV1* frame) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!frame || frame->struct_size < sizeof(*frame) || !frame->project ||
            !frame->measure_text || !frame->draw_text || !frame->draw_line || !frame->draw_rect)
            return;
        const auto settings = c.options.load();
        const auto model = c.model.load();
        if (!settings || !model || !settings->showMarkers) return;
        const auto player = c.playerPos.load();
        const auto highlight = c.highlightedKey.load();
        const std::uint32_t bg = OverlayRgba(12, 16, 22, 190);

        for (const auto& target : model->targets) {
            if (target.worldId && model->worldId && target.worldId != model->worldId) continue;
            const bool isRare = target.specialType != 0;
            const bool isHighlighted = highlight != 0 && PackTargetKey(target.worldId, target.objectId) == highlight;
            if (!isRare && !isHighlighted) continue;
            if (target.position[0] == 0.0 && target.position[1] == 0.0 && target.position[2] == 0.0) continue;

            float screen[2]{};
            double depth{};
            if (!frame->project(frame->user, target.position, screen, &depth)) continue;
            if (!std::isfinite(screen[0]) || !std::isfinite(screen[1])) continue;
            if (screen[0] < -4096.0f || screen[0] > 16384.0f || screen[1] < -4096.0f || screen[1] > 16384.0f)
                continue;

            const float sx = screen[0];
            const float sy = screen[1];
            const std::uint32_t color = RarityOverlayColor(target.specialType, target.taken);
            constexpr float kRadius = 7.0f;
            frame->draw_line(frame->user, sx, sy - kRadius, sx + kRadius, sy, color, 2.0f);
            frame->draw_line(frame->user, sx + kRadius, sy, sx, sy + kRadius, color, 2.0f);
            frame->draw_line(frame->user, sx, sy + kRadius, sx - kRadius, sy, color, 2.0f);
            frame->draw_line(frame->user, sx - kRadius, sy, sx, sy - kRadius, color, 2.0f);

            char label[256]{};
            int length = 0;
            if (player) {
                const double dx = target.position[0] - player->x;
                const double dy = target.position[1] - player->y;
                const double dz = target.position[2] - player->z;
                const double distance = std::sqrt(dx * dx + dy * dy + dz * dz);
                length = std::snprintf(label, sizeof(label), "%s  %.1fm", target.overlayTitle.c_str(), distance);
            } else {
                length = std::snprintf(label, sizeof(label), "%s", target.overlayTitle.c_str());
            }
            if (length <= 0) continue;
            const auto safeLen = static_cast<std::size_t>(
                std::min<int>(length, static_cast<int>(sizeof(label) - 1)));
            const CabbirdStringViewV1 textView{label, safeLen};
            float tw{}, th{};
            if (!frame->measure_text(frame->user, textView, 1.0f, &tw, &th)) continue;
            const float tx = sx - tw * 0.5f;
            const float ty = sy - kRadius - th - 6.0f;
            frame->draw_rect(frame->user, tx - 4.0f, ty - 2.0f, tw + 8.0f, th + 4.0f, bg);
            frame->draw_text(frame->user, textView, tx, ty, color, 1.0f);
        }
    } catch (...) {}
}

void QueueSettingsSave(Context& c, const Settings& s) {
    c.options.store(std::make_shared<Settings>(s));
    c.publishRequested.store(true);
    if (!c.saves.Queue(Json(s).dump()))
        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan: failed to queue settings save");
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        CabbirdWindowStateV1 state{sizeof(state)};
        if (!c.window.id || !Succeeded(c.windows->state(c.windows->user, c.window, &state)) || !state.open) return;
        int visible{};
        if (!Succeeded(c.windows->begin(c.windows->user, c.window, 0, &visible))) return;
        struct End { Context& c; ~End() { c.windows->end(c.windows->user, c.window); } } end{c};
        if (!visible) return;

        const auto model = c.model.load();
        const bool busy = model && (model->phase == Phase::Binding || model->phase == Phase::Scanning);

        Settings localSettings;
        std::array<char, 128> localNameBuffer{};
        {
            std::scoped_lock lock(c.settingsMutex);
            localSettings = c.settings;
            localNameBuffer = c.nameBuffer;
        }
        const auto beforeSettings = localSettings;

        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.show_taken", "Show caught pets")),
            &localSettings.showTaken);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.current_map", "Only show pets on current map")),
            &localSettings.currentMapOnly);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.show_markers", "Show rare pet markers on screen")),
            &localSettings.showMarkers);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.allow_teleport", "Allow direct teleport")),
            &localSettings.allowTeleport);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.only_uncaught_rarity", "Only uncaught rarities")),
            &localSettings.onlyUncaughtRarity);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.hide_full_progress", "Hide full dex progress")),
            &localSettings.hideFullProgress);
        c.ui->checkbox(c.ui->user, StringView(c.text.Text("settings.prefer_unowned", "Sort by dex progress")),
            &localSettings.preferUnowned);

        if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("action.scan", "Scan")), 0, 0, !busy && !c.faulted.load()))
            c.command.store(Command::Scan);
        if (c.ui->same_line) c.ui->same_line(c.ui->user, 0.0f, 8.0f);
        if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("action.clear_map", "Clear cache & rescan")), 0, 0, !busy && !c.faulted.load()))
            c.command.store(Command::ClearMap);

        if (model && model->petTotal && (localSettings.allowTeleport || model->sweeping)) {
            const bool sweeping = model->sweeping;
            const auto sweepLabel = sweeping
                ? c.text.Text("action.sweep_stop", "Stop sweep")
                : c.text.Text("action.sweep_start", "Sweep whole map");
            if (c.ui->button_enabled(c.ui->user, StringView(sweepLabel), 0, 0, !busy || sweeping)) {
                c.command.store(sweeping ? Command::SweepStop : Command::SweepStart);
            }
            if (sweeping) {
                const std::string done = std::to_string(model->sweepDone), count = std::to_string(model->sweepTotal);
                const std::string_view sweepArgs[]{done, count};
                c.ui->text(c.ui->user, StringView(c.text.Format("state.sweep", "Sweeping: {0}/{1}", sweepArgs)));
            }
        }

        if (!c.stateDirectory_.empty() &&
            c.ui->button_enabled(c.ui->user, StringView(c.text.Text("action.export", "Export list")), 0, 0, !busy)) {
            c.exportRequested.store(true);
        }

        if (model && model->phase == Phase::Unavailable) {
            c.ui->text(c.ui->user, StringView(c.text.Text("state.unavailable", "Unavailable")));
            if (!model->failure.empty()) {
                if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(model->failure));
                else c.ui->text(c.ui->user, StringView(model->failure));
            }
        }

        if (model && (model->rareTotal || model->rareTaken)) {
            const std::string total = std::to_string(model->rareTotal),
                taken = std::to_string(model->rareTaken),
                left = std::to_string(model->rareTotal > model->rareTaken ? model->rareTotal - model->rareTaken : 0);
            const std::string_view rareArgs[]{total, left, taken};
            c.ui->text(c.ui->user, StringView(c.text.Format("state.rare",
                "Rare pets: {0} total, {1} remaining, {2} caught", rareArgs)));
        }

        if (model && !model->categories.empty()) {
            c.ui->text(c.ui->user, StringView(c.text.Text("settings.rarity_categories",
                "Rarity categories (all selected by default)")));
            for (const auto& row : model->categories) {
                const bool all = localSettings.allCategories != 0;
                const bool on = all || std::find(localSettings.categories.begin(), localSettings.categories.end(), row.id) !=
                    localSettings.categories.end();
                int checked = on ? 1 : 0;
                const std::string label = row.label + " (" + std::to_string(row.count) + ")##rarity_" + std::to_string(row.id);
                c.ui->checkbox(c.ui->user, StringView(label), &checked);
                if ((checked != 0) == on) continue;
                if (all) {
                    localSettings.allCategories = 0;
                    localSettings.categories.clear();
                    for (const auto& other : model->categories) localSettings.categories.push_back(other.id);
                }
                auto& ids = localSettings.categories;
                if (checked != 0) {
                    if (std::find(ids.begin(), ids.end(), row.id) == ids.end()) ids.push_back(row.id);
                } else {
                    ids.erase(std::remove(ids.begin(), ids.end(), row.id), ids.end());
                }
            }
            if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("settings.categories_all", "Select all")),
                    0, 0, localSettings.allCategories == 0)) {
                localSettings.allCategories = 1;
                localSettings.categories.clear();
            }
            if (c.ui->same_line) c.ui->same_line(c.ui->user, 0.0f, 8.0f);
            if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("settings.categories_rare", "Rare only")),
                    0, 0, true)) {
                localSettings.allCategories = 0;
                localSettings.categories = {1, 2, 3, 4, 5};
            }
        }

        c.ui->text(c.ui->user, StringView(c.text.Text("settings.name_filter",
            "Search by pet name (pinyin supported, empty = all)")));
        c.ui->input_text(c.ui->user, StringView(c.text.Text("settings.name_filter_short", "Name")),
            localNameBuffer.data(), localNameBuffer.size(), 0);
        localSettings.nameFilter = localNameBuffer.data();

        if (model && !model->names.empty()) {
            c.ui->text(c.ui->user, StringView(c.text.Text("settings.name_picker", "Pet names (click to search)")));
            constexpr std::size_t kNameColumns = 4;
            constexpr float kNameBoxHeight = 160.0f;
            if (c.ui->begin_child(c.ui->user, StringView("rarity-scan-names"), 0.0f, kNameBoxHeight, CABBIRD_UI_CHILD_V1_NONE)) {
                if (c.ui->begin_table(c.ui->user, StringView("rarity-scan-names-grid"),
                        static_cast<int>(kNameColumns), CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                    std::size_t column = 0;
                    for (const auto& row : model->names) {
                        if (!localSettings.nameFilter.empty() && !NameMatches(localSettings.nameFilter, row.label)) continue;
                        if (column == 0) c.ui->table_next_row(c.ui->user);
                        column = (column + 1) % kNameColumns;
                        c.ui->table_next_column(c.ui->user);
                        const std::string label = row.label + " (" + std::to_string(row.count) + ")##name_" + row.label;
                        const bool active = localSettings.nameFilter == row.label;
                        if (c.ui->button_enabled(c.ui->user, StringView(label), 0, 0, true)) {
                            if (active) {
                                localSettings.nameFilter.clear();
                                localNameBuffer[0] = '\0';
                            } else {
                                localSettings.nameFilter = row.label;
                                std::snprintf(localNameBuffer.data(), localNameBuffer.size(), "%s", row.label.c_str());
                            }
                        }
                    }
                    c.ui->end_table(c.ui->user);
                }
            }
            c.ui->end_child(c.ui->user);
            if (!localSettings.nameFilter.empty()) {
                if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("settings.name_clear", "Clear name search")),
                        0, 0, true)) {
                    localSettings.nameFilter.clear();
                    localNameBuffer[0] = '\0';
                }
            }
        }

        if (model && !model->targets.empty()) {
            std::vector<const Target*> view;
            view.reserve(model->targets.size());
            for (const auto& target : model->targets)
                if (RarityEnabled(localSettings, target.specialType)) view.push_back(&target);
            constexpr std::size_t kRowsPerPage = 20;
            if (view.empty()) {
                c.ui->text(c.ui->user, StringView(c.text.Text("table.filtered_empty",
                    "No target in the selected categories")));
            } else {
                const std::size_t pages = (view.size() + kRowsPerPage - 1) / kRowsPerPage;
                const auto page = std::min<std::size_t>(localSettings.page, pages - 1);
                localSettings.page = static_cast<std::uint32_t>(page);
                const std::string pageNumber = std::to_string(page + 1), pageCount = std::to_string(pages);
                const std::string_view pageArgs[]{pageNumber, pageCount};
                c.ui->text(c.ui->user, StringView(c.text.Format("table.page", "Page {0}/{1}", pageArgs)));

                if (c.ui->begin_table(c.ui->user, StringView("rarity-scan-results"), 9, CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
                    const auto cell = [&](std::string_view text) {
                        c.ui->table_next_column(c.ui->user);
                        if (c.ui->text_wrapped) c.ui->text_wrapped(c.ui->user, StringView(text));
                        else c.ui->text(c.ui->user, StringView(text));
                    };
                    const auto dexText = [&](const Target& target) -> std::string {
                        if (target.caughtLimit > 0) {
                            const auto countStr = std::to_string(target.caughtCount);
                            const auto limitStr = std::to_string(target.caughtLimit);
                            const std::string_view dexArgs[]{countStr, limitStr};
                            return target.rarityCaught
                                ? c.text.Format("dex.count_owned", "{0}/{1} (owned)", dexArgs)
                                : c.text.Format("dex.count", "{0}/{1}", dexArgs);
                        }
                        if (target.rarityCaught) return c.text.Text("dex.owned_only", "Owned");
                        return c.text.Text("dex.unknown", "--");
                    };
                    c.ui->table_next_row(c.ui->user);
                    cell(c.text.Text("table.kind", "Category"));
                    cell(c.text.Text("table.name", "Name"));
                    cell(c.text.Text("table.id", "ID"));
                    cell(c.text.Text("table.position", "World coordinates"));
                    cell(c.text.Text("table.completion", "Status"));
                    cell(c.text.Text("table.dex", "Dex"));
                    cell(c.text.Text("table.source", "Source"));
                    cell(c.text.Text("table.map", "Map"));
                    cell(c.text.Text("table.action", "Action"));

                    const auto first = page * kRowsPerPage;
                    const auto last = std::min(view.size(), first + kRowsPerPage);
                    for (std::size_t index = first; index < last; ++index) {
                        const auto& target = *view[index];
                        c.ui->table_next_row(c.ui->user);
                        cell(target.category);
                        cell(target.name);
                        cell(std::to_string(target.objectId));
                        cell(PositionText(target));
                        cell(target.taken ? c.text.Text("state.caught", "Caught")
                                          : c.text.Text("state.unknown", "Unknown"));
                        cell(dexText(target));
                        cell(target.kind == "node" ? c.text.Text("source.node", "Node")
                                                   : c.text.Text("source.map", "Map"));
                        const bool here = !model->worldId || !target.worldId || target.worldId == model->worldId;
                        if (here) {
                            const auto areaIt = model->areaNames.find(model->worldId);
                            cell(areaIt != model->areaNames.end() && !areaIt->second.empty()
                                ? areaIt->second
                                : (!model->worldName.empty() ? model->worldName : c.text.Text("table.map_here", "Here")));
                        } else {
                            const auto areaIt = model->areaNames.find(target.worldId);
                            cell(areaIt != model->areaNames.end() && !areaIt->second.empty()
                                ? areaIt->second : std::to_string(target.worldId));
                        }
                        c.ui->table_next_column(c.ui->user);
                        const bool hasCoords = target.position[0] != 0.0 || target.position[1] != 0.0 ||
                            target.position[2] != 0.0;
                        const std::string locateLabel = std::string(c.text.Text("action.locate", "Locate")) +
                            "##loc_" + std::to_string(target.worldId) + "_" + std::to_string(target.objectId) +
                            "_" + std::to_string(index);
                        if (c.ui->button_enabled(c.ui->user, StringView(locateLabel), 0, 0, hasCoords && !c.faulted.load())) {
                            c.locateKey.store(PackTargetKey(target.worldId, target.objectId));
                            c.locateRequested.store(true);
                        }
                        if (localSettings.allowTeleport) {
                            if (c.ui->same_line) c.ui->same_line(c.ui->user, 0.0f, 4.0f);
                            const std::string tpLabel = std::string(c.text.Text("action.teleport", "Teleport")) +
                                "##tp_" + std::to_string(target.worldId) + "_" + std::to_string(target.objectId) +
                                "_" + std::to_string(index);
                            if (c.ui->button_enabled(c.ui->user, StringView(tpLabel), 0, 0, here)) {
                                c.manualKey.store(PackTargetKey(target.worldId, target.objectId));
                                c.manualRequested.store(true);
                            }
                        }
                    }
                    c.ui->end_table(c.ui->user);
                }
                if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("table.previous", "Previous page")), 0, 0, page > 0))
                    localSettings.page = static_cast<std::uint32_t>(page - 1);
                if (c.ui->button_enabled(c.ui->user, StringView(c.text.Text("table.next", "Next page")), 0, 0, page + 1 < pages))
                    localSettings.page = static_cast<std::uint32_t>(page + 1);
            }
        }

        if (localSettings != beforeSettings && Valid(localSettings)) {
            {
                std::scoped_lock lock(c.settingsMutex);
                c.settings = localSettings;
                c.nameBuffer = localNameBuffer;
            }
            QueueSettingsSave(c, localSettings);
        }
    } catch (...) {}
}

// ---------------------------------------------------------------------------
// Lifecycle & Update
// ---------------------------------------------------------------------------

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** out) noexcept {
    if (!host || !out) return Status(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *out = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Query<CabbirdCoreServiceV1>(host, CABBIRD_CORE_SERVICE_V1_ID);
        c->state = Query<CabbirdPluginStateServiceV1>(host, CABBIRD_PLUGIN_STATE_SERVICE_V1_ID);
        c->ui = Query<CabbirdUiServiceV1>(host, CABBIRD_UI_SERVICE_V1_ID);
        c->windows = Query<CabbirdWindowServiceV1>(host, CABBIRD_WINDOW_SERVICE_V1_ID);
        c->config = Query<CabbirdConfigServiceV1>(host, CABBIRD_CONFIG_SERVICE_V1_ID);
        c->scheduler = Query<CabbirdSchedulerServiceV1>(host, CABBIRD_SCHEDULER_SERVICE_V1_ID);
        c->il2cpp = Query<CabbirdIl2CppServiceV1>(host, CABBIRD_IL2CPP_SERVICE_V1_ID);
        c->metadata = Query<CabbirdUnityMetadataServiceV1>(host, CABBIRD_UNITY_METADATA_SERVICE_V1_ID);
        c->player = Query<CabbirdUnityPlayerServiceV1>(host, CABBIRD_UNITY_PLAYER_SERVICE_V1_ID);
        c->teleport = Query<CabbirdUnityPlayerTeleportServiceV1>(host, CABBIRD_UNITY_PLAYER_TELEPORT_SERVICE_V1_ID);
        c->overlay = Query<CabbirdUnityOverlayServiceV1>(host, CABBIRD_UNITY_OVERLAY_SERVICE_V1_ID);
        if (c->overlay && (!c->overlay->subscribe || !c->overlay->unsubscribe))
            c->overlay = nullptr;

        if (!c->ui || !c->ui->text || !c->ui->checkbox || !c->ui->input_text || !c->ui->button_enabled ||
            !c->ui->begin_child || !c->ui->end_child || !c->ui->begin_table || !c->ui->table_next_row ||
            !c->ui->table_next_column || !c->ui->end_table ||
            !c->windows || !c->windows->register_window || !c->windows->release_window || !c->windows->state ||
            !c->windows->begin || !c->windows->end ||
            !c->config || !c->config->register_schema || !c->config->read || !c->config->write_atomic ||
            !c->scheduler || !c->scheduler->schedule ||
            !c->il2cpp || !c->il2cpp->with_runtime ||
            !c->metadata || !c->metadata->resolve_method || !c->metadata->resolve_instance_field ||
            !c->player || !c->player->snapshot || !c->teleport || !c->teleport->teleport)
            return Status(CABBIRD_STATUS_V1_UNAVAILABLE);

        if (c->state && c->state->directory) {
            std::vector<char> buffer(4096);
            size_t size = buffer.size();
            if (Succeeded(c->state->directory(c->state->user, buffer.data(), &size)) && size > 0 && size < buffer.size()) {
                std::string text(buffer.data(), size);
                while (!text.empty() && text.back() == '\0') text.pop_back();
                const int characters = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
                if (characters > 0) {
                    std::wstring wide(static_cast<std::size_t>(characters), L'\0');
                    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), characters);
                    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
                    while (wide.size() > 1 && (wide.back() == L'\\' || wide.back() == L'/')) wide.pop_back();
                    if (!wide.empty()) c->stateDirectory_ = wide + L'\\';
                }
            }
        }

        const auto schemaText = SettingsSchema().dump();
        CabbirdGenerationHandleV1 schemaHandle{};
        const auto registered = c->config->register_schema(c->config->user, StringView(kConfig), 1,
            {reinterpret_cast<const std::uint8_t*>(schemaText.data()), schemaText.size()}, &schemaHandle);
        if (!Succeeded(registered)) return registered;

        std::size_t size{};
        std::uint32_t version{};
        const auto reading = c->config->read(c->config->user, StringView(kConfig), &version, {}, &size);
        if ((Succeeded(reading) || reading.code == CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) && size && size <= 4096 && version == 1) {
            std::vector<std::uint8_t> bytes(size);
            if (Succeeded(c->config->read(c->config->user, StringView(kConfig), &version, {bytes.data(), bytes.size()}, &size)) &&
                version == 1 && size <= bytes.size()) {
                try {
                    const auto stored = Json::parse(bytes.begin(), bytes.begin() + size).get<Settings>();
                    if (Valid(stored)) c->settings = stored;
                } catch (...) {}
            }
        }
        c->saves.Bind(host, c->config, kConfig, 1);
        c->options.store(std::make_shared<Settings>(c->settings));
        std::snprintf(c->nameBuffer.data(), c->nameBuffer.size(), "%s", c->settings.nameFilter.c_str());

        Publish(*c);
        *out = c.release();
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        const auto title = c.text.Text("window.title", "Rarity Scan");
        CabbirdWindowSpecV1 spec{sizeof(spec)};
        spec.id = StringView("rarity-scan");
        spec.title = StringView(title);
        spec.initial_width = 860;
        spec.initial_height = 480;
        spec.minimum_width = 100;
        spec.minimum_height = 100;
        spec.maximum_width = 8192;
        spec.maximum_height = 8192;
        spec.default_open = 1;
        const auto winStatus = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(winStatus)) return winStatus;
        if (c.overlay) {
            const auto ovStatus = c.overlay->subscribe(c.overlay->user, DrawOverlay, &c, &c.overlaySubscription);
            if (!Succeeded(ovStatus))
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                    "RarityScan start: overlay subscribe failed=" + std::to_string(ovStatus.code));
        }
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.command.store(Command::None);
        c.manualRequested.store(false);
        c.manualPending_ = false;
        c.locateRequested.store(false);
        c.locatePending_ = false;
        c.focusPending_ = false;
        c.verifyPending_ = false;
        c.exportRequested.store(false);
        c.sweep_ = Sweep::Idle;
        c.sweepPoints_.clear();
        c.sweepVisits_.clear();
        c.phase_ = Phase::Stopped;
        if (!c.saves.Flush())
            LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan stop: settings flush refused");
        FlushFileWrites(c);
        if (c.overlaySubscription.id && c.overlay) {
            const auto ovStatus = c.overlay->unsubscribe(c.overlay->user, c.overlaySubscription);
            if (Succeeded(ovStatus) || ovStatus.code == CABBIRD_STATUS_V1_NOT_FOUND)
                c.overlaySubscription = {};
            else
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan stop: overlay unsubscribe failed");
        }
        if (c.window.id) {
            const auto status = c.windows->release_window(c.windows->user, c.window);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND && status.code != CABBIRD_STATUS_V1_UNAVAILABLE)
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan stop: release_window failed");
            c.window = {};
        }
        return Ok();
    } catch (...) {
        return Status(CABBIRD_STATUS_V1_FAILED);
    }
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try { delete static_cast<Context*>(raw); } catch (...) {}
}

void ResetForScan(Context& c) {
    c.phase_ = Phase::Binding;
    c.detail_.clear();
    c.worldName_.clear();
    c.targets_.clear();
    c.nodeTargets_.clear();
    c.wholeMapKinds_.clear();
    c.wholeMapIds_.clear();
    c.wholeMapIdsSet_.clear();
    c.wholeMapIdKinds_.clear();
    c.wholeMapKindIndex_ = 0;
    c.wholeMapIndex_ = 0;
    c.wholeMapGathering_ = true;
    c.wholeMapDone_ = false;
    c.nodes_.clear();
    c.nodesReady_ = false;
    c.appearanceSeen_.clear();
    c.cells_.clear();
    c.areasDone_ = false;
    c.mapTargetsSeen_.clear();
    c.specialScanned_ = false;
    c.takenIds_.clear();
    c.petIds_.clear();
    c.positionCache_.clear();
    c.objectKind_.clear();
    c.petTotal_ = 0;
    c.petKnown_ = 0;
    c.petStoreReady_ = false;
    c.caughtCounts_.clear();
    c.caughtRarityFlags_.clear();
    c.sweep_ = Sweep::Idle;
    c.sweepPoints_.clear();
    c.sweepVisits_.clear();
    c.sweepIndex_ = 0;
    c.sweepLastKnown_ = 0;
    c.sweepIdle_ = 0;
    c.nextRareRefresh_ = {};
    Publish(c);
}

void CABBIRD_CALL Update(void* raw, double) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (c.faulted.load()) return;

        if (c.publishRequested.exchange(false)) Publish(c);

        const auto command = c.command.exchange(Command::None);
        if (command == Command::Scan) {
            ResetForScan(c);
        } else if (command == Command::ClearMap) {
            c.known_.clear();
            {
                std::scoped_lock lock(c.ioMutex);
                c.pendingCacheWrite = SerializeKnownJson(c);
            }
            ScheduleFileWrites(c);
            ResetForScan(c);
        } else if (command == Command::SweepStop) {
            c.sweep_ = Sweep::Idle;
            c.sweepPoints_.clear();
            c.sweepVisits_.clear();
            c.sweepIndex_ = 0;
            c.sweepLastKnown_ = c.petKnown_;
            c.sweepIdle_ = 0;
            Publish(c);
        } else if (command == Command::SweepStart) {
            c.sweepPoints_.clear();
            c.sweepVisits_.clear();
            for (const auto& area : c.cells_) {
                if (!area.unknown) continue;
                SweepPoint point;
                point.cellId = area.areaId;
                if (area.hasUnknown) {
                    point.position[0] = area.unknownPosition.x;
                    point.position[1] = area.unknownPosition.y;
                    point.position[2] = area.unknownPosition.z;
                } else {
                    point.position[0] = area.center.x;
                    point.position[1] = area.center.y;
                    point.position[2] = area.center.z;
                }
                c.sweepPoints_.push_back(point);
            }
            c.sweepIndex_ = 0;
            c.sweepLastKnown_ = c.petKnown_;
            c.sweepIdle_ = 0;
            c.sweep_ = c.sweepPoints_.empty() ? Sweep::Idle : Sweep::Teleport;
            Publish(c);
        }

        if (c.exportRequested.exchange(false) && !c.stateDirectory_.empty()) {
            {
                std::scoped_lock lock(c.ioMutex);
                c.pendingExportWrite = SerializeKnownJson(c);
            }
            ScheduleFileWrites(c);
        }

        if (c.locateRequested.exchange(false)) {
            c.pendingLocateKey_ = c.locateKey.exchange(0);
            c.locatePending_ = true;
        }

        if (c.locatePending_) {
            c.locatePending_ = false;
            const Target* selected = nullptr;
            for (const auto& item : c.targets_) {
                if (PackTargetKey(item.worldId, item.objectId) == c.pendingLocateKey_) {
                    selected = &item;
                    break;
                }
            }
            if (!selected) {
                const std::int32_t worldId = static_cast<std::int32_t>(c.pendingLocateKey_ >> 32u);
                const std::int32_t objectId = static_cast<std::int32_t>(c.pendingLocateKey_ & 0xffffffffu);
                const auto it = c.known_.find(std::make_pair(worldId, objectId));
                if (it != c.known_.end()) selected = &it->second;
            }
            if (!selected) {
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan locate failed: target not found");
            } else {
                c.highlightedKey.store(PackTargetKey(selected->worldId, selected->objectId));
                c.hasOverlayTargets.store(true);
                LocateWorkState work{&c, selected};
                static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, LocateWork, &work));
            }
        }

        if (c.focusPending_) {
            if (Clock::now() >= c.focusDeadline_) {
                c.focusPending_ = false;
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                    "RarityScan locate focus timed out (area=" + std::to_string(c.pendingFocusAreaId_) + ")");
            } else {
                static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, FocusWork, &c));
            }
        }

        if (c.manualRequested.exchange(false)) {
            c.pendingManualKey_ = c.manualKey.exchange(0);
            c.manualPending_ = true;
            c.manualDeadline_ = Clock::now() + std::chrono::seconds(2);
        }

        if (c.manualPending_) {
            const Target* selected = nullptr;
            for (const auto& item : c.targets_) {
                if (PackTargetKey(item.worldId, item.objectId) == c.pendingManualKey_) {
                    selected = &item;
                    break;
                }
            }
            if (!selected) {
                const std::int32_t worldId = static_cast<std::int32_t>(c.pendingManualKey_ >> 32u);
                const std::int32_t objectId = static_cast<std::int32_t>(c.pendingManualKey_ & 0xffffffffu);
                const auto it = c.known_.find(std::make_pair(worldId, objectId));
                if (it != c.known_.end()) selected = &it->second;
            }
            if (!selected) {
                c.manualPending_ = false;
                LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, "RarityScan teleport rejected: target not found");
            } else {
                // PlayerSnapshot activates a 250 ms refresh window and returns NOT_FOUND on a cold call;
                // keep retrying until the next game tick populates the player snapshot.
                CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
                const auto snapStatus = c.player->snapshot(c.player->user, &player);
                const bool ready = Succeeded(snapStatus) &&
                    (player.flags & CABBIRD_UNITY_PLAYER_V1_VALID) != 0 && player.entity_id != 0;
                if (!ready) {
                    const bool transient = snapStatus.code == CABBIRD_STATUS_V1_NOT_FOUND ||
                        snapStatus.code == CABBIRD_STATUS_V1_UNAVAILABLE;
                    if (!transient || Clock::now() >= c.manualDeadline_) {
                        c.manualPending_ = false;
                        std::string msg = "RarityScan teleport rejected: player snapshot failed status=" +
                            std::to_string(snapStatus.code);
                        if (player.reason[0] != '\0') {
                            msg += " reason=";
                            msg += player.reason;
                        }
                        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, msg);
                    }
                } else {
                    c.manualPending_ = false;
                    const bool zeroPos = selected->position[0] == 0.0 && selected->position[1] == 0.0 &&
                        selected->position[2] == 0.0;
                    if (zeroPos) {
                        LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                            "RarityScan teleport rejected: target has no valid coordinates (id=" +
                            std::to_string(selected->objectId) + ")");
                    } else {
                        CabbirdUnityPlayerWriteResultV1 prev{sizeof(prev)};
                        c.verifyBaselineSeq_ = c.teleport->state &&
                            Succeeded(c.teleport->state(c.teleport->user, &prev))
                            ? prev.request_sequence : 0u;
                        CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
                        request.entity_id = player.entity_id;
                        std::copy(selected->position, selected->position + 3, request.position);
                        const auto moved = c.teleport->teleport(c.teleport->user, &request);
                        if (!Succeeded(moved)) {
                            LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                                "RarityScan teleport rejected: teleport failed=" + std::to_string(moved.code));
                        } else {
                            c.highlightedKey.store(PackTargetKey(selected->worldId, selected->objectId));
                            c.hasOverlayTargets.store(true);
                            LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_INFO,
                                "RarityScan teleport submitted: id=" + std::to_string(selected->objectId) +
                                " pos=(" + PositionText(*selected) + ") kind=" + selected->kind);
                            if (c.teleport->state) {
                                c.verifyPending_ = true;
                                c.verifyDeadline_ = Clock::now() + std::chrono::seconds(3);
                            }
                        }
                    }
                }
            }
        }

        if (c.verifyPending_ && c.teleport->state) {
            CabbirdUnityPlayerWriteResultV1 result{sizeof(result)};
            const auto st = c.teleport->state(c.teleport->user, &result);
            if (Succeeded(st) && result.request_sequence != c.verifyBaselineSeq_ &&
                result.result_code != CABBIRD_UNITY_PLAYER_WRITE_V1_RESULT_PENDING) {
                c.verifyPending_ = false;
                if (result.result_code != CABBIRD_UNITY_PLAYER_WRITE_V1_RESULT_OK) {
                    std::string msg = "RarityScan teleport result=" + std::to_string(result.result_code) +
                        " err=" + std::to_string(result.position_error);
                    if (st.message.data && st.message.size) {
                        msg += " detail=";
                        msg.append(st.message.data, st.message.size);
                    }
                    LogMessage(c, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, msg);
                }
            } else if (Clock::now() >= c.verifyDeadline_) {
                c.verifyPending_ = false;
            }
        }

        if (c.sweep_ != Sweep::Idle) {
            switch (c.sweep_) {
                case Sweep::Teleport: {
                    if (c.sweepIndex_ >= c.sweepPoints_.size()) { c.sweep_ = Sweep::Idle; Publish(c); break; }
                    const auto& point = c.sweepPoints_[c.sweepIndex_];
                    if (c.sweepTeleportDeadline_ == Clock::time_point{})
                        c.sweepTeleportDeadline_ = Clock::now() + std::chrono::seconds(2);
                    CabbirdUnityPlayerSnapshotV1 player{sizeof(player)};
                    const auto snapStatus = c.player->snapshot(c.player->user, &player);
                    const bool ready = Succeeded(snapStatus) &&
                        (player.flags & CABBIRD_UNITY_PLAYER_V1_VALID) != 0 && player.entity_id != 0;
                    if (!ready && (snapStatus.code == CABBIRD_STATUS_V1_NOT_FOUND ||
                            snapStatus.code == CABBIRD_STATUS_V1_UNAVAILABLE) &&
                        Clock::now() < c.sweepTeleportDeadline_) {
                        break;
                    }
                    c.sweepTeleportDeadline_ = {};
                    bool moved = false;
                    if (ready) {
                        CabbirdUnityPlayerWriteRequestV1 request{sizeof(request)};
                        request.entity_id = player.entity_id;
                        std::copy(point.position, point.position + 3, request.position);
                        moved = Succeeded(c.teleport->teleport(c.teleport->user, &request));
                    }
                    ++c.sweepVisits_[point.cellId];
                    if (moved) {
                        c.sweepWait_ = 90;
                        c.sweep_ = Sweep::Wait;
                    } else {
                        ++c.sweepIndex_;
                    }
                    Publish(c);
                    break;
                }
                case Sweep::Wait: {
                    if (c.sweepWait_ > 0) { --c.sweepWait_; break; }
                    ResetForScan(c);
                    c.sweep_ = Sweep::Scan;
                    break;
                }
                case Sweep::Scan: {
                    if (c.phase_ != Phase::Ready) break;
                    ++c.sweepIndex_;
                    const auto added = c.petKnown_ > c.sweepLastKnown_ ? c.petKnown_ - c.sweepLastKnown_ : 0;
                    c.sweepLastKnown_ = c.petKnown_;
                    c.sweepIdle_ = added ? 0 : c.sweepIdle_ + 1;
                    if (c.sweepIdle_ >= 3 || (c.petTotal_ && c.petKnown_ >= c.petTotal_)) {
                        c.sweep_ = Sweep::Idle;
                        c.sweepPoints_.clear();
                        Publish(c);
                        break;
                    }
                    std::vector<SweepPoint> remaining;
                    for (const auto& area : c.cells_) {
                        if (!area.unknown || c.sweepVisits_[area.areaId] >= 2) continue;
                        SweepPoint point;
                        point.cellId = area.areaId;
                        if (area.hasUnknown) {
                            point.position[0] = area.unknownPosition.x;
                            point.position[1] = area.unknownPosition.y;
                            point.position[2] = area.unknownPosition.z;
                        } else {
                            point.position[0] = area.center.x;
                            point.position[1] = area.center.y;
                            point.position[2] = area.center.z;
                        }
                        remaining.push_back(point);
                    }
                    c.sweepPoints_ = std::move(remaining);
                    if (c.sweepPoints_.empty()) {
                        c.sweep_ = Sweep::Idle;
                        Publish(c);
                        break;
                    }
                    if (c.sweepIndex_ >= c.sweepPoints_.size()) c.sweepIndex_ = 0;
                    c.sweep_ = Sweep::Teleport;
                    Publish(c);
                    break;
                }
                default: break;
            }
        }

        if (c.phase_ == Phase::Binding || c.phase_ == Phase::Scanning) {
            if (!Succeeded(c.il2cpp->with_runtime(c.il2cpp->user, RuntimeWork, &c)))
                Fail(c, "runtime callback failed");
        } else if (c.phase_ == Phase::Ready && c.sweep_ == Sweep::Idle) {
            const auto now = Clock::now();
            if (now >= c.nextRareRefresh_) {
                c.nextRareRefresh_ = now + std::chrono::seconds(1);
                static_cast<void>(c.il2cpp->with_runtime(c.il2cpp->user, RuntimeWork, &c));
            }
        }

        const auto settings = c.options.load();
        if (settings && settings->showMarkers && c.hasOverlayTargets.load() && (++c.playerSampleTick_ % 4u) == 0u) {
            CabbirdUnityPlayerSnapshotV1 snap{sizeof(snap)};
            if (Succeeded(c.player->snapshot(c.player->user, &snap)) &&
                (snap.flags & CABBIRD_UNITY_PLAYER_V1_VALID) != 0 && snap.entity_id != 0) {
                auto nextPos = std::make_shared<PlayerPos>();
                nextPos->x = snap.position[0];
                nextPos->y = snap.position[1];
                nextPos->z = snap.position[2];
                c.playerPos.store(std::move(nextPos));
            }
        }
    } catch (...) {}
}

} // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor)) return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {}};
    *descriptor = {sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        StringView("cabbird.rarity-scan"), StringView("Rarity Scan"),
        StringView("Cabbird"), StringView("1.0.0"), Load, Start, Stop, Unload, Update, Draw};
    return Ok();
}
