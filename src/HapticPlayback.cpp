#include "HapticPlayback.h"

#include <Windows.h>
#include <Logging.h>
#include <roapi.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace {
using namespace std::chrono_literals;
constexpr size_t maxPending = 32;
constexpr auto maxCueAge = 250ms;
constexpr int unknownDamage = 8;
constexpr char damageName[] = "TakeDamage";

struct TG_Player;

struct TrueGearDll {
    std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module{nullptr, &FreeLibrary};
    TG_Player* (__cdecl* create)(unsigned short, const char*, const char*) = nullptr;
    void (__cdecl* destroy)(TG_Player*) = nullptr;
    int (__cdecl* registerTemplate)(TG_Player*, const char*, const char*) = nullptr;
    const char* (__cdecl* getTemplate)(const TG_Player*, const char*) = nullptr;
    int (__cdecl* playContent)(TG_Player*, const char*) = nullptr;
    unsigned long (__cdecl* lastError)(const TG_Player*) = nullptr;

    bool Load(const std::filesystem::path& path) {
        const auto loaded = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!loaded) {
            const auto error = GetLastError();
            Logger::Warn("[HITMAN_TrueGear] Could not load {} (Win32 {}).", path.string(), error);
            return false;
        }
        module.reset(loaded);
        return Resolve(create, "TG_Create") && Resolve(destroy, "TG_Destroy") &&
            Resolve(registerTemplate, "TG_RegisterTemplate") && Resolve(getTemplate, "TG_GetTemplate") &&
            Resolve(playContent, "TG_PlayContent") && Resolve(lastError, "TG_LastError");
    }

private:
    template<class Function>
    bool Resolve(Function& function, const char* name) const {
        function = reinterpret_cast<Function>(GetProcAddress(module.get(), name));
        if (!function) {
            Logger::Warn("[HITMAN_TrueGear] TrueGearCppSDK.dll is missing {}.", name);
        }
        return function != nullptr;
    }
};

struct JsonApartment {
    const HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
    ~JsonApartment() {
        if (SUCCEEDED(result)) {
            RoUninitialize();
        }
    }
};

int DamageSector(std::string_view detail) {
    constexpr std::string_view field = "direction_deg=";
    const auto start = detail.find(field);
    if (start == std::string_view::npos) {
        return unknownDamage;
    }
    detail.remove_prefix(start + field.size());
    detail = detail.substr(0, detail.find(' '));
    float degrees = 0.f;
    const auto* end = detail.data() + detail.size();
    const auto parsed = std::from_chars(detail.data(), end, degrees);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(degrees) || degrees < 0.f || degrees > 360.f) {
        return unknownDamage;
    }
    return static_cast<int>(std::lround(degrees / 45.f)) % unknownDamage;
}

std::string DamageCopy(const char* templateJson, int sector) {
    using namespace winrt::Windows::Data::Json;
    if (!templateJson) {
        return {};
    }
    try {
        // Parsing the registered string makes an independent copy for this hit.
        const auto effect = JsonObject::Parse(winrt::to_hstring(templateJson));
        if (effect.GetNamedString(L"uuid") != L"TakeDamage") {
            return {};
        }
        const auto tracks = effect.GetNamedArray(L"tracks");
        if (tracks.Size() == 0) {
            return {};
        }
        // One counterclockwise ring per row, from the front right to the back right.
        constexpr std::array ring{3, 2, 1, 0, 100, 101, 102, 103};
        for (const auto& value : tracks) {
            const auto track = value.GetObject();
            const auto type = track.GetNamedString(L"action_type");
            JsonArray indices;
            if (type == L"Shake") {
                std::vector<int> points;
                for (const auto& index : track.GetNamedArray(L"index")) {
                    const double number = index.GetNumber();
                    if (!std::isfinite(number) || number < 0 || number > 119 ||
                        (number > 19 && number < 100) || std::trunc(number) != number) {
                        return {};
                    }
                    const int point = static_cast<int>(number);
                    if (sector == unknownDamage) {
                        points.push_back(point);
                        points.push_back(point < 100 ? point + 100 : point - 100);
                    } else {
                        const int row = point % 100 / 4 * 4;
                        const auto position = std::ranges::find(ring, point - row) - ring.begin();
                        points.push_back(row + ring[(position + sector) % ring.size()]);
                    }
                }
                if (points.empty()) {
                    return {};
                }
                std::ranges::sort(points);
                points.erase(std::unique(points.begin(), points.end()), points.end());
                for (const int point : points) {
                    indices.Append(JsonValue::CreateNumberValue(point));
                }
            } else if (type == L"Electrical" && sector % 4 != 0) {
                indices.Append(JsonValue::CreateNumberValue(sector < 4 ? 0 : 100));
            } else {
                continue;
            }
            track.SetNamedValue(L"index", indices);
        }
        return winrt::to_string(effect.Stringify());
    } catch (const winrt::hresult_error&) {
        return {};
    }
}

std::string ReadEffect(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto size = stream.tellg();
    if (size <= 0 || size > 128 * 1024) {
        return {};
    }
    std::string contents(static_cast<size_t>(size), '\0');
    stream.seekg(0);
    if (!stream.read(contents.data(), static_cast<std::streamsize>(contents.size()))) {
        return {};
    }
    return contents;
}
}

