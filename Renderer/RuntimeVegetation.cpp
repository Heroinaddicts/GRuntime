#include "RuntimeRenderer.h"
#include "RuntimeVegetationDistance.h"
#include "Scene.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace GRuntime {
namespace {
struct BoxUnion {
    double Low[3],High[3];
    bool Bounded=true;
    BoxUnion() {
        std::fill_n(Low,3,std::numeric_limits<double>::infinity());
        std::fill_n(High,3,-std::numeric_limits<double>::infinity());
    }
    void Add(const RenderFrustum::Box& box) {
        if(!box.Valid){Bounded=false;return;}
        for(unsigned j=0;j<3;++j) {
            const auto radius=std::abs(box.Axis[0][j])+std::abs(box.Axis[1][j])+std::abs(box.Axis[2][j]);
            Low[j]=std::min(Low[j],box.Center[j]-radius);
            High[j]=std::max(High[j],box.Center[j]+radius);
        }
    }
    bool Valid() const {return Bounded&&Low[0]<=High[0];}
};
}

bool Renderer::SetVegetationEffects(const VegetationEffectsSettings& s) {
    const auto positive=[](float x){return std::isfinite(x)&&x>=0;};
    const auto unit=[&](float x){return positive(x)&&x<=1;};
    const auto direction=std::hypot(s.WindDirection.X,s.WindDirection.Y);
    if(!positive(s.LODTransitionWidth)||!unit(s.WindStrength)||!positive(s.WindSpeed)||
       !std::isfinite(direction)||direction<1.e-6f||!unit(s.LeafTransmission)||
       !positive(s.SeasonTint.R)||!positive(s.SeasonTint.G)||!positive(s.SeasonTint.B)||!std::isfinite(s.SeasonTint.A)||
       !positive(s.DistanceAAStart)||!positive(s.DistanceAAEnd)||s.DistanceAAEnd<=s.DistanceAAStart||
       !unit(s.DistanceAAStrength)||!std::isfinite(s.FixedTimeSeconds))return false;
    const auto& previous=_VegetationEffects;
    const bool boundsChanged=s.WindStrength!=previous.WindStrength||s.LODTransitionWidth!=previous.LODTransitionWidth;
    const bool windChanged=s.WindStrength>0&&(s.WindDirection.X!=previous.WindDirection.X||
        s.WindDirection.Y!=previous.WindDirection.Y||s.WindSpeed!=previous.WindSpeed);
    const bool coverageChanged=s.SmoothBillboards!=previous.SmoothBillboards||
        s.DistanceAAStrength!=previous.DistanceAAStrength||(s.DistanceAAStrength>0&&
        (s.DistanceAAStart!=previous.DistanceAAStart||s.DistanceAAEnd!=previous.DistanceAAEnd));
    if(boundsChanged)_PreparedKnown=false;
    if(boundsChanged||windChanged||coverageChanged) {
        _ShadowValid=false;
        _SpotShadowValid=false;
    }
    // Lighting-only controls and time do not change the prepared draw list.
    // The renderer invalidates shadow maps when the sampled wind changes.
    _VegetationEffects=s;
    return true;
}

void Renderer::SetVegetationLODEnabled(bool enabled) {
    if(_VegetationLODEnabled==enabled)return;
    _VegetationLODEnabled=enabled;
    _PreparedKnown=false;
}

bool Renderer::AppendVegetation(VegetationCell& cell,const TerrainVegetationData& data,
        const IGameObject& owner,const Mat4d& world) {
    cell.First=_SceneObjects.size();
    cell.World=world;
    if(data.Parts.empty()||data.Instances.empty())return true;
    // The resident transform buffer is addressed by a UInt32 byte range.
    const auto limit=std::numeric_limits<std::uint32_t>::max()/sizeof(InstanceVertex);
    if(cell.First>limit||data.Instances.size()>(limit-cell.First)/data.Parts.size())
        return Fail("Vegetation exceeds the resident transform buffer limit");
    cell.Parts.reserve(data.Parts.size());
    for(const auto& source:data.Parts) {
        auto& part=cell.Parts.emplace_back();
        part.Cell=&cell;
        part.Mesh=source.Mesh;
        part.LocalTransform=source.LocalTransform;
        part.MinDistance=source.MinDistance;
        part.MaxDistance=source.MaxDistance;
        const auto ranges=MakeVegetationPartRange(source.MinDistance,source.MaxDistance,data.Parts);
        part.MinTransitionLimit=ranges.MinTransitionLimit;
        part.MaxTransitionLimit=ranges.MaxTransitionLimit;
        cell.LastTransition=std::max({cell.LastTransition,part.MinDistance+.5*part.MinTransitionLimit,
            part.MaxDistance+.5*part.MaxTransitionLimit});
        cell.HasRanges|=source.MinDistance>0||source.MaxDistance>0;
        part.Materials=source.Materials;
        part.MaterialCache.resize(part.Materials.size());
    }
    const bool staticShadow=(owner.GetStaticFlags()&StaticFlags::ShadowCasterStatic)!=StaticFlags::None;
    cell.LocalTransforms.reserve(data.Parts.size()*data.Instances.size());
    cell.PlantOrigins.reserve(data.Instances.size());
    for(const auto& plant:data.Instances) {
        const auto plantIndex=static_cast<std::uint32_t>(_SceneObjects.size());
        const auto ordinal=static_cast<std::uint32_t>(cell.PlantOrigins.size());
        for(std::size_t i=0;i<data.Parts.size();++i) {
            const auto& source=data.Parts[i];
            const auto local=plant.LocalTransform*source.LocalTransform;
            const auto transform=RenderObjectTransform::FromModel(world*local);
            if(!transform.Valid) {
                cell.SkippedTransforms=true;
                ++_Statistics.SkippedObjects;
                continue;
            }
            if(plantIndex==_SceneObjects.size()) {
                const auto& t=plant.LocalTransform;
                cell.PlantOrigins.push_back({t(0,3),t(1,3),t(2,3)});
            }
            auto& draw=_SceneObjects.emplace_back();
            draw.InstanceIndex=static_cast<std::uint32_t>(_SceneObjects.size()-1);
            draw.PlantIndex=plantIndex;
            draw.PlantOrdinal=ordinal;
            draw.Vegetation=&cell.Parts[i];
            draw.ObjectID=owner.GetInstanceID();
            draw.Layer=owner.GetLayer();
            draw.ShadowMode=source.Casting;
            draw.ReceiveShadows=source.ReceiveShadows;
            draw.StaticShadowCaster=staticShadow;
            SetDrawTransform(draw,transform);
            cell.LocalTransforms.push_back(local);
        }
    }
    if(cell.SkippedTransforms)Diagnostic("Skipped singular/nonfinite vegetation transforms: "+owner.GetName());
    return true;
}

