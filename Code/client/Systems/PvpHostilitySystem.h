#pragma once

struct Actor;

/**
 * @brief Who the local player is fighting in PvP.
 *
 * Players are all in the player faction, so the game never sees one as hostile to another: summons don't attack,
 * runes don't go off, mods like Precision skip their hits. With PvP on, a player and their summons form a side. When
 * the local side hurts another player's side, or is hurt by it, the two sides are hostile on this client
 * (Actor::IsHostileToActor answers true between them) until neither has hurt the other for kHostilityDuration. The
 * other client learns it through RequestPvpAggression. A third player who hurt neither side stays neutral to both.
 *
 * A side is a player id. The local player and its summons are the local player's id, another player's copy has its
 * PlayerComponent, another player's summon its SummonOwnerComponent.
 */
namespace PvpHostilitySystem
{
// A HitEvent: apHitter hurt apHittee on this client. Main thread.
void OnHit(Actor* apHitter, Actor* apHittee) noexcept;
// Another player's side hurt the local side, see RequestPvpAggression. Main thread.
void OnAggressionReceived(uint32_t aPlayerId) noexcept;
// Ends hostilities that timed out and refreshes the sides of other players' actors. Main thread, every frame.
void Update(float aDelta) noexcept;
// Whether the sides of the two actors are hostile to each other. Any thread, it's called from the game's AI.
bool AreHostile(Actor* apA, Actor* apB) noexcept;
// Whether apActor is the copy of a player in the local player's party. Any thread, the detection worker reads it.
bool IsPartyMemberCopy(const Actor* apActor) noexcept;
// The remote players the local player is hostile with. Main thread.
bool IsHostileWith(uint32_t aPlayerId) noexcept;
// Whether the local player is hostile with anyone. Main thread.
bool HasAnyHostility() noexcept;
} // namespace PvpHostilitySystem
