#include <Windows.h>

#include "NearbyExplosion.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <limits>
#include <type_traits>

#include <Glacier/Enums.h>
#include <Glacier/ZSpatialEntity.h>

namespace {

// HITMAN3.exe 3.290.1.0 (Steam).
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uintptr_t SplashVtable = 0x1DDAD48;
constexpr uintptr_t SplashUpdate = 0x339D50;
constexpr uintptr_t ImpulseVtable = 0x1DDB7C0;
constexpr uintptr_t ImpulseExecute = 0x32DF50;
constexpr size_t SplashTypeOffset = 0xDC;
constexpr size_t SplashConfiguredCountOffset = 0x100;
constexpr size_t SplashPendingOffset = 0x178;
constexpr size_t ImpulseExecutedOffset = 0x08;
constexpr size_t ImpulseTypeOffset = 0x14;
constexpr size_t ImpulseOriginOffset = 0x60;
constexpr size_t ImpulseEffectsRadiusOffset = 0x98;
constexpr int SplashUpdatePriority = 0x68;
constexpr float MinimumEffectsRadius = 0.05f;
constexpr float MaxNearbyDistance = 12.f;
constexpr size_t MaxPendingExplosions = 128;
constexpr size_t MaxQueuedExplosions = 128;
constexpr int32_t MaxBlastCount = 1024;

struct PendingState {
    uintptr_t impulse;
    int32_t remaining;
};

static_assert(offsetof(PendingState, remaining) == 8);

std::atomic<uintptr_t> gameBase = 0;

template <class T>
bool ReadMemory(uintptr_t base, size_t offset, T& value) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (base < 0x10000 || base > std::numeric_limits<uintptr_t>::max() - offset - sizeof(T)) {
        return false;
    }
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(base + offset), &value, sizeof(T),
        &bytesRead) && bytesRead == sizeof(T);
}

template <size_t Size>
bool MatchesBytes(uintptr_t base, size_t rva, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(base, rva, actual) && actual == expected;
}

bool HasVtable(uintptr_t address, uintptr_t vtable) {
    uintptr_t actual = 0;
    return ReadMemory(address, 0, actual) && actual == vtable;
}

bool ReadPending(uintptr_t base, uintptr_t splash, PendingState& state) {
    return HasVtable(splash, base + SplashVtable) && ReadMemory(splash, SplashPendingOffset, state) &&
        state.remaining >= 0 && state.remaining <= MaxBlastCount && HasVtable(state.impulse, base + ImpulseVtable);
}

bool IsSplashUpdate(const NearbyExplosionTracker::UpdateDelegate& delegate, int priority, EUpdateMode mode,
    uintptr_t base) {
    return base && priority == SplashUpdatePriority && static_cast<uint8_t>(mode) == 0 &&
        reinterpret_cast<uintptr_t>(delegate.m_mfp) == base + SplashUpdate && !delegate.m_pad &&
        !delegate.pStaticFunc && delegate.pInst;
}

bool Finite(const std::array<float, 3>& values) {
    return std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]);
}

} // namespace

