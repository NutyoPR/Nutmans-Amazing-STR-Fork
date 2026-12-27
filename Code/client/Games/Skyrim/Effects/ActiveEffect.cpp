#include "ActiveEffect.h"

// The game doesn't delete an active effect that leaves its target right away. 36961 queues the delete as a task that
// a job thread runs later, and sets a flag on the effect so that it's only queued once. That check isn't atomic: two
// threads that let go of the same effect at once both queue it, the first task frees it and the second one crashes on
// the freed effect. This is the same function, with the flag set atomically.

using TQueueDeleteActiveEffect = void(void*, ActiveEffect*);
using TDetachActiveEffect = void(ActiveEffect*);
using TQueueTask = uint32_t(void*, void*);

static TQueueDeleteActiveEffect* RealQueueDeleteActiveEffect = nullptr;
static TDetachActiveEffect* s_detachActiveEffect = nullptr;
static TQueueTask* s_queueTask = nullptr;

namespace
{
constexpr long kQueuedForDelete = 0x40000000;
constexpr uint32_t kDeleteActiveEffectTask = 0x37;
// The size of the task the original builds on its stack, 0x1406595D0 copies it into the queue.
constexpr size_t kPackedTaskSize = 0x80;
} // namespace

// Never calls the original, it only does the same work.
static void HookQueueDeleteActiveEffect(void* apTaskQueue, ActiveEffect* apEffect)
{
    if (!apEffect)
        return;

    const long cPreviousFlags = _InterlockedOr(reinterpret_cast<volatile long*>(&apEffect->uiFlags), kQueuedForDelete);
    // Already queued, by this thread earlier (the original returns here too) or by another one right now.
    if (cPreviousFlags & kQueuedForDelete)
        return;

    alignas(16) uint8_t task[kPackedTaskSize]{};
    *reinterpret_cast<uint32_t*>(task) = kDeleteActiveEffectTask;
    *reinterpret_cast<ActiveEffect**>(task + 8) = apEffect;

    s_detachActiveEffect(apEffect);
    s_queueTask(apTaskQueue, task);
}

static TiltedPhoques::Initializer s_activeEffectHooks(
    []()
    {
        POINTER_SKYRIMSE(TQueueDeleteActiveEffect, s_queueDeleteActiveEffect, 36961);
        POINTER_SKYRIMSE(TDetachActiveEffect, s_detach, 34087);
        POINTER_SKYRIMSE(TQueueTask, s_queue, 36993);

        s_detachActiveEffect = s_detach.Get();
        s_queueTask = s_queue.Get();

        RealQueueDeleteActiveEffect = s_queueDeleteActiveEffect.Get();

        TP_HOOK(&RealQueueDeleteActiveEffect, HookQueueDeleteActiveEffect);
    });
