#include <Services/PartyDialogueService.h>

#include <Services/PartyService.h>
#include <Services/TransportService.h>

#include <Events/UpdateEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/PartyLeftEvent.h>

#include <Messages/NotifyDialogueSnapshot.h>
#include <Messages/NotifyDialogueVote.h>

#include <World.h>

using namespace PartyDialogue;

namespace
{
// How often the profile line is logged, when there was anything to profile.
constexpr double kProfileInterval = 60.0;

uint64_t Average(const uint64_t acTotal, const uint64_t acCount) noexcept
{
    return acCount ? acTotal / acCount : 0;
}
} // namespace

PartyDialogueService::PartyDialogueService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
    , m_context{aWorld, aTransport}
    , m_leader(m_context)
    , m_member(m_context)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&PartyDialogueService::OnUpdate>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&PartyDialogueService::OnDisconnected>(this);
    m_partyLeftConnection = aDispatcher.sink<PartyLeftEvent>().connect<&PartyDialogueService::OnPartyLeft>(this);
    m_snapshotConnection = aDispatcher.sink<NotifyDialogueSnapshot>().connect<&PartyDialogueService::OnNotifyDialogueSnapshot>(this);
    m_voteConnection = aDispatcher.sink<NotifyDialogueVote>().connect<&PartyDialogueService::OnNotifyDialogueVote>(this);
}

void PartyDialogueService::OnDialogueMenuCall(const char* apMethod, const GFxValue* apArgs, const uint32_t aCount) noexcept
{
    // Each side ignores it unless it's the player's.
    m_leader.OnMovieCall(apMethod, apArgs, aCount);
    m_member.OnMovieCall(apMethod);
}

void PartyDialogueService::OnUpdate(const UpdateEvent& acEvent) noexcept
{
    const Clock::time_point cStart = Clock::now();

    const auto& partyService = m_world.GetPartyService();
    const bool cInParty = m_transport.IsOnline() && partyService.IsInParty();
    const Role cRole = !cInParty ? Role::kNone : partyService.IsLeader() ? Role::kLeader : Role::kMember;
    const uint32_t cLeaderId = cInParty ? partyService.GetLeaderPlayerId() : 0;

    if (cRole != m_role || cLeaderId != m_leaderId)
        SetRole(cRole, cLeaderId);

    m_member.TrackMenu();

    switch (cRole)
    {
    case Role::kLeader: m_leader.Update(acEvent.Delta); break;
    case Role::kMember: m_member.Update(acEvent.Delta); break;
    default: break;
    }

    if (cRole != Role::kNone)
    {
        const uint64_t cUs = ElapsedUs(cStart);
        std::scoped_lock lock(m_context.Mutex);
        Stats& stats = m_context.Counters;
        ++stats.Updates;
        stats.UpdateTotalUs += cUs;
        stats.UpdateMaxUs = std::max(stats.UpdateMaxUs, cUs);
    }

    m_profileCooldown -= acEvent.Delta;
    if (m_profileCooldown <= 0.0)
    {
        m_profileCooldown = kProfileInterval;
        LogProfile();
    }
}

void PartyDialogueService::OnNotifyDialogueSnapshot(const NotifyDialogueSnapshot& acMessage) noexcept
{
    const auto& partyService = m_world.GetPartyService();
    if (!partyService.IsInParty() || partyService.IsLeader() || acMessage.PlayerId != partyService.GetLeaderPlayerId())
        return;

    // It can arrive before OnUpdate has seen this leader, whose first update would then reset it.
    if (m_role != Role::kMember || m_leaderId != acMessage.PlayerId)
        SetRole(Role::kMember, acMessage.PlayerId);

    m_member.OnSnapshot(acMessage);
}

void PartyDialogueService::OnNotifyDialogueVote(const NotifyDialogueVote& acMessage) noexcept
{
    m_leader.OnVote(acMessage);
}

void PartyDialogueService::OnDisconnected(const DisconnectedEvent& acEvent) noexcept
{
    SetRole(Role::kNone, 0);
}

void PartyDialogueService::OnPartyLeft(const PartyLeftEvent& acEvent) noexcept
{
    SetRole(Role::kNone, 0);
}

