#include "WeaponReloadFallback.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>

namespace {

constexpr uint32_t StartReloadPin = 0xAE5ABFE8;
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
std::atomic<uintptr_t> gameBase = 0;

template<class T>
bool ReadMemory(uintptr_t address, T& result) {
    SIZE_T read = 0;
    return address && ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &result,
        sizeof(result), &read) && read == sizeof(result);
}

template<size_t Size>
bool Matches(uintptr_t address, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(address, actual) && actual == expected;
}

struct NativeCallStack {
    uintptr_t base;
    std::array<void*, 32> frames{};
    USHORT count;

    explicit NativeCallStack(uintptr_t game) : base(game),
        count(RtlCaptureStackBackTrace(0, static_cast<ULONG>(frames.size()), frames.data(), nullptr)) {}

    bool Contains(uintptr_t returnRva) const {
        return std::find(frames.begin(), frames.begin() + count, reinterpret_cast<void*>(base + returnRva)) !=
            frames.begin() + count;
    }
};

} // namespace

bool InitializeWeaponReloadFallback() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    constexpr auto emptyMagazine = std::to_array<uint8_t>({
        0x33, 0xD2, 0x48, 0x8B, 0x4D, 0xF0, 0x0F, 0x10, 0x45, 0xC0, 0x0F, 0x11, 0x84, 0x08, 0x98, 0x01,
        0x00, 0x00, 0x49, 0x8B, 0x06, 0x49, 0x8B, 0xCE, 0xFF, 0x90, 0xA0, 0x00, 0x00, 0x00,
    });
    constexpr auto ejectAnimation = std::to_array<uint8_t>({
        0x48, 0x8D, 0x8F, 0x08, 0x05, 0x00, 0x00, 0x48, 0x8B, 0xD0, 0xFF, 0x53, 0x28,
    });
    constexpr auto setInsertedAmmo = std::to_array<uint8_t>({
        0x48, 0x8B, 0xCE, 0x8B, 0x55, 0x28, 0x84, 0xC0, 0x75, 0x03, 0x41, 0x8B, 0xD5, 0x41, 0xFF, 0x90,
        0xA0, 0x00, 0x00, 0x00,
    });
    constexpr auto insertMagazine = std::to_array<uint8_t>({0xE8, 0xD3, 0xD1, 0x3D, 0x00});
    constexpr auto chamberRound = std::to_array<uint8_t>({0x8D, 0x57, 0xFF, 0x48, 0x8B, 0x01, 0xFF, 0x90, 0xA0, 0, 0, 0});
    constexpr auto chamberAfterFullPull = std::to_array<uint8_t>({0x8B, 0xD0, 0x48, 0x8D, 0x4B, 0x28, 0xE8, 0x60, 0x0B, 0, 0});
    constexpr auto chamberAfterPump = std::to_array<uint8_t>({0x8B, 0xD0, 0x48, 0x8D, 0x4B, 0x28, 0xE8, 0xD6, 0xFC, 0xFF, 0xFF});
    const bool verified = ReadMemory(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew <= 0x1000 && ReadMemory(base + dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC && nt.FileHeader.TimeDateStamp == GameTimestamp &&
        nt.OptionalHeader.SizeOfImage == GameImageSize && nt.OptionalHeader.CheckSum == GameChecksum &&
        Matches(base + 0x4E6E1C, emptyMagazine) && Matches(base + 0x4E70C7, ejectAnimation) &&
        Matches(base + 0x8C57A1, setInsertedAmmo) && Matches(base + 0x4E7ED8, insertMagazine) &&
        Matches(base + 0x4E8D26, chamberRound) && Matches(base + 0x4E8165, chamberAfterFullPull) &&
        Matches(base + 0x4E8FEF, chamberAfterPump);
    gameBase.store(verified ? base : 0, std::memory_order_release);
    return verified;
}

bool IsWeaponStartReloadPin(uint32_t pin) {
    return pin == StartReloadPin;
}

bool IsNativeMagazineEject() {
    const auto base = gameBase.load(std::memory_order_acquire);
    return base && NativeCallStack(base).Contains(0x4E70D4);
}

std::optional<WeaponReloadSignal> ReadNativeMagazineChange(int oldCount, int newCount) {
    const auto base = gameBase.load(std::memory_order_acquire);
    if (!base || (newCount != 0 && newCount == oldCount)) {
        return {};
    }
    // The SDK detours the setter entry. The return addresses identify the gameplay callers still on the stack.
    const NativeCallStack stack(base);
    if (newCount == 0 && stack.Contains(0x4E6E3A)) {
        return WeaponReloadSignal::MagazineEjected;
    }
    if (newCount > oldCount && stack.Contains(0x8C57B5) && stack.Contains(0x4E7EDD)) {
        return WeaponReloadSignal::MagazineInserted;
    }
    if (newCount == oldCount - 1 && stack.Contains(0x4E8D32) &&
        (stack.Contains(0x4E8170) || stack.Contains(0x4E8FFA))) {
        return WeaponReloadSignal::WeaponRacked;
    }
    return {};
}
