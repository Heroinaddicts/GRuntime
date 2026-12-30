#include "../Renderer/RuntimeShadowsMath.h"
#include "../Renderer/RuntimeFrustum.h"
#include "../Renderer/RuntimeShadowVisibility.h"
#include "../Renderer/RuntimeShadowOrder.h"
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using namespace GRuntime;

namespace {
void Check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
bool Close(float a,float b,float epsilon=1e-4f){return std::fabs(a-b)<=epsilon;}
void Contained(const RuntimeShadowMath::Cascade& cascade,Vector3 world){
    const auto clip=cascade.ViewProjection*Vector4{world.X,world.Y,world.Z,1};
    Check(std::fabs(clip.X)<=1.0001f&&std::fabs(clip.Y)<=1.0001f&&clip.Z>=-.0001f&&clip.Z<=1.0001f,
        "Receiver/caster point escaped the fitted canonical light frustum");
}
Vector4 ReceiverPoint(const FrameCamera& camera,float aspect,const Mat4& inverse,
    float x,float y,float distance,bool radial) {
    const auto& projection=camera.Projection;
    if(projection.Projection==CameraProjection::Orthographic)
        return inverse*Vector4{x*aspect*projection.OrthographicHeight*.5f,y*projection.OrthographicHeight*.5f,-distance,1};
    const float tangent=std::tan(projection.VerticalFovRadians*.5f);
    Vector3 ray{x*aspect*tangent,y*tangent,-1};
    if(radial)Check(ray.TryNormalize(ray),"Invalid radial receiver direction");
    return inverse*Vector4{distance*ray.X,distance*ray.Y,distance*ray.Z,1};
}
void CheckReceiverCorners(const FrameCamera& camera,float aspect,const RuntimeShadowMath::Cascade& cascade,bool radial){
    Mat4 inverse;
    Check(RuntimeMath::TryInverseAffine(camera.View,inverse),"Invalid test view");
    for(unsigned index=0;index<8;++index){
        const float depth=index<4?cascade.NearDepth:cascade.FarDepth;
        const auto world=ReceiverPoint(camera,aspect,inverse,index&1?1.f:-1.f,index&2?1.f:-1.f,depth,radial);
        Contained(cascade,{world.X,world.Y,world.Z});
    }
}
bool CheckReceiverFootprints(const FrameCamera& camera,float aspect,const RuntimeShadowMath::CascadeSet& cascades){
    constexpr unsigned tile=1024;
    constexpr float pcfRadius=2.5f;
    Vector4 bias[4]{};
    for(unsigned index=0;index<cascades.Count;++index)bias[index].Y=10*cascades.Entries[index].WorldUnitsPerTexel;
    std::array<RuntimeShadowMath::ReceiverFootprint,4> footprints;
    Check(RuntimeShadowMath::BuildReceiverFootprints(camera,aspect,cascades,tile,bias,pcfRadius,footprints),
        "The current camera could not bound receivers in retained shadow tiles");
    Mat4 inverse;
    Check(RuntimeMath::TryInverseAffine(camera.View,inverse),"Invalid receiver test view");
    bool clipsUnusedTexels=false;
    for(unsigned index=0;index<cascades.Count;++index){
        const auto& cascade=cascades.Entries[index];
        const auto& footprint=footprints[index];
        for(unsigned row=0;row<2;++row)
            clipsUnusedTexels|=footprint.Maximum[row]-footprint.Minimum[row]<1.9;
        const bool radial=camera.Projection.Projection==CameraProjection::Perspective&&cascades.Count>1;
        Mat4d fromLight;
        Check(RuntimeMath::TryInverseAffine(Mat4d(cascade.ViewProjection),fromLight),"Invalid light matrix");
        // Pixels in the preceding shell's transition band also read this map.
        float first=cascade.NearDepth;
        if(radial&&index)first-=.1f*(first-cascades.Entries[index-1].NearDepth);
        for(float distance:{first,(first+cascade.FarDepth)*.5f,cascade.FarDepth})
        for(int u=-4;u<=4;++u)for(int v=-4;v<=4;++v){
            const float x=u*.25f,y=v*.25f;
            const auto point=ReceiverPoint(camera,aspect,inverse,x,y,distance,radial);
            if(-(camera.View*point).Z<camera.Projection.NearPlane-1e-5f)continue;
            if(radial) {
                // Construct possible shadow taps first, then move their casters
                // towards the light. Include the most distant corner of the
                // high quality filter and the preceding cascade's blend band.
                const double tap=2*(pcfRadius+.5)/tile;
                for(float sign:{-1.f,1.f}) {
                    const auto query=cascade.ViewProjection*(point+Vector4{sign*bias[index].Y,0,0,0});
                    if(query.Z<0||query.Z>1)continue;
                    for(double depth:{0.,.5*query.Z,double(query.Z)}) {
                        const auto coordinate=[&](unsigned row) {
                            return float(fromLight(row,0)*(query.X+sign*tap)+fromLight(row,1)*(query.Y-sign*tap)+
                                fromLight(row,2)*depth+fromLight(row,3));
                        };
                        const Bounds caster{{coordinate(0)+.2f,coordinate(1),coordinate(2)},{.2f,0,0}};
                        Check(footprint.Rays.MayReach(caster),"Rejected an occluder at a possible receiver tap");
                    }
                }
            }
            for(unsigned row=0;row<2;++row){
                const auto& matrix=cascade.ViewProjection;
                Vector3 axis{matrix(row,0),matrix(row,1),matrix(row,2)};
                Check(axis.TryNormalize(axis),"Invalid shadow footprint axis");
                // Exercise the largest admissible displacement on this axis.
                const auto shift=Vector4{axis.X*bias[index].Y,axis.Y*bias[index].Y,axis.Z*bias[index].Y,0};
                const auto positive=matrix*(point+shift);
                const auto negative=matrix*(point+Vector4{-shift.X,-shift.Y,-shift.Z,0});
                const auto clipPadding=2*(pcfRadius+.5f)/tile;
                const float upper=row==0?positive.X:positive.Y,lower=row==0?negative.X:negative.Y;
                Check(upper+clipPadding<=footprint.Maximum[row]&&lower-clipPadding>=footprint.Minimum[row],
                    "Visible receiver bias or a PCF tap escaped the dynamic shadow footprint");
            }
        }
    }
    return clipsUnusedTexels;
}

void CheckCasterVisibility(const RuntimeShadowMath::CascadeSet& cascades,
    const std::array<RuntimeShadowMath::ReceiverFootprint,4>& footprints) {
    using namespace RuntimeShadowMath;
    struct CellBounds {
        bool HasBounds;
        RenderFrustum::Box WorldBox;
    };
    struct Part { const CellBounds* Cell; };
    struct Item { const Part* Vegetation; bool CullBoxKnown,Skinned; RenderFrustum::Box CullBox; };
    struct Section { const Item* Object; Bounds World; std::uint8_t VisibleCascades=0xff; };
    constexpr Vector3 extent{.5f,.75f,1.f};
    const CellBounds cell{true,{{-12,-1,-32},{12,1,-8},Mat4d{}}};
    const Part part{&cell};
    std::array<Item,90> items{};
    std::vector<Section> sections;
    for(unsigned i=0;i<items.size();++i) {
        const Vector3 center{i%3==0?0.f:float(i%17)-8,0.f,i%5==0?-300.f:-10.f-float(i%20)};
        items[i]={i%4==0&&i%5?&part:nullptr,i%3!=0,i%2!=0,{center-extent,center+extent,Mat4d{}}};
        for(unsigned section=0;section<1+i%6;++section)sections.push_back({&items[i],{center,extent}});
    }
    for(auto layer:{CasterVisibility::Layer::Primary,CasterVisibility::Layer::Dynamic})
    for(bool clipped:{false,true}) {
        const CasterVisibility visibility(cascades,clipped?footprints.data():nullptr,layer);
        // A worker block may split any section group or plant cell.
        for(std::size_t begin=0;begin<sections.size();begin+=7)
            visibility.Mark(std::span(sections).subspan(begin,std::min<std::size_t>(7,sections.size()-begin)));
        Check(!visibility.Mark(std::span(sections)),"Unchanged per-section cascade masks were discarded");
        sections.back().VisibleCascades^=1u;
        Check(visibility.Mark(std::span(sections)),"A single changed cascade mask failed to invalidate retained batches");
        unsigned kept=0;
        for(const auto& section:sections) {
            const auto& item=*section.Object;
            unsigned expected=0;
            for(unsigned i=0;i<cascades.Count;++i) {
                const auto& p=cascades.Entries[i].ViewProjection;
                const auto& r=footprints[i];
                const bool crop=clipped&&layer==CasterVisibility::Layer::Primary;
                const auto volume=crop?RenderFrustum::Frustum(p,std::max(-1.,r.Minimum[0]),std::min(1.,r.Maximum[0]),
                    std::max(-1.,r.Minimum[1]),std::min(1.,r.Maximum[1])):RenderFrustum::Frustum(p);
                if(item.Vegetation&&!volume.Intersects(cell.WorldBox))continue;
                const bool hit=item.CullBoxKnown&&!item.Skinned&&(!clipped||crop)?
                    volume.Intersects(item.CullBox)&&(!clipped||r.Rays.MayReach(section.World)):
                    IntersectsShadowClip(section.World,p,clipped?&r:nullptr);
                if(hit)expected|=1u<<i;
            }
            Check(section.VisibleCascades==expected,"Grouped caster visibility differs from per-section atlas testing");
            kept+=expected!=0;
        }
        Check(kept&&kept<sections.size(),"Caster visibility fixture must retain and reject sections");
        // A rejected packet keeps its old masks. Re-entering the view must
        // force selection even when those masks happen to be correct.
        CellBounds outside{true,{{10000,10000,10000},{10001,10001,10001},Mat4d{}}};
        const CellBounds inside{false,{}};
        const Part farPart{&outside},nearPart{&inside};
        const Item farItem{&farPart,false,false,{}},nearItem{&nearPart,false,false,{}};
        struct Packet { std::vector<Section> Sections; bool Hidden=false; };
        std::vector<Packet> packets(3);
        packets[0].Sections.assign(16,{&farItem,{{0,0,-10},extent}});
        packets[2].Sections.assign(4,{&nearItem,{{0,0,-10},extent}});
        Check(visibility.MarkCells(std::span(packets).first(2))&&packets[0].Hidden&&
              packets[0].Sections[0].VisibleCascades==0xff&&packets[2].Sections[0].VisibleCascades==0xff,
              "Cell rejection touched cold sections or a neighbouring worker");
        Check(visibility.MarkCells(std::span(packets).last(1))&&!visibility.MarkCells(std::span(packets)),
              "Unchanged cell masks invalidated cached shadow batches");
        const auto expected=packets[2].Sections.front().VisibleCascades;
        Check(expected!=0,"Visible cell was rejected");
        for(auto& part:packets[0].Sections)part.VisibleCascades=expected;
        outside.HasBounds=false;
        Check(visibility.MarkCells(std::span(packets))&&!packets[0].Hidden&&
              !visibility.Mark(std::span(packets[0].Sections))&&!visibility.MarkCells(std::span(packets)),
              "Cell re-entry with identical masks kept stale shadow batches");
        outside.HasBounds=true;
        Check(visibility.MarkCells(std::span(packets))&&packets[0].Hidden&&
              !visibility.MarkCells(std::span(packets)),"A hidden cell continued to contribute");
    }
}

void CheckCasterOrder() {
    std::vector<std::size_t> order;
    for(const auto size:{0u,15u,255u,256u,257u,4096u,8192u})for(const auto states:{1u,17u,33u,4096u}) {
        const auto state=[&](std::size_t i){return (i*71+(i/7)*13)%states;};
        const auto before=[&](std::size_t a,std::size_t b){return state(a)<state(b);};
        std::vector<std::size_t> expected(size);
        std::iota(expected.begin(),expected.end(),std::size_t{0});
        std::stable_sort(expected.begin(),expected.end(),before);
        // Different sections may have the same leading keys. Reuse the
        // output across changes of count and much less repetitive layouts.
        RuntimeShadowMath::BuildCasterOrder(order,size,before,[&](auto i){return state(i)%5;});
        Check(order==expected,"Caster grouping changed section order or stable ties");
        // All groups share the last slot. Exercise wraparound, fallback to
        // stable sort and reuse of an output previously containing indices.
        RuntimeShadowMath::BuildCasterOrder(order,size,before,[](auto){return ~std::size_t{0};});
        Check(order==expected,"Colliding caster groups changed stable section order");
    }
}
void CheckRetainedCasterDepth() {
    using namespace RuntimeShadowMath;
    FrameCamera camera;
    camera.Projection.NearPlane=.1f;
    camera.Projection.FarPlane=500;
    camera.Projection.VerticalFovRadians=Pi/3;
    CasterDepthCache cache;
    for(int row=-12;row<=12;++row)for(int col=-18;col<=18;++col)
        cache.World.push_back({{float(col*3),float(row*3),float((row-6)*5)},{.25f,4,.3f}});
    Bounds moving{{0,2,-9},{1,1,1}};
    Vector3 light{.3f,.8f,.6f};
    const auto verify=[&](unsigned count,float distance) {
        auto all=cache.World;
        all.push_back(moving);
        CascadeSet full,cached;
        Check(Build(camera,16.f/9,light,distance,count,1024,all.data(),all.size(),full)&&
              Build(camera,16.f/9,light,distance,count,1024,&moving,1,cached,1,nullptr,0xf,{},1,0,{},&cache),
              "Failed to fit mixed resident and moving casters");
        for(unsigned i=0;i<count;++i) {
            const auto& a=full.Entries[i];
            const auto& b=cached.Entries[i];
            Check(a.DepthRange==b.DepthRange&&a.WorldUnitsPerTexel==b.WorldUnitsPerTexel&&
                  std::equal(std::begin(a.ViewProjection.Data),std::end(a.ViewProjection.Data),std::begin(b.ViewProjection.Data)),
                  "Retained casters changed the fitted shadow projection");
        }
    };
    for(auto count:{1u,2u,4u}) {
        verify(count,100);
        moving.Center={light.X*200,light.Y*200,light.Z*200-9};
        verify(count,100);
        moving.Center={0,2,-9};
        verify(count,100);
        camera.View(0,3)+=35;
        verify(count,100);
        light.X=-light.X;
        verify(count,100);
        verify(count,50);
    }
    cache.Clear();
    cache.World.push_back({{-105,70,-20},{1,2,3}});
    verify(4,50);
    // Change the first range's length while retaining subsequent ranges.
    // Include empty, small, overlapping, off-axis and very tall casters.
    for(int frame=0;frame<48;++frame) {
        cache.Clear(frame!=0);
        for(int cell=0;cell<39;++cell) {
            const auto first=cache.World.size();
            const int parts=cell==0?frame%25:cell%4==3?0:cell%4==1?5:32;
            for(int part=0;part<parts;++part) {
                const float x=(cell-21)*7.f+part*.35f;
                const float y=cell==0?float(frame*3):float(part%9);
                const float z=(cell%7-4)*15.f;
                cache.World.push_back({{x,y,z},{part==7?66.f:.25f,part==2?25.f:1.f,1.f}});
            }
            cache.AppendRange(first,frame&&cell!=0);
        }
        camera.View(0,3)=float(frame-24)*3.125f;
        camera.View(1,3)=float(frame%5)-2;
        if(frame%9==0)light.X=-light.X;
        verify(1,30);
        verify(4,80);
        verify(4,80);
        camera.View(2,3)+=.5f;
        verify(2,50);
    }
    cache.Clear();
    cache.World.push_back({{},{1,-1,1}});
    cache.AppendRange(0,false);
    CascadeSet rejected;
    Check(!Build(camera,1,light,50,4,1024,nullptr,0,rejected,1,nullptr,0xf,{},1,0,{},&cache),
          "Retained invalid bounds bypassed shadow fitting validation");
    cache.Clear();
    cache.World.assign(9,moving);
    cache.AppendRange(0,false);
    cache.World.push_back(moving);
    cache.AppendRange(9,false);
    verify(4,60);
    cache.Clear(true);
    cache.World.assign(9,moving);
    cache.AppendRange(0,true);
    cache.World.push_back(moving);
    cache.World.back().Center.X=std::numeric_limits<float>::quiet_NaN();
    cache.AppendRange(9,false);
    Check(!Build(camera,1,light,50,4,1024,nullptr,0,rejected,1,nullptr,0xf,{},1,0,{},&cache),
          "An equal-size edit bypassed validation after a retained range");
    cache.World.back()=moving;
    verify(4,60);
    cache.Clear(true);
    cache.World.assign(9,moving);
    cache.AppendRange(0,true);
    cache.World.push_back(moving);
    cache.World.push_back({{},{-1,1,1}});
    cache.AppendRange(9,true);
    Check(!Build(camera,1,light,50,4,1024,nullptr,0,rejected,1,nullptr,0xf,{},1,0,{},&cache),
          "Extending a cached range reused outdated validation");
}

void CheckRadialReceiverBounds(){
    FrameCamera camera;
    camera.Projection.NearPlane=.1f;
    camera.Projection.FarPlane=500;
    camera.Projection.VerticalFovRadians=Pi/3;
    RuntimeShadowMath::CascadeSet cascades;
    constexpr float aspect=16.f/9;
    Check(RuntimeShadowMath::Build(camera,aspect,{0,1,0},100,4,1024,nullptr,0,cascades),
        "Cannot fit reference radial shadow shells");
    Vector4 bias[4]{};
    std::array<RuntimeShadowMath::ReceiverFootprint,4> footprints;
    Check(RuntimeShadowMath::BuildReceiverFootprints(camera,aspect,cascades,1024,bias,2.5f,footprints),
        "Cannot clip the radial receiver cone");
    CheckCasterVisibility(cascades,footprints);
    // At the right edge, x = a * (-z). The outer sphere is reached at y = 0.
    // A frustum truncated at z = -R would include receivers beyond this shell.
    const auto& far=cascades.Entries[3];
    const auto& rays=footprints[3].Rays;
    Check(!rays.MayReach({{0,0,-4},{1,1,1}}),"A near caster cannot reach the outer shell");
    Check(!rays.MayReach({{0,-60,-60},{1,1,1}}),"Kept a caster downstream of the receivers");
    Check(rays.MayReach({{0,60,-60},{1,1,1}}),"Lost a shadow entering from above the view");
    Check(rays.MayReach({{0,0,-4},{1,1,70}}),"Tested the centre without the full caster extent");
    Check(rays.MayReach({{0,0,-4},{1,-1,1}})&&
          rays.MayReach({{0,std::numeric_limits<float>::quiet_NaN(),-4},{1,1,1}})&&
          RuntimeShadowMath::ReceiverFootprint{}.Rays.MayReach({{0,0,-4},{1,1,1}}),
          "An invalid bound or unprepared receiver volume rejected a caster");
    const double a=aspect*std::tan(double(camera.Projection.VerticalFovRadians)*.5);
    const double halfWidth=far.FarDepth*a/std::hypot(1.,a)*std::abs(far.ViewProjection(0,0));
    const double padding=2*(2.5+.5)/1024;
    Check(footprints[3].Minimum[0]<=-halfWidth-padding&&footprints[3].Maximum[0]>=halfWidth+padding&&
        footprints[3].Maximum[0]-footprints[3].Minimum[0]<2*(halfWidth+.01),
        "Radial shadow receivers were clipped or retained the unused far corners");

    // Non-uniform camera scale, shear and translation make the light axes
    // non-unit in view space. Cover both signs and the preceding blend band.
    Check(TryMakeLookAt({3,8,15},{0,0,0},{0,1,0},camera.View),"Cannot create an oblique receiver view");
    camera.View(0,1)+=.2f;
    for(unsigned column=0;column<4;++column){
        camera.View(0,column)*=.7f;
        camera.View(1,column)*=1.6f;
    }
    for(float fov:{5.f,60.f,155.f})for(float ratio:{.33f,aspect,4.f}){
        camera.Projection.VerticalFovRadians=fov*(Pi/180);
        Check(RuntimeShadowMath::Build(camera,ratio,{-.7f,.3f,.2f},100,4,1024,nullptr,0,cascades),
            "Cannot fit oblique radial shadow shells");
        CheckReceiverFootprints(camera,ratio,cascades);
    }
    camera.View={};
    camera.View(0,0)=1.e-6f;
    Check(!RuntimeShadowMath::BuildReceiverFootprints(camera,aspect,cascades,1024,bias,2.5f,footprints),
        "An ill-conditioned view allowed receiver rejection");
    camera.View(0,0)=0;
    Check(!RuntimeShadowMath::BuildReceiverFootprints(camera,aspect,cascades,1024,bias,2.5f,footprints),
        "A singular view allowed receiver rejection");
}

void CheckAutumnFieldRadialFit(){
    FrameCamera camera;
    camera.Position={-.1f,.968f,-14.592f};
    camera.Projection.NearPlane=.05f;
    constexpr float aspect=2004.f/718;
    constexpr Vector3 light{-.729491f,.190809f,.656837f};
    constexpr std::array<float,3> splits{.17f,0,0};
    RuntimeShadowMath::CascadeSet initial,turned;
    const auto fit=[&](Vector3 forward,RuntimeShadowMath::CascadeSet& result){
        Check(TryMakeLookAt(camera.Position,camera.Position+forward,{0,1,0},camera.View),"Cannot aim field fixture");
        Check(RuntimeShadowMath::Build(camera,aspect,light,88,2,2048,nullptr,0,result,
            1,nullptr,3,splits,2,1.6f),"Cannot fit two radial field cascades");
    };
    fit({0,-.12f,.992774f},initial);
    Check(Close(initial.Entries[0].FarDepth,15.0015f)&&Close(initial.Entries[1].FarDepth,88),
        "The scene's authored 17% split moved");
    for(const Vector3 forward:{Vector3{1,.2f,0},Vector3{-.5f,-.4f,-1},Vector3{0,.75f,1}}){
        fit(forward,turned);
        for(unsigned index=0;index<turned.Count;++index){
            const auto& a=initial.Entries[index];
            const auto& b=turned.Entries[index];
            for(unsigned row=0;row<4;++row)for(unsigned col=0;col<4;++col)
                Check(Close(a.ViewProjection(row,col),b.ViewProjection(row,col),1e-5f),
                    "Turning about a fixed eye changed a radial light projection");
            // The far corners of a wide frustum at axial depth r lie outside
            // the selected radius r. No map needs that unused width.
            Check(b.Radius>=b.FarDepth&&b.Radius<b.FarDepth*1.05f,
                "The radial field map lost coverage or spent texels on off-shell frustum corners");
            for(const Vector3 axis:{Vector3{1,0,0},Vector3{0,1,0},Vector3{0,0,1},light}){
                Contained(b,camera.Position+axis*b.FarDepth);
                Contained(b,camera.Position-axis*b.FarDepth);
            }
        }
    }
}
}

