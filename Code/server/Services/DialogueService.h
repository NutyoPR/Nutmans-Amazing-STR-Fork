#pragma once

#include <Events/PacketEvent.h>

struct World;
struct DialogueSnapshotRequest;
struct DialogueVoteRequest;
struct CutsceneStateRequest;

/**
 * @brief Relays the party leader's conversation to the rest of the party, and the members' votes to the leader. Also
 * where the leader's cutscene is, so that the members' games stay in step with it.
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
    void OnDialogueSnapshot(const PacketEvent<DialogueSnapshotRequest>& acMessage) const noexcept;
    void OnDialogueVote(const PacketEvent<DialogueVoteRequest>& acMessage) const noexcept;
    void OnCutsceneState(const PacketEvent<CutsceneStateRequest>& acMessage) const noexcept;

private:
    World& m_world;

    entt::scoped_connection m_dialogueSnapshotConnection;
    entt::scoped_connection m_dialogueVoteConnection;
    entt::scoped_connection m_cutsceneStateConnection;
};
