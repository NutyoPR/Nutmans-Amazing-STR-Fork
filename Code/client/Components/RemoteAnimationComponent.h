#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

struct RemoteAnimationComponent
{
    List<ActionEvent> TimePoints;
    ActionEvent LastRanAction;
    ActionEvent LastProcessedAction;
    uint32_t ReplayCount;
    bool ResetAnimationGraphForReplay{false};
    // Actions the behavior graph refused since the last log line about it
    uint32_t RefusedCount{0};
    // Local ticks before which the same problem isn't logged again
    uint64_t NextQueueLogTick{0};
    uint64_t NextRefusedLogTick{0};
    uint32_t LastLoggedIdleId{0};
};
