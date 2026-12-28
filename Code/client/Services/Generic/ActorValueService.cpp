#include <TiltedOnlinePCH.h>

#include <Systems/RemoteDeathSystem.h>

#include <Services/ActorValueService.h>
#include <World.h>
#include <Forms/ActorValueInfo.h>
#include <Games/References.h>
#include <Components.h>
#include <Systems/OwnershipSystem.h>
#include <Systems/DamageDiagnostics.h>

#include <Events/UpdateEvent.h>
#include <Events/ActorRemovedEvent.h>
#include <Events/ConnectedEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/HealthChangeEvent.h>
#include <Events/PlayerHitEvent.h>
#include <Forms/TESObjectWEAP.h>

#include <Messages/NotifyActorValueChanges.h>
#include <Messages/RequestActorValueChanges.h>
#include <Messages/NotifyActorMaxValueChanges.h>
#include <Messages/RequestActorMaxValueChanges.h>
#include <Messages/NotifyHealthChangeBroadcast.h>
#include <Messages/RequestHealthChangeBroadcast.h>
#include <Messages/NotifyDeathStateChange.h>
#include <Messages/RequestDeathStateChange.h>
#include <Messages/RequestPlayerHit.h>
#include <Messages/NotifyPlayerHit.h>

#include <misc/ActorValueOwner.h>

ActorValueService::ActorValueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_dispatcher(aDispatcher)
    , m_transport(aTransport)
{
    m_world.on_construct<LocalComponent>().connect<&ActorValueService::OnLocalComponentAdded>(this);
    m_dispatcher.sink<DisconnectedEvent>().connect<&ActorValueService::OnDisconnected>(this);
    m_dispatcher.sink<ActorRemovedEvent>().connect<&ActorValueService::OnActorRemoved>(this);
    m_dispatcher.sink<UpdateEvent>().connect<&ActorValueService::OnUpdate>(this);
    m_dispatcher.sink<NotifyActorValueChanges>().connect<&ActorValueService::OnActorValueChanges>(this);
    m_dispatcher.sink<NotifyActorMaxValueChanges>().connect<&ActorValueService::OnActorMaxValueChanges>(this);
    m_dispatcher.sink<HealthChangeEvent>().connect<&ActorValueService::OnHealthChange>(this);
    m_dispatcher.sink<NotifyHealthChangeBroadcast>().connect<&ActorValueService::OnHealthChangeBroadcast>(this);
    m_dispatcher.sink<NotifyDeathStateChange>().connect<&ActorValueService::OnDeathStateChange>(this);
    m_dispatcher.sink<PlayerHitEvent>().connect<&ActorValueService::OnPlayerHit>(this);
    m_dispatcher.sink<NotifyPlayerHit>().connect<&ActorValueService::OnNotifyPlayerHit>(this);
}

void ActorValueService::CreateActorValuesComponent(const entt::entity aEntity, Actor* apActor) noexcept
{
    auto& actorValuesComponent = m_world.emplace_or_replace<ActorValuesComponent>(aEntity);

    for (int i = 0; i < ActorValueInfo::kActorValueCount; i++)
    {
        float value = apActor->GetActorValue(i);
        actorValuesComponent.CurrentActorValues.ActorValuesList.insert({i, value});
        float maxValue = apActor->GetActorPermanentValue(i);
        actorValuesComponent.CurrentActorValues.ActorMaxValuesList.insert({i, maxValue});
    }
}

void ActorValueService::OnLocalComponentAdded(entt::registry& aRegistry, const entt::entity aEntity) noexcept
{
    const auto& formIdComponent = aRegistry.get<FormIdComponent>(aEntity);
    Actor* pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));

    if (pActor != NULL)
    {
        auto& localComponent = aRegistry.get<LocalComponent>(aEntity);
        localComponent.IsDead = pActor->IsDead();
        localComponent.IsWeaponDrawn = pActor->actorState.IsWeaponDrawn();
        CreateActorValuesComponent(aEntity, pActor);
    }
}

