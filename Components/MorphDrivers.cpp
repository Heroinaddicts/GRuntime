#include "RendererAppearance.h"
#include "MorphDriverEvaluation.h"
#include "TransformComponent.h"
#include "GameObject.h"
#include "GRuntime.h"

namespace GRuntime {
// Used on an unpublished render transaction candidate. Only an explicit
// replacement resets parameter overrides. A retained set must still fit.
bool RendererAppearance::PrepareDrivers(Runtime& runtime,IScene& scene,const MorphDriverSet* replacement,
                                        std::string& error) {
    if (replacement) {
        if (!ValidateMorphDriverSet(*replacement,error)) return false;
        ClearDrivers();
        if (!replacement->Drivers.empty()) {
            Drivers=std::make_shared<const MorphDriverSet>(*replacement);
            for (const auto& p : Drivers->Parameters) DriverParameters.push_back({p.ID,p.DefaultValue});
        }
    }
    return !Drivers || (CheckDriverChannels(error) && EvaluateDrivers(runtime,scene,error));
}

bool RendererAppearance::EvaluateDrivers(Runtime& runtime,IScene& scene,std::string& error,bool* changed) {
    error.clear();
    if (changed) *changed=false;
    if (!Drivers) return true;
    const IAnimatorComponent* animator=nullptr;
    if (const auto id=Drivers->AnimatorObjectID) {
        auto* node=runtime.Find(id);
        if (runtime.IsInScene(node) && node->GetScene()==&scene)
            animator=node->Object->GetComponent<IAnimatorComponent>();
        if (!animator) {error="Missing or foreign morph driver Animator "+std::to_string(id);return false;}
    }
    // Resolve from the current bindings on each sample. An Animator can rebind
    // to another live node without replacing either component or the mesh.
    const auto bone=[&](const std::string& path)->const TransformComponent* {
        std::uint64_t id=0;
        auto* node=animator && animator->ResolveBone(path,id)?runtime.Find(id):nullptr;
        if (runtime.IsInScene(node) && node->GetScene()==&scene && node->BuiltinTransform)
            return node->BuiltinTransform;
        error="Missing morph driver bone or transform "+path;
        return nullptr;
    };
    const auto read=[&](const MorphDriverInput& input,double& result) {
        switch (input.Source) {
        case MorphDriverSource::Parameter:
            for (const auto& p : DriverParameters) if (p.ID==input.ID) {result=p.Value;return true;}
            error="Missing parameter "+std::to_string(input.ID);
            return false;
        case MorphDriverSource::Channel: {
            const auto* c=Channel(input.ID);
            if (!c) {error="Missing channel "+std::to_string(input.ID);return false;}
            result=AnimatedWeight(*c,Weight(*c,MorphSource::Base));
            return true;
        }
        case MorphDriverSource::JointAngle: {
            const auto* joint=bone(input.Bone);
            if (!joint) return false;
            Quaternion rotation,q;
            if (!joint->GetCurrentLocalRotation(rotation) || !rotation.TryNormalize(q)) {
                error="Invalid local rotation for "+input.Bone;
                return false;
            }
            result=2.0*std::atan2(std::hypot(double(q.X),double(q.Y),double(q.Z)),std::abs(double(q.W)));
            return true;
        }
        case MorphDriverSource::JointDistance: {
            const auto* first=bone(input.Bone);
            if (!first) return false;
            const auto* second=bone(input.OtherBone);
            if (!second) return false;
            const auto a=first->GetWorldMatrix().Translation(), b=second->GetWorldMatrix().Translation();
            result=std::hypot(a.X-b.X,a.Y-b.Y,a.Z-b.Z);
            return true;
        }
        default: error="Invalid input source";return false;
        }
    };
    DriverScratch.clear();
    for (const auto& d : Drivers->Drivers) {
        float output;
        if (!EvaluateMorphDriver(d,read,output,error)) return false;
        DriverScratch.push_back({d.Output,output});
    }
    // Never leak a partial correction set if a later driver fails.
    if (DriverScratch!=DriverCorrections) {
        DriverCorrections.swap(DriverScratch);
        if (changed) *changed=true;
    }
    return true;
}
} // namespace GRuntime
