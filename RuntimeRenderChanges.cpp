#include "Scene.h"
#include "Components/AnimatorComponent.h"
#include "Components/ComponentFactory.h"
#include "Components/MeshComponent.h"
#include "Components/RendererCandidate.h"
#include "Components/SkinnedMeshRendererComponent.h"
#include "Renderer/RuntimeRenderResourceCache.h"
#include "Api/RuntimeSurfaceBinding.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <set>

namespace GRuntime {
namespace {
// Provider callbacks may call back into the same scene. Hold the guard over
// snapshot reads as well as geometry loading, including pending ticket work.
struct RenderReadGuard {
    bool& Active;
    explicit RenderReadGuard(bool& active):Active(active) { Active=true; }
    ~RenderReadGuard() { Active=false; }
};
struct Dependency {
    ResourceReference Resource;
    std::uint64_t Revision;
    bool operator==(const Dependency&) const = default;
};
struct ChangeIdentity {
    std::uint64_t Provider=0;
    std::vector<std::uint64_t> Components;
    std::vector<Dependency> Dependencies;
    bool operator==(const ChangeIdentity&) const = default;
};
struct AnimationCandidate {
    AnimatorComponent* Animator=nullptr;
    const AnimatorRenderChange* Edit=nullptr;
    bool Rebind=false;
    std::vector<JointAdjustment> Before;
    std::vector<MorphBinding> PreviousBindings;
    std::span<const MorphBinding> Bindings() const {
        if (Edit && Edit->Bindings) return *Edit->Bindings;
        return Animator->GetMorphBindings();
    }
};
std::uint64_t NextRequest() {
    static std::atomic<std::uint64_t> next=0;
    return ++next;
}
bool Overlaps(const RenderChangeSet& first,const RenderChangeSet& second) {
    for (const auto& part : first.Parts)
        for (const auto& other : second.Parts) if (part.ObjectID==other.ObjectID) return true;
    for (const auto& edit : first.Animators)
        for (const auto& other : second.Animators) if (edit.ObjectID==other.ObjectID) return true;
    return false;
}
}

struct PendingRenderChanges {
    RenderChangeTicket Ticket;
    RenderChangeSet Changes;
    ChangeIdentity Submitted;
    bool Prepared=false,Ready=false;
    ChangeIdentity Identity;
    std::vector<std::shared_ptr<const MeshLayout>> Meshes;
    std::vector<std::shared_ptr<const MaterialLayout>> Materials;
    std::shared_ptr<RenderPreloadQueue::Receipt> Upload;
    std::weak_ptr<RenderResourceCache::UploadLifetime> UploadOwner;
};

class RenderTransaction {
    Scene& World;
    Runtime& Owner;
    const RenderChangeSet& Changes;
    std::vector<RendererCandidate> Parts;
    std::map<std::uint64_t,AnimationCandidate> Animations;
    ChangeIdentity Identity;
    std::vector<RenderPreloadItem> Preload;
    std::unique_ptr<Runtime::DeformationLinks> NewLinks;

