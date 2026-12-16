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
    // Players whose own copy of this runtime NPC is currently matched to it, see CharacterService::AdoptMatchingRuntimeNpc,
    // with the cookie of the assignment request that made the match. An entry lives only as long as that binding: the
    // client releases it (by cookie) when it cancels the request or (by entity) when it unloads its copy, and it goes when
    // the player becomes the owner or leaves. A release naming an older cookie never touches a newer match.
    struct Adoption
    {
        uint32_t PlayerId;
        uint32_t Cookie;
    };
    Vector<Adoption> Adoptions{};

    bool IsAdoptedBy(uint32_t aPlayerId) const noexcept
    {
        return std::any_of(Adoptions.begin(), Adoptions.end(), [aPlayerId](const Adoption& acAdoption) { return acAdoption.PlayerId == aPlayerId; });
    }

    // Returns whether anything was released.
    bool DropAdoption(uint32_t aPlayerId) noexcept
    {
        const auto cBefore = Adoptions.size();
        std::erase_if(Adoptions, [aPlayerId](const Adoption& acAdoption) { return acAdoption.PlayerId == aPlayerId; });
        return Adoptions.size() != cBefore;
    }

    bool DropAdoption(uint32_t aPlayerId, uint32_t aCookie) noexcept
    {
        const auto cBefore = Adoptions.size();
        std::erase_if(Adoptions, [aPlayerId, aCookie](const Adoption& acAdoption) { return acAdoption.PlayerId == aPlayerId && acAdoption.Cookie == aCookie; });
        return Adoptions.size() != cBefore;
    }
};