void ActorValueService::OnDisconnected(const DisconnectedEvent& acEvent) noexcept
{
    // TODO: this crashes sometimes, no clue why
    m_world.clear<ActorValuesComponent>();
    // The next session hands out the same server ids again
    m_smallHealthChanges.clear();
}

void ActorValueService::OnActorRemoved(const ActorRemovedEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent>();
    const uint32_t formId = acEvent.FormId;

    const auto it = std::find_if(
        std::begin(view), std::end(view),
        [view, formId](auto entity)
        {
            const auto& formIdComponent = view.get<FormIdComponent>(entity);

            return formIdComponent.Id == formId;
        });

    if (it != std::end(view))
        m_world.remove<ActorValuesComponent>(*it);
}

void ActorValueService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    RunPendingOwnerUpdates();
    RunSmallHealthUpdates();
    RunPlayerHealthUpdates();
    RunDownedHealthUpdates();
    RunDeathStateUpdates();
    RunActorValuesUpdates();
}

void ActorValueService::BroadcastActorValues() noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent, LocalComponent, ActorValuesComponent>();

    for (auto entity : view)
    {
        auto& formIdComponent = view.get<FormIdComponent>(entity);
        auto* pForm = TESForm::GetById(formIdComponent.Id);
        auto* pActor = Cast<Actor>(pForm);

        if (!pActor)
            continue;

        auto& localComponent = view.get<LocalComponent>(entity);
        auto& actorValuesComponent = view.get<ActorValuesComponent>(entity);

        RequestActorValueChanges requestValueChanges;
        requestValueChanges.Id = localComponent.Id;
        requestValueChanges.OwnershipEpoch = localComponent.OwnershipEpoch;
        requestValueChanges.Tick = m_transport.GetClock().GetCurrentTick();
        RequestActorMaxValueChanges requestMaxValueChanges;
        requestMaxValueChanges.Id = localComponent.Id;
        requestMaxValueChanges.OwnershipEpoch = localComponent.OwnershipEpoch;
        requestMaxValueChanges.Tick = requestValueChanges.Tick;

        bool isPlayer = pActor->GetExtension() && pActor->GetExtension()->IsPlayer();

        for (int i = 0; i < ActorValueInfo::kActorValueCount; i++)
        {
            if (isPlayer && i == ActorValueInfo::kDragonSouls)
                continue;
            
            float newValue = pActor->GetActorValue(i);
            float oldValue = actorValuesComponent.CurrentActorValues.ActorValuesList[i];
            if (newValue != oldValue)
            {
                requestValueChanges.Values.insert({i, newValue});
                actorValuesComponent.CurrentActorValues.ActorValuesList[i] = newValue;
            }

            float newMaxValue = pActor->GetActorPermanentValue(i);
            float oldMaxValue = actorValuesComponent.CurrentActorValues.ActorMaxValuesList[i];
            if (newMaxValue != oldMaxValue)
            {
                requestMaxValueChanges.Values.insert({i, newMaxValue});
                actorValuesComponent.CurrentActorValues.ActorMaxValuesList[i] = newMaxValue;
            }
        }

        if (requestValueChanges.Values.size() > 0)
        {
            m_transport.Send(requestValueChanges);
        }

        if (requestMaxValueChanges.Values.size() > 0)
        {
            m_transport.Send(requestMaxValueChanges);
        }
    }
}

