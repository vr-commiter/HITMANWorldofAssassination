#include "PropButtonInteraction.h"

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>

#include <Glacier/EntityFactory.h>
#include <Glacier/Enums.h>

#include "PropButtonBinding.h"

namespace {

// HITMAN3.exe 3.290.1.0 Steam.
constexpr uint32_t GameTimestamp = 0x6AD8CF7E;
constexpr uint32_t GameImageSize = 0x04A38000;
constexpr uint32_t GameChecksum = 0x027F1591;
constexpr uint32_t GetTrue = 0x342170C0;
constexpr uint32_t OnTrue = 0x1544EC99;
constexpr uintptr_t PollVtable = 0x1EFFDD8;
constexpr uintptr_t VolumeListenerVtable = 0x1E13F50;

// Physical touch routing in the active PCVR templates.
constexpr uint64_t TouchBlueprint = 0x00EC36A123E8A021;
constexpr uint64_t TouchRootId = 0x307AF091C0E5CC14;
constexpr uint64_t VacuumBlueprint = 0x0062918348748038;
constexpr uint64_t PackagedTouchId = 0x675F5BEDD5D9DD96;

struct BlueprintChild {
    int index;
    uint64_t id;
    uint64_t blueprint;
};

constexpr BlueprintChild Interaction{6, 0xA064AC899D0ADCB7, 0x00BCEFCA48C4D710};
constexpr BlueprintChild ProgressAdapter{0, 0x5085A1F3F4D86559, 0x00E6762B1EA049F4};
constexpr BlueprintChild UsablePoll{5, 0x9CC137E524866D82, 0x00AFDD37926363E6};
constexpr BlueprintChild NativePoll{0, 0xD246DCC44ADAC910, 0x007E744E98A3F93A};
constexpr BlueprintChild HandTouch{1, 0x88F0743BEEB9957A, 0x007B67318DDC56EE};
constexpr BlueprintChild LeftVolume{7, 0x1FA52006BC49921E, 0x007E0056629B1107};
constexpr BlueprintChild RightVolume{15, 0xCFD67EA4B4E01501, 0x007E0056629B1107};
constexpr BlueprintChild NativeListener{2, 0x639AEACB7463ADFC, 0x004564DBEDAD1419};
constexpr BlueprintChild VacuumTouch{6, 0xCBA417E34CD6E0F8, TouchBlueprint};

struct TemplateInstance {
    ZEntityRef entity;
    ZEntityBlueprintFactoryBase* factory;
};

struct AuthoredTarget {
    uint64_t id;
    std::string_view name;
};

constexpr AuthoredTarget AuthoredTargets[] = {
#include "PropButtonTargets.inc"
};

constexpr AuthoredTarget AuthoredPackageTargets[] = {
#include "PropButtonPackageTargets.inc"
};

std::atomic<uintptr_t> gameBase = 0;

template <typename T>
bool ReadMemory(uintptr_t address, T& value) {
    SIZE_T bytesRead = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
        &value, sizeof(value), &bytesRead) && bytesRead == sizeof(value);
}

template <size_t Size>
bool MatchesBytes(uintptr_t base, uintptr_t rva, const std::array<uint8_t, Size>& expected) {
    std::array<uint8_t, Size> actual{};
    return ReadMemory(base + rva, actual) && actual == expected;
}

uint64_t EntityId(const ZEntityRef& entity) {
    const auto* type = entity ? entity->GetType() : nullptr;
    return type ? type->m_nEntityID : 0;
}

template <size_t Size>
const AuthoredTarget* FindAuthoredTargetId(const AuthoredTarget (&targets)[Size], uint64_t id) {
    const auto found = std::lower_bound(std::begin(targets), std::end(targets), id,
        [](const AuthoredTarget& target, uint64_t id) { return target.id < id; });
    return found != std::end(targets) && found->id == id ? found : nullptr;
}

template <typename Predicate>
ZEntityRef FindAncestor(const ZEntityRef& entity, Predicate predicate) {
    if (!entity) {
        return {};
    }
    std::array<ZEntityRef, 24> ancestors{entity};
    size_t count = 1;
    for (size_t i = 0; i < count; ++i) {
        const auto& candidate = ancestors[i];
        if (predicate(candidate)) {
            return candidate;
        }
        for (const auto& parent : {candidate.GetOwningEntity(), candidate.GetLogicalParent()}) {
            const auto end = ancestors.begin() + count;
            if (parent && count < ancestors.size() && std::find(ancestors.begin(), end, parent) == end) {
                ancestors[count++] = parent;
            }
        }
    }
    return {};
}

