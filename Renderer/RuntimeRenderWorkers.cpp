#include "RuntimeRenderWorkers.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <utility>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace GRuntime {
namespace {

unsigned ConfiguredWorkerCount() noexcept {
#if defined(GRUNTIME_SKIN_WORKERS)
    constexpr unsigned count=GRUNTIME_SKIN_WORKERS;
    static_assert(count==0||count==2||count==4);
    return count;
#else
#if defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX)
    if(std::thread::hardware_concurrency()>=8)return 4;
#endif
    return 0;
#endif
}

}

struct RuntimeRenderWorkers::State {
    explicit State(unsigned count):Count(count) {}

    ~State() {
        {
            std::lock_guard lock(Mutex);
            Stopping=true;
        }
        WorkAvailable.notify_all();
        for(auto& thread:Threads)if(thread.joinable())thread.join();
    }

    void Start() {
        for(std::size_t index=0;index<Count;++index)
            Threads[index]=std::thread(&State::Work,this);
    }

    // The caller participates in the same queue as the workers. A worker
    // descheduled before taking a block has no outstanding claim and cannot
    // hold up a completed batch. All claims and retirements are serialized
    // by Mutex; a callback is the only code run with the lock released.
    void Consume(std::unique_lock<std::mutex>& lock) noexcept {
        while(Next<Blocks) {
            const auto index=Next++;
            const auto size=Items/Blocks;
            const auto extra=Items%Blocks;
            const auto begin=index*size+std::min(index,extra);
            const auto end=begin+size+(index<extra?1u:0u);
            const auto task=Task;
            auto* context=Context;
            lock.unlock();
            task(context,begin,end);
            lock.lock();
            if(!--Remaining)WorkFinished.notify_one();
        }
    }

    void Dispatch(std::size_t count,void* context,BlockTask task) noexcept {
        std::unique_lock lock(Mutex);
        Items=count;
        Blocks=Remaining=std::min(count,static_cast<std::size_t>(Count)+1);
        Next=0;
        Context=context;
        Task=task;
        ++Generation;
        WorkAvailable.notify_all();
        Consume(lock);
        WorkFinished.wait(lock,[this] {return Remaining==0;});
        Context=nullptr;
        Task=nullptr;
    }

    void Work() noexcept {
        std::uint64_t seen=0;
        std::unique_lock lock(Mutex);
        for(;;) {
            WorkAvailable.wait(lock,[this,&seen] {return Stopping||seen!=Generation;});
            if(Stopping)return;
            seen=Generation;
            Consume(lock);
        }
    }

    const unsigned Count;
    std::array<std::thread,4> Threads;
    std::mutex Mutex;
    std::condition_variable WorkAvailable,WorkFinished;
    std::uint64_t Generation=0;
    std::size_t Items=0,Blocks=0,Next=0,Remaining=0;
    void* Context=nullptr;
    BlockTask Task=nullptr;
    bool Stopping=false;
};

RuntimeRenderWorkers::RuntimeRenderWorkers() noexcept=default;
RuntimeRenderWorkers::~RuntimeRenderWorkers()=default;

unsigned RuntimeRenderWorkers::WorkerCount() noexcept {
    if(!_Initialized) {
        _Initialized=true;
        const auto count=ConfiguredWorkerCount();
        if(count) {
            try {
                // Own the state before starting any thread so partial startup can join safely.
                auto state=std::make_unique<State>(count);
                state->Start();
                _State=std::move(state);
            } catch(...) {
                // Keep this Runtime on its serial path when a worker cannot start.
            }
        }
    }
    return _State?_State->Count:0;
}

void RuntimeRenderWorkers::RunBlocks(std::size_t count,void* context,BlockTask task) noexcept {
    if(!count)return;
    if(count==1||!WorkerCount()) {
        task(context,0,count);
        return;
    }
    _State->Dispatch(count,context,task);
}

}
