#include <TiltedOnlinePCH.h>

#include <Systems/PvpHostilitySystem.h>

#include <World.h>
#include <Components.h>
#include <Actor.h>
#include <PlayerCharacter.h>
#include <Games/ActorExtension.h>
#include <Services/TransportService.h>
#include <Utils.h>
#include <Messages/RequestPvpAggression.h>

#include <algorithm>
#include <atomic>
#include <shared_mutex>
#include <unordered_set>

namespace PvpHostilitySystem
{
namespace
{
// How long two sides stay hostile after the last time one hurt the other.
constexpr float kHostilityDuration = 60.f;
// The other client is told again at most this often while the fight goes on, enough to keep its hostility alive.
constexpr float kAggressionResendDelay = 5.f;

struct Hostility
{
    float TimeLeft = kHostilityDuration;
    float ResendCooldown = 0.f;
};

// Main thread only.
std::unordered_map<uint32_t, Hostility> s_hostilities;

// What AreHostile() reads from the game's threads, published by the main thread.
std::shared_mutex s_publishedLock;
std::atomic<bool> s_anyHostility{false};
uint32_t s_publishedLocalId = 0;
std::unordered_set<uint32_t> s_publishedHostileSides;
// Form id of another player's copy or summon -> that player's id.
std::unordered_map<uint32_t, uint32_t> s_publishedRemoteSides;

// Form ids of the party members' copies, for IsPartyMemberCopy(). Published by the main thread every frame.
std::shared_mutex s_partyLock;
std::unordered_set<uint32_t> s_publishedPartyCopies;

void PublishPartyCopies() noexcept
{
    auto& world = World::Get();
    const auto& cMembers = world.GetPartyService().GetPartyMembers();

    std::unordered_set<uint32_t> partyCopies;
    if (world.GetPartyService().IsInParty())
    {
        auto playerView = world.view<FormIdComponent, PlayerComponent>();
        for (const auto cEntity : playerView)
        {
            if (std::find(cMembers.begin(), cMembers.end(), playerView.get<PlayerComponent>(cEntity).Id) != cMembers.end())
                partyCopies.insert(playerView.get<FormIdComponent>(cEntity).Id);
        }
    }

    {
        std::shared_lock _(s_partyLock);
        if (partyCopies == s_publishedPartyCopies)
            return;
    }
    std::unique_lock _(s_partyLock);
    s_publishedPartyCopies = std::move(partyCopies);
}

bool IsPvpEnabled() noexcept
{
    return World::Get().GetServerSettings().PvpEnabled;
}

uint32_t LocalId() noexcept
{
    return World::Get().GetTransport().GetLocalPlayerId();
}

std::optional<entt::entity> FindEntity(uint32_t aFormId) noexcept
{
    auto view = World::Get().view<FormIdComponent>();
    for (const auto cEntity : view)
    {
        if (view.get<FormIdComponent>(cEntity).Id == aFormId)
            return cEntity;
    }
    return std::nullopt;
}

// Main thread: the side of apActor, if it's a player or a player's summon.
std::optional<uint32_t> GetSide(Actor* apActor) noexcept
{
    if (!apActor)
        return std::nullopt;
    if (apActor == PlayerCharacter::Get())
        return LocalId();

    ActorExtension* pExtension = apActor->GetExtension();
    if (!pExtension)
        return std::nullopt;

    if (pExtension->IsRemote())
    {
        const auto cEntity = FindEntity(apActor->formID);
        if (!cEntity)
            return std::nullopt;
        if (const auto* pPlayer = World::Get().try_get<PlayerComponent>(*cEntity))
            return pPlayer->Id;
        if (const auto* pSummonOwner = World::Get().try_get<SummonOwnerComponent>(*cEntity))
            return pSummonOwner->PlayerId;
        return std::nullopt;
    }

    // Other players' summons are commanded by the local player too, but they're remote, see above.
    if (apActor->IsPlayerSummon())
        return LocalId();

    return std::nullopt;
}

void Publish() noexcept
{
    std::unordered_set<uint32_t> hostileSides;
    std::unordered_map<uint32_t, uint32_t> remoteSides;

    if (!s_hostilities.empty())
    {
        for (const auto& [cPlayerId, _] : s_hostilities)
            hostileSides.insert(cPlayerId);

        auto& world = World::Get();
        auto playerView = world.view<FormIdComponent, PlayerComponent>();
        for (const auto cEntity : playerView)
            remoteSides[playerView.get<FormIdComponent>(cEntity).Id] = playerView.get<PlayerComponent>(cEntity).Id;

        auto summonView = world.view<FormIdComponent, SummonOwnerComponent>();
        for (const auto cEntity : summonView)
            remoteSides[summonView.get<FormIdComponent>(cEntity).Id] = summonView.get<SummonOwnerComponent>(cEntity).PlayerId;
    }

    std::unique_lock _(s_publishedLock);
    s_publishedLocalId = LocalId();
    s_publishedHostileSides = std::move(hostileSides);
    s_publishedRemoteSides = std::move(remoteSides);
    s_anyHostility = !s_publishedHostileSides.empty();
}

// Returns true if the hostility is new.
bool MarkHostile(uint32_t aPlayerId, const char* acpReason) noexcept
{
    if (aPlayerId == 0 || aPlayerId == LocalId())
        return false;

    const bool cIsNew = !s_hostilities.contains(aPlayerId);
    s_hostilities[aPlayerId].TimeLeft = kHostilityDuration;

    if (cIsNew)
    {
        spdlog::info("[PvpHostility] now hostile with player {:X}: {}", aPlayerId, acpReason);
        Publish();
    }
    return cIsNew;
}

void SendAggression(uint32_t aPlayerId, Actor* apHittee) noexcept
{
    auto it = s_hostilities.find(aPlayerId);
    if (it == s_hostilities.end() || it->second.ResendCooldown > 0.f)
        return;

    const auto cEntity = FindEntity(apHittee->formID);
    const auto cServerId = cEntity ? Utils::GetServerId(*cEntity) : std::nullopt;
    if (!cServerId)
        return;

    RequestPvpAggression request;
    request.HitteeId = *cServerId;
    if (World::Get().GetTransport().Send(request))
        it->second.ResendCooldown = kAggressionResendDelay;
}
} // namespace

void OnHit(Actor* apHitter, Actor* apHittee) noexcept
{
    if (!IsPvpEnabled() || !apHitter || !apHittee || apHitter == apHittee)
        return;

    const auto cHitterSide = GetSide(apHitter);
    const auto cHitteeSide = GetSide(apHittee);
    if (!cHitterSide || !cHitteeSide || *cHitterSide == *cHitteeSide)
        return;

    const uint32_t cLocalId = LocalId();
    if (*cHitterSide == cLocalId)
    {
        // The local side hurt another player's side: hostile here, and the other client is told.
        MarkHostile(*cHitteeSide, "the local side hurt theirs");
        SendAggression(*cHitteeSide, apHittee);
    }
    else if (*cHitteeSide == cLocalId)
    {
        MarkHostile(*cHitterSide, "their side hurt the local side");
    }
}

void OnAggressionReceived(uint32_t aPlayerId) noexcept
{
    if (!IsPvpEnabled())
        return;

    MarkHostile(aPlayerId, "their side hurt the local side on their client");
}

void Update(float aDelta) noexcept
{
    PublishPartyCopies();

    if (s_hostilities.empty() && !s_anyHostility)
        return;

    if (!IsPvpEnabled())
        s_hostilities.clear();

    for (auto it = s_hostilities.begin(); it != s_hostilities.end();)
    {
        it->second.TimeLeft -= aDelta;
        it->second.ResendCooldown -= aDelta;
        if (it->second.TimeLeft <= 0.f)
        {
            spdlog::info("[PvpHostility] no longer hostile with player {:X}", it->first);
            it = s_hostilities.erase(it);
        }
        else
            ++it;
    }

    // Every frame: copies and summons of the hostile players come and go.
    Publish();
}

bool AreHostile(Actor* apA, Actor* apB) noexcept
{
    if (!s_anyHostility || !apA || !apB || apA == apB)
        return false;

    std::shared_lock _(s_publishedLock);

    const auto getSide = [](Actor* apActor) -> uint32_t
    {
        if (apActor == PlayerCharacter::Get())
            return s_publishedLocalId;
        if (const auto it = s_publishedRemoteSides.find(apActor->formID); it != s_publishedRemoteSides.end())
            return it->second;
        // Not another player's copy or summon: the local player's summon, or no side. A remote summon without a known
        // owner commands the local player too, but isn't the local player's.
        const ActorExtension* pExtension = apActor->GetExtension();
        if (pExtension && pExtension->IsLocal() && apActor->IsPlayerSummon())
            return s_publishedLocalId;
        return 0;
    };

    const uint32_t cSideA = getSide(apA);
    const uint32_t cSideB = getSide(apB);
    if (cSideA == 0 || cSideB == 0 || cSideA == cSideB)
        return false;

    return (cSideA == s_publishedLocalId && s_publishedHostileSides.contains(cSideB)) || (cSideB == s_publishedLocalId && s_publishedHostileSides.contains(cSideA));
}

bool IsPartyMemberCopy(const Actor* apActor) noexcept
{
    if (!apActor)
        return false;

    std::shared_lock _(s_partyLock);
    return s_publishedPartyCopies.contains(apActor->formID);
}

bool IsHostileWith(uint32_t aPlayerId) noexcept
{
    return s_hostilities.contains(aPlayerId);
}

bool HasAnyHostility() noexcept
{
    return !s_hostilities.empty();
}
} // namespace PvpHostilitySystem