HapticPlayback::~HapticPlayback() {
    if (worker_.joinable()) {
        worker_.request_stop();
        worker_.join();
    }
}

void HapticPlayback::Start(const std::filesystem::path& resources) noexcept {
    accepting_.store(true);
    try {
        worker_ = std::jthread([this, resources](std::stop_token stop) {
            try {
                Run(stop, resources);
            } catch (const std::exception& error) {
                Logger::Error("[HITMAN_TrueGear] Playback worker failed: {}", error.what());
            }
            accepting_.store(false);
        });
    } catch (const std::exception& error) {
        accepting_.store(false);
        Logger::Error("[HITMAN_TrueGear] Could not start playback: {}", error.what());
    }
}

void HapticPlayback::Post(std::string_view name, std::string_view detail, std::string_view prefix,
    std::string_view secondPrefix) noexcept {
    try {
        if (!accepting_.load() || (name.ends_with("Grab") && detail.find("source=vr_chest") != std::string_view::npos)) {
            return;
        }
        if (name == "MagazineEjected" || name == "MagazineInserted" || name == "WeaponRacked" ||
            name == "MagazineAmmoAdded") {
            name = "WeaponReload";
            prefix = {};
            secondPrefix = {};
        }
        std::string key(prefix);
        key += name;
        std::string secondKey;
        if (!secondPrefix.empty()) {
            secondKey = secondPrefix;
            secondKey += name;
        }
        const int sector = name == damageName ? DamageSector(detail) : unknownDamage;
        const auto now = Clock::now();
        {
            std::lock_guard lock(mutex_);
            if (pending_.size() == maxPending) {
                pending_.pop_front();
            }
            pending_.push_back({std::move(key), std::move(secondKey), sector, now});
        }
        ready_.notify_one();
    } catch (...) {
        // An unavailable haptic cue must not interrupt a game callback.
    }
}

void HapticPlayback::Clear() {
    std::lock_guard lock(mutex_);
    pending_.clear();
}

void HapticPlayback::Run(std::stop_token stop, const std::filesystem::path& resources) {
    std::unordered_map<std::string, std::string> effects;
    std::error_code error;
    const auto directory = resources / L"Effects";
    for (const auto& entry : std::filesystem::directory_iterator(directory, error)) {
        if (entry.is_regular_file() && entry.path().extension() == L".asset_json") {
            auto effect = ReadEffect(entry.path());
            if (!effect.empty()) {
                effects.emplace(entry.path().stem().string(), std::move(effect));
            }
        }
    }
    if (effects.empty()) {
        Logger::Error("[HITMAN_TrueGear] No effects could be loaded from Retail/HITMAN_TrueGear/Effects.");
        return;
    }

    Logger::Info("[HITMAN_TrueGear] Loaded {} haptic effects.", effects.size());
    TrueGearDll sdk;
    if (!sdk.Load(resources.parent_path() / L"TrueGearCppSDK.dll")) {
        return;
    }
    // The player is destroyed on this worker before its DLL is unloaded.
    std::unique_ptr<TG_Player, decltype(sdk.destroy)> player(sdk.create(0, nullptr, nullptr), sdk.destroy);
    if (!player) {
        Logger::Error("[HITMAN_TrueGear] The native TrueGear player could not be created.");
        return;
    }
    const JsonApartment json;
    const auto damage = effects.find(damageName);
    if (SUCCEEDED(json.result) && damage != effects.end() && !DamageCopy(damage->second.c_str(), 0).empty() &&
        sdk.registerTemplate(player.get(), damageName, damage->second.c_str())) {
        effects.erase(damage);
        Logger::Info("[HITMAN_TrueGear] Registered the TakeDamage effect template.");
    } else {
        Logger::Warn("[HITMAN_TrueGear] Could not register the TakeDamage effect template.");
    }

    bool connected = false;
    auto nextError = Clock::time_point{};
    const auto play = [&](const std::string& name, int sector) {
        const std::string* effect;
        std::string modified;
        if (name == damageName) {
            modified = DamageCopy(sdk.getTemplate(player.get(), damageName), sector);
            effect = &modified;
        } else if (const auto found = effects.find(name); found != effects.end()) {
            effect = &found->second;
        } else {
            return;
        }
        if (effect->empty()) {
            return;
        }
        if (sdk.playContent(player.get(), effect->c_str())) {
            if (!connected) {
                Logger::Info("[HITMAN_TrueGear] TrueGear playback connected.");
                connected = true;
            }
        } else {
            connected = false;
            if (Clock::now() >= nextError) {
                nextError = Clock::now() + 10s;
                Logger::Warn("[HITMAN_TrueGear] TrueGear playback unavailable (WinHTTP {}).", sdk.lastError(player.get()));
            }
        }
    };
    while (!stop.stop_requested()) {
        Cue cue;
        {
            std::unique_lock lock(mutex_);
            if (!ready_.wait(lock, stop, [this] { return !pending_.empty(); }) || stop.stop_requested()) {
                break;
            }
            cue = std::move(pending_.front());
            pending_.pop_front();
        }
        if (Clock::now() - cue.time <= maxCueAge) {
            play(cue.name, cue.damageSector);
            if (!cue.secondName.empty()) {
                play(cue.secondName, cue.damageSector);
            }
        }
    }
}
