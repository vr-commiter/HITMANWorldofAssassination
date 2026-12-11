#include "VacuumInteraction.h"

#include <algorithm>
#include <array>

#include <Glacier/EntityFactory.h>

namespace {

// The active templates in chunk0patch4.rpkg share the same native action entity ID.
constexpr uint64_t VacuumBlueprint = 0x0062918348748038;
constexpr uint64_t WinchBlueprint = 0x008973E2F1C6B30E;
constexpr uint64_t ActivatorBlueprint = 0x00398A3D046FC377;
constexpr uint64_t SubactionId = 0x8D3F75D05C8A615B;
constexpr int SubactionIndex = 23;
constexpr int TurnOnIndex = 11;
constexpr uint64_t TurnOnId = 0x50B8C8F323F42846;
constexpr int TurnOffIndex = 7;
constexpr uint64_t TurnOffId = 0xD1B57683E18EAD24;

struct TemplateInstance {
    ZEntityRef entity;
    ZEntityBlueprintFactoryBase* factory;
};

bool IsTemplate(const ZEntityBlueprintFactoryBase* factory, uint64_t id) {
    return factory && factory->IsTemplateEntityBlueprintFactory() && factory->m_ridResource.GetID() == id;
}

bool HasSubEntity(ZEntityBlueprintFactoryBase& factory, int index, uint64_t id) {
    return factory.GetSubEntitiesCount() > index && factory.GetSubEntityId(index) == id;
}

std::optional<TemplateInstance> ReadTemplateChild(const TemplateInstance& parent, int index,
    uint64_t entityId, uint64_t blueprintId) {
    if (!HasSubEntity(*parent.factory, index, entityId)) {
        return std::nullopt;
    }
    auto* factory = parent.factory->GetSubEntityBlueprint(index);
    if (!IsTemplate(factory, blueprintId)) {
        return std::nullopt;
    }
    const ZEntityRef entity(parent.factory->GetSubEntity(parent.entity.m_pObj, index));
    return entity ? std::optional(TemplateInstance{entity, factory}) : std::nullopt;
}

bool MatchesActivatorSubaction(const TemplateInstance& activator, const ZEntityRef& emitter, int index, uint64_t id) {
    const auto interaction = ReadTemplateChild(activator, index, id, 0x0001DA791B3E0ADF);
    if (!interaction) {
        return false;
    }
    const auto wrapper = ReadTemplateChild(*interaction, 0, 0x94EFBDB3D72B0FB9, 0x000EDE848016CBE4);
    return wrapper && HasSubEntity(*wrapper->factory, SubactionIndex, SubactionId) &&
        ZEntityRef(wrapper->factory->GetSubEntity(wrapper->entity.m_pObj, SubactionIndex)) == emitter;
}

bool MatchesVacuumSubaction(const TemplateInstance& vacuum, const ZEntityRef& emitter) {
    const auto distraction = ReadTemplateChild(vacuum, 7, 0xD0540E77E5E79EE4, 0x00BF6C89436DC561);
    if (!distraction) {
        return false;
    }
    const auto activator = ReadTemplateChild(*distraction, 17, 0x3BD21B06F863B910, ActivatorBlueprint);
    return activator && (MatchesActivatorSubaction(*activator, emitter, TurnOnIndex, TurnOnId) ||
        MatchesActivatorSubaction(*activator, emitter, TurnOffIndex, TurnOffId));
}

bool MatchesWinchSubaction(const TemplateInstance& winch, const ZEntityRef& emitter) {
    const auto activator = ReadTemplateChild(winch, 9, 0x062C909B9EA98D0E, ActivatorBlueprint);
    return activator && MatchesActivatorSubaction(*activator, emitter, TurnOnIndex, TurnOnId);
}

} // namespace

std::optional<AuthoredPropActionTarget> FindAuthoredPropActionTarget(const ZEntityRef& emitter, const ZEntityRef& target) {
    const auto* emitterType = emitter ? emitter->GetType() : nullptr;
    if (!emitterType || emitterType->m_nEntityID != SubactionId) {
        return std::nullopt;
    }

    std::array<ZEntityRef, 24> ancestors{emitter, target};
    size_t count = target && target != emitter ? 2 : 1;
    for (size_t index = 0; index < count; ++index) {
        const auto& entity = ancestors[index];
        auto* factory = entity.GetBlueprintFactory();
        if (IsTemplate(factory, VacuumBlueprint) && MatchesVacuumSubaction({entity, factory}, emitter)) {
            return AuthoredPropActionTarget{entity, PropActionKind::Vacuum};
        }
        if (IsTemplate(factory, WinchBlueprint) && MatchesWinchSubaction({entity, factory}, emitter)) {
            return AuthoredPropActionTarget{entity, PropActionKind::Winch};
        }
        for (const auto& parent : {entity.GetLogicalParent(), entity.GetOwningEntity()}) {
            const auto end = ancestors.begin() + count;
            if (count < ancestors.size() && parent && std::find(ancestors.begin(), end, parent) == end) {
                ancestors[count++] = parent;
            }
        }
    }
    return std::nullopt;
}
