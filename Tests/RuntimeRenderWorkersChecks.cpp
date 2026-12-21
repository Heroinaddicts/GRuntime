#include "../Renderer/RuntimeRenderWorkers.h"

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
    return 0;
}
