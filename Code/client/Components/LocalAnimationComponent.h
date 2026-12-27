#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

#include <Structs/ActionEvent.h>

struct LocalAnimationComponent
{
    Vector<ActionEvent> Actions;
    ActionEvent LastProcessedAction;
    // Actions performed since RateStartTick, to log actors that flood their copies
    uint32_t RateCount{0};
    uint64_t RateStartTick{0};

    void Append(const ActionEvent& acEvent) noexcept { Actions.push_back(acEvent); }
};
