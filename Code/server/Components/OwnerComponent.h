#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

struct Player;
struct OwnerComponent
{
    OwnerComponent(Player* apPlayer, uint32_t aOwnershipEpoch = 1)
        : pOwner(apPlayer)
        , OwnershipEpoch(aOwnershipEpoch)
    {
    }

    Player* GetOwner() const { return reinterpret_cast<Player*>(pOwner); }

    void SetOwner(Player* apPlayer) { pOwner = apPlayer; }

    bool IsCurrentOwner(const Player* apPlayer, uint32_t aOwnershipEpoch) const noexcept
    {
        return apPlayer && GetOwner() == apPlayer && aOwnershipEpoch != 0 && OwnershipEpoch == aOwnershipEpoch;
    }

    Player* pOwner;
    uint32_t OwnershipEpoch;
    Vector<const Player*> InvalidOwners{};
    // Players whose own copy of this runtime NPC is currently matched to it, see CharacterService::AdoptMatchingRuntimeNpc.
    // An entry lives only as long as that binding: the client drops it when it cancels the request or unloads its copy,
    // and it goes when the player becomes the owner or leaves.
    Vector<uint32_t> AdoptedByPlayerIds{};

    void DropAdoption(uint32_t aPlayerId) noexcept
    {
        AdoptedByPlayerIds.erase(std::remove(AdoptedByPlayerIds.begin(), AdoptedByPlayerIds.end(), aPlayerId), AdoptedByPlayerIds.end());
    }
};
