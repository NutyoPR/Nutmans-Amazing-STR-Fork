#include <Services/DialogueService.h>

#include <Components.h>
#include <GameServer.h>
#include <World.h>

#include <Messages/DialogueSnapshotRequest.h>
#include <Messages/NotifyDialogueSnapshot.h>
#include <Messages/DialogueVoteRequest.h>
#include <Messages/NotifyDialogueVote.h>
#include <Messages/CutsceneStateRequest.h>
#include <Messages/NotifyCutsceneState.h>

DialogueService::DialogueService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
{
    m_dialogueSnapshotConnection = aDispatcher.sink<PacketEvent<DialogueSnapshotRequest>>().connect<&DialogueService::OnDialogueSnapshot>(this);
    m_dialogueVoteConnection = aDispatcher.sink<PacketEvent<DialogueVoteRequest>>().connect<&DialogueService::OnDialogueVote>(this);
    m_cutsceneStateConnection = aDispatcher.sink<PacketEvent<CutsceneStateRequest>>().connect<&DialogueService::OnCutsceneState>(this);
}

void DialogueService::OnDialogueSnapshot(const PacketEvent<DialogueSnapshotRequest>& acMessage) const noexcept
{
    Player* const pPlayer = acMessage.pPlayer;

    // Only the leader drives dialogue. A late report from a former leader is dropped here.
    if (!m_world.GetPartyService().IsPlayerLeader(pPlayer))
    {
        spdlog::debug("Ignored dialogue snapshot from player {:X}, who doesn't lead a party", pPlayer->GetId());
        return;
    }

    NotifyDialogueSnapshot notify{};
    notify.PlayerId = pPlayer->GetId();
    notify.Snapshot = acMessage.Packet.Snapshot;

    GameServer::Get()->SendToParty(notify, pPlayer->GetParty(), pPlayer);
}

void DialogueService::OnDialogueVote(const PacketEvent<DialogueVoteRequest>& acMessage) const noexcept
{
    Player* const pPlayer = acMessage.pPlayer;
    const auto& cPacket = acMessage.Packet;

    if (cPacket.VoteKind >= DialogueVoteRequest::kCount)
        return;

    const auto* pParty = m_world.GetPartyService().GetPlayerParty(pPlayer);
    // The leader counts its own votes locally, so only members' votes travel.
    if (!pParty || pParty->LeaderPlayerId == pPlayer->GetId())
    {
        spdlog::debug("Ignored dialogue vote from player {:X}, who isn't a party member", pPlayer->GetId());
        return;
    }

    const Player* const pLeader = m_world.GetPlayerManager().GetById(pParty->LeaderPlayerId);
    if (!pLeader)
        return;

    NotifyDialogueVote notify{};
    notify.PlayerId = pPlayer->GetId();
    notify.VoteKind = cPacket.VoteKind;
    notify.Seq = cPacket.Seq;
    notify.Value = cPacket.Value;

    GameServer::Get()->Send(pLeader->GetConnectionId(), notify);
}

void DialogueService::OnCutsceneState(const PacketEvent<CutsceneStateRequest>& acMessage) const noexcept
{
    Player* const pPlayer = acMessage.pPlayer;
    const auto& cPacket = acMessage.Packet;

    if (!m_world.GetPartyService().IsPlayerLeader(pPlayer))
    {
        spdlog::debug("Ignored cutscene state from player {:X}, who doesn't lead a party", pPlayer->GetId());
        return;
    }

    NotifyCutsceneState notify{};
    notify.PlayerId = pPlayer->GetId();
    notify.SceneId = cPacket.SceneId;
    notify.Phase = cPacket.Phase;
    notify.CellId = cPacket.CellId;
    notify.WorldSpaceId = cPacket.WorldSpaceId;
    notify.Position = cPacket.Position;

    GameServer::Get()->SendToParty(notify, pPlayer->GetParty(), pPlayer);
}
