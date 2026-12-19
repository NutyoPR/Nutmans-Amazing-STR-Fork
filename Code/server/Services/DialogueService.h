#pragma once

#include <Events/PacketEvent.h>

struct World;
struct DialogueStateRequest;

/**
 * @brief Relays the party leader's conversation state to the rest of the party.
 *
 * Stateless on purpose: members drop the state themselves when the leader changes, the party ends or they
 * disconnect, so there is nothing to clean up here.
 */
struct DialogueService
{
    DialogueService(World& aWorld, entt::dispatcher& aDispatcher) noexcept;
    ~DialogueService() noexcept = default;

    TP_NOCOPYMOVE(DialogueService);

protected:
    void OnDialogueState(const PacketEvent<DialogueStateRequest>& acMessage) const noexcept;

private:
    World& m_world;

    entt::scoped_connection m_dialogueStateConnection;
};