    // Inspect the final set of meshes, independent of edit order. Loading and
    // signature checks are needed only on link or geometry changes. A change
    // to a source must include every existing follower in this check.
    bool PrepareLinks(std::string& error) {
        using ID=std::uint64_t;
        std::map<ID,const RendererCandidate*> changed;
        std::set<ID> validate;
        const auto stage=[&]() -> Runtime::DeformationLinks& {
            if (!NewLinks) NewLinks=std::make_unique<Runtime::DeformationLinks>();
            return *NewLinks;
        };
        for (const auto& part:Parts) {
            if (!part.SurfaceChanged && !part.DriversChanged && !part.MeshChanged) continue;
            const auto id=part.Renderer->GetGameObject()->GetInstanceID();
            if (part.DriversChanged && part.Appearance && part.Appearance->Drivers)
                stage().Drivers.emplace(id,part.Appearance->Drivers->AnimatorObjectID);
            if (!part.SurfaceChanged && !part.MeshChanged) continue;
            if (!Owner._Deformations && !part.SurfaceChanged && !part.Renderer->GetSurfaceBinding()) continue;
            changed.emplace(id,&part);
            if (part.Surface)
                stage().Followers[part.Surface->SourceObjectID].insert(id);
            if (part.Surface || (!part.SurfaceChanged && part.Renderer->GetSurfaceBinding())) validate.insert(id);
            if (Owner._Deformations) {
                const auto& index=Owner._Deformations->Followers;
                if (const auto it=index.find(id);it!=index.end()) validate.insert(it->second.begin(),it->second.end());
            }
        }
        if (validate.empty()) return true;

        const auto renderer=[&](ID id) -> IMeshRendererComponent* {
            auto* node=Owner.Find(id);
            if (!Owner.IsInScene(node) || node->SceneOwner!=&World) return nullptr;
            return node->Object->GetComponent<IMeshRendererComponent>();
        };
        const auto surface=[&](ID id,const IMeshRendererComponent& part) {
            const auto it=changed.find(id);
            return it!=changed.end() && it->second->SurfaceChanged ?
                static_cast<const SurfaceBinding*>(it->second->Surface.get()) : part.GetSurfaceBinding();
        };
        struct Input {
            ResourceReference Ref;
            std::uint64_t Revision;
            std::unique_ptr<MeshRenderData> Mesh;
        };
        std::map<ID,Input> inputs;
        auto* provider=Owner.GetResourceProvider();
        const auto describe=[&](ID id,const IMeshRendererComponent& part) -> Input* {
            if (auto it=inputs.find(id);it!=inputs.end()) return &it->second;
            auto* mesh=part.GetGameObject()->GetComponent<IMeshComponent>();
            if (!mesh || !provider) {error="Surface binding requires a mesh resource provider";return nullptr;}
            const auto it=changed.find(id);
            const auto ref=it!=changed.end()?it->second->MeshRef:mesh->GetMesh();
            if (ref.Guid.empty() || IsBuiltinResource(ref)) {error="Surface binding requires explicit mesh data";return nullptr;}
            Identity.Components.push_back(part.GetComponentInstanceID());
            Identity.Components.push_back(mesh->GetComponentInstanceID());
            DependencyFor(ref,RenderPreloadKind::Mesh);
            return &inputs.emplace(id,Input{ref,Identity.Dependencies.back().Revision,{}}).first->second;
        };
        const auto load=[&](Input& input) {
            if (input.Mesh) return true;
            input.Mesh=std::make_unique<MeshRenderData>();
            if (!provider->LoadMesh(input.Ref,*input.Mesh,error)) {
                error="Surface mesh "+input.Ref.Guid+": "+error;return false;
            }
            return true;
        };
        for (const ID id:validate) {
            const auto* target=renderer(id);
            if (!target) {error="Missing surface follower "+std::to_string(id);return false;}
            const auto* binding=surface(id,*target);
            if (!binding) continue; // Explicit detach in this batch.
            const auto sourceID=binding->SourceObjectID;
            const auto* source=renderer(sourceID);
            if (!source || sourceID==id || surface(sourceID,*source)) {
                error="Surface source must be a different, unbound renderer in this scene: "+std::to_string(sourceID);
                return false;
            }
            auto* a=describe(sourceID,*source);
            if (!a) return false;
            auto* b=describe(id,*target);
            if (!b) return false;
            const auto it=changed.find(id);
            const auto* prepared=it==changed.end()?nullptr:it->second->PreparedSurface;
            if (prepared) {
                if (!prepared->Matches(Identity.Provider,a->Ref,a->Revision,b->Ref,b->Revision,binding->Data)) {
                    error="Stale or mismatched prepared surface for follower "+std::to_string(id);return false;
                }
            } else if (!load(*a) || !load(*b) || !ValidateSurfaceBinding(*binding->Data,*a->Mesh,*b->Mesh,error)) {
                error="Surface follower "+std::to_string(id)+": "+error;return false;
            }
        }
        for (const auto& [id,input]:inputs) {
            if (Owner.GetResourceProvider()!=provider || provider->GetResourceRevision(input.Ref)!=input.Revision) {
                error="Surface mesh changed during validation: "+std::to_string(id);return false;
            }
        }
        return true;
    }