bool InitializeNearbyExplosion() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    uintptr_t execute = 0;
    constexpr auto update = std::to_array<uint8_t>({
        0x40, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x83, 0xB9, 0x80, 0x01, 0x00, 0x00, 0x00,
    });
    constexpr auto dispatch = std::to_array<uint8_t>({
        0xE8, 0xCE, 0x04, 0x00, 0x00, 0x48, 0x8B, 0x8F, 0x78, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x01, 0xFF, 0x50, 0x40,
    });
    constexpr auto configureType = std::to_array<uint8_t>({
        0x8B, 0x8A, 0xB4, 0x00, 0x00, 0x00, 0x41, 0x89, 0x48, 0x14,
    });
    const bool verified = ReadMemory(base, 0, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew <= 0x1000 && ReadMemory(base, dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && nt.FileHeader.TimeDateStamp == GameTimestamp &&
        nt.OptionalHeader.SizeOfImage == GameImageSize && nt.OptionalHeader.CheckSum == GameChecksum &&
        MatchesBytes(base, SplashUpdate, update) && MatchesBytes(base, 0x339DCD, dispatch) &&
        MatchesBytes(base, 0x32DD84, configureType) && ReadMemory(base, ImpulseVtable + 0x40, execute) &&
        execute == base + ImpulseExecute;
    gameBase.store(verified ? base : 0, std::memory_order_release);
    return verified;
}

void NearbyExplosionTracker::OnRegistration(const UpdateDelegate& delegate, int priority, EUpdateMode mode) {
    const uintptr_t base = gameBase.load(std::memory_order_acquire);
    if (!IsSplashUpdate(delegate, priority, mode, base)) {
        return;
    }

    std::lock_guard lock(mutex_);
    const auto splash = reinterpret_cast<uintptr_t>(delegate.pInst);
    PendingState state{};
    EMassImpulseType type{};
    int32_t configuredCount = 0;
    if (pending_.size() >= MaxPendingExplosions || !ReadPending(base, splash, state) || state.remaining == 0 ||
        !ReadMemory(splash, SplashTypeOffset, type) || type != EMassImpulseType::eMIT_Explosion ||
        !ReadMemory(splash, SplashConfiguredCountOffset, configuredCount) || configuredCount < state.remaining ||
        configuredCount > MaxBlastCount) {
        return;
    }
    pending_.try_emplace(splash, Pending{state.impulse, state.remaining, configuredCount});
}

void NearbyExplosionTracker::OnRemoval(const UpdateDelegate& delegate, int priority, EUpdateMode mode) {
    const uintptr_t base = gameBase.load(std::memory_order_acquire);
    if (!IsSplashUpdate(delegate, priority, mode, base)) {
        return;
    }

    std::lock_guard lock(mutex_);
    const auto splash = reinterpret_cast<uintptr_t>(delegate.pInst);
    if (const auto found = pending_.find(splash); found != pending_.end()) {
        CaptureExecuted(base, splash, found->second);
        pending_.erase(found);
    }
}

bool NearbyExplosionTracker::CaptureExecuted(uintptr_t base, uintptr_t splash, Pending& pending) {
    PendingState state{};
    if (!ReadPending(base, splash, state) || state.impulse != pending.impulse) {
        return false;
    }
    int32_t configuredCount = 0;
    if (!ReadMemory(splash, SplashConfiguredCountOffset, configuredCount) || configuredCount < 0 ||
        configuredCount > MaxBlastCount) {
        return false;
    }
    if (configuredCount != pending.configuredCount) {
        pending.configuredCount = configuredCount;
        pending.remaining = state.remaining;
        return true;
    }
    const int32_t executed = pending.remaining - state.remaining;
    if (executed <= 0) {
        pending.remaining = state.remaining;
        return true;
    }

    // The splash update decrements the count, configures the impulse, then executes it.
    uint8_t executionStarted = 0;
    if (!ReadMemory(state.impulse, ImpulseExecutedOffset, executionStarted) || executionStarted != 1) {
        return true;
    }
    pending.remaining = state.remaining;
    EMassImpulseType type{};
    std::array<float, 3> origin{}, radii{};
    if (!ReadMemory(state.impulse, ImpulseTypeOffset, type) || type != EMassImpulseType::eMIT_Explosion ||
        !ReadMemory(state.impulse, ImpulseOriginOffset, origin) || !Finite(origin) ||
        !ReadMemory(state.impulse, ImpulseEffectsRadiusOffset, radii) || !Finite(radii)) {
        return true;
    }
    const float radius = *std::max_element(radii.begin(), radii.end());
    if (radius >= MinimumEffectsRadius) {
        const auto count = std::min(static_cast<size_t>(executed), MaxQueuedExplosions - detonations_.size());
        detonations_.insert(detonations_.end(), count, Detonation{origin[0], origin[1], origin[2], radius});
    }
    return true;
}

void NearbyExplosionTracker::Sample(const ZEntityRef& localPlayer, void* context, Writer write) {
    const uintptr_t base = gameBase.load(std::memory_order_acquire);
    if (!base) {
        return;
    }

    std::vector<Detonation> detonations;
    {
        std::lock_guard lock(mutex_);
        for (auto entry = pending_.begin(); entry != pending_.end();) {
            if (CaptureExecuted(base, entry->first, entry->second)) {
                ++entry;
            } else {
                entry = pending_.erase(entry);
            }
        }
        detonations.swap(detonations_);
    }
    if (detonations.empty() || !localPlayer || !write || !Globals::TypeRegistry || !*Globals::TypeRegistry) {
        return;
    }
    const auto* type = localPlayer->GetType();
    const auto* spatial = type && type->m_pInterfaceData ? localPlayer.QueryInterface<ZSpatialEntity>() : nullptr;
    if (!spatial) {
        return;
    }

    const auto player = spatial->GetObjectToWorldMatrix().Trans;
    for (const auto& blast : detonations) {
        const float distance = std::hypot(blast.x - player.x, blast.y - player.y, blast.z - player.z);
        if (std::isfinite(distance) && distance <= std::min(blast.radius, MaxNearbyDistance)) {
            write(context, NearbyExplosion{distance, blast.radius});
        }
    }
}

void NearbyExplosionTracker::Reset() {
    std::lock_guard lock(mutex_);
    pending_.clear();
    detonations_.clear();
}