ZEntityRef FindAncestorId(const ZEntityRef& entity, uint64_t id) {
    return FindAncestor(entity, [id](const auto& candidate) { return EntityId(candidate) == id; });
}

bool HasBlueprint(const ZEntityBlueprintFactoryBase* factory, uint64_t id) {
    return factory && factory->IsTemplateEntityBlueprintFactory() && factory->m_ridResource.GetID() == id;
}

ZEntityBlueprintFactoryBase* FindBlueprint(const ZEntityRef& entity) {
    const auto* type = entity ? entity->GetType() : nullptr;
    return type && type->m_pInterfaceData && Globals::TypeRegistry && *Globals::TypeRegistry ?
        entity.GetBlueprintFactory() : nullptr;
}

const AuthoredTarget* FindAuthoredTarget(const ZEntityRef& touch) {
    const auto id = EntityId(touch);
    if (const auto* target = FindAuthoredTargetId(AuthoredTargets, id)) {
        return target;
    }
    if (id != TouchRootId) {
        return nullptr;
    }

    // A shared Touch root can inherit its ID from the nested blueprint.
    const AuthoredTarget* found = nullptr;
    FindAncestor(touch, [&](const auto& ancestor) {
        if (ancestor == touch) {
            return false;
        }
        auto* factory = FindBlueprint(ancestor);
        if (!factory || !factory->IsTemplateEntityBlueprintFactory()) {
            return false;
        }
        const auto count = factory->GetSubEntitiesCount();
        for (const auto& target : AuthoredTargets) {
            const auto index = factory->GetSubEntityIndex(target.id);
            if (index >= 0 && index < count && factory->GetSubEntityId(index) == target.id &&
                HasBlueprint(factory->GetSubEntityBlueprint(index), TouchBlueprint) &&
                ZEntityRef(factory->GetSubEntity(ancestor.m_pObj, index)) == touch) {
                found = &target;
                return true;
            }
        }
        return false;
    });
    return found;
}

std::string_view ResolveTargetName(const ZEntityRef& touch, const AuthoredTarget& authored) {
    if (authored.id != PackagedTouchId) {
        return authored.name;
    }
    const AuthoredTarget* package = nullptr;
    FindAncestor(touch, [&](const auto& candidate) {
        package = FindAuthoredTargetId(AuthoredPackageTargets, EntityId(candidate));
        return package != nullptr;
    });
    return package ? package->name : authored.name;
}

template <typename... Children>
bool MatchesPath(const TemplateInstance& parent, const ZEntityRef& emitter, const BlueprintChild& child,
    const Children&... remaining) {
    if (parent.factory->GetSubEntitiesCount() <= child.index || parent.factory->GetSubEntityId(child.index) != child.id) {
        return false;
    }
    const ZEntityRef entity(parent.factory->GetSubEntity(parent.entity.m_pObj, child.index));
    if (!entity) {
        return false;
    }
    if constexpr (sizeof...(remaining) == 0) {
        return entity == emitter;
    } else {
        auto* factory = parent.factory->GetSubEntityBlueprint(child.index);
        return HasBlueprint(factory, child.blueprint) && MatchesPath({entity, factory}, emitter, remaining...);
    }
}

ZEntityRef FindTouchByRole(const ZEntityRef& emitter, const BlueprintChild& first, const BlueprintChild& second) {
    const auto inner = FindAncestorId(emitter, first.id);
    const auto outer = FindAncestorId(inner, second.id);
    return FindAncestor(outer, [](const auto& candidate) { return FindAuthoredTarget(candidate) != nullptr; });
}

ZEntityRef FindBoundTouch(const ZEntityRef& adapter) {
    const auto touch = FindAncestor(adapter, [&](const auto& candidate) {
        if (!FindAuthoredTarget(candidate)) {
            return false;
        }
        auto* factory = FindBlueprint(candidate);
        return HasBlueprint(factory, TouchBlueprint) && MatchesPath({candidate, factory}, adapter, Interaction, ProgressAdapter);
    });
    return touch ? touch : FindTouchByRole(adapter, ProgressAdapter, Interaction);
}