bool Renderer::MoveVegetation(VegetationCell& cell,const Mat4d& world,const RenderFrustum::Frustum& frustum) {
    if(!std::memcmp(world.Data,cell.World.Data,sizeof(world.Data)))return true;
    if(cell.SkippedTransforms)return false;
    cell.StableRadius=0;
    if(cell.BoundsWindStrength>0)cell.BoundsWindStrength=-1;
    if(cell.HasLOD||cell.HasRanges||cell.BoundsWindStrength!=_VegetationEffects.WindStrength)_PreparedKnown=false;
    for(std::size_t i=0;i<cell.LocalTransforms.size();++i) {
        if(!UpdateDrawTransform(_SceneObjects[cell.First+i],world*cell.LocalTransforms[i],frustum))return false;
    }
    cell.World=world;
    if(cell.HasBounds)cell.WorldBox={cell.Minimum,cell.Maximum,_Space.RelativeModel(world),cell.WindPadding};
    return true;
}

void Renderer::PrepareVegetationCells(const RenderFrustum::Frustum& frustum,WorldPoint cameraPosition) {
    for(auto& [id,cell]:_VegetationCells) {
        if(!cell.ResourcesReady) {
            for(auto& part:cell.Parts) {
                part.Geometry=Mesh(part.Mesh,!cell.HasRanges);
                if(part.Geometry&&(!part.Geometry->Data.Bones.empty()||!part.Geometry->Data.TerrainMaterials.empty())) {
                    Diagnostic("Vegetation requires a static mesh with ordinary material slots: "+part.Mesh.Guid);
                    part.Geometry=nullptr;
                }
                if(const auto* mesh=part.Geometry) {
                    // Another group may already have generated levels for the same resource.
                    cell.HasLOD|=!cell.HasRanges&&bool(mesh->VegetationLODs[0]);
                }
            }
            BoxUnion bounds;
            for(std::size_t i=0;i<cell.LocalTransforms.size();++i) {
                auto& draw=_SceneObjects[cell.First+i];
                const auto* mesh=draw.Geometry=draw.Vegetation->Geometry;
                if(!mesh)continue;
                if(!mesh->CullBoundsKnown){bounds.Bounded=false;continue;}
                bounds.Add({mesh->CullMinimum,mesh->CullMaximum,cell.LocalTransforms[i]});
            }
            cell.HasBounds=bounds.Valid();
            if(cell.HasBounds) {
                const auto& low=bounds.Low;const auto& high=bounds.High;
                cell.Minimum={float(low[0]),float(low[1]),float(low[2])};
                cell.Maximum={float(high[0]),float(high[1]),float(high[2])};
                cell.WorldBox={cell.Minimum,cell.Maximum,_Space.RelativeModel(cell.World)};
            }
            cell.ResourcesReady=true;
        }
        // The envelope depends on the full transform and strength, never the
        // current wind phase or camera origin. Refit only when either changes.
        if(cell.BoundsWindStrength!=_VegetationEffects.WindStrength) {
            cell.WindPadding=0;
            double rootY=0;
            for(std::size_t i=0;i<cell.LocalTransforms.size();++i) {
                auto& draw=_SceneObjects[cell.First+i];
                float padding=0;
                if(_VegetationEffects.WindStrength>0) {
                    if(draw.PlantIndex==cell.First+i) {
                        const auto& p=cell.PlantOrigins[draw.PlantOrdinal];
                        rootY=cell.World.TransformPoint({p.X,p.Y,p.Z}).Y;
                    }
                    if(const auto* mesh=draw.Geometry) {
                        const auto& b=mesh->Data.LocalBounds;
                        const RenderFrustum::Box box(mesh->CullBoundsKnown?mesh->CullMinimum:b.Center-b.Extents,
                            mesh->CullBoundsKnown?mesh->CullMaximum:b.Center+b.Extents,draw.WorldModel);
                        const double height=std::abs(box.Center[1]-rootY)+std::abs(box.Axis[0][1])+
                            std::abs(box.Axis[1][1])+std::abs(box.Axis[2][1]);
                        const double displacement=height*_VegetationEffects.WindStrength;
                        padding=box.Valid&&displacement<=std::numeric_limits<float>::max()?
                            static_cast<float>(displacement):std::numeric_limits<float>::infinity();
                        if(padding<displacement)padding=std::nextafter(padding,std::numeric_limits<float>::infinity());
                    }
                }
                cell.WindPadding=std::max(cell.WindPadding,padding);
                if(draw.WindPadding==padding)continue;
                draw.WindPadding=padding;
                draw.CullBoxKnown=false;
                draw.LocalLightGeneration=0;
                draw.ReflectionProbeGeneration=0;
            }
            cell.BoundsWindStrength=_VegetationEffects.WindStrength;
            if(cell.HasBounds)cell.WorldBox={cell.Minimum,cell.Maximum,_Space.RelativeModel(cell.World),cell.WindPadding};
        }
        cell.Outside=cell.HasBounds&&!frustum.Intersects(cell.WorldBox);
        if(!cell.HasRanges&&!cell.HasLOD)continue;
        // Offscreen plants still cast into the visible scene. All parts of
        // one plant use the same origin under nonuniform parent transforms.
        const float width=_VegetationEffects.LODTransitionWidth;
        if(cell.StableRadius>0) {
            const auto movement=cameraPosition-cell.RangeCamera;
            if(movement.Dot(movement)<cell.StableRadius*cell.StableRadius)continue;
        }
        double nearestSquared=std::numeric_limits<double>::infinity();
        cell.HasSelectedCasters=!cell.HasRanges;
        double distanceSquared=0;
        VegetationDistanceSelection automatic;
        for(std::size_t i=0;i<cell.LocalTransforms.size();++i) {
            auto& draw=_SceneObjects[cell.First+i];
            if(draw.PlantIndex==cell.First+i) {
                const auto& origin=cell.PlantOrigins[draw.PlantOrdinal];
                const Vector3d offset=cell.World.TransformPoint({origin.X,origin.Y,origin.Z})-cameraPosition;
                distanceSquared=offset.Dot(offset);
                nearestSquared=std::min(nearestSquared,distanceSquared);
                if(cell.HasLOD&&_VegetationLODEnabled)
                    automatic=SelectAutomaticVegetationLOD(distanceSquared,width);
            }
            auto selected=automatic;
            if(cell.HasRanges) {
                const auto& part=*draw.Vegetation;
                selected=SelectVegetationPart({part.MinDistance,part.MaxDistance,part.MinTransitionLimit,
                    part.MaxTransitionLimit},distanceSquared,width);
                cell.HasSelectedCasters|=!selected.Culled&&draw.ShadowMode!=ShadowCastingMode::Off;
            } else if(!draw.Geometry||!draw.Geometry->VegetationLODs[0]) {
                // Count the plant's primary level for statistics, but leave
                // parts without derived geometry fully visible in every band.
                draw.VegetationLOD=automatic.LOD;
                continue;
            } else selected=ResolveAutomaticVegetationLOD(selected,bool(draw.Geometry->VegetationLODs[1]));
            if(draw.VegetationRangeCulled==selected.Culled&&draw.VegetationLOD==selected.LOD&&
                draw.SecondaryLOD==selected.SecondaryLOD&&draw.VegetationFade==selected.Fade)continue;
            if(!cell.HasRanges&&(draw.VegetationLOD!=selected.LOD||draw.SecondaryLOD!=selected.SecondaryLOD||
                bool(draw.VegetationFade)!=bool(selected.Fade)))_OpaqueDrawOrderKnown=false;
            if(draw.VegetationRangeCulled&&!selected.Culled)RebaseDraw(draw);
            draw.VegetationRangeCulled=selected.Culled;
            draw.VegetationLOD=selected.LOD;
            draw.SecondaryLOD=selected.SecondaryLOD;
            draw.VegetationFade=selected.Fade;
            _ColorInstanceBatchesKnown=false;
            _ShadowValid=false;
            _SpotShadowValid=false;
        }
        if(cell.HasRanges) {
            // Use actual plant origins, not mesh bounds. Even the widest
            // legal transition ends before LastTransition. Leave a margin
            // at the boundary for rounding of camera distances.
            cell.RangeCamera=cameraPosition;
            cell.StableRadius=std::max(0.,std::sqrt(nearestSquared)-cell.LastTransition-.001);
        }
    }
    if(!_OpaqueDrawOrderKnown)for(auto& [id,cell]:_VegetationCells)cell.OpaqueSlots=0;
}

}