void ActorValueService::OnHealthChange(const HealthChangeEvent& acEvent) noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent>();

    const auto hitteeIt = std::find_if(std::begin(view), std::end(view), [id = acEvent.HitteeId, view](entt::entity entity) { return view.get<FormIdComponent>(entity).Id == id; });

    if (hitteeIt == std::end(view))
    {
        spdlog::warn("Health change event form id component not found, form id: {:X}", acEvent.HitteeId);
        return;
    }

    std::optional<uint32_t> serverIdRes = Utils::GetServerId(*hitteeIt);
    if (!serverIdRes.has_value())
    {
        spdlog::error("{}: failed to find server id", __FUNCTION__);
        return;
    }

    uint32_t serverId = serverIdRes.value();

    if (acEvent.DeltaHealth > -1.0f && acEvent.DeltaHealth < 1.0f)
    {
        if (m_smallHealthChanges.find(serverId) == m_smallHealthChanges.end())
            m_smallHealthChanges[serverId] = acEvent.DeltaHealth;
        else
            m_smallHealthChanges[serverId] += acEvent.DeltaHealth;
        return;
    }

    RequestHealthChangeBroadcast requestHealthChange;
    requestHealthChange.Id = serverId;
    requestHealthChange.DeltaHealth = acEvent.DeltaHealth;
    // A hit on someone else's actor isn't on its owner's timeline
    if (m_world.all_of<LocalComponent>(*hitteeIt))
        requestHealthChange.Tick = m_transport.GetClock().GetCurrentTick();

    m_transport.Send(requestHealthChange);

    spdlog::debug("Sent out delta health through collection: {:X}:{:f}", serverId, acEvent.DeltaHealth);
}

void ActorValueService::RunSmallHealthUpdates() noexcept
{
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenUpdates = 250ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenUpdates)
        return;

    lastSendTimePoint = now;

    if (!m_smallHealthChanges.empty())
    {
        for (auto& value : m_smallHealthChanges)
        {
            RequestHealthChangeBroadcast requestHealthChange;
            requestHealthChange.Id = value.first;
            requestHealthChange.DeltaHealth = value.second;

            m_transport.Send(requestHealthChange);

            spdlog::debug("Sent out delta health through timer, {:X}:{:f}", value.first, value.second);
        }

        m_smallHealthChanges.clear();
    }
}

void ActorValueService::RunPlayerHealthUpdates() noexcept
{
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenUpdates = 250ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenUpdates)
        return;

    lastSendTimePoint = now;

    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent, LocalComponent, ActorValuesComponent>();
    for (auto entity : view)
    {
        const auto& formIdComponent = view.get<FormIdComponent>(entity);
        // 0x14 is the player character.
        if (formIdComponent.Id != 0x14)
            continue;

        Actor* const pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!pActor)
            return;

        auto& actorValuesComponent = view.get<ActorValuesComponent>(entity);
        const float cHealth = pActor->GetActorValue(ActorValueInfo::kHealth);
        float& sentHealth = actorValuesComponent.CurrentActorValues.ActorValuesList[ActorValueInfo::kHealth];
        if (cHealth == sentHealth)
            return;

        // Also keeps BroadcastActorValues() from sending the same value again.
        sentHealth = cHealth;

        const auto& localComponent = view.get<LocalComponent>(entity);
        RequestActorValueChanges request;
        request.Id = localComponent.Id;
        request.OwnershipEpoch = localComponent.OwnershipEpoch;
        request.Tick = m_transport.GetClock().GetCurrentTick();
        request.Values.insert({ActorValueInfo::kHealth, cHealth});
        m_transport.Send(request);
        return;
    }
}