int main(){
    try{
        CheckRadialReceiverBounds();
        CheckCasterOrder();
        CheckRetainedCasterDepth();
        CheckAutumnFieldRadialFit();
        FrameCamera camera;camera.Projection.NearPlane=.1f;camera.Projection.FarPlane=1000;
        RuntimeShadowMath::CascadeSet cascades;
        for(auto count:{1u,2u,4u}){
            Check(RuntimeShadowMath::Build(camera,16.0f/9,{.3f,.8f,.6f},50,count,1024,nullptr,0,cascades),
                "Perspective cascade generation failed");
            Check(cascades.Count==count&&Close(cascades.Entries.front().NearDepth,.1f)&&
                Close(cascades.Entries[count-1].FarDepth,50),"Cascade camera-depth endpoints are incorrect");
            for(unsigned index=0;index<count;++index){
                const auto& entry=cascades.Entries[index];
                Check(entry.FarDepth>entry.NearDepth&&entry.WorldUnitsPerTexel>0&&entry.DepthRange>0&&
                    Close(entry.WorldUnitsPerTexel,entry.Radius*2/1024),"Invalid cascade scale/bias metadata");
                if(index)Check(entry.NearDepth==cascades.Entries[index-1].FarDepth,"Gap between cascade intervals");
                CheckReceiverCorners(camera,16.0f/9,entry,count>1);
            }
        }
        Check(TryMakeLookAt({9,7,11},{1,0,-3},{0,1,0},camera.View),"Rotated camera setup failed");
        Check(RuntimeShadowMath::Build(camera,1.3f,{0,-1,0},20,4,512,nullptr,0,cascades),
            "Vertical light or rotated view produced a singular light basis");
        for(unsigned index=0;index<cascades.Count;++index)CheckReceiverCorners(camera,1.3f,cascades.Entries[index],true);

        camera.View={};camera.Projection.Projection=CameraProjection::Orthographic;
        camera.Projection.NearPlane=0;camera.Projection.FarPlane=40;camera.Projection.OrthographicHeight=12;
        Check(RuntimeShadowMath::Build(camera,2,{0,1,0},80,4,512,nullptr,0,cascades),"Orthographic near-zero view failed");
        for(unsigned index=0;index<4;++index){
            Check(Close(cascades.Entries[index].FarDepth,float(index+1)*10),"Orthographic cascade splits were not uniform/camera-far limited");
            CheckReceiverCorners(camera,2,cascades.Entries[index],false);
        }

        camera.Projection.NearPlane=2;
        constexpr std::array<float,3> authoredSplits{.125f,.375f,.75f};
        for(auto projection:{CameraProjection::Perspective,CameraProjection::Orthographic}) {
            camera.Projection.Projection=projection;
            Check(RuntimeShadowMath::Build(camera,2,{0,1,0},80,4,512,nullptr,0,cascades,1,nullptr,0xF,authoredSplits),
                "Manual cascade splits failed");
            constexpr std::array<float,4> depths{6.75f,16.25f,30.5f,40};
            for(unsigned index=0;index<4;++index) {
                const auto& cascade=cascades.Entries[index];
                Check(Close(cascade.NearDepth,index?depths[index-1]:2)&&Close(cascade.FarDepth,depths[index]),
                    "Manual splits did not use the effective near-to-far interval");
                CheckReceiverCorners(camera,2,cascade,projection==CameraProjection::Perspective);
            }
        }
        const auto manual=cascades;
        Check(RuntimeShadowMath::Build(camera,2,{0,1,0},80,4,512,nullptr,0,cascades,1,nullptr,0x6,authoredSplits),
            "Selective fitting with manual splits failed");
        for(unsigned index=0;index<4;++index)
            Check(cascades.Entries[index].NearDepth==manual.Entries[index].NearDepth&&
                cascades.Entries[index].FarDepth==manual.Entries[index].FarDepth,"Selective fitting changed the manual depth partition");
        Check(RuntimeShadowMath::Build(camera,2,{0,1,0},30,2,512,nullptr,0,cascades,1,nullptr,0xF,{.25f,0,0})&&
            Close(cascades.Entries[0].FarDepth,9)&&Close(cascades.Entries[1].FarDepth,30),
            "Manual split did not respect a shorter shadow distance");
        const float mediumRadius=cascades.Entries[0].Radius;
        Check(RuntimeShadowMath::Build(camera,2,{0,1,0},30,2,512,nullptr,0,cascades,1,nullptr,0xF,{.25f,0,0},2.0f)&&
            cascades.Entries[0].Radius>mediumRadius,"High-quality filter footprint did not increase receiver padding");

        const LightShadowSettings defaults;
        Check(defaults.StaticUpdateMode==StaticShadowUpdateMode::AutomaticIncremental&&
            defaults.FilterQuality==ShadowFilterQuality::Medium&&defaults.CascadeSplits==std::array<float,3>{}&&
            Close(defaults.FadeStart,.9f)&&IsValidLightShadows(defaults),"Incorrect public shadow defaults");
        auto custom=defaults;
        custom.CascadeSplits=authoredSplits;
        custom.StaticUpdateMode=StaticShadowUpdateMode::FullCascade;
        custom.FilterQuality=ShadowFilterQuality::High;
        for(float fade:{0.f,1.f}) {
            custom.FadeStart=fade;
            Check(IsValidLightShadows(custom),"Manual cascade splits or fade endpoint were rejected");
        }
        constexpr std::array<std::array<float,3>,5> invalidSplits{{{.25f,0,.75f},
            {.25f,.25f,.75f},{.5f,.25f,.75f},{.25f,.5f,1},{-.25f,.5f,.75f}}};
        for(const auto& invalid:invalidSplits) {
            custom.CascadeSplits=invalid;
            Check(!IsValidLightShadows(custom),"Partial, unsorted or out-of-range cascade splits were accepted");
        }
        custom.CascadeCount=2;
        custom.CascadeSplits={.25f,0,0};
        Check(IsValidLightShadows(custom),"Two cascades must accept a single manual split");
        custom.CascadeSplits[1]=.75f;
        Check(!IsValidLightShadows(custom),"Unused split entry was accepted");
        custom.CascadeSplits={};
        custom.FadeStart=std::numeric_limits<float>::quiet_NaN();
        Check(!IsValidLightShadows(custom),"Nonfinite fade start was accepted");
        custom.FadeStart=1.01f;
        Check(!IsValidLightShadows(custom),"Out-of-range fade start was accepted");
        custom.FadeStart=.9f;
        custom.FilterQuality=static_cast<ShadowFilterQuality>(255);
        Check(!IsValidLightShadows(custom),"Unknown shadow filter quality was accepted");
        custom.FilterQuality=ShadowFilterQuality::Low;
        custom.StaticUpdateMode=static_cast<StaticShadowUpdateMode>(255);
        Check(!IsValidLightShadows(custom),"Unknown static shadow update mode was accepted");

        camera={};camera.Projection.FarPlane=50;
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,1,1024,nullptr,0,cascades),"Stable fit setup failed");
        const auto original=cascades.Entries[0];
        camera.View(0,3)=-original.WorldUnitsPerTexel*.1f;
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,1,1024,nullptr,0,cascades),"Small translation failed");
        for(unsigned row=0;row<2;++row)for(unsigned column=0;column<4;++column)
            Check(original.ViewProjection(row,column)==cascades.Entries[0].ViewProjection(row,column),
                "Sub-texel camera motion moved the snapped light XY transform");

        camera.View={};
        RuntimeShadowMath::CascadeSet guarded;
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,4,512,nullptr,0,guarded,1.125),"Guarded cascade generation failed");
        Mat4 staticProjection[4];float splits[4];
        for(unsigned index=0;index<4;++index){
            staticProjection[index]=guarded.Entries[index].ViewProjection;
            splits[index]=guarded.Entries[index].FarDepth;
        }
        camera.View(0,3)=-.25f;
        Check(RuntimeShadowMath::CoveredCascades(camera,1,staticProjection,splits,4,512,1,1.0f)==0xF,
            "Small camera motion escaped guarded coverage");
        const Bounds movingCaster{{.25f,20,-6},{.5f,.8f,.5f}};
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,4,512,&movingCaster,1,cascades,1,staticProjection),
            "Moving caster depth fit failed in the retained tile");
        for(unsigned index=0;index<4;++index){
            for(unsigned row=0;row<2;++row)for(unsigned column=0;column<4;++column)
                Check(cascades.Entries[index].ViewProjection(row,column)==staticProjection[index](row,column),
                    "Dynamic depth fit moved the cached static UV coordinates");
            CheckReceiverCorners(camera,1,cascades.Entries[index],true);
        }
        // The guard is 12.5% of each shell radius: 1.25 m exceeds the
        // first shell's margin (~0.81 m) and fits the second's (~1.70 m).
        camera.View(0,3)=-1.25f;
        const auto covered=RuntimeShadowMath::CoveredCascades(camera,1,staticProjection,splits,4,512,1,1.0f);
        Check(covered==0xE,"Moderate movement should invalidate only the nearest cascade");
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,4,512,nullptr,0,cascades,1.125,nullptr,0xF&~covered),
            "Refitting only the uncovered cascade failed");
        for(unsigned index=0;index<4;++index) {
            Check(cascades.Entries[index].FarDepth==splits[index],"Partial fitting changed the depth partition");
            if(!(covered&(1u<<index)))staticProjection[index]=cascades.Entries[index].ViewProjection;
        }
        Check(RuntimeShadowMath::CoveredCascades(camera,1,staticProjection,splits,4,512,1,1.0f)==0xF,
            "Retaining three projections after partial fitting left missing coverage");
        camera.View(0,3)=-100;
        Check(RuntimeShadowMath::CoveredCascades(camera,1,staticProjection,splits,4,512,1,1.0f)==0,
            "Camera teleport reused an uncovered light tile");
        camera.View(0,3)=0;camera.View(1,3)=-100;
        Check(RuntimeShadowMath::CoveredCascades(camera,1,staticProjection,splits,4,512,1,1.0f)==0,
            "Camera motion escaped only light depth without refitting");

        // A wide Game view should keep the far shadow footprint when yawing
        // and pitching, including a small third-person orbit around the eye.
        camera={};camera.Projection.FarPlane=120;
        constexpr float wideAspect=2.2f;
        constexpr std::uint32_t farCascades=0xE;
        const Vector3 eye{23,7,-19};
        Check(TryMakeLookAt(eye,eye+Vector3{0,-.25f,1},{0,1,0},camera.View),"Initial orbit view failed");
        Check(RuntimeShadowMath::Build(camera,wideAspect,{.3f,.8f,.6f},120,4,1024,nullptr,0,
            guarded,1.125),"Rotation-stable cascade generation failed");
        for(unsigned index=0;index<4;++index){
            staticProjection[index]=guarded.Entries[index].ViewProjection;
            splits[index]=guarded.Entries[index].FarDepth;
        }
        bool clippedDynamicReceivers=false;
        for(unsigned step=0;step<24;++step) {
            const float yaw=2*Pi*step/24;
            const Vector3 direction{std::sin(yaw),.55f*std::sin(yaw*2),std::cos(yaw)};
            const auto offset=Vector3{std::cos(yaw)*3,0,std::sin(yaw)*3};
            Check(TryMakeLookAt(eye+offset,eye+offset+direction,{0,1,0},camera.View),"Rotated orbit view failed");
            const auto mask=RuntimeShadowMath::CoveredCascades(camera,wideAspect,staticProjection,splits,4,1024,2,1.0f);
            Check((mask&farCascades)==farCascades,"Turn or small orbit escaped a rotation-stable far cascade");
            Check(RuntimeShadowMath::Build(camera,wideAspect,{.3f,.8f,.6f},120,4,1024,nullptr,0,cascades,1,staticProjection),
                "Dynamic refit failed during receiver-footprint test");
            clippedDynamicReceivers|=CheckReceiverFootprints(camera,wideAspect,cascades);
        }
        Check(clippedDynamicReceivers,"No camera heading culled any dynamic shadow receiver texels");
        const Vector3 distantEye{500,7,-19};
        Check(TryMakeLookAt(distantEye,distantEye+Vector3{0,0,1},{0,1,0},camera.View),"Teleported orbit view failed");
        Check((RuntimeShadowMath::CoveredCascades(camera,wideAspect,staticProjection,splits,4,1024,2,1.0f)&farCascades)==0,
            "A large translation incorrectly retained rotation-stable far cascades");

        constexpr unsigned scrollTile=1024;
        Mat4 oldScroll,newScroll;
        oldScroll(0,3)=.125f;oldScroll(1,3)=-.25f;
        newScroll=oldScroll;
        newScroll(0,3)-=76.f*2/scrollTile;
        newScroll(1,3)+=19.f*2/scrollTile;
        int scrollX=0,scrollY=0;
        Check(RuntimeShadowMath::TryShadowScroll(oldScroll,newScroll,scrollTile,scrollX,scrollY)&&scrollX==-76&&scrollY==-19,
            "Integer light-space translation returned wrong top-first texel offset");
        Check(RuntimeShadowMath::TryShadowScroll(newScroll,oldScroll,scrollTile,scrollX,scrollY)&&scrollX==76&&scrollY==19,
            "Reversing a scroll did not reverse its texel offset");
        Check(RuntimeShadowMath::TryShadowScroll(oldScroll,oldScroll,scrollTile,scrollX,scrollY)&&!scrollX&&!scrollY,
            "Unchanged projection returned a scroll");
        const auto rejectScroll=[&](Mat4 candidate,std::size_t row,std::size_t column,float change) {
            candidate(row,column)+=change;
            Check(!RuntimeShadowMath::TryShadowScroll(oldScroll,candidate,scrollTile,scrollX,scrollY),
                "Projection requiring a full redraw was accepted for scrolling");
        };
        rejectScroll(newScroll,0,0,.25f);
        rejectScroll(newScroll,1,2,.25f);
        rejectScroll(newScroll,2,3,.25f);
        rejectScroll(newScroll,3,2,.25f);
        rejectScroll(oldScroll,1,3,1.f/scrollTile);
        rejectScroll(oldScroll,0,3,257.f*2/scrollTile);
        Check(RuntimeShadowMath::WrapShadowTexel(-1,scrollTile)==1023&&
            RuntimeShadowMath::WrapShadowTexel(1024,scrollTile)==0&&
            RuntimeShadowMath::WrapShadowTexel(2049,scrollTile)==1&&
            RuntimeShadowMath::WrapShadowTexel(-2049,scrollTile)==1023,
            "Physical shadow texel did not wrap at either edge");

        camera.View={};
        camera.Projection.FarPlane=50;
        const Bounds aboveView{{0,100,-10},{1,1,1}};
        Mat4 cameraProjection;Check(TryMakePerspective(camera.Projection.VerticalFovRadians,1,.1f,50,cameraProjection),"Camera setup failed");
        const RenderFrustum::Frustum cameraFrustum(cameraProjection);
        Check(!cameraFrustum.Intersects(aboveView.Min(),aboveView.Max(),{}),"Caster fixture is not outside the camera view");
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,1,1024,&aboveView,1,cascades),
            "Off-camera casting bounds failed");
        Contained(cascades.Entries[0],{0,101,-10});
        Check(cascades.Entries[0].DepthRange>original.DepthRange&&Close(cascades.Entries[0].Radius,original.Radius),
            "Off-camera caster failed to extend depth, or expanded the stable XY receiver fit");
        const Bounds unrelated{{10000,10000,-10},{1,1,1}};
        Check(RuntimeShadowMath::Build(camera,1,{0,1,0},50,1,1024,&unrelated,1,cascades)&&
            Close(cascades.Entries[0].DepthRange,original.DepthRange),"Unrelated caster expanded shadow depth precision unnecessarily");

        // A long rotated mesh lies outside the cascade on its short axis.
        // Expanding to world axes first makes its bound overlap the tile.
        const float diagonal=std::sqrt(.5f);
        Mat4 lightProjection,model;
        lightProjection(0,0)=lightProjection(0,1)=lightProjection(1,1)=diagonal;
        lightProjection(1,0)=-diagonal;
        model(0,0)=-diagonal;model(1,0)=model(0,1)=model(1,1)=diagonal;
        model(0,3)=model(1,3)=1.35f*diagonal;
        model(2,3)=.5f;
        const Vector3 localExtent{2,.25f,.2f};
        const Bounds loose{{model(0,3),model(1,3),model(2,3)},
            {2.25f*diagonal,2.25f*diagonal,.2f}};
        const RenderFrustum::Frustum lightFrustum(lightProjection);
        Check(lightFrustum.Intersects(loose.Min(),loose.Max(),{})&&
            !lightFrustum.Intersects(-localExtent,localExtent,model),
            "Rotated shadow caster retained the world-AABB false positive");
        model(0,3)=model(1,3)=1.24999f*diagonal;
        Check(lightFrustum.Intersects(-localExtent,localExtent,model),
            "Mirrored caster crossing the cascade edge was dropped");

        const auto preserved=cascades;
        const auto rejected=[&](const FrameCamera& input,float aspect,Vector3 light,float distance,unsigned count,unsigned resolution,
            const Bounds* bounds=nullptr,std::size_t size=0){
            Check(!RuntimeShadowMath::Build(input,aspect,light,distance,count,resolution,bounds,size,cascades),"Invalid input was accepted");
            Check(cascades.Count==preserved.Count&&cascades.Entries[0].DepthRange==preserved.Entries[0].DepthRange&&
                cascades.Entries[0].ViewProjection(0,0)==preserved.Entries[0].ViewProjection(0,0),"Rejected input partially changed output");
        };
        rejected(camera,0,{0,1,0},50,4,1024);rejected(camera,1,{},50,4,1024);
        rejected(camera,1,{0,1,0},.05f,4,1024);rejected(camera,1,{0,1,0},50,3,1024);
        rejected(camera,1,{0,1,0},50,4,4);rejected(camera,1,{0,1,0},50,4,1024,nullptr,1);
        auto invalid=camera;invalid.View(0,0)=0;rejected(invalid,1,{0,1,0},50,4,1024);
        invalid=camera;invalid.Projection.VerticalFovRadians=Pi;rejected(invalid,1,{0,1,0},50,4,1024);
        invalid=camera;invalid.Projection.FarPlane=std::numeric_limits<float>::infinity();rejected(invalid,1,{0,1,0},50,4,1024);
        const Bounds negative{{},{-1,1,1}};rejected(camera,1,{0,1,0},50,4,1024,&negative,1);
        std::cout<<"PASS directional shadow math: automatic/manual cascades, shadow controls validation, canonical containment, texel stability, off-camera casters and transactional rejection\n";
        return 0;
    }catch(const std::exception& failure){std::cerr<<"FAIL "<<failure.what()<<'\n';return 1;}
}
