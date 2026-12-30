#include "../Renderer/RuntimeRenderWorkers.h"
#include "../Renderer/RuntimeCellVisibility.h"

#include <array>
#include <atomic>
#include <thread>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

int main() {
    using namespace GRuntime;
#if defined(GRUNTIME_SKIN_WORKERS)
    constexpr unsigned expected = GRUNTIME_SKIN_WORKERS;
#elif defined(_WIN32) || (defined(__APPLE__) && TARGET_OS_OSX)
    const unsigned expected = std::thread::hardware_concurrency() >= 8 ? 4u : 0u;
#else
    constexpr unsigned expected = 0;
#endif
    RuntimeRenderWorkers workers;
    if (workers.WorkerCount() != expected) return 1;
    using Visits = std::array<std::atomic<unsigned>, 73>;
    for (std::size_t n = 0; n <= 73; ++n) {
        Visits visits{};
        workers.RunBlocks(n, &visits, [](void* data, std::size_t begin, std::size_t end) noexcept {
            for (auto index = begin; index < end; ++index)
                ++(*static_cast<Visits*>(data))[index];
        });
        for (std::size_t index = 0; index < visits.size(); ++index)
            if (visits[index] != (index < n ? 1u : 0u)) return 2;
    }
    // A late worker may observe a subsequent generation immediately. Vary
    // both the number of blocks and the context on every submission. Keep
    // all the contexts alive so a late or duplicated write is observable.
    constexpr std::size_t rounds=2048;
    auto work = std::make_unique<Visits[]>(rounds);
    for (std::size_t r = 0; r < rounds; ++r) {
        workers.RunBlocks((r*31)%74,&work[r],[](void* data,std::size_t begin,std::size_t end) noexcept {
            auto& visits=*static_cast<Visits*>(data);
            if (begin%3==1) std::this_thread::yield();
            for (auto i=begin;i<end;++i) ++visits[i];
        });
        const auto n=(r*31)%74;
        for (std::size_t i=0;i<work[r].size();++i)
            if (work[r][i]!=(i<n?1u:0u)) return 3;
    }
    for (std::size_t r=0;r<rounds;++r) {
        const auto n=(r*31)%74;
        for (std::size_t i=0;i<work[r].size();++i)
            if (work[r][i]!=(i<n?1u:0u)) return 4;
    }
    // Reuse the same queue owner with empty, partial and unequal cell runs.
    // Delayed consumers must not leave holes, duplicate work or outlive the join.
    using CellVisits=std::array<std::atomic<unsigned>,789>;
    auto cells=std::make_unique<CellVisits[]>(128);
    for(std::size_t r=0;r<128;++r) {
        const auto count=(r*173)%790;
        RunCellVisibility(workers,count,&cells[r],[](void* data,std::size_t first,std::size_t end) noexcept {
            if(first%3==1)std::this_thread::yield();
            for(auto i=first;i<end;++i)++(*static_cast<CellVisits*>(data))[i];
        });
    }
    for(std::size_t r=0;r<128;++r)
        for(std::size_t i=0;i<cells[r].size();++i)
            if(cells[r][i]!=(i<(r*173)%790?1u:0u))return 5;
    return 0;
}
