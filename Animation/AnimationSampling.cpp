#include "AnimationSampling.h"
#include "AnimationResources.h"
#include "RuntimeMath.h"
#include <algorithm>
#include <cmath>
#include <set>
#include <map>
#include <tuple>

namespace GRuntime::AnimationSampling {
namespace {
bool Fail(std::string& error,const char* message){error=message;return false;}
bool ValidPose(const TransformPose& p,Quaternion& rotation) {
    return RuntimeMath::IsFinite(p.Position)&&RuntimeMath::IsFinite(p.Scale)&&p.Rotation.TryNormalize(rotation);
}
}
bool Validate(const SkeletonData& data,std::string& error) {
    if(data.Nodes.empty()||data.Nodes.size()>100000)return Fail(error,"Skeleton node count is invalid");
    std::set<std::string> paths;
    for(std::size_t i=0;i<data.Nodes.size();++i){const auto& n=data.Nodes[i];
        Quaternion rotation;
        if(n.Path.empty()||!paths.insert(n.Path).second||!ValidPose(n.Transform,rotation)||n.Parent < -1 || n.Parent>=std::int64_t(data.Nodes.size()))return Fail(error,"Invalid skeleton node, path or transform");
    }
    // Linear, iterative cycle check; deep imported skeletons never recurse or rescan ancestors.
    std::vector<std::uint8_t> colors(data.Nodes.size(),0);
    for(std::size_t i=0;i<data.Nodes.size();++i){
        auto node=std::int64_t(i);
        while(node>=0&&!colors[node]){colors[node]=1;node=data.Nodes[node].Parent;}
        if(node>=0&&colors[node]==1)return Fail(error,"Skeleton contains a parent cycle");
        node=std::int64_t(i);while(node>=0&&colors[node]==1){colors[node]=2;node=data.Nodes[node].Parent;}
    }
    return true;
}
bool PrepareClip(AnimationClipData& data,std::string& error) {
    if(!std::isfinite(data.Duration)||data.Duration<0||!std::isfinite(data.SampleRate)||data.SampleRate<=0||
       (data.Tracks.empty()&&data.MorphTracks.empty())||data.Tracks.size()>100000||data.MorphTracks.size()>100000||
       data.Tracks.empty()!=data.Frames.empty()||data.Frames.size()>1000001)return Fail(error,"AnimationClip dimensions are invalid");
    if(data.Tracks.empty()&&(!data.SourceAvatar.Guid.empty()||data.SourceAvatar.LocalID||!data.RootMotion.empty()||!data.RootMotionNodePath.empty()))
        return Fail(error,"Morph-only AnimationClip cannot have an Avatar or root motion");
    std::set<std::pair<std::string_view,MorphChannelID>> channels;
    for(const auto& track:data.MorphTracks) {
        if(track.Target.empty()||track.Target.find('\0')!=std::string::npos||!track.Channel||
           !channels.emplace(track.Target,track.Channel).second||!std::isfinite(track.Reference)||
           track.Keys.empty()||track.Keys.size()>1000001)
            return Fail(error,"Invalid or duplicate AnimationClip morph track");
        float last=-1;
        for(const auto& key:track.Keys) {
            if(!std::isfinite(key.Time)||key.Time<0||key.Time<=last||key.Time>data.Duration||
               !std::isfinite(key.Value)||!std::isfinite(key.InSlope)||!std::isfinite(key.OutSlope)||
               key.Interpolation>MorphInterpolation::Hermite)
                return Fail(error,"Invalid or unsorted AnimationClip morph keys");
            last=key.Time;
        }
    }
    // Only this private prepared copy is sorted. Additive layers can then
    // look up sparse reference channels without a nested scan per frame.
    std::sort(data.MorphTracks.begin(),data.MorphTracks.end(),[](const auto& a,const auto& b){
        return std::tie(a.Target,a.Channel)<std::tie(b.Target,b.Channel);
    });
    std::set<std::string> paths;for(const auto& path:data.Tracks)if(path.empty()||!paths.insert(path).second)return Fail(error,"AnimationClip has duplicate or empty track paths");
    float previous=-1;
    for(auto& frame:data.Frames){if(!std::isfinite(frame.Time)||frame.Time<0||frame.Time>data.Duration+1e-4f||frame.Time<=previous||frame.Poses.size()!=data.Tracks.size())return Fail(error,"AnimationClip frame layout or time is invalid");
        for(auto& pose:frame.Poses) {
            Quaternion rotation;
            if(!ValidPose(pose,rotation))return Fail(error,"AnimationClip contains an invalid pose");
            pose.Rotation=rotation;
        }
        previous=frame.Time;
    }
    if(!data.Frames.empty()&&(data.Frames.front().Time!=0||std::fabs(data.Frames.back().Time-data.Duration)>1e-4f))return Fail(error,"AnimationClip samples must include both time endpoints");
    if(!data.RootMotion.empty()) {
        if(data.RootMotion.size()!=data.Frames.size()||!paths.count(data.RootMotionNodePath))return Fail(error,"Root-motion samples require a bound source path and matching frame count");
        for(const auto& motion:data.RootMotion){Quaternion q;if(!RuntimeMath::IsFinite(motion.Translation)||!motion.Rotation.TryNormalize(q))return Fail(error,"Invalid root-motion rigid transform");}
        const auto& first=data.RootMotion.front();
        if(std::fabs(first.Translation.X)>1e-4f||std::fabs(first.Translation.Y)>1e-4f||std::fabs(first.Translation.Z)>1e-4f||std::fabs(first.Rotation.X)>1e-4f||std::fabs(first.Rotation.Y)>1e-4f||std::fabs(first.Rotation.Z)>1e-4f||std::fabs(std::fabs(first.Rotation.W)-1)>1e-4f)return Fail(error,"Root motion must start at identity");
    }else if(!data.RootMotionNodePath.empty())return Fail(error,"Root-motion path without samples");
    if(data.Events.size()>4096)return Fail(error,"AnimationClip has too many events");
    float lastEvent=-1;
    for(const auto& event:data.Events){if(!std::isfinite(event.Time)||event.Time<0||event.Time>data.Duration||event.Time<lastEvent||event.Name.empty()||event.Name.size()>256||event.Name.find('\0')!=std::string::npos||event.Payload.size()>65536)return Fail(error,"Invalid or unsorted animation event");lastEvent=event.Time;}
    return true;
}
double SampleMorph(const MorphTrack& track,double time) {
    const auto upper=std::upper_bound(track.Keys.begin(),track.Keys.end(),time,
        [](double t,const MorphKeyframe& k){return t<k.Time;});
    if(upper==track.Keys.begin())return track.Keys.front().Value;
    const auto& a=*(upper-1);
    if(upper==track.Keys.end()||a.Interpolation==MorphInterpolation::Step)return a.Value;
    const auto& b=*upper;
    const double dt=double(b.Time)-a.Time,t=(time-a.Time)/dt;
    if(a.Interpolation==MorphInterpolation::Linear)return std::lerp(double(a.Value),double(b.Value),t);
    const double u=1-t;
    return (1+2*t)*u*u*a.Value+(1+2*u)*t*t*b.Value+dt*t*u*(u*a.OutSlope-t*b.InSlope);
}
void SampleMorphs(const AnimationClipData& clip,double seconds,bool loop,
                  std::vector<AnimatorMorphContribution>& output,const AnimatorLayer* layer,
                  const AnimationClipData* reference) {
    output.clear();
    if(clip.MorphTracks.empty())return;
    const auto time=loop&&clip.Duration>0?std::fmod(seconds,clip.Duration):std::min(seconds,double(clip.Duration));
    const bool additive=layer&&layer->BlendingMode==AnimatorLayerBlendingMode::Additive;
    output.reserve(clip.MorphTracks.size());
    for(const auto& track:clip.MorphTracks) {
        double value=SampleMorph(track,time);
        const bool relative=track.Relative||additive;
        if(relative) {
            double origin=track.Reference;
            if(additive&&reference) {
                const auto it=std::lower_bound(reference->MorphTracks.begin(),reference->MorphTracks.end(),track,
                    [](const auto& a,const auto& b){return std::tie(a.Target,a.Channel)<std::tie(b.Target,b.Channel);});
                if(it!=reference->MorphTracks.end()&&it->Channel==track.Channel&&it->Target==track.Target)
                    origin=SampleMorph(*it,layer->ReferenceTime);
            }
            value-=origin;
        }
        output.push_back({track.Target,track.Channel,relative?0.:1.,value});
    }
}
void AccumulateMorph(const AnimatorMorphContribution& input,const MorphBinding& route,double alpha,
                     double& baseFactor,double& offset) {
    // Map both sample and reference. Bias cancels for relative tracks.
    const double retain=1-alpha*input.AbsoluteCoverage;
    baseFactor*=retain;
    offset=retain*offset+alpha*(route.Scale*input.Offset+route.Bias*input.AbsoluteCoverage);
}
void BlendMorphs(std::vector<AnimatorMorphContribution>& from,
                 const std::vector<AnimatorMorphContribution>& to,double weight) {
    if(weight<=0||(from.empty()&&to.empty()))return;
    if(weight>=1){from=to;return;}
    // Missing endpoints are identity operations. Offsets are premultiplied,
    // so a branch contributes exactly once even with sparse coverage.
    using Key=std::pair<std::string_view,MorphChannelID>;
    std::map<Key,std::size_t> indices;
    from.reserve(from.size()+to.size());
    for(auto& value:from) {
        indices.emplace(Key{value.Target,value.Channel},indices.size());
        value.AbsoluteCoverage*=1-weight;
        value.Offset*=1-weight;
    }
    for(const auto& value:to) {
        const auto it=indices.find({value.Target,value.Channel});
        if(it==indices.end())from.push_back({value.Target,value.Channel,weight*value.AbsoluteCoverage,weight*value.Offset});
        else {
            auto& dst=from[it->second];
            dst.AbsoluteCoverage+=weight*value.AbsoluteCoverage;
            dst.Offset+=weight*value.Offset;
        }
    }
}
bool Validate(const AnimatorControllerData& input,std::string& error) {
    AnimatorControllerData data=input;
    for(std::size_t index=0;index<input.Layers.size();++index){const auto& layer=input.Layers[index];
        if(layer.SyncedLayerIndex< -1||layer.SyncedLayerIndex>=int(input.Layers.size())||layer.SyncedLayerIndex==int(index))return Fail(error,"Invalid or cyclic synchronized layer");
        if(layer.SyncedLayerIndex<0){if(!layer.MotionOverrides.empty()||layer.SyncedLayerAffectsTiming)return Fail(error,"Only synchronized layers accept motion overrides or timing");continue;}
        if(index==0||input.Layers[layer.SyncedLayerIndex].SyncedLayerIndex>=0||!layer.States.empty()||!layer.Transitions.empty()||layer.DefaultState!=0)return Fail(error,"Synchronized layer must reference an independent state machine and cannot own topology");
        if(layer.SyncedLayerAffectsTiming&&layer.BlendingMode!=AnimatorLayerBlendingMode::Override)return Fail(error,"Additive sync layer cannot affect timing");
        auto& resolved=data.Layers[index];const auto& source=input.Layers[layer.SyncedLayerIndex];resolved.States=source.States;resolved.Transitions=source.Transitions;resolved.DefaultState=source.DefaultState;
        std::set<std::string> overridden;
        for(const auto& motion:layer.MotionOverrides){if(!overridden.insert(motion.State).second)return Fail(error,"Duplicate synchronized motion override");
            bool found=false;for(auto& state:resolved.States)if(state.Name==motion.State){found=true;state.Clip=motion.Clip;state.BlendParameter=motion.BlendParameter;state.Motions=motion.Motions;}
            if(!found)return Fail(error,"Synchronized override points to missing source state");}
    }

    if(data.Layers.empty()||data.Layers.size()>64)return Fail(error,"Controller must contain 1..64 layers");
    std::map<std::string,AnimatorParameterType> parameters;
    for(const auto& p:data.Parameters)if(p.Name.empty()||!parameters.emplace(p.Name,p.Type).second||!std::isfinite(p.DefaultValue)||p.Type>AnimatorParameterType::Trigger || ((p.Type==AnimatorParameterType::Bool||p.Type==AnimatorParameterType::Trigger)&&p.DefaultValue!=0&&p.DefaultValue!=1) || (p.Type==AnimatorParameterType::Int&&std::trunc(p.DefaultValue)!=p.DefaultValue))return Fail(error,"Controller parameter declaration is invalid");
    std::set<std::string> layerNames;
    for(std::size_t index=0;index<data.Layers.size();++index){const auto& layer=data.Layers[index];
        if(layer.Name.empty()||!layerNames.insert(layer.Name).second||layer.States.empty()||layer.States.size()>65536||layer.DefaultState>=layer.States.size()||layer.BlendingMode>AnimatorLayerBlendingMode::Additive||!std::isfinite(layer.DefaultWeight)||layer.DefaultWeight<0||layer.DefaultWeight>1||!std::isfinite(layer.ReferenceTime)||layer.ReferenceTime<0)return Fail(error,"Controller layer declaration is invalid");
        if(index==0&&(layer.BlendingMode!=AnimatorLayerBlendingMode::Override||layer.DefaultWeight!=1||!layer.Mask.Guid.empty()||layer.Mask.LocalID||!layer.ReferenceClip.Guid.empty()||layer.ReferenceClip.LocalID||layer.ReferenceTime!=0))return Fail(error,"Base layer must be unmasked Override with weight 1 and no additive reference");
        if((layer.Mask.Guid.empty())!=(layer.Mask.LocalID==0)||(layer.ReferenceClip.Guid.empty())!=(layer.ReferenceClip.LocalID==0))return Fail(error,"Layer contains an incomplete resource reference");
        if(layer.BlendingMode!=AnimatorLayerBlendingMode::Additive&&(!layer.ReferenceClip.Guid.empty()||layer.ReferenceTime!=0))return Fail(error,"Only Additive layers accept reference poses");
        if(layer.ReferenceClip.Guid.empty()&&layer.ReferenceTime!=0)return Fail(error,"ReferenceTime requires a reference clip");
    std::set<std::string> names;
    for(const auto& s:layer.States){if(s.Name.empty()||!names.insert(s.Name).second||!std::isfinite(s.Speed)||s.Speed<0)return Fail(error,"Controller state is invalid");
        if(s.BlendParameter.empty()){if(s.Clip.Guid.empty()||!s.Clip.LocalID||!s.Motions.empty())return Fail(error,"Clip state must reference one prepared clip");}
        else {const auto parameter=parameters.find(s.BlendParameter);if(parameter==parameters.end()||parameter->second!=AnimatorParameterType::Float||s.Motions.empty())return Fail(error,"1D blend state requires a Float parameter and motions");
            float previous=-INFINITY;for(const auto& motion:s.Motions){if(!std::isfinite(motion.Threshold)||motion.Threshold<=previous||!std::isfinite(motion.Speed)||motion.Speed<=0||motion.Clip.Guid.empty()||!motion.Clip.LocalID)return Fail(error,"1D blend thresholds or clips are invalid");previous=motion.Threshold;}}
    }
    for(const auto& t:layer.Transitions){if(t.From < -1||t.From>=std::int64_t(layer.States.size())||t.To>=layer.States.size()||!std::isfinite(t.Duration)||t.Duration<0||!std::isfinite(t.ExitTime)||t.ExitTime<0||!std::isfinite(t.TargetOffset)||t.TargetOffset<0||(!t.HasExitTime&&t.Conditions.empty()))return Fail(error,"Controller transition declaration is invalid");
        for(const auto& c:t.Conditions)if(!parameters.count(c.Parameter)||c.Compare>AnimatorCompare::IfNot||!std::isfinite(c.Value))return Fail(error,"Controller condition declaration is invalid");
    }
    }return true;
}
namespace {
Quaternion UnitRotation(const Quaternion& q) {
    // Identity rest poses and constant tracks need no rescaling. Keep the
    // original component signs, including negative identity.
    if(q.X==0&&q.Y==0&&q.Z==0&&std::fabs(q.W)==1)return q;
    Quaternion unit;
    q.TryNormalize(unit);
    return unit;
}
TransformPose BlendUnit(const TransformPose& a,const TransformPose& b,Quaternion qa,Quaternion qb,float w) {
    float dot=qa.X*qb.X+qa.Y*qb.Y+qa.Z*qb.Z+qa.W*qb.W;if(dot<0){qb={-qb.X,-qb.Y,-qb.Z,-qb.W};dot=-dot;}
    TransformPose result;
    result.Position=a.Position*(1-w)+b.Position*w;result.Scale=a.Scale*(1-w)+b.Scale*w;
    float left=1-w,right=w;
    if(dot<0.9995f) {
        const float angle=std::acos(std::clamp(dot,-1.f,1.f)),sine=std::sin(angle),inv=1/sine;
        // Reuse sin(angle) at the endpoints, but preserve the rounding of
        // sine * inv and normalization. The next layer may be 180 degrees away.
        if(w==1)right=sine*inv;
        else if(w==0)left=sine*inv;
        else {left=std::sin((1-w)*angle)*inv;right=std::sin(w*angle)*inv;}
    }
    result.Rotation=UnitRotation({qa.X*left+qb.X*right,qa.Y*left+qb.Y*right,qa.Z*left+qb.Z*right,qa.W*left+qb.W*right});
    return result;
}
}
TransformPose Blend(const TransformPose& a,const TransformPose& b,float weight) {
    return BlendUnit(a,b,UnitRotation(a.Rotation),UnitRotation(b.Rotation),std::clamp(weight,0.f,1.f));
}
void BlendContributions(std::vector<TransformPose>& poses,std::vector<float>& coverage,
    const std::vector<TransformPose>& other,const std::vector<float>& otherCoverage,float weight){
    const float blend=std::clamp(weight,0.f,1.f);
    for(std::size_t i=0;i<poses.size();++i){
        const float left=coverage[i]*(1-blend),right=otherCoverage[i]*blend,total=left+right;
        if(total>0)poses[i]=Blend(poses[i],other[i],right/total);
        coverage[i]=total;
    }
}
bool Sample(AnimationResources& resources,const AnimationClipData& clip,const SkeletonData& skeleton,
            double seconds,bool loop,std::vector<TransformPose>& output,std::string& error,std::vector<float>* coverage){
    if(!std::isfinite(seconds))return Fail(error,"Invalid animation sample time");
    if(clip.Frames.empty()) {
        if(!clip.Tracks.empty()||clip.MorphTracks.empty())return Fail(error,"Invalid empty animation clip");
        output.clear();
        for(const auto& node:skeleton.Nodes)output.push_back(node.Transform);
        if(coverage)coverage->assign(output.size(),0);
        return true;
    }
    const auto* nodes=resources.TrackNodes(clip,skeleton,error);
    if(!nodes)return false;
    double time=std::max(0.0,seconds);if(loop&&clip.Duration>0)time=std::fmod(time,clip.Duration);else time=std::min(time,double(clip.Duration));
    auto upper=std::upper_bound(clip.Frames.begin(),clip.Frames.end(),time,[](double value,const AnimationFrame& frame){return value<frame.Time;});
    const AnimationFrame& b=upper==clip.Frames.end()?clip.Frames.back():*upper;
    const AnimationFrame& a=upper==clip.Frames.begin()?b:*(upper-1);
    const float factor=b.Time>a.Time?std::clamp(float((time-a.Time)/(b.Time-a.Time)),0.f,1.f):0.f;
    const auto count=skeleton.Nodes.size();
    output.resize(count);
    if(coverage)coverage->assign(count,0);
    if(nodes->size()!=count)
        for(std::size_t i=0;i<count;++i)output[i]=skeleton.Nodes[i].Transform;
    for(std::size_t i=0;i<nodes->size();++i) {
        const auto node=(*nodes)[i];
        const auto& from=a.Poses[i];
        const auto& to=b.Poses[i];
        output[node]=BlendUnit(from,to,from.Rotation,to.Rotation,factor);
        if(coverage)(*coverage)[node]=1;
    }
    return true;
}
}