    void CommitLinks() {
        auto& current=Owner._Deformations;
        if (!current) {current=std::move(NewLinks);return;}
        // After staging, Surface holds the old binding. Transfer preallocated
        // map/set nodes only after the last fallible pose operation.
        for (const auto& part:Parts) {
            const auto id=part.Renderer->GetGameObject()->GetInstanceID();
            if (part.DriversChanged) current->Drivers.erase(id);
            if (!part.SurfaceChanged || !part.Surface) continue;
            auto it=current->Followers.find(part.Surface->SourceObjectID);
            if (it==current->Followers.end()) continue;
            it->second.erase(id);
            if (it->second.empty()) current->Followers.erase(it);
        }
        if (!NewLinks) return;
        current->Drivers.merge(NewLinks->Drivers);
        current->Followers.merge(NewLinks->Followers);
        for (auto& [id,targets]:NewLinks->Followers) current->Followers.at(id).merge(targets);
    }

    void DependencyFor(const ResourceReference& ref,RenderPreloadKind kind,bool upload=true) {
        if (ref.Guid.empty()) return;
        auto* provider=Owner.GetResourceProvider();
        Identity.Dependencies.push_back({ref,provider && !IsBuiltinResource(ref)?provider->GetResourceRevision(ref):0});
        if (upload) Preload.push_back({kind,ref});
    }
    bool Collect(std::string& error) {
        if (Changes.Parts.empty() && Changes.Animators.empty()) {error="Empty render change set";return false;}
        Identity.Provider=Owner.AppearanceCache().Generation;
        std::set<std::uint64_t> parts;
        Parts.reserve(Changes.Parts.size());
        for (const auto& change : Changes.Parts) {
            if (!parts.insert(change.ObjectID).second) {error="Duplicate part "+std::to_string(change.ObjectID);return false;}
            auto& part=Parts.emplace_back();
            if (!part.Prepare(Owner,World,change,error)) {
                error="Part "+std::to_string(change.ObjectID)+": "+error;return false;
            }
            Identity.Components.push_back(part.Renderer->GetComponentInstanceID());
            Identity.Components.push_back(part.Mesh?part.Mesh->GetComponentInstanceID():0);
            Identity.Components.push_back(part.Skin?part.Skin->GetComponentInstanceID():0);
            if (part.Geometry) DependencyFor(part.MeshRef,RenderPreloadKind::Mesh);
            for (const auto& surface : part.Surfaces) {
                DependencyFor(surface->Resource,RenderPreloadKind::Material);
                DependencyFor(surface->Material.Shader,RenderPreloadKind::Material,false);
            }
            if (part.Appearance) {
                for (const auto& [slot,surface] : part.Appearance->Slots) {
                    DependencyFor(surface->Resource,RenderPreloadKind::Material);
                    DependencyFor(surface->Material.Shader,RenderPreloadKind::Material,false);
                }
                for (const auto& t : part.Appearance->Textures) DependencyFor(t.Resource,RenderPreloadKind::Texture);
            }
            if (part.MeshChanged) {
                const auto found=Owner._AnimatorsByBone.find(change.ObjectID);
                if (found!=Owner._AnimatorsByBone.end()) for (const auto id : found->second) {
                    auto* state=Owner.Find(id);
                    if (!Owner.IsInScene(state)) continue;
                    const auto* animator=state->Object->GetComponent<IAnimatorComponent>();
                    if (!animator) continue;
                    for (const auto& route : animator->GetMorphBindings())
                        if (route.ObjectID==change.ObjectID) {Animations[id].Rebind=true;break;}
                }
            }
        }
        if (!PrepareLinks(error)) return false;
        for (const auto& edit : Changes.Animators) {
            auto& entry=Animations[edit.ObjectID];
            if (entry.Edit || (!edit.Joints && !edit.Bindings)) {error="Duplicate or empty Animator change";return false;}
            entry.Edit=&edit;
            entry.Rebind|=edit.Bindings.has_value();
        }
        std::set<std::uint64_t> jointWriters;
        std::map<std::pair<std::uint64_t,MorphChannelID>,std::uint64_t> channelWriters;
        for (auto& [id,item] : Animations) {
            auto* node=Owner.Find(id);
            item.Animator=Owner.IsInScene(node) && node->GetScene()==&World ?
                dynamic_cast<AnimatorComponent*>(node->Object->GetComponent<IAnimatorComponent>()) : nullptr;
            if (!item.Animator) {error="Missing or foreign Animator "+std::to_string(id);return false;}
            Identity.Components.push_back(item.Animator->GetComponentInstanceID());
            DependencyFor(item.Animator->GetSkeleton(),RenderPreloadKind::Mesh,false);
            if (item.Edit && item.Edit->Joints) {
                for (const auto& edit : *item.Edit->Joints) if (!jointWriters.insert(edit.Bone.ObjectID).second) {
                    error="Conflicting joint writers at "+std::to_string(edit.Bone.ObjectID);return false;
                }
                if (!item.Animator->ValidateJointAdjustments(*item.Edit->Joints)) {
                    error=item.Animator->GetLastError();return false;
                }
                const auto previous=item.Animator->GetJointAdjustments();
                item.Before.assign(previous.begin(),previous.end());
            }
            if (item.Rebind) {
                for (const auto& route : item.Bindings()) if (route.ObjectID) {
                    const auto [it,unique]=channelWriters.emplace(std::make_pair(route.ObjectID,route.OutputChannel),id);
                    if (!unique && it->second!=id) {error="Multiple Animators drive the same morph channel";return false;}
                }
                const auto previous=item.Animator->GetMorphBindings();
                item.PreviousBindings.assign(previous.begin(),previous.end());
            }
        }
        return true;
    }