void ActorValueService::RunDownedHealthUpdates() noexcept
{
    if (!m_transport.IsConnected())
        return;

    auto view = m_world.view<FormIdComponent, LocalComponent, ActorValuesComponent>();
    for (auto entity : view)
    {
        Actor* const pActor = Cast<Actor>(TESForm::GetById(view.get<FormIdComponent>(entity).Id));
        auto& actorValuesComponent = view.get<ActorValuesComponent>(entity);
        if (!pActor || pActor->actorState.IsEssentialDown() == actorValuesComponent.WasDown || pActor->GetExtension()->IsPlayer())
            continue;

        actorValuesComponent.WasDown = !actorValuesComponent.WasDown;

        // Also keeps BroadcastActorValues() from sending the same value again.
        const float cHealth = pActor->GetActorValue(ActorValueInfo::kHealth);
        actorValuesComponent.CurrentActorValues.ActorValuesList[ActorValueInfo::kHealth] = cHealth;

        const auto& localComponent = view.get<LocalComponent>(entity);
        RequestActorValueChanges request;
        request.Id = localComponent.Id;
        request.OwnershipEpoch = localComponent.OwnershipEpoch;
        request.Tick = m_transport.GetClock().GetCurrentTick();
        request.Values.insert({ActorValueInfo::kHealth, cHealth});
        m_transport.Send(request);
        spdlog::info("Local NPC {:X} {}, sending its health {:.1f}", pActor->formID, actorValuesComponent.WasDown ? "went down" : "got up", cHealth);
    }
}

void ActorValueService::RunDeathStateUpdates() noexcept
{
    // Every frame, so copies fall with the hit that killed the actor. Only a change is sent.
    auto localView = m_world.view<FormIdComponent, LocalComponent>();

    for (auto entity : localView)
    {
        const auto& formIdComponent = localView.get<FormIdComponent>(entity);
        Actor* const pActor = Cast<Actor>(TESForm::GetById(formIdComponent.Id));
        if (!pActor)
            continue;

        auto& localComponent = localView.get<LocalComponent>(entity);

        bool isDead = pActor->IsDead();
        if (isDead != localComponent.IsDead)
        {
            localComponent.IsDead = isDead;

            spdlog::info("Sending death state {} for local actor {:X}, server id: {:X}", isDead, pActor->formID, localComponent.Id);

            RequestDeathStateChange requestChange;
            requestChange.Id = localComponent.Id;
            requestChange.OwnershipEpoch = localComponent.OwnershipEpoch;
            requestChange.Tick = m_transport.GetClock().GetCurrentTick();
            requestChange.IsDead = isDead;

            m_transport.Send(requestChange);
        }
    }
}

void ActorValueService::RunActorValuesUpdates() noexcept
{
    static std::chrono::steady_clock::time_point lastSendTimePoint;
    constexpr auto cDelayBetweenUpdates = 1000ms;

    const auto now = std::chrono::steady_clock::now();
    if (now - lastSendTimePoint < cDelayBetweenUpdates)
        return;

    lastSendTimePoint = now;

    BroadcastActorValues();
}

namespace
{
// An NPC's owner has it at this health. Zero health only puts an essential or protected NPC down, and its owner may bring
// it back (a boss's second phase), so its copy isn't dead until the owner's death state says so. Any other NPC dies here
// right away: held alive at zero health, it would kneel or stand instead of falling into its ragdoll.
void ApplyOwnerHealth(World& aWorld, const entt::entity aEntity, Actor* apActor, const float aHealth) noexcept
{
    auto* pRemote = aWorld.try_get<RemoteComponent>(aEntity);
    // Late health for an NPC whose death is still waiting for its body.
    if (pRemote && pRemote->IsDead)
        return;

    if (aHealth > 0.f || apActor->GoesDown())
    {
        apActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, ActorValueInfo::kHealth, aHealth);
        // A body that is still loading goes down once it's there, see CharacterService::RunRemoteUpdates.
        if (!aWorld.any_of<WaitingFor3D>(aEntity))
            RemoteDeathSystem::UpdateDown(apActor, aHealth);
        return;
    }

    if (pRemote)
        pRemote->IsDead = true;

    // A body that isn't loaded yet dies once it is, see CharacterService::RunRemoteUpdates. Zero health now would leave it
    // dead without its physical death, on its feet.
    if (auto* pWaiting = aWorld.try_get<WaitingFor3D>(aEntity))
    {
        pWaiting->SpawnRequest.IsDead = true;
        apActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, ActorValueInfo::kHealth, 1.f);
        return;
    }

    apActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, ActorValueInfo::kHealth, aHealth);
    RemoteDeathSystem::Apply(apActor, true);
}
} // namespace

