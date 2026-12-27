#include <TiltedOnlinePCH.h>

#include <Services/RunnerService.h>

#include <Events/UpdateEvent.h>

RunnerService::RunnerService(entt::dispatcher& aDispatcher) noexcept
    : m_dispatcher(aDispatcher)
{
}

void RunnerService::Queue(std::function<void()> aFunctor) noexcept
{
    std::scoped_lock _{m_lock};
    m_tasks.push_back(std::move(aFunctor));
}

void RunnerService::OnUpdate(const UpdateEvent& acUpdateEvent) noexcept
{
    // The tasks run without the lock: they call into the game, whose hooks queue more on this same thread. An NPC that
    // starts talking from a task does.
    Vector<std::function<void()>> tasks;
    {
        std::scoped_lock _{m_lock};
        tasks.swap(m_tasks);
    }

    for (auto& task : tasks)
        task();
}
