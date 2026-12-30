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
        _PlantPackets.Invalidate();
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
    _PlantPackets.Invalidate();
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
    cell.ColorItems.reserve(data.Parts.size()*data.Instances.size());
    cell.WorldOrigins.reserve(data.Instances.size());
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
                cell.WorldOrigins.push_back(world.TransformPoint({t(0,3),t(1,3),t(2,3)}));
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
            auto& item=cell.ColorItems.emplace_back();
            item.Plant=ordinal;
            item.Part=static_cast<std::uint32_t>(i);
            item.Negative=draw.Negative;
            item.ShadowsOnly=draw.ShadowMode==ShadowCastingMode::ShadowsOnly;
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
    cell.RangeKnown=false;
    _PlantPackets.Invalidate();
    if(cell.BoundsWindStrength>0)cell.BoundsWindStrength=-1;
    if(cell.HasLOD||cell.HasRanges||cell.BoundsWindStrength!=_VegetationEffects.WindStrength)_PreparedKnown=false;
    for(std::size_t i=0;i<cell.LocalTransforms.size();++i) {
        auto& draw=_SceneObjects[cell.First+i];
        if(!UpdateDrawTransform(draw,world*cell.LocalTransforms[i],frustum))return false;
        cell.ColorItems[i].Negative=draw.Negative;
    }
    for(std::size_t i=0;i<cell.PlantOrigins.size();++i) {
        const auto& p=cell.PlantOrigins[i];
        cell.WorldOrigins[i]=world.TransformPoint({p.X,p.Y,p.Z});
    }
    cell.World=world;
    if(cell.HasBounds)cell.WorldBox={cell.Minimum,cell.Maximum,_Space.RelativeModel(world),cell.WindPadding};
    return true;
}