template <class T> bool ActorValueService::WaitForPlayback(const T& acMessage) const noexcept
{
    const auto entity = Utils::FindEntityByServerId(acMessage.Id);
    // Nothing of an actor that is still loading is shown, and it spawns with the latest state
    if (acMessage.Tick == 0 || !entity || m_world.any_of<WaitingFor3D>(*entity) || !m_world.all_of<RemoteComponent>(*entity))
        return false;

    // From another owner than the one being played back: Apply drops it if it's an old one, and it must not hold up the rest
    if constexpr (requires { acMessage.OwnershipEpoch; })
    {
        if (acMessage.OwnershipEpoch != m_world.get<RemoteComponent>(*entity).OwnershipEpoch)
            return false;
    }

    const auto* pInterpolation = m_world.try_get<InterpolationComponent>(*entity);
    const auto* pPending = m_world.try_get<PendingOwnerUpdatesComponent>(*entity);
    if (!pInterpolation || (pInterpolation->Clock.HasReached(acMessage.Tick) && (!pPending || pPending->Updates.empty())))
        return false;

    m_world.get_or_emplace<PendingOwnerUpdatesComponent>(*entity).Updates.push_back(acMessage);
    return true;
}

void ActorValueService::RunPendingOwnerUpdates() noexcept
{
    // Collected first, applying one can add or remove components
    Vector<PendingOwnerUpdatesComponent::Update> due;

    for (auto entity : m_world.view<PendingOwnerUpdatesComponent>())
    {
        auto& updates = m_world.get<PendingOwnerUpdatesComponent>(entity).Updates;
        const auto* pInterpolation = m_world.try_get<InterpolationComponent>(entity);

        while (!updates.empty())
        {
            const uint64_t cTick = std::visit([](const auto& acUpdate) { return acUpdate.Tick; }, updates.front());
            if (pInterpolation && !m_world.any_of<WaitingFor3D>(entity) && !pInterpolation->Clock.HasReached(cTick))
                break;

            due.push_back(std::move(updates.front()));
            updates.pop_front();
        }
    }

    for (const auto& update : due)
        std::visit([this](const auto& acUpdate) { Apply(acUpdate); }, update);
}

void ActorValueService::OnHealthChangeBroadcast(const NotifyHealthChangeBroadcast& acMessage) const noexcept
{
    if (!WaitForPlayback(acMessage))
        Apply(acMessage);
}

void ActorValueService::OnActorValueChanges(const NotifyActorValueChanges& acMessage) const noexcept
{
    if (!WaitForPlayback(acMessage))
        Apply(acMessage);
}

void ActorValueService::OnActorMaxValueChanges(const NotifyActorMaxValueChanges& acMessage) const noexcept
{
    if (!WaitForPlayback(acMessage))
        Apply(acMessage);
}

void ActorValueService::OnDeathStateChange(const NotifyDeathStateChange& acMessage) const noexcept
{
    if (!WaitForPlayback(acMessage))
        Apply(acMessage);
}

