#pragma once

/**
 * @brief Dispatched when a script changed an actor's outfit (Actor.SetOutfit).
 */
struct OutfitChangeEvent
{
    explicit OutfitChangeEvent(const uint32_t aFormId)
        : FormId(aFormId)
    {
    }

    uint32_t FormId{};
};
