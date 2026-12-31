#include "GRuntimeExport.h"
#include "RuntimeClusterLightingChecks.h"
#include <algorithm>
#include <iostream>
#include <vector>

namespace {
using namespace GRuntime;
using namespace GRuntime::ClusterChecks;

// An independent, exhaustive reference for the public irradiance function.
// There is deliberately no grid, depth reduction or list compaction here.
struct Source {
    ILightComponent* Light;
    Vector3d Position;
    LightSettings Settings;
};
std::array<double,3> Irradiance(const std::vector<Source>& sources,double x,double y) {
    std::array<double,3> result{};
    for(const auto& s:sources) {
        const auto& l=s.Settings;
        if(!(l.CullingMask&1u)||!l.Enabled)continue;
        const double dx=s.Position.X-x,dy=s.Position.Y-y,z=s.Position.Z;
        const double d2=dx*dx+dy*dy+z*z,r2=double(l.Range)*l.Range;
        if(d2>=r2||z<=0)continue;
        const double cosine=z/std::sqrt(d2);
        double weight=1-(d2/r2)*(d2/r2);
        if(l.Type==LightType::Spot) {
            // All spot lights face world -Z.
            const double inner=std::cos(l.InnerSpotAngleDegrees*std::acos(-1.)/360.);
            const double outer=std::cos(l.OuterSpotAngleDegrees*std::acos(-1.)/360.);
            weight*=std::clamp((cosine-outer)/(inner-outer),0.,1.);
        }
        const double value=weight*weight*l.Intensity*cosine/std::max(.01,d2);
        result[0]+=l.Color.R*value;
        result[1]+=l.Color.G*value;
        result[2]+=l.Color.B*value;
    }
    return result;
}
constexpr unsigned Width=131,Height=99;
void Compare(IRuntimeViewport& viewport,RenderView& view,const std::vector<Source>& lights,unsigned frame,bool builtin) {
    const bool rendered=viewport.Render(view);
    Check(rendered,"Render: "+viewport.GetLastError());
    std::vector<std::uint8_t> image;
    std::string error;
    const bool read=viewport.ReadPixels(image,error);
    Check(read&&image.size()==Width*Height*4,"Readback: "+error);
    const auto& stats=viewport.GetStatistics();
    Check(stats.ClusterLightCount>=65&&stats.ClusterLightCount<=lights.size(),"Incomplete multi-word test fixture");
    if(!builtin)Check(stats.ClusterLightCount<lights.size(),"Layer exclusion was not exercised");
    const auto& camera=view.Camera;
    const auto& lens=camera.Projection;
    const double extent=lens.Projection==CameraProjection::Orthographic?lens.OrthographicHeight*.5:
        std::tan(lens.VerticalFovRadians*.5)*camera.Position.Z;
    unsigned illuminated=0;
    for(unsigned y=0;y<Height;++y)for(unsigned x=0;x<Width;++x) {
        // Back-project the pixel centre to z=0, using the camera axes.
        const double wx=camera.Position.X+camera.View(0,0)*(2.*x+1-Width)*extent/Height;
        const double wy=camera.Position.Y+camera.View(1,1)*(Height-2.*y-1)*extent/Height;
        const auto rgb=Irradiance(lights,wx,wy);
        if(*std::max_element(rgb.begin(),rgb.end())>.025)++illuminated;
        for(unsigned channel=0;channel<3;++channel) {
            // Lit's dielectric base reflects four percent of white. The
            // custom fragment returns incident irradiance before the BRDF.
            const auto expected=std::lround(std::min(1.,rgb[channel]*(builtin?.96:1.))*255.);
            const auto actual=image[(y*Width+x)*4+channel];
            if(std::abs(expected-actual)>1)
                throw std::runtime_error("Cluster pixel mismatch at frame "+std::to_string(frame)+", pixel "+
                    std::to_string(x)+","+std::to_string(y)+", channel "+std::to_string(channel)+
                    ", expected "+std::to_string(expected)+", got "+std::to_string(actual));
        }
    }
    Check(illuminated>Width*Height/3,"Insufficient lit pixels to exercise cluster boundaries");
}
void Exercise(IGRuntime& runtime,IRuntimeViewport& viewport) {
    auto* scene=runtime.CreateScene("Cluster coverage oracle");
    Check(scene!=nullptr,"Scene creation failed");
    auto* receiver=Quad(*scene,Opaque,{8,0,0});
    std::vector<Source> lights;
    for(unsigned i=0;i<161;++i) {
        Source s{};
        auto* object=scene->CreateGameObject("Emitter");
        s.Position={(int(i*61%211)-105)*.010,(int(i*23%151)-75)*.010,.06+(i*7%25)*.008};
        object->GetTransform()->SetLocalPosition(s.Position);
        object->GetTransform()->SetLocalRotation({0,1,0,0});
        s.Light=object->AddComponent<ILightComponent>();
        auto& l=s.Settings;
        l.Type=i%3==0?LightType::Spot:LightType::Point;
        l.InnerSpotAngleDegrees=38;l.OuterSpotAngleDegrees=115;
        l.Intensity=.0012f+.00031f*(i%7);
        l.Range=.27f+.036f*(i%5);
        l.Color={float(i%7+1)/7,float(i%11+1)/11,float(i%13+1)/13,1};
        l.CullingMask=i%13==0?2:1;
        Check(s.Light&&s.Light->SetSettings(l),"Cannot place emitter");
        lights.push_back(s);
    }
    RenderView view;view.Scene=scene;view.DrawGrid=false;view.ClearColor={0,0,0,1};
    auto& lens=view.Camera.Projection;
    lens.NearPlane=.5f;lens.FarPlane=8;
    lens.OrthographicHeight=1.15f;
    lens.VerticalFovRadians=.55f;
    // z=2 lies on the logarithmic boundary exactly halfway between .5 and 8.
    // Move both the camera and lights across the boundary and tile edges.
    constexpr Surface surfaces[]={Opaque,AlphaRead,AlphaWrite};
    for(unsigned i=0;i<12;++i) {
        const auto surface=surfaces[(i/2)%3];
        Check(receiver->SetMaterial(0,{Guid,surface}),"Cannot change coverage mode");
        lens.Projection=i%2?CameraProjection::Orthographic:CameraProjection::Perspective;
        const double pan=.025*(int(i)-5);
        view.Camera.Position={pan,-pan*.5,2.+(int(i%3)-1)*.0005};
        Check(TryMakeLookAt(view.Camera.Position,{pan,-pan*.5,0},{0,1,0},view.Camera.View),"Invalid camera");
        auto& moving=lights[32];
        moving.Position={-.65+.12*i,.31-.062*i,.12};
        moving.Light->GetGameObject()->GetTransform()->SetLocalPosition(moving.Position);
        moving.Settings.Range=.31f+.025f*i;
        moving.Settings.Intensity=.006f;
        Check(moving.Light->SetSettings(moving.Settings),"Cannot update emitter");
        Compare(viewport,view,lights,i,false);
    }
    // Keep both layer bits visible to the view frustum, with layer one
    // hidden by the front quad. Full and partial point-light words must
    // respond to changes even when only a non-leading record is edited.
    receiver->GetGameObject()->GetTransform()->SetLocalPosition({});
    Check(receiver->SetMaterial(0,{Guid,Solid}),"Cannot install Lit receiver");
    Check(Quad(*scene,Solid,{0,0,-.1})->GetGameObject()->SetLayer(1),"Cannot install second layer");
    for(auto& s:lights) {
        s.Settings.Type=LightType::Point;
        s.Settings.CullingMask=3;
        Check(s.Light->SetSettings(s.Settings),"Cannot set point group");
    }
    auto& member=lights[35];
    member.Position={.04,-.03,.18};
    member.Light->GetGameObject()->GetTransform()->SetLocalPosition(member.Position);
    member.Settings.Intensity=.015f;
    member.Settings.Range=.39f;
    for(unsigned i=0;i<8;++i) {
        lens.Projection=i%2?CameraProjection::Orthographic:CameraProjection::Perspective;
        member.Settings.Type=i/2==2?LightType::Spot:LightType::Point;
        member.Settings.CullingMask=i/2==1?2:3;
        Check(member.Light->SetSettings(member.Settings),"Cannot vary point group");
        Compare(viewport,view,lights,12+i,true);
    }
    Check(runtime.DestroyScene(scene),"Cannot release test scene");
}
}
int main(int argc,char** argv) {
    try {
        Check(argc==2,"Pass Runtime SDK directory");
        Resources resources;
        std::unique_ptr<IGRuntime> runtime(Export(argv[1]));
        Check(bool(runtime),"Cannot load Runtime");
        std::string error;
        std::unique_ptr<IRuntimeViewport> viewport(runtime->CreateOffscreenRenderer(Width,Height,&resources,error));
        if(!viewport){std::cout<<"SKIP Runtime GPU unavailable: "<<error<<'\n';return 77;}
        Exercise(*runtime,*viewport);
        std::cout<<"PASS 161 lights, 20 frames, "<<20*Width*Height<<" pixels against exhaustive irradiance\n";
        return 0;
    } catch(const std::exception& ex){std::cerr<<"FAIL "<<ex.what()<<'\n';return 1;}
}
