#include "RuntimeGpuTiming.h"
#include <iterator>
#include <utility>

namespace GRuntime {
namespace {
using Status=GRHI::GpuTimingStatus;
constexpr auto LastSlot=static_cast<std::uint32_t>(GpuStage::Morph);
static_assert(LastSlot<16);
}

void GpuTimingQueue::Reset(GpuTimingState state) noexcept {
    _Recording={};
    while(_Count)_Pending[--_Count]={};
    _Latest={};
    _Width=_Height=0;
    _State=state;
}

void GpuTimingQueue::Begin(GRHI::ICommandBuffer& command,std::uint64_t id,
                           std::uint32_t width,std::uint32_t height) noexcept {
    if(_State==GpuTimingState::Unsupported)return;
    if(width!=_Width||height!=_Height) {
        Reset();
        _Width=width;_Height=height;
    }
    Collect();
    // Do not retire an outstanding query just to admit a newer submission.
    if(_Count==_Pending.size())return;
    GRHI::IGpuTimingQuery* query=nullptr;
    try {
        const auto status=command.BeginTiming(query);
        if(status==Status::Pending&&query) {
            _Recording.Query.reset(query);
            _Recording.Id=id;
            return;
        }
        Reset(status==Status::Unsupported?GpuTimingState::Unsupported:GpuTimingState::Failed);
    }catch(...) {Reset(GpuTimingState::Failed);}
}

void GpuTimingQueue::Tag(GpuStage stage) noexcept {
    if(!_Recording.Query)return;
    const auto slot=static_cast<std::uint32_t>(stage);
    try {
        if(slot&&slot<=LastSlot&&_Recording.Query->TagActivePass(slot)) {
            ++_Recording.Tags[slot];
            return;
        }
    }catch(...) {}
    Reset(GpuTimingState::Failed);
}

void GpuTimingQueue::Submitted() noexcept {
    if(!_Recording.Query)return;
    _Pending[_Count++]=std::move(_Recording);
    _Recording={};
}

bool GpuTimingQueue::Publish(const Sample& sample,const GRHI::GpuTimingResult& result) noexcept {
    // One logical pass may be split into several native segments. Never
    // publish a partial command or attribute an untagged slot to this view.
    for(std::size_t i=0;i<std::size(result.Segments);++i) {
        const auto expected=i<sample.Tags.size()?sample.Tags[i]:0u;
        if(result.Segments[i]<expected||(!expected&&(result.Segments[i]||result.Nanoseconds[i])))return false;
    }
    const auto pass=[&](GpuStage stage) {
        const auto slot=static_cast<std::uint32_t>(stage);
        return GpuPassTiming{result.Nanoseconds[slot],result.Segments[slot]};
    };
    _Latest={sample.Id,_Width,_Height,pass(GpuStage::DirectionalShadow),pass(GpuStage::SpotShadow),
        pass(GpuStage::DepthPrepass),pass(GpuStage::HiZ),pass(GpuStage::LightCulling),
        pass(GpuStage::Forward),pass(GpuStage::Reflection),pass(GpuStage::Display),pass(GpuStage::Diagnostics),pass(GpuStage::Morph)};
    return true;
}

void GpuTimingQueue::Collect() noexcept {
    // Prefer the newest terminal result. Older queries cannot overwrite it,
    // even if their completion is observed in a different order.
    for(std::size_t n=_Count;n;--n) {
        auto& sample=_Pending[n-1];
        GRHI::GpuTimingResult result{};
        auto status=Status::Failed;
        try {status=sample.Query->Poll(result);}catch(...) {}
        if(status==Status::Pending)continue;
        if(status==Status::Ready&&Publish(sample,result))_State=GpuTimingState::Ready;
        else {
            _State=GpuTimingState::Failed;
            _Latest={};
        }
        for(std::size_t i=n;i<_Count;++i)_Pending[i-n]=std::move(_Pending[i]);
        const auto remaining=_Count-n;
        while(_Count>remaining)_Pending[--_Count]={};
        break;
    }
}

GpuTimingState GpuTimingQueue::Poll(GpuFrameTiming& out) noexcept {
    Collect();
    out=_Latest;
    return _State;
}
}