void PartyDialogueService::SetRole(const Role aRole, const uint32_t aLeaderId) noexcept
{
    m_role = aRole;
    m_leaderId = aLeaderId;
    m_leader.Reset(aRole == Role::kLeader);
    m_member.Reset(aRole == Role::kMember);
    spdlog::info("[PartyDialogue] Role changed to {} (leader {})", GetRoleName(), aLeaderId);
}

PartyDialogueService::Stats PartyDialogueService::GetStats() const noexcept
{
    std::scoped_lock lock(m_context.Mutex);
    return m_context.Counters;
}

DialogueSnapshot PartyDialogueService::GetSnapshot() const noexcept
{
    return m_role == Role::kLeader ? m_leader.GetSnapshot() : m_member.GetSnapshot();
}

const char* PartyDialogueService::GetRoleName() const noexcept
{
    switch (m_role)
    {
    case Role::kLeader: return "leader";
    case Role::kMember: return "member";
    default: return "none";
    }
}

void PartyDialogueService::LogState() const noexcept
{
    const DialogueSnapshot cSnapshot = GetSnapshot();

    spdlog::info("[PartyDialogue] State: role {}, leader {}", GetRoleName(), m_leaderId);
    spdlog::info(
        "[PartyDialogue] Snapshot: {}, speaker {:X} \"{}\", turn {}, line {} \"{}\", voice ready {}, list shown {}, selected {}",
        cSnapshot.InConversation ? "talking" : "not talking", cSnapshot.SpeakerId, cSnapshot.SpeakerName, cSnapshot.TurnSeq, cSnapshot.LineSeq, cSnapshot.Line,
        cSnapshot.VoiceReady, cSnapshot.ListShown, cSnapshot.SelectedIndex);
    spdlog::info("[PartyDialogue] Players [{}], voted [{}], skip [{}]", JoinIds(cSnapshot.Participants), JoinIds(cSnapshot.TopicVoters), JoinIds(cSnapshot.SkipVoters));
    for (const auto& cTopic : cSnapshot.Topics)
        spdlog::info(
            "[PartyDialogue]   topic {}: \"{}\" voters [{}], on it [{}]{}", cTopic.Index, cTopic.Text, JoinIds(cTopic.Voters), JoinIds(cTopic.Hovering),
            cTopic.IsNew ? ", new" : "");
    m_leader.LogState();
    m_member.LogState();
}

void PartyDialogueService::LogProfile() noexcept
{
    Stats now;
    Stats start;
    {
        std::scoped_lock lock(m_context.Mutex);
        now = m_context.Counters;
        start = std::exchange(m_profileWindowStart, m_context.Counters);
    }

    const uint64_t cHooks = now.HookCalls - start.HookCalls;
    const uint64_t cSent = now.SnapshotsSent - start.SnapshotsSent;
    const uint64_t cReceived = now.SnapshotsReceived - start.SnapshotsReceived;
    const uint64_t cVotes = now.VotesSent - start.VotesSent + now.VotesReceived - start.VotesReceived;
    if (cHooks == 0 && cSent == 0 && cReceived == 0 && cVotes == 0)
        return;

    const uint64_t cUpdates = now.Updates - start.Updates;
    spdlog::info(
        "[PartyDialogue] Profile ({}): update avg {} us (max {} us overall); hooks {} calls, avg {} us (max {} us overall); snapshots {} sent, avg {} bytes (max {}), {} received; "
        "votes {} sent, {} received ({} stale); vote ack last {} ms, max {} ms; {} speech checks averaged; {} movie calls into the party menu",
        GetRoleName(), Average(now.UpdateTotalUs - start.UpdateTotalUs, cUpdates), now.UpdateMaxUs, cHooks, Average(now.HookTotalUs - start.HookTotalUs, cHooks), now.HookMaxUs,
        cSent, Average(now.SnapshotBytesTotal - start.SnapshotBytesTotal, cSent), now.SnapshotBytesMax, cReceived, now.VotesSent - start.VotesSent,
        now.VotesReceived - start.VotesReceived, now.StaleVotes - start.StaleVotes, now.VoteAckLastMs, now.VoteAckMaxMs, now.SpeechChecksAveraged - start.SpeechChecksAveraged,
        now.MirrorInvokes - start.MirrorInvokes);
}