void ActorValueService::Apply(const NotifyHealthChangeBroadcast& acMessage) const noexcept
{
    Actor* pActor = Utils::GetByServerId<Actor>(acMessage.Id);
    if (!pActor)
    {
        spdlog::error("{}: could not find actor server id {:X}", __FUNCTION__, acMessage.Id);
        return;
    }

    DamageDiagnostics::OnHealthBroadcastReceived(acMessage.Id, acMessage.DeltaHealth);

    // A player's health is owned by their own client, hits on it arrive as NotifyPlayerHit. Copies of other players
    // take their owner's health from the actor value sync. A dead body with health can end up back on its feet.
    if (pActor->GetExtension()->IsPlayer() || pActor->IsDead())
        return;

    const float newHealth = pActor->GetActorValue(ActorValueInfo::kHealth) + acMessage.DeltaHealth;
    const auto entity = Utils::FindEntityByServerId(acMessage.Id);
    if (entity && pActor->GetExtension()->IsRemote())
    {
        ApplyOwnerHealth(m_world, *entity, pActor, newHealth);
        return;
    }

    // Another player's hit on an NPC that runs here (heals are only sent by the owner).
    pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, ActorValueInfo::kHealth, newHealth);
    if (pActor->GetActorValue(ActorValueInfo::kHealth) <= 0.f && !pActor->IsDead())
    {
        // A player's hit kills a protected NPC, but the engine only knows the player of this client.
        if (pActor->IsEssential())
            pActor->Kill();
        else
            RemoteDeathSystem::Kill(pActor);
    }

    // TODO(cosideci): find fix for player health sync so this can be used again
    /*
    if (pActor->GetExtension()->IsRemotePlayer())
        World::Get().GetOverlayService().SetPlayerHealthPercentage(pActor->formID);
    */
}

void ActorValueService::Apply(const NotifyActorValueChanges& acMessage) const noexcept
{
    const auto entity = OwnershipSystem::AcceptRemoteUpdate(m_world, acMessage.Id, acMessage.OwnershipEpoch);
    const auto* pFormIdComponent = entity ? m_world.try_get<FormIdComponent>(*entity) : nullptr;
    if (!pFormIdComponent)
        return;

    Actor* const pActor = Cast<Actor>(TESForm::GetById(pFormIdComponent->Id));

    if (!pActor)
        return;

    for (const auto& [key, value] : acMessage.Values)
    {
        // Regen and heals aren't sent as deltas, so a copy's health has to follow its owner's value. That also undoes
        // any drift from hits that the owner never applied. A dead copy keeps its health, or it gets back up.
        if (key == ActorValueInfo::kHealth && pActor->GetExtension()->IsRemote() && (pActor->GetExtension()->IsPlayer() || !pActor->IsDead()))
        {
            if (!pActor->GetExtension()->IsPlayer())
            {
                ApplyOwnerHealth(m_world, *entity, pActor, value);
                continue;
            }

            pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, key, value);
            continue;
        }

        // Syncing dragon souls triggers "Dragon soul collected" event
        if (key == ActorValueInfo::kDragonSouls || key == ActorValueInfo::kHealth)
            continue;

        spdlog::debug("Actor value update, server ID: {:X}, key: {}, value: {}", acMessage.Id, key, value);

        if (key == ActorValueInfo::kStamina || key == ActorValueInfo::kMagicka || key == ActorValueInfo::kHealth)
        {
            pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, key, value);
            continue;
        }
        pActor->SetActorValue(key, value);
    }
}

void ActorValueService::Apply(const NotifyActorMaxValueChanges& acMessage) const noexcept
{
    const auto entity = OwnershipSystem::AcceptRemoteUpdate(m_world, acMessage.Id, acMessage.OwnershipEpoch);
    const auto* pFormIdComponent = entity ? m_world.try_get<FormIdComponent>(*entity) : nullptr;
    if (!pFormIdComponent)
        return;

    Actor* pActor = Cast<Actor>(TESForm::GetById(pFormIdComponent->Id));

    if (!pActor)
        return;

    for (const auto& [key, value] : acMessage.Values)
    {
        if (key == ActorValueInfo::kDragonSouls)
            continue;

        spdlog::debug("Actor max value update, server ID: {:X}, key: {}, value: {}", acMessage.Id, key, value);

        // The maximum carries the current health along with it, but the owner's current health arrived just before this. A
        // boss whose new race has less health would end up with a sliver of it. When the maximum drops, make room first, so
        // the health never touches zero in between.
        const float cHealth = pActor->GetActorValue(ActorValueInfo::kHealth);
        if (key == ActorValueInfo::kHealth && cHealth > 0.f && pActor->GetExtension()->IsRemote() && !pActor->IsDead())
        {
            const float cDrop = pActor->GetActorPermanentValue(key) - value;
            if (cDrop > 0.f)
                pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, key, cHealth + cDrop);
            pActor->ForceActorValue(ActorValueOwner::ForceMode::PERMANENT, key, value);
            pActor->ForceActorValue(ActorValueOwner::ForceMode::DAMAGE, key, cHealth);
            continue;
        }

        pActor->ForceActorValue(ActorValueOwner::ForceMode::PERMANENT, key, value);
    }
}

