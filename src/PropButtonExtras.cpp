#include "PropButtonExtras.h"

#include <algorithm>
#include <array>

#include <Glacier/EntityFactory.h>

namespace {

constexpr uint32_t OnTruePin = 0x1544EC99;

// Effective world keypad templates in chunk0patch4.rpkg.
constexpr uint64_t WorldKeypadBlueprint = 0x005B7E795C023A76;
constexpr uint64_t KeypadControlBlueprint = 0x0062B06BC00EB42F;
constexpr uint64_t NumberedKeyBlueprint = 0x00768DA9C3D10D06;
constexpr uint64_t KeypadButtonBlueprint = 0x003F08738B25312A;
constexpr uint64_t HandTouchBlueprint = 0x007B67318DDC56EE;
constexpr uint64_t VolumeBlueprint = 0x007E0056629B1107;
constexpr uint64_t ListenerBlueprint = 0x004564DBEDAD1419;

constexpr uint64_t KeypadControlId = 0x7A66F9EE74C5E2FE;
constexpr uint64_t KeypadButtonId = 0x27B0C79FE1DB0723;
constexpr uint64_t HandTouchId = 0x6008569D92153174;
constexpr uint64_t LeftVolumeId = 0x1FA52006BC49921E;
constexpr uint64_t RightVolumeId = 0xCFD67EA4B4E01501;
constexpr uint64_t ListenerId = 0x639AEACB7463ADFC;

constexpr std::array<uint64_t, 12> NumberedKeys{
    0x66CB3C1711C9F85C, 0x44752FC28896D90B, 0x15F4D8596C9D78C6, 0x646BAC533F3243F0,
    0xA477A1E6C8090E1A, 0x51811167DB8748AC, 0x468FDA18830D5AF2, 0x5D67D30E69D6EAF1,
    0xDDBE4FD3123DB0DD, 0xEEF033D44EBCF1A0, 0xC1DB58C0C930B945, 0x3651AB17E6C3BA73,
};

struct Instance {
    ZEntityRef entity;
    ZEntityBlueprintFactoryBase* factory;
};

uint64_t EntityId(const ZEntityRef& entity) {
    const auto* type = entity ? entity->GetType() : nullptr;
    return type ? type->m_nEntityID : 0;
}

std::optional<Instance> ReadChild(const Instance& parent, uint64_t id, uint64_t blueprint) {
    const int index = parent.factory->GetSubEntityIndex(id);
    if (index < 0 || index >= parent.factory->GetSubEntitiesCount() || parent.factory->GetSubEntityId(index) != id) {
        return std::nullopt;
    }
    auto* factory = parent.factory->GetSubEntityBlueprint(index);
    if (!factory || factory->m_ridResource.GetID() != blueprint) {
        return std::nullopt;
    }
    const ZEntityRef entity(parent.factory->GetSubEntity(parent.entity.m_pObj, index));
    return entity ? std::optional(Instance{entity, factory}) : std::nullopt;
}

std::optional<PropButtonExtra> MatchKeypad(const Instance& keypad, const ZEntityRef& emitter, uint64_t volumeId) {
    const auto control = ReadChild(keypad, KeypadControlId, KeypadControlBlueprint);
    if (!control) {
        return std::nullopt;
    }
    for (const auto keyId : NumberedKeys) {
        const auto key = ReadChild(*control, keyId, NumberedKeyBlueprint);
        const auto button = key ? ReadChild(*key, KeypadButtonId, KeypadButtonBlueprint) : std::nullopt;
        const auto handTouch = button ? ReadChild(*button, HandTouchId, HandTouchBlueprint) : std::nullopt;
        const auto volume = handTouch ? ReadChild(*handTouch, volumeId, VolumeBlueprint) : std::nullopt;
        if (!volume) {
            continue;
        }

        // The native listener forwards OnTrue through the volume. The keypad's
        // enabled and per-hand ready conditions gate this signal before Number.
        const auto listener = ReadChild(*volume, ListenerId, ListenerBlueprint);
        if (volume->entity == emitter || (listener && listener->entity == emitter)) {
            return PropButtonExtra{key->entity, volumeId == LeftVolumeId ? EHeroHand::Left : EHeroHand::Right};
        }
    }
    return std::nullopt;
}

} // namespace

bool IsPropButtonExtraPin(uint32_t pin) {
    return pin == OnTruePin;
}

std::optional<PropButtonExtra> ReadPropButtonExtra(const ZEntityRef& emitter, uint32_t pin) {
    if (!IsPropButtonExtraPin(pin) || !emitter || !Globals::TypeRegistry || !*Globals::TypeRegistry) {
        return std::nullopt;
    }

    uint64_t volumeId = EntityId(emitter);
    if (volumeId == ListenerId) {
        for (const auto& parent : {emitter.GetOwningEntity(), emitter.GetLogicalParent()}) {
            const uint64_t parentId = EntityId(parent);
            if (parentId == LeftVolumeId || parentId == RightVolumeId) {
                volumeId = parentId;
                break;
            }
        }
    }
    if (volumeId != LeftVolumeId && volumeId != RightVolumeId) {
        return std::nullopt;
    }

    std::array<ZEntityRef, 16> ancestors{emitter};
    size_t count = 1;
    for (size_t index = 0; index < count; ++index) {
        const auto& entity = ancestors[index];
        const auto* type = entity->GetType();
        auto* factory = type && type->m_pInterfaceData ? entity.GetBlueprintFactory() : nullptr;
        if (factory && factory->IsTemplateEntityBlueprintFactory() &&
            factory->m_ridResource.GetID() == WorldKeypadBlueprint) {
            if (const auto button = MatchKeypad({entity, factory}, emitter, volumeId)) {
                return button;
            }
        }
        for (const auto& parent : {entity.GetOwningEntity(), entity.GetLogicalParent()}) {
            const auto end = ancestors.begin() + count;
            if (count < ancestors.size() && parent && std::find(ancestors.begin(), end, parent) == end) {
                ancestors[count++] = parent;
            }
        }
    }
    return std::nullopt;
}
