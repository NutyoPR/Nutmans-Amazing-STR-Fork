#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

#include <Messages/NotifyActorMaxValueChanges.h>
#include <Messages/NotifyActorValueChanges.h>
#include <Messages/NotifyDeathStateChange.h>
#include <Messages/NotifyHealthChangeBroadcast.h>

#include <variant>

/**
 * @brief Health, actor values and deaths of a remote actor that its playback hasn't reached yet, oldest first.
 *
 * A copy's movement and animations are shown a little late, see PlaybackClock. Applied on arrival, a death would show before
 * the hit that caused it. Goes away with the owner it came from: the next one starts from the server's state, which already
 * includes everything in here.
 */
struct PendingOwnerUpdatesComponent
{
    using Update = std::variant<NotifyActorValueChanges, NotifyActorMaxValueChanges, NotifyHealthChangeBroadcast, NotifyDeathStateChange>;

    List<Update> Updates;
};