void ActorValueService::Apply(const NotifyDeathStateChange& acMessage) const noexcept
{
    const auto entity = OwnershipSystem::AcceptRemoteUpdate(m_world, acMessage.Id, acMessage.OwnershipEpoch);
    if (!entity)
        return;

    m_world.get<RemoteComponent>(*entity).IsDead = acMessage.IsDead;
    if (auto* pWaiting = m_world.try_get<WaitingFor3D>(*entity))
        pWaiting->SpawnRequest.IsDead = acMessage.IsDead;

    const auto* pFormId = m_world.try_get<FormIdComponent>(*entity);
    Actor* pActor = pFormId ? Cast<Actor>(TESForm::GetById(pFormId->Id)) : nullptr;
    if (!m_world.any_of<WaitingFor3D>(*entity))
        RemoteDeathSystem::Apply(pActor, acMessage.IsDead);
}

namespace
{
std::optional<uint32_t> ServerIdOfForm(World& aWorld, uint32_t aFormId) noexcept
{
    auto view = aWorld.view<FormIdComponent>();
    const auto it = std::find_if(view.begin(), view.end(), [view, aFormId](entt::entity aEntity) { return view.get<FormIdComponent>(aEntity).Id == aFormId; });
    if (it == view.end())
        return std::nullopt;
    return Utils::GetServerId(*it);
}
} // namespace

void ActorValueService::OnPlayerHit(const PlayerHitEvent& acEvent) const noexcept
{
    if (!m_transport.IsConnected())
        return;

    const auto cHitteeId = ServerIdOfForm(m_world, acEvent.HitteeId);
    if (!cHitteeId)
    {
        spdlog::warn("{}: no server id for hit player {:X}", __FUNCTION__, acEvent.HitteeId);
        return;
    }

    RequestPlayerHit request;
    request.HitteeId = *cHitteeId;
    request.AttackerId = ServerIdOfForm(m_world, acEvent.AttackerId).value_or(0);
    if (acEvent.WeaponId)
        World::Get().GetModSystem().GetServerModId(acEvent.WeaponId, request.WeaponId);
    request.Damage = acEvent.Damage;
    request.Flags = acEvent.Flags;

    m_transport.Send(request);
}

void ActorValueService::OnNotifyPlayerHit(const NotifyPlayerHit& acMessage) const noexcept
{
    Actor* pActor = Utils::GetByServerId<Actor>(acMessage.HitteeId);
    if (!pActor || !pActor->GetExtension()->IsLocalPlayer())
    {
        spdlog::warn("{}: hit for {:X} is not for the local player", __FUNCTION__, acMessage.HitteeId);
        return;
    }

    Actor* pAttacker = acMessage.AttackerId ? Utils::GetByServerId<Actor>(acMessage.AttackerId) : nullptr;
    TESObjectWEAP* pWeapon = nullptr;
    if (const uint32_t cWeaponId = World::Get().GetModSystem().GetGameId(acMessage.WeaponId))
        pWeapon = Cast<TESObjectWEAP>(TESForm::GetById(cWeaponId));

    pActor->ApplyHitFromOwner(pAttacker, pWeapon, acMessage.Damage, acMessage.Flags);
}
