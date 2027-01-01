#pragma once
#include "Api/RuntimeRenderApi.h"
#include "GRHIApi.h"
#include <array>
#include <memory>

namespace GRuntime {
// GRHI owns the meaning of a native segment. These slot names are Runtime-only.
enum class GpuStage : std::uint32_t {
    DirectionalShadow=1, SpotShadow, DepthPrepass, HiZ, LightCulling,
    Forward, Reflection, Display, Diagnostics, Morph
};

// Created only for an explicitly enabled viewport. No renderer, command or
// pass pointers survive a submission. Query handles are released on this thread.
class GpuTimingQueue {
    struct Sample {
        std::unique_ptr<GRHI::IGpuTimingQuery> Query;
        std::uint64_t Id=0;
        std::array<std::uint32_t,static_cast<std::size_t>(GpuStage::Morph)+1> Tags{};
    };
    std::array<Sample,4> _Pending;
    std::size_t _Count=0;
    Sample _Recording;
    GpuTimingState _State=GpuTimingState::Pending;
    GpuFrameTiming _Latest{};
    std::uint32_t _Width=0,_Height=0;

    bool Publish(const Sample&,const GRHI::GpuTimingResult&) noexcept;
    void Collect() noexcept;
public:
    void Reset(GpuTimingState state=GpuTimingState::Pending) noexcept;
    void Begin(GRHI::ICommandBuffer&,std::uint64_t id,std::uint32_t width,std::uint32_t height) noexcept;
    void Tag(GpuStage stage) noexcept;
    void Submitted() noexcept;
    GpuTimingState Poll(GpuFrameTiming&) noexcept;
};

// Outlives CommandScope. In particular a mandatory surface release Submit
// during error cleanup never publishes the incomplete frame.
class GpuTimingFrame {
    GpuTimingQueue* _Queue;
public:
    explicit GpuTimingFrame(GpuTimingQueue* queue) noexcept:_Queue(queue) {}
    GpuTimingFrame(const GpuTimingFrame&)=delete;
    GpuTimingFrame& operator=(const GpuTimingFrame&)=delete;
    ~GpuTimingFrame() {if(_Queue)_Queue->Reset(GpuTimingState::Failed);}
    void Skip() noexcept {_Queue=nullptr;}
    void Submitted() noexcept {if(_Queue)_Queue->Submitted();_Queue=nullptr;}
};
}