void Renderer::PrepareVegetationCells(const RenderFrustum::Frustum& frustum,WorldPoint cameraPosition) {
    if(_PlantPackets.Objects!=_SceneObjects.data()||_PlantPackets.Origin!=_Space.Origin) {
        _PlantPackets.Invalidate();
        _PlantPackets.Objects=_SceneObjects.data();
        _PlantPackets.Origin=_Space.Origin;
    }
    for(auto& [id,cell]:_VegetationCells) {
        if(cell.PreparedFirst!=cell.First||cell.PreparedResidentFirst!=cell.ResidentFirst) {
            cell.PreparedFirst=cell.First;
            cell.PreparedResidentFirst=cell.ResidentFirst;
            _PlantPackets.Invalidate();
        }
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
        const bool outside=cell.HasBounds&&!frustum.Intersects(cell.WorldBox);
        if(outside!=cell.Outside)_PlantPackets.ColorKnown=false;
        cell.Outside=outside;
        if(!cell.HasRanges&&!cell.HasLOD)continue;
        // Offscreen plants still cast into the visible scene. All parts of
        // one plant use the same origin under nonuniform parent transforms.
        const float width=_VegetationEffects.LODTransitionWidth;
        if(cell.RangeKnown&&cell.RangeWidth==width&&cell.RangeLODEnabled==_VegetationLODEnabled) {
            if(cell.RangeCamera==cameraPosition)continue;
            const auto movement=cameraPosition-cell.RangeCamera;
            if(movement.Dot(movement)<cell.StableRadius*cell.StableRadius)continue;
        }
        cell.RangeKnown=false;
        double nearestSquared=std::numeric_limits<double>::infinity(),farthestSquared=0;
        cell.HasSelectedCasters=!cell.HasRanges;
        double distanceSquared=0;
        VegetationDistanceSelection automatic;
        for(std::size_t i=0;i<cell.ColorItems.size();++i) {
            auto& item=cell.ColorItems[i];
            const auto& part=cell.Parts[item.Part];
            if(i==0||item.Plant!=cell.ColorItems[i-1].Plant) {
                const Vector3d offset=cell.WorldOrigins[item.Plant]-cameraPosition;
                distanceSquared=offset.Dot(offset);
                nearestSquared=std::min(nearestSquared,distanceSquared);
                farthestSquared=std::max(farthestSquared,distanceSquared);
                if(cell.HasLOD&&_VegetationLODEnabled)
                    automatic=SelectAutomaticVegetationLOD(distanceSquared,width);
            }
            auto selected=automatic;
            if(cell.HasRanges) {
                selected=SelectVegetationPart({part.MinDistance,part.MaxDistance,part.MinTransitionLimit,
                    part.MaxTransitionLimit},distanceSquared,width);
                if(!selected.Culled&&!cell.HasSelectedCasters)
                    cell.HasSelectedCasters=_SceneObjects[cell.First+i].ShadowMode!=ShadowCastingMode::Off;
            } else if(!part.Geometry||!part.Geometry->VegetationLODs[0]) {
                // Count the plant's primary level for statistics, but leave
                // parts without derived geometry fully visible in every band.
                if(item.Level!=automatic.LOD) {
                    _PlantPackets.ColorKnown=false;
                    _SceneObjects[cell.First+i].VegetationLOD=item.Level=automatic.LOD;
                }
                continue;
            } else selected=ResolveAutomaticVegetationLOD(selected,bool(part.Geometry->VegetationLODs[1]));
            if(item.Culled==selected.Culled&&item.Level==selected.LOD&&
                item.Secondary==selected.SecondaryLOD&&item.Fade==selected.Fade)continue;
            auto& draw=_SceneObjects[cell.First+i];
            // Selected meshes now have independent color states. A distance
            // change affects which slots are visible, not the scene layout.
            if(draw.VegetationRangeCulled&&!selected.Culled)RebaseDraw(draw);
            draw.VegetationRangeCulled=item.Culled=selected.Culled;
            draw.VegetationLOD=item.Level=selected.LOD;
            draw.SecondaryLOD=item.Secondary=selected.SecondaryLOD;
            draw.VegetationFade=item.Fade=selected.Fade;
            cell.CasterSelectionDirty=true;
            _PlantPackets.InvalidateSelection();
            _ColorInstanceBatchesKnown=false;
            _ShadowValid=false;
            _SpotShadowValid=false;
        }
        cell.RangeKnown=true;
        cell.RangeCamera=cameraPosition;
        cell.RangeWidth=width;
        cell.RangeLODEnabled=_VegetationLODEnabled;
        // Every origin distance can change by at most the camera translation.
        // Retain selections only when the entire expanded interval stays in
        // one non-fading band. The reference eye is unchanged on cache hits.
        const auto nearest=std::sqrt(nearestSquared),farthest=std::sqrt(farthestSquared);
        cell.StableRadius=0;
        if(!std::isfinite(nearest)||!std::isfinite(farthest))continue;
        const double margin=.001+16*std::numeric_limits<double>::epsilon()*farthest;
        if(cell.HasRanges) {
            double gap=nearest-cell.LastTransition;
            if(gap<=margin) {
                gap=std::numeric_limits<double>::infinity();
                const auto constrain=[&](double distance,float limit) {
                    if(distance<=0)return;
                    const double half=.5*std::min(width,limit);
                    gap=std::min(gap,std::max(nearest-distance-half,distance-half-farthest));
                };
                for(const auto& part:cell.Parts) {
                    constrain(part.MinDistance,part.MinTransitionLimit);
                    constrain(part.MaxDistance,part.MaxTransitionLimit);
                }
            }
            cell.StableRadius=std::max(0.,gap-margin);
        } else if(!_VegetationLODEnabled) {
            cell.StableRadius=std::numeric_limits<double>::infinity();
        } else {
            // Automatic primary levels are monotonic and their solid bands
            // are contiguous. Probe a cache radius using the actual selector,
            // keeping its transition limits and quantization in one place.
            const double radius=std::max(1.,double(width));
            const double low=std::max(0.,nearest-radius),high=farthest+radius;
            const auto first=SelectAutomaticVegetationLOD(low*low,width);
            const auto last=SelectAutomaticVegetationLOD(high*high,width);
            if(first.LOD==last.LOD&&!first.Fade&&!last.Fade)
                cell.StableRadius=std::max(0.,radius-margin);
        }
    }
    if(!_OpaqueDrawOrderKnown) {
        _PlantPackets.Invalidate();
        for(auto& [id,cell]:_VegetationCells)cell.OpaqueSlots=0;
    }
}

}
