#pragma once

#ifndef TP_INTERNAL_COMPONENTS_GUARD
#error Include Components.h instead
#endif

// A local actor whose outfit a script changed: its whole inventory goes to the server once the new outfit is worn.
struct PendingOutfitSnapshotComponent
{
    double Age = 0.0;
};
