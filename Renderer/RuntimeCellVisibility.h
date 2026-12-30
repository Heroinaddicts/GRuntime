#pragma once
#include "RuntimeRenderWorkers.h"
#include <algorithm>
#include <atomic>

namespace GRuntime {
// Neighbouring cells often share a visibility result. Contiguous partitions
// can leave one thread processing most of the surviving objects. Let each
// participant claim small runs until all cells have been tested. Completion
// and the lifetime of the snapshot still belong to RunBlocks.
inline void RunCellVisibility(RuntimeRenderWorkers& workers,std::size_t count,void* context,
                              RuntimeRenderWorkers::BlockTask test) noexcept {
    constexpr std::size_t cellsPerRun=16;
    if(!count)return;
    if(count<=cellsPerRun||!workers.WorkerCount()) {
        test(context,0,count);
        return;
    }
    struct Queue {
        std::size_t Count,Runs;
        void* Context;
        RuntimeRenderWorkers::BlockTask Test;
        std::atomic_size_t Next{0};
    } queue{count,1+(count-1)/cellsPerRun,context,test};
    workers.RunBlocks(queue.Runs,&queue,[](void* opaque,std::size_t,std::size_t) noexcept {
        auto& work=*static_cast<Queue*>(opaque);
        for(;;) {
            const auto index=work.Next.fetch_add(1,std::memory_order_relaxed);
            if(index>=work.Runs)break;
            const auto first=index*cellsPerRun;
            work.Test(work.Context,first,index+1==work.Runs?work.Count:first+cellsPerRun);
        }
    });
}
}
