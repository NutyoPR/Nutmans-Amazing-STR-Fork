#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

#include <Structs/ActorValues.h>

struct ActorValuesComponent
{
    ActorValues CurrentActorValues{};
    // Whether the NPC was down (essential or protected, at zero health) when its health was last sent for that.
    bool WasDown{false};
};
