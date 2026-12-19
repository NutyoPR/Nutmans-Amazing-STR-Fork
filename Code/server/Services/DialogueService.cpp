#include <Services/DialogueService.h>

#include <Components.h>
#include <GameServer.h>
#include <World.h>

#include <Messages/DialogueStateRequest.h>
#include <Messages/NotifyDialogueState.h>

DialogueService::DialogueService(World& aWorld, entt::dispatcher& aDispatcher) noexcept
    : m_world(aWorld)
{
    m_dialogueStateConnection = aDispatcher.sink<PacketEvent<DialogueStateRequest>>().connect<&DialogueService::OnDialogueState>(this);
}

void DialogueService::OnDialogueState(const PacketEvent<DialogueStateRequest>& acMessage) const noexcept
{
    Player* const pPlayer = acMessage.pPlayer;

    // Only the leader drives dialogue. A late report from a former leader is dropped here.
    if (!m_world.GetPartyService().IsPlayerLeader(pPlayer))
    {
        spdlog::debug("Ignored dialogue state from player {:X}, who doesn't lead a party", pPlayer->GetId());
        return;
    }

    NotifyDialogueState notify{};
    notify.PlayerId = pPlayer->GetId();
    notify.InConversation = acMessage.Packet.InConversation;
    notify.SpeakerId = acMessage.Packet.SpeakerId;

    GameServer::Get()->SendToParty(notify, pPlayer->GetParty(), pPlayer);
}
