#include "TransformComponent.h"
#include "ComponentFactory.h"
#include "RuntimeMath.h"
#include "GameObject.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <optional>
#include <vector>

namespace {
bool UnitRotation(GRuntime::Quaternion value,GRuntime::Quaternion& unit) {
    const double squared=double(value.X)*value.X+double(value.Y)*value.Y+double(value.Z)*value.Z+double(value.W)*value.W;
    // Float单位四元数本身有舍入误差。保留此范围内的分量，使getter值写回/撤销恢复精确幂等。
    if(std::isfinite(squared) && std::fabs(squared-1.0)<=8.0*std::numeric_limits<float>::epsilon()) unit=value;
    else if(!value.TryNormalize(unit)) return false;
    // q/-q规范为同一表示，包括W==0的180度旋转。
    if(unit.W<0 || (unit.W==0 && (unit.Z<0 || (unit.Z==0 && (unit.Y<0 || (unit.Y==0 && unit.X<0))))))
        unit={-unit.X,-unit.Y,-unit.Z,-unit.W};
    return true;
}
}

namespace GRuntime {
TransformComponent::TransformComponent(IGameObject* owner)
    : BuiltinComponent<ITransformComponent>(owner, TypeName) {
    if(auto* access=dynamic_cast<ObjectAccess*>(owner))_OwnerState=&access->State();
}
TransformComponent::~TransformComponent() {
    if(_OwnerState&&_HasPresentationPhysicsWorld)_OwnerState->Owner.TrackPresentationOverride(false);
}

void TransformComponent::InvalidateLocalMatrix() {
    _LocalMatrixKnown=false;
    _WorldMatrixChangeEpoch=0;
    if (_OwnerState) {
        _OwnerState->Owner.InvalidateTransforms();
        _OwnerState->Owner.InvalidatePhysicsTransform(*_OwnerState);
    }
}

bool TransformComponent::IsSceneRoot() const {
    if(_OwnerState&&!_OwnerState->IsSceneRoot())return false;
    return _GameObject&&static_cast<IGameObject*>(_GameObject->GetScene())==_GameObject;
}

void TransformComponent::NotifyAuthoringChange() {
    if(_OwnerState)
        _OwnerState->Owner.NotifyTransformChange(*_OwnerState);
}

void TransformComponent::SetLocalPosition(Vector3d value) {
    if (IsSceneRoot() || !RuntimeMath::IsFinite(value)) return;
    const auto current=GetLocalPosition();
    if(value.X==current.X&&value.Y==current.Y&&value.Z==current.Z)return;
    PrepareAuthoringChange();
    _Position = value;
    InvalidateLocalMatrix();
    ++_AuthoringRevision;
    NotifyAuthoringChange();
}

bool TransformComponent::SetLocalRotation(Quaternion value) {
    Quaternion unit;
    if (!UnitRotation(value,unit)) return false;
    if (IsSceneRoot()) return unit.X == 0.0f && unit.Y == 0.0f && unit.Z == 0.0f;
    const auto current=GetLocalRotation();
    if (unit.X == current.X && unit.Y == current.Y && unit.Z == current.Z && unit.W == current.W) return true;
    PrepareAuthoringChange();
    _Rotation = unit;
    InvalidateLocalMatrix();
    ++_AuthoringRevision;
    NotifyAuthoringChange();
    return true;
}

void TransformComponent::SetLocalScale(Vector3 value) {
    if (IsSceneRoot() || !RuntimeMath::IsFinite(value) ||
        (value.X == _Scale.X && value.Y == _Scale.Y && value.Z == _Scale.Z)) return;
    PrepareAuthoringChange();
    _Scale = value;
    InvalidateLocalMatrix();
    ++_AuthoringRevision;
    NotifyAuthoringChange();
}

Mat4d TransformComponent::GetLocalMatrix() const {
    if(!_LocalMatrixKnown) {
        if(_HasPhysicsPose&&_PhysicsDynamic)_LocalMatrixCache=_PhysicsMatrix;
        else if(_PoseOwner)_LocalMatrixCache=_EvaluatedMatrix;
        else if(_HasPhysicsPose)_LocalMatrixCache=_PhysicsMatrix;
        else _LocalMatrixCache=RuntimeMath::ComposeTRSd(_Position,_Rotation,_Scale);
        _LocalMatrixKnown=true;
    }
    return _LocalMatrixCache;
}

bool TransformComponent::GetCurrentLocalRotation(Quaternion& output) const {
    if (_PoseOwner && !(_HasPhysicsPose && _PhysicsDynamic)) {
        output=_EvaluatedRotation;
        return true;
    }
    output=GetLocalRotation();
    return true;
}
bool TransformComponent::GetCurrentWorldRotation(const IGameObject& object,Mat4d& output,bool presentation) {
    Mat4d result;
    for(const IGameObject* node=&object;node;node=node->Parent()) {
        auto* local=node->GetTransform();
        if(!local)return false;
        Quaternion rotation;
        const auto* transform=dynamic_cast<const TransformComponent*>(local);
        if(presentation&&transform&&transform->_HasPresentationPhysicsWorld) {
            result=RuntimeMath::ComposeTRSd({},transform->_PhysicsPresentation->Rotation,{1,1,1})*result;
            break;
        }
        if(transform) {
            if(!transform->GetCurrentLocalRotation(rotation))return false;
            // A separately simulated child body has an independent world pose.
            if(transform->_HasPhysicsPose)presentation=false;
        }else rotation=local->GetLocalRotation();
        result=RuntimeMath::ComposeTRSd({},rotation,{1,1,1})*result;
    }
    output=result;
    return true;
}

bool TransformComponent::SetEvaluatedPose(std::uint64_t animatorID,const Mat4d& matrix,Quaternion rotation) {
    return CommitEvaluatedPose(animatorID,matrix,rotation,nullptr);
}

bool TransformComponent::CommitEvaluatedPose(std::uint64_t animatorID,const Mat4d& matrix,Quaternion rotation,
                                              std::uint64_t* clipRenderRoot) {
    Quaternion unit;
    if(!animatorID || IsSceneRoot() || (_HasPhysicsPose&&_PhysicsDynamic) || !RuntimeMath::IsFinite(matrix) ||
       (_PoseOwner && _PoseOwner!=animatorID) || !UnitRotation(rotation,unit)) return false;
    bool changed=_PoseOwner!=animatorID || unit.X!=_EvaluatedRotation.X || unit.Y!=_EvaluatedRotation.Y ||
        unit.Z!=_EvaluatedRotation.Z || unit.W!=_EvaluatedRotation.W;
    for(unsigned index=0;index<16&&!changed;++index)changed=_EvaluatedMatrix.Data[index]!=matrix.Data[index];
    _EvaluatedMatrix=matrix;_EvaluatedRotation=unit;_PoseOwner=animatorID;
    // A presentation reset can publish a separate transform change.
    if(clipRenderRoot&&(_HasPresentationPhysicsWorld||_HasPhysicsPose)) {
        *clipRenderRoot=0;
        clipRenderRoot=nullptr;
    }
    SetPresentationPhysicsPose(nullptr);
    if(changed){InvalidateLocalMatrix();NotifyRuntimePropertiesChanged(_OwnerState,true,clipRenderRoot);}
    return true;
}
void TransformComponent::ClearEvaluatedPose(std::uint64_t animatorID) {if(_PoseOwner==animatorID){_PoseOwner=0;InvalidateLocalMatrix();NotifyRuntimePropertiesChanged(_OwnerState);}}

Mat4d TransformComponent::GetWorldMatrix() const {
    if(!_OwnerState) {
        Mat4d world=GetLocalMatrix();
        for(IGameObject* parent=_GameObject->Parent();parent;parent=parent->Parent())
            if(auto* transform=parent->GetTransform())world=transform->GetLocalMatrix()*world;
        return world;
    }
    return ResolveBuiltinWorldMatrix();
}
const Mat4d& TransformComponent::ResolveBuiltinWorldMatrix() const {
    const auto epoch=_OwnerState->Owner.GetTransformEpoch();
    if(_WorldMatrixEpoch==epoch)return _WorldMatrixCache;
    if(const auto* parent=_OwnerState->Parent) {
        if(const auto* transform=parent->BuiltinTransform;transform&&transform->_WorldMatrixEpoch==epoch)
            return ResolveWorldFromParent(transform->_WorldMatrixCache,transform->_WorldMatrixChangeEpoch,epoch);
    } else return ResolveWorldFromParent(Mat4d{},0,epoch);
    // A new epoch asks for verification. Only a local change or a changed
    // parent matrix requires recomputing the cached result.
    std::array<const TransformComponent*,16> chain;
    std::optional<std::vector<const TransformComponent*>> deepChain;
    std::size_t count=0;
    const TransformComponent* current=this;
    Mat4d world;
    std::uint64_t parentChange=0;
    while(current) {
        if(current->_WorldMatrixEpoch==epoch) {
            world=current->_WorldMatrixCache;
            parentChange=current->_WorldMatrixChangeEpoch;
            break;
        }
        if(count<chain.size())chain[count]=current;
        else {
            if(!deepChain)deepChain.emplace();
            deepChain->push_back(current);
        }
        ++count;
        const auto* parent=current->_OwnerState->Parent;
        current=parent?parent->BuiltinTransform:nullptr;
        if(parent&&!current) {
            if(const auto* transform=parent->Object->GetTransform()) {
                world=transform->GetWorldMatrix();
                parentChange=epoch;
            }
        }
    }
    while(count>0) {
        --count;
        const auto* item=count<chain.size()?chain[count]:(*deepChain)[count-chain.size()];
        world=item->ResolveWorldFromParent(world,parentChange,epoch);
        parentChange=item->_WorldMatrixChangeEpoch;
    }
    return _WorldMatrixCache;
}
const Mat4d& TransformComponent::ResolveWorldFromParent(const Mat4d& world,std::uint64_t parentChange,std::uint64_t epoch) const {
    if(!_WorldMatrixChangeEpoch||_ParentMatrixChangeEpoch!=parentChange) {
        _WorldMatrixCache=world*GetLocalMatrix();
        _WorldMatrixChangeEpoch=epoch;
        _ParentMatrixChangeEpoch=parentChange;
    }
    _WorldMatrixEpoch=epoch;
    return _WorldMatrixCache;
}
Mat4d TransformComponent::GetPresentationWorldMatrix() const {
    if(_HasPresentationPhysicsWorld)return _PhysicsPresentation->World;
    if(!_OwnerState||!_OwnerState->Owner.HasPresentationOverrides())return GetWorldMatrix();
    const auto logicalEpoch=_OwnerState->Owner.GetTransformEpoch();
    const auto presentationEpoch=_OwnerState->Owner.GetPresentationEpoch();
    if(_PresentationCache && _PresentationCache->TransformEpoch==logicalEpoch &&
       _PresentationCache->PresentationEpoch==presentationEpoch)return _PresentationCache->World;
    // Only a branch below an opted-in body needs a separate matrix. Reuse
    // the usual world cache for unrelated branches and independent bodies.
    auto* node=this;
    while(node&&!node->_HasPresentationPhysicsWorld) {
        if(node->_HasPhysicsPose)return GetWorldMatrix();
        const auto* parent=node->_OwnerState->Parent;
        node=parent?parent->BuiltinTransform:nullptr;
        if(parent&&!node)
            node=dynamic_cast<const TransformComponent*>(parent->Object->GetTransform());
    }
    if(!node)return GetWorldMatrix();
    Mat4d local;
    for(const auto* child=_OwnerState;child!=node->_OwnerState;child=child->Parent) {
        const auto* native=child->BuiltinTransform;
        local=(native?native->GetLocalMatrix():child->Object->GetTransform()->GetLocalMatrix())*local;
    }
    if(!_PresentationCache)_PresentationCache=std::make_unique<PresentationCache>();
    *_PresentationCache={node->_PhysicsPresentation->World*local,logicalEpoch,presentationEpoch};
    return _PresentationCache->World;
}

bool TransformComponent::TrySetLocalTRS(Vector3d position, Quaternion rotation, Vector3 scale) {
    Quaternion unit;
    if(IsSceneRoot()||!RuntimeMath::IsFinite(position)||!RuntimeMath::IsFinite(scale)||!UnitRotation(rotation,unit))
        return false;

    // Compare against the same pose as the individual setters before taking
    // ownership from physics. Keep signed zeros in unchanged channels.
    const auto current=GetLocalRotation();
    const bool move=position!=GetLocalPosition();
    const bool rotate=unit.X!=current.X||unit.Y!=current.Y||unit.Z!=current.Z||unit.W!=current.W;
    const bool resize=scale.X!=_Scale.X||scale.Y!=_Scale.Y||scale.Z!=_Scale.Z;
    if(!move&&!rotate&&!resize)return true;

    PrepareAuthoringChange();
    if(move)_Position=position;
    if(rotate)_Rotation=unit;
    if(resize)_Scale=scale;
    InvalidateLocalMatrix();
    ++_AuthoringRevision;
    NotifyAuthoringChange();
    return true;
}

bool TransformComponent::SetLocalMatrix(const Mat4d& value) {
    if (IsSceneRoot()) return false;
    Vector3d position; Vector3 scale;
    Quaternion rotation;
    if (!RuntimeMath::TryDecomposeTRS(value, position, rotation, scale)) return false;
    Quaternion unit;
    if(!UnitRotation(rotation,unit)) return false;
    _Position = position;
    _Rotation = unit;
    _Scale = scale;
    _HasPhysicsPose=false;
    SetPresentationPhysicsPose(nullptr);
    InvalidateLocalMatrix();
    ++_AuthoringRevision;
    NotifyAuthoringChange();
    return true;
}
void TransformComponent::PrepareAuthoringChange() {
    if(_HasPresentationPhysicsWorld)SetPresentationPhysicsPose(nullptr);
    if(!_HasPhysicsPose)return;
    _Position=_PhysicsPosition;
    _Rotation=_PhysicsRotation;
    _HasPhysicsPose=false;
}
bool TransformComponent::SetPhysicsPose(const Mat4d& local,bool dynamic) {
    if(IsSceneRoot())return false;
    // Only a previously decomposed physics pose supplies a validated basis.
    // Compare complete columns, including signed zeros and the affine bottom row.
    const bool sameBasis=_HasPhysicsPose&&!std::memcmp(local.Data,_PhysicsMatrix.Data,12*sizeof(double));
    Vector3d position;Quaternion rotation;
    if(sameBasis) {
        position={local(0,3),local(1,3),local(2,3)};
        if(local(3,3)!=1.0||!RuntimeMath::IsFinite(position))return false;
        rotation=_PhysicsRotation;
    } else {
        Vector3 scale;
        if(!RuntimeMath::TryDecomposeTRS(local,position,rotation,scale))return false;
    }
    bool changed=!_HasPhysicsPose||_PhysicsDynamic!=dynamic;
    for(unsigned index=sameBasis?12:0;index<16&&!changed;++index)changed=_PhysicsMatrix.Data[index]!=local.Data[index];
    _PhysicsPosition=position;_PhysicsRotation=rotation;_PhysicsMatrix=local;
    _HasPhysicsPose=true;_PhysicsDynamic=dynamic;
    if(changed){InvalidateLocalMatrix();NotifyRuntimePropertiesChanged(_OwnerState);}
    return true;
}
void TransformComponent::ClearPhysicsPose(){
    const bool changed=_HasPhysicsPose;
    _HasPhysicsPose=false;_PhysicsDynamic=false;
    SetPresentationPhysicsPose(nullptr);
    if(changed){InvalidateLocalMatrix();NotifyRuntimePropertiesChanged(_OwnerState);}
}
void TransformComponent::SetPresentationPhysicsPose(const Mat4d* world,Quaternion rotation) {
    const bool available=world!=nullptr;
    if(_HasPresentationPhysicsWorld==available && (!available ||
       (rotation.X==_PhysicsPresentation->Rotation.X && rotation.Y==_PhysicsPresentation->Rotation.Y &&
        rotation.Z==_PhysicsPresentation->Rotation.Z && rotation.W==_PhysicsPresentation->Rotation.W &&
        std::equal(std::begin(world->Data),std::end(world->Data),std::begin(_PhysicsPresentation->World.Data)))))return;
    if(available) {
        if(!_PhysicsPresentation)_PhysicsPresentation=std::make_unique<PresentationPhysicsPose>();
        *_PhysicsPresentation={*world,rotation};
    }
    if(_OwnerState) {
        if(_HasPresentationPhysicsWorld!=available)_OwnerState->Owner.TrackPresentationOverride(available);
        _OwnerState->Owner.InvalidatePresentationTransforms();
    }
    _HasPresentationPhysicsWorld=available;
    NotifyRuntimePropertiesChanged(_OwnerState,false);
}
}
