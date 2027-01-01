#include "RuntimeRenderer.h"
#include "RuntimePickingMath.h"
#include "RuntimeVegetationCoverage.h"
#include "GRuntime.h"
#include "Scene.h"
#include <algorithm>
#include <exception>
#include <set>

namespace {
struct QueryScope {
    bool& Busy;
    explicit QueryScope(bool& busy):Busy(busy) {Busy=true;}
    ~QueryScope() {Busy=false;}
};
}
namespace GRuntime {
bool Renderer::GetWorldBounds(IScene* scene,std::uint64_t objectID,WorldBounds& bounds) {
    bounds={};if(!BeginQuery(scene)) return false;
    QueryScope query(_Rendering);RuntimeOperation operation(_Runtime);
    try {
        SyncRevision();IGameObject* object=nullptr;MeshGPU* mesh=nullptr;Mat4d model;
        auto* node=_Runtime.Find(objectID);
        if(!_Runtime.IsInScene(node)||node->SceneOwner!=scene)return false;
        auto* owner=_Runtime.QueryGameObject(objectID);
        if(auto* group=owner->GetComponent<ITerrainVegetationComponent>();group&&!owner->GetComponent<IMeshComponent>()) {
            const auto world=owner->GetTransform()->GetPresentationWorldMatrix();
            const auto* loaded=_VegetationStream.Find(objectID,group->GetData());
            if(!loaded)return false;
            const auto& data=*loaded;
            const auto& sceneState=static_cast<const Scene&>(*scene);
            const auto revision=sceneState.GetRenderRevision();
            WorldPoint minimum,maximum;
            bool found=false;
            for(std::size_t i=0;i<data.Parts.size();++i) {
                const auto part=data.Parts[i];
                const auto* geometry=Mesh(part.Mesh);
                if(sceneState.GetRenderRevision()!=revision)return Fail("Vegetation changed while querying its bounds");
                if(!geometry||!geometry->CullBoundsKnown)continue;
                for(const auto& instance:data.Instances) {
                    const auto& t=instance.LocalTransform;
                    auto matrix=world*(t*part.LocalTransform);
                    if(_VegetationWind.W>0) {
                        const auto root=world.TransformPoint({t(0,3),t(1,3),t(2,3)});
                        matrix=VegetationCoverage::WindModel(matrix,root,_VegetationWind);
                    }
                    const auto box=PickingMath::TransformBounds(matrix,geometry->CullMinimum,geometry->CullMaximum);
                    const auto low=box.Min(),high=box.Max();
                    if(!RuntimeMath::IsFinite(low)||!RuntimeMath::IsFinite(high))return Fail("Vegetation bounds are not finite");
                    if(!found){minimum=low;maximum=high;found=true;continue;}
                    minimum={std::min(minimum.X,low.X),std::min(minimum.Y,low.Y),std::min(minimum.Z,low.Z)};
                    maximum={std::max(maximum.X,high.X),std::max(maximum.Y,high.Y),std::max(maximum.Z,high.Z)};
                }
            }
            if(!found)return false;
            bounds.Extents=(maximum-WorldPoint{})*.5-(minimum-WorldPoint{})*.5;
            bounds.Center=minimum+bounds.Extents;
            return true;
        }
        if(!QueryObject(scene,objectID,object,mesh,model)) return false;
        Vector3 localMinimum,localMaximum;
        // 先求被section引用顶点的本地AABB，不信任源产物的bounds。
        // 再变换盒子而非每个三角形顶点，使Center始终为M*localCenter，旋转非对称网格时不漂移。
        const auto* renderer=object->GetComponent<IMeshRendererComponent>();
        const bool skinned=mesh->Morph||(renderer&&renderer->GetSurfaceBinding())||
            object->GetComponent<ISkinnedMeshRendererComponent>()!=nullptr;
        if(!skinned&&mesh->ReferencedBoundsKnown) {
            localMinimum=mesh->ReferencedMinimum;localMaximum=mesh->ReferencedMaximum;
        } else {
            std::vector<Vector3> posedPositions;
            if(skinned&&!PosedPositions(*object,*mesh,posedPositions))return false;
            const auto& positions=skinned?posedPositions:mesh->Positions;
            bool first=true;
            for(const auto& section:mesh->Data.Sections) for(std::uint32_t index=0;index<section.IndexCount;++index) {
                const auto& point=positions[mesh->Indices[section.FirstIndex+index]];
                if(first) {localMinimum=localMaximum=point;first=false;}
                else {
                    localMinimum={std::min(localMinimum.X,point.X),std::min(localMinimum.Y,point.Y),std::min(localMinimum.Z,point.Z)};
                    localMaximum={std::max(localMaximum.X,point.X),std::max(localMaximum.Y,point.Y),std::max(localMaximum.Z,point.Z)};
                }
            }
            if(first)return Fail("World mesh bounds are empty");
            if(!skinned) {
                mesh->ReferencedMinimum=localMinimum;mesh->ReferencedMaximum=localMaximum;
                mesh->ReferencedBoundsKnown=true;
            }
        }
        const auto candidate=PickingMath::TransformBounds(model,localMinimum,localMaximum);
        if(!RuntimeMath::IsFinite(candidate.Min())||!RuntimeMath::IsFinite(candidate.Max()))
            return Fail("World mesh bounds are not finite");
        bounds=candidate;return true;
    } catch(const std::exception& exception) {return Fail(std::string("Runtime bounds: ")+exception.what());}
    catch(...) {return Fail("Unexpected Runtime bounds failure");}
}
bool Renderer::AppendSelectionOutline(IScene* scene,std::uint64_t objectID,DebugDrawList& draw,const Color& tint,bool depthTest) {
    if(!BeginQuery(scene)) return false;
    if(!RuntimeMath::IsFinite(tint)||tint.R<0||tint.G<0||tint.B<0||tint.A<0||tint.A>1) return Fail("Invalid selection outline color");
    QueryScope query(_Rendering);RuntimeOperation operation(_Runtime);
    try {
        SyncRevision();IGameObject* object=nullptr;MeshGPU* mesh=nullptr;Mat4d model;
        if(!QueryObject(scene,objectID,object,mesh,model)) return false;
        const auto* renderer=object->GetComponent<IMeshRendererComponent>();
        const bool skinned=mesh->Morph||(renderer&&renderer->GetSurfaceBinding())||
            object->GetComponent<ISkinnedMeshRendererComponent>()!=nullptr;
        std::vector<Vector3> posedPositions;
        if(skinned&&!PosedPositions(*object,*mesh,posedPositions))return false;
        const auto& positions=skinned?posedPositions:mesh->Positions;
        constexpr std::size_t limit=1048576;
        if(draw.Lines.size()>limit/2 || draw.Triangles.size()>limit/3 || draw.Lines.size()*2+draw.Triangles.size()*3>limit)
            return Fail("Existing debug draw exceeds vertex limit");
        const std::size_t available=(limit-draw.Lines.size()*2-draw.Triangles.size()*3)/2;
        if(_OutlinedMesh!=mesh) {
            std::set<std::pair<std::uint32_t,std::uint32_t>> seen;
            std::vector<std::pair<std::uint32_t,std::uint32_t>> edges;
            for(const auto& section:mesh->Data.Sections) for(std::uint32_t offset=0;offset<section.IndexCount;offset+=3) {
                const auto* indices=mesh->Indices.data()+section.FirstIndex+offset;
                for(int edge=0;edge<3;++edge) {
                    const auto a=std::min(indices[edge],indices[(edge+1)%3]),b=std::max(indices[edge],indices[(edge+1)%3]);
                    if(a==b||!seen.emplace(a,b).second)continue;
                    if(edges.size()>=limit/2)return Fail("Selection outline exceeds debug vertex limit");
                    edges.emplace_back(a,b);
                }
            }
            _OutlineEdges.swap(edges);_OutlinedMesh=mesh;
        }
        if(_OutlineEdges.size()>available)return Fail("Selection outline exceeds debug vertex limit");
        std::vector<DebugLine> lines;
        lines.reserve(_OutlineEdges.size());
        for(const auto& [a,b]:_OutlineEdges) {
            const auto worldPoint=[&](const Vector3& p){return model.TransformPoint({p.X,p.Y,p.Z});};
            const auto from=worldPoint(positions[a]),to=worldPoint(positions[b]);
            if(!RuntimeMath::IsFinite(from)||!RuntimeMath::IsFinite(to)) return Fail("Selection outline has nonfinite world positions");
            lines.push_back({from,to,tint,depthTest});
        }
        // reserve/insert只会复制无抛出的值类型；分配失败时已有列表保持不变。
        draw.Lines.reserve(draw.Lines.size()+lines.size());draw.Lines.insert(draw.Lines.end(),lines.begin(),lines.end());return true;
    } catch(const std::exception& exception) {return Fail(std::string("Runtime selection outline: ")+exception.what());}
    catch(...) {return Fail("Unexpected Runtime selection outline failure");}
}
}