    // No callbacks or transform writes occur while a candidate layout is
    // visible to the internal binding checks. Revert by swap on any failure.
    struct StagedInputs {
        std::vector<RendererCandidate>& Parts;
        bool Retain=false;
        explicit StagedInputs(std::vector<RendererCandidate>& parts):Parts(parts) {
            for (auto& item : Parts) item.SwapInputs();
        }
        ~StagedInputs() {if (!Retain) for (auto& item : Parts) item.SwapInputs();}
    };
    bool ValidateBindings(std::string& error) {
        for (const auto& [id,item] : Animations) if (item.Rebind && !item.Animator->ValidateMorphBindings(item.Bindings())) {
            error="Animator "+std::to_string(id)+": "+item.Animator->GetLastError();return false;
        }
        return true;
    }
public:
    RenderTransaction(Scene& world,const RenderChangeSet& changes)
        :World(world),Owner(world.State().Owner),Changes(changes) {}
    // Capture only identities and cheap revision counters on submission. No
    // Load*, mesh decoding, shader interaction or callbacks on the caller's stack.
    bool Snapshot(ChangeIdentity& result,std::string& error) {
        error.clear();
        if (!Owner.IsOwnerThread() || Owner.IsShuttingDown() || !Owner.IsInScene(&World.State()) ||
            Owner.IsDispatchingAnimatorOperation()) {
            error="Render change requires a live scene on the owner thread";return false;
        }
        if (Owner._ApplyingRenderChanges) {error="Nested render transaction";return false;}
        RenderReadGuard guard(Owner._ApplyingRenderChanges);
        if (Changes.Parts.empty() && Changes.Animators.empty()) {error="Empty render change set";return false;}
        auto object=[&](std::uint64_t id)->IGameObject* {
            auto* state=Owner.Find(id);
            return Owner.IsInScene(state) && state->GetScene()==&World && state->Object!=&World ? state->Object:nullptr;
        };
        const auto record=[&](const IComponent* c) {
            Identity.Components.push_back(c?c->GetComponentInstanceID():0);
        };
        const auto mark=[&](const ResourceReference& ref) {
            DependencyFor(ref,RenderPreloadKind::Mesh,false);
        };
        const auto textures=[&](const std::vector<MaterialOverride>& values) {
            for (const auto& v:values) if (const auto* ref=std::get_if<ResourceReference>(&v.Value)) mark(*ref);
        };
        Identity.Provider=Owner.AppearanceCache().Generation;
        std::set<std::uint64_t> parts,animators;
        for (const auto& edit:Changes.Parts) {
            auto* part=object(edit.ObjectID);
            auto* renderer=part?part->GetComponent<IMeshRendererComponent>():nullptr;
            if (!renderer || !parts.insert(edit.ObjectID).second) {
                error="Invalid or duplicate render part "+std::to_string(edit.ObjectID);return false;
            }
            auto* mesh=part->GetComponent<IMeshComponent>();
            auto* skin=part->GetComponent<ISkinnedMeshRendererComponent>();
            record(renderer);record(mesh);record(skin);
            if (mesh) mark(mesh->GetMesh());
            if (edit.Mesh) mark(*edit.Mesh);
            for (std::size_t slot=0;slot<renderer->GetMaterialCount();++slot) mark(renderer->GetMaterial(slot));
            if (edit.Materials) for (const auto& ref:*edit.Materials) mark(ref);
            if (edit.Overrides) textures(*edit.Overrides);
            if (edit.Defaults) textures(edit.Defaults->Materials);
            const auto* surface=edit.Surface ? &*edit.Surface : renderer->GetSurfaceBinding();
            if (surface && surface->SourceObjectID) {
                auto* source=object(surface->SourceObjectID);
                auto* geometry=source ? source->GetComponent<IMeshComponent>() : nullptr;
                auto* sourceRenderer=source ? source->GetComponent<IMeshRendererComponent>() : nullptr;
                if (!geometry || !sourceRenderer) {error="Missing surface source";return false;}
                record(geometry);record(sourceRenderer);mark(geometry->GetMesh());
            }
            const auto* drivers=edit.Drivers ? &*edit.Drivers : renderer->GetMorphDrivers();
            if (drivers && drivers->AnimatorObjectID) {
                auto* target=object(drivers->AnimatorObjectID);
                auto* rig=target ? target->GetComponent<IAnimatorComponent>() : nullptr;
                if (!rig) {error="Missing driver Animator";return false;}
                record(rig);mark(rig->GetSkeleton());
            }
            const auto animatorID=edit.AnimatorObjectID.value_or(skin?skin->GetAnimatorObjectID():0);
            if (animatorID) {
                auto* target=object(animatorID);
                auto* animator=target?target->GetComponent<IAnimatorComponent>():nullptr;
                if (!animator) {error="Missing Animator "+std::to_string(animatorID);return false;}
                Identity.Components.push_back(animatorID);
                record(animator);
                mark(animator->GetSkeleton());
            }
        }
        for (const auto& edit:Changes.Animators) {
            auto* target=object(edit.ObjectID);
            auto* animator=target?target->GetComponent<IAnimatorComponent>():nullptr;
            if (!animator || !animators.insert(edit.ObjectID).second || (!edit.Joints && !edit.Bindings)) {
                error="Invalid or duplicate Animator "+std::to_string(edit.ObjectID);return false;
            }
            record(animator);
            mark(animator->GetSkeleton());
            if (edit.Bindings) for (const auto& binding:*edit.Bindings) {
                auto* destination=object(binding.ObjectID);
                if (!destination && !binding.Optional) {
                    error="Missing morph target "+std::to_string(binding.ObjectID);return false;
                }
                record(destination?destination->GetComponent<IMeshRendererComponent>():nullptr);
                if (auto* mesh=destination?destination->GetComponent<IMeshComponent>():nullptr) mark(mesh->GetMesh());
            }
        }
        result=std::move(Identity);
        return true;
    }
    bool Evaluate(PendingRenderChanges* preparing,const ChangeIdentity* expected,std::string& error) {
        if (!Collect(error)) return false;
        error.clear();
        if (expected && *expected!=Identity) {error="StaleHandle: render dependencies or components changed";return false;}
        if (preparing) {
            {
                StagedInputs staging(Parts);
                if (!ValidateBindings(error)) return false;
            }
            preparing->Identity=std::move(Identity);
            for (const auto& part : Parts) {
                if (part.Geometry) preparing->Meshes.push_back(part.Geometry);
                preparing->Materials.insert(preparing->Materials.end(),part.Surfaces.begin(),part.Surfaces.end());
            }
            const auto device=Owner._RenderResourceCaches.find(Owner.GetResourceProvider());
            if (!Preload.empty() && device!=Owner._RenderResourceCaches.end() && device->second->Leases) {
                auto& lifetime=device->second->UploadOwner;
                if (!lifetime) lifetime=std::make_shared<RenderResourceCache::UploadLifetime>();
                preparing->UploadOwner=lifetime;
                preparing->Upload=std::make_shared<RenderPreloadQueue::Receipt>();
                if (!RenderPreloadQueue::Enqueue(device->second->Preloads,Preload,error,preparing->Upload)) return false;
            }
            return true;
        }
        StagedInputs staging(Parts);
        if (!ValidateBindings(error)) return false;
        std::vector<AnimationCandidate*> joints,bindings;
        joints.reserve(Animations.size());
        bindings.reserve(Animations.size());
        for (auto& [id,item] : Animations) {
            if (item.Edit && item.Edit->Joints) {
                if (!item.Animator->ApplyJointAdjustments(*item.Edit->Joints)) {
                    error=item.Animator->GetLastError();break;
                }
                joints.push_back(&item);
            }
            if (item.Rebind) {
                if (!item.Animator->SetMorphBindings(item.Bindings())) {
                    error=item.Animator->GetLastError();break;
                }
                bindings.push_back(&item);
            }
        }
        if (error.empty() && !Animations.empty())
            for (auto& part:Parts) if (!part.RefreshDrivers(Owner,World,error)) {
                if (error.empty()) error="Cannot evaluate drivers for the candidate pose";
                break;
            }
        if (!error.empty()) {
            for (auto* item : joints) item->Animator->ApplyJointAdjustments(item->Before);
            for (auto& part : Parts) part.SwapInputs();
            staging.Retain=true;
            for (auto* item : bindings) item->Animator->SetMorphBindings(item->PreviousBindings);
            return false;
        }
        staging.Retain=true;
        CommitLinks();
        for (auto& part : Parts) part.Publish(Owner);
        for (auto* item : joints) NotifyComponentChanged(item->Animator->GetGameObject(),item->Animator);
        return true;
    }
    bool Run(PendingRenderChanges* preparing,const ChangeIdentity* expected,std::string& error) {
        error.clear();
        if (!Owner.IsOwnerThread() || Owner.IsShuttingDown() || !Owner.IsInScene(&World.State()) ||
            Owner.IsDispatchingAnimatorOperation()) {
            error="Render changes require a live scene on the owner thread";return false;
        }
        if (Owner._ApplyingRenderChanges) {error="Nested render transaction";return false;}
        RenderReadGuard guard(Owner._ApplyingRenderChanges);
        try {return Evaluate(preparing,expected,error);}
        catch (const std::exception& e) {error=e.what();return false;}
    }
};

void Scene::ReportRenderChange(RenderChangeTicket ticket,RenderChangeState status,const std::string& error) {
    auto& owner=State().Owner;
    if (owner._Listeners.empty() || owner.IsShuttingDown()) return;
    try {
        owner._RenderChangeEvents.emplace_back(++owner._EventSequence,RenderChangeEvent{ticket,status,error});
    } catch (...) {} // Notification failure must never roll back a published frame.
}

void Scene::SupersedeRenderChanges(const RenderChangeSet& changes) {
    std::erase_if(_PendingRenderChanges,[&](const auto& prior) {
        if (!Overlaps(changes,prior->Changes)) return false;
        ReportRenderChange(prior->Ticket,RenderChangeState::Superseded);
        return true;
    });
}

bool Scene::ApplyRenderChanges(const RenderChangeSet& changes,std::string& error) {
    if (!State().Owner.IsOwnerThread()) {error="Not on the owner thread";return false;}
    RuntimeOperation operation(State().Owner);
    if (!RenderTransaction(*this,changes).Run(nullptr,nullptr,error)) return false;
    SupersedeRenderChanges(changes);
    return true;
}
bool Scene::PrepareRenderChanges(const RenderChangeSet& changes,RenderChangeTicket& output,std::string& error) {
    if (!State().Owner.IsOwnerThread()) {error="Not on the owner thread";return false;}
    RuntimeOperation operation(State().Owner);
    try {
        auto pending=std::make_shared<PendingRenderChanges>();
        pending->Changes=changes;
        if (!RenderTransaction(*this,changes).Snapshot(pending->Submitted,error)) return false;
        pending->Ticket={GetInstanceID(),NextRequest()};
        _PendingRenderChanges.reserve(_PendingRenderChanges.size()+1);
        SupersedeRenderChanges(changes);
        _PendingRenderChanges.push_back(pending);
        State().Owner._HasRenderPreparation=true;
        output=pending->Ticket;
        ReportRenderChange(output,RenderChangeState::Pending);
        return true;
    } catch (const std::exception& e) {error=e.what();return false;}
}

// Loading is deferred to the owner boundary. Once the CPU validation passes,
// GPU resource preparation runs on a drawable frame, shared across viewports.
// Poll only live tickets. The publication path revalidates the same revisions.
void Scene::ProgressRenderChanges() {
    if (!State().Owner.IsInScene(&State())) return;
    std::erase_if(_PendingRenderChanges,[&](const auto& pending) {
        std::string error;
        try {
            if (!pending->Prepared) {
                ChangeIdentity current;
                if (!RenderTransaction(*this,pending->Changes).Snapshot(current,error) || current!=pending->Submitted) {
                    if (error.empty()) error="StaleHandle: render inputs changed before preparation";
                } else if (!RenderTransaction(*this,pending->Changes).Run(pending.get(),nullptr,error)) {
                    if (error.empty()) error="Render preparation failed";
                } else pending->Prepared=true;
            }
            if (error.empty()) {
                if (pending->Ready) return false;
                if (const auto& receipt=pending->Upload) {
                    if (!receipt->Closed) {State().Owner._HasRenderPreparation=true;return false;}
                    if (pending->UploadOwner.expired()) error="StaleHandle: prepared GPU cache was released";
                    else error=receipt->Failure;
                    if (error.empty() && !receipt->Pending.empty()) error="GPU preparation cancelled";
                }
                if (error.empty()) {
                    pending->Ready=true;
                    ReportRenderChange(pending->Ticket,RenderChangeState::Ready);
                    return false;
                }
            }
        } catch (const std::exception& e) {error=e.what();}
        ReportRenderChange(pending->Ticket,RenderChangeState::Failed,error);
        return true;
    });
}

bool Scene::CancelRenderChanges(RenderChangeTicket ticket) {
    if (!State().Owner.IsOwnerThread() || State().Owner._ApplyingRenderChanges) return false;
    if (!std::erase_if(_PendingRenderChanges,[&](const auto& pending){return pending->Ticket==ticket;})) return false;
    ReportRenderChange(ticket,RenderChangeState::Cancelled);
    return true;
}
bool Scene::CommitRenderChanges(RenderChangeTicket ticket,std::string& error) {
    if (!State().Owner.IsOwnerThread()) {error="Not on the owner thread";return false;}
    if (State().Owner._ApplyingRenderChanges) {error="Nested render transaction";return false;}
    RuntimeOperation operation(State().Owner);
    const auto it=std::find_if(_PendingRenderChanges.begin(),_PendingRenderChanges.end(),
        [&](const auto& pending){return pending->Ticket==ticket;});
    if (it==_PendingRenderChanges.end()) {error="StaleHandle: unknown or superseded render request";return false;}
    const auto pending=*it;
    if (!pending->Ready) {error="Pending: render changes are not ready";return false;}
    _PendingRenderChanges.erase(it);
    try {
        ChangeIdentity current;
        if (pending->Upload && pending->UploadOwner.expired()) {
            error="StaleHandle: prepared GPU cache was released before commit";
        } else if (!RenderTransaction(*this,pending->Changes).Snapshot(current,error) || current!=pending->Submitted) {
            if (error.empty()) error="StaleHandle: render inputs changed before commit";
        } else if (RenderTransaction(*this,pending->Changes).Run(nullptr,&pending->Identity,error)) {
            ReportRenderChange(ticket,RenderChangeState::Committed);
            return true;
        }
    } catch (const std::exception& e) {error=e.what();}
    ReportRenderChange(ticket,RenderChangeState::Failed,error);
    return false;
}
}