ZEntityRef FindTouch(const ZEntityRef& emitter, PropButtonSignal signal, std::optional<EHeroHand>& hand) {
    const auto touch = FindAncestor(emitter, [&](const auto& candidate) {
        if (!FindAuthoredTarget(candidate)) {
            return false;
        }
        auto* factory = FindBlueprint(candidate);
        if (!HasBlueprint(factory, TouchBlueprint)) {
            return false;
        }
        const TemplateInstance instance{candidate, factory};
        if (signal == PropButtonSignal::Pressed) {
            return MatchesPath(instance, emitter, Interaction, UsablePoll, NativePoll);
        }
        const auto left = MatchesPath(instance, emitter, HandTouch, LeftVolume, NativeListener);
        const auto right = MatchesPath(instance, emitter, HandTouch, RightVolume, NativeListener);
        if (left == right) {
            return false;
        }
        hand = left ? EHeroHand::Left : EHeroHand::Right;
        return true;
    });
    if (touch) {
        return touch;
    }

    // Nested authored roles can still identify this instance when its factory is borrowed by an outer prefab.
    if (signal == PropButtonSignal::Pressed) {
        return FindTouchByRole(emitter, UsablePoll, Interaction);
    }
    const auto left = FindTouchByRole(emitter, LeftVolume, HandTouch);
    const auto right = FindTouchByRole(emitter, RightVolume, HandTouch);
    if (static_cast<bool>(left) == static_cast<bool>(right)) {
        return {};
    }
    hand = left ? EHeroHand::Left : EHeroHand::Right;
    return left ? left : right;
}

} // namespace

bool InitializePropButtonInteraction() {
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    constexpr std::array<uint8_t, 15> readPoll{
        0xFF, 0x50, 0x28, 0x8B, 0x15, 0x72, 0xFE, 0xF0, 0x00, 0x48, 0x8B, 0xCB, 0x88, 0x44, 0x24,
    };
    constexpr std::array<uint8_t, 14> readVolumeEdge{
        0x84, 0xD2, 0x8B, 0x15, 0x87, 0x93, 0x7D, 0x01, 0x48, 0x8B, 0xCB, 0x75, 0x06, 0x8B,
    };
    const bool supported = base && ReadMemory(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        dos.e_lfanew >= sizeof(dos) && dos.e_lfanew <= 0x1000 && ReadMemory(base + dos.e_lfanew, nt) &&
        nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.FileHeader.TimeDateStamp == GameTimestamp && nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        nt.OptionalHeader.SizeOfImage == GameImageSize && nt.OptionalHeader.CheckSum == GameChecksum &&
        MatchesBytes(base, 0xE333A5, readPoll) && MatchesBytes(base, 0x568055, readVolumeEdge);
    gameBase.store(supported ? base : 0, std::memory_order_release);
    return supported;
}

bool IsPropButtonInteractionPin(uint32_t pin) {
    return (pin == GetTrue || pin == OnTrue) && gameBase.load(std::memory_order_acquire) != 0;
}

std::optional<PropButtonInteraction> ReadPropButtonInteraction(
    const ZEntityRef& emitter, uint32_t pin, const ZEntityRef& localPlayer) {
    const auto base = gameBase.load(std::memory_order_acquire);
    if (!base || !emitter || !localPlayer || (pin != GetTrue && pin != OnTrue)) {
        return std::nullopt;
    }
    const bool pressed = pin == GetTrue;
    uintptr_t vtable = 0;
    const bool exactLeaf = EntityId(emitter) == (pressed ? NativePoll.id : NativeListener.id) &&
        ReadMemory(reinterpret_cast<uintptr_t>(emitter.GetEntity()), vtable) &&
        vtable == base + (pressed ? PollVtable : VolumeListenerVtable);
    if (!pressed && !exactLeaf) {
        return std::nullopt;
    }

    const auto signal = pressed ? PropButtonSignal::Pressed : PropButtonSignal::HandEntered;
    std::optional<EHeroHand> hand;
    auto touch = exactLeaf ? FindTouch(emitter, signal, hand) : ZEntityRef{};
    if (pressed) {
        if (const auto binding = ReadPropButtonBinding(emitter, pin); binding && binding->active) {
            const auto boundTouch = FindBoundTouch(binding->adapter);
            if (boundTouch && (boundTouch == touch || (!touch && binding->owner == localPlayer))) {
                touch = boundTouch;
                hand = binding->hand;
            }
        }
    }
    const auto* authored = FindAuthoredTarget(touch);
    if (!authored) {
        return std::nullopt;
    }

    if (authored->id == VacuumTouch.id) {
        const auto vacuum = FindAncestor(touch, [&](const auto& candidate) {
            auto* factory = FindBlueprint(candidate);
            return HasBlueprint(factory, VacuumBlueprint) && MatchesPath({candidate, factory}, touch, VacuumTouch);
        });
        return PropButtonInteraction{signal, touch, vacuum ? vacuum : touch, hand, PropActionKind::Vacuum, authored->name};
    }
    return PropButtonInteraction{signal, touch, touch, hand, PropActionKind::Generic, ResolveTargetName(touch, *authored)};
}
