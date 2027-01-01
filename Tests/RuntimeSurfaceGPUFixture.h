#pragma once
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include "GeneratedMorphFixture.h"
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace SurfaceFixture {
using namespace GRuntime;
using Pixels=std::vector<std::uint8_t>;
constexpr char Guid[]="b064163cadbe41c2a36b0555b5d6883e";
constexpr unsigned Side=128;
constexpr unsigned Preview=100, Inspect=101, Precision=102, Receiver=103;

inline void Require(bool ok,const std::string& error) {
    if(!ok)throw std::runtime_error(error);
}
template<class T>
void Append(Pixels& bytes,const T& value) {
    const auto* p=reinterpret_cast<const std::uint8_t*>(&value);
    bytes.insert(bytes.end(),p,p+sizeof(value));
}

struct Vertex {
    Vector3 P;
    Vector3 N{0,0,1};
    Vector4 T{1,0,0,-1};
};
constexpr Vector3 Corner(unsigned i) {return {i&1?.25f:-.25f,i&2?.25f:-.25f,0};}

// Interleaved UV and skin data stay on the original vertices. Reference
// meshes carry the expected local P/N/T directly, without any morph/wrap.
template<std::size_t N>
MeshRenderData Mesh(const std::array<Vertex,N>& vertices,bool skin) {
    static_assert(N==3||N==4);
    MeshRenderData mesh;
    mesh.VertexCount=N;mesh.VertexStride=skin?80:48;
    mesh.TangentOffset=24;mesh.UVOffset=40;
    if(skin) {
        mesh.BoneIndicesOffset=48;mesh.BoneWeightsOffset=64;
        mesh.Bones={{"/root",{}}};
    }
    Vector3 low=vertices[0].P,high=low;
    for(unsigned i=0;i<N;++i) {
        const auto& [p,n,t]=vertices[i];
        Append(mesh.Bytes,p);Append(mesh.Bytes,n);Append(mesh.Bytes,t);
        Append(mesh.Bytes,Vector2{float(i&1),float(i>>1)});
        if(skin) {
            Append(mesh.Bytes,std::array<std::uint32_t,4>{});
            Append(mesh.Bytes,Vector4{1,0,0,0});
        }
        low={std::min(low.X,p.X),std::min(low.Y,p.Y),std::min(low.Z,p.Z)};
        high={std::max(high.X,p.X),std::max(high.Y,p.Y),std::max(high.Z,p.Z)};
    }
    mesh.LocalBounds={(high+low)*.5f,(high-low)*.5f};
    mesh.IndexOffset=mesh.Bytes.size();
    Append(mesh.Bytes,std::array<std::uint32_t,3>{0,1,2});
    if constexpr(N==4)Append(mesh.Bytes,std::array<std::uint32_t,3>{1,3,2});
    mesh.IndexCount=N==4?6:3;
    mesh.Sections={{0,mesh.IndexCount,0}};
    return mesh;
}
template<class F>
MeshRenderData Quad(bool skin,F vertex) {
    std::array<Vertex,4> v;
    for(unsigned i=0;i<v.size();++i)v[i]=vertex(Corner(i));
    return Mesh(v,skin);
}

struct Provider final : IRuntimeResourceProvider {
    std::vector<MeshRenderData> Meshes;
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& m,std::string& error) override {
        if(ref.LocalID<1||ref.LocalID>Meshes.size()) {m={};error="Unknown synthetic mesh";return false;}
        m=Meshes[ref.LocalID-1];return true;
    }
    bool LoadTexture(const ResourceReference&,TextureRenderData& t,std::string& error) override {
        t={};error="No textures in surface fixture";return false;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& m,std::string& error) override {
        m={};m.DoubleSided=true;
        if(ref.LocalID==Preview)m.ShadingModel=MaterialShadingModel::Preview;
        else if(ref.LocalID==Receiver)m.ShadingModel=MaterialShadingModel::Lit;
        else if(ref.LocalID==Inspect||ref.LocalID==Precision)m.Shader={Guid,ref.LocalID+100};
        else {error="Unknown synthetic material";return false;}
        return true;
    }
    bool LoadShader(const ResourceReference& ref,ShaderRenderData& data,std::string& error) override {
        data={};
        if(ref.LocalID!=Inspect+100&&ref.LocalID!=Precision+100) {error="Unknown fixture shader";return false;}
        data.Name="Surface fixture";
        ShaderPassData color;
        color.Cull=ShaderCullMode::Off;
        auto& draw=color.Vertex.Uniforms.emplace_back();
        draw.Source=ShaderUniformSource::Draw;draw.Size=256;
        color.Vertex.UsesTangent=true;
        color.SkinnedVertex=color.Vertex;color.SkinnedVertex.StorageBufferCount=2;
#define SURFACE_CODE(program,name,format,platform) program.Codes.push_back({ShaderProgramFormat::format, \
    ShaderProgramPlatform::platform,EmbeddedShaders::name##format##Entry, \
    {EmbeddedShaders::name##format,EmbeddedShaders::name##format+sizeof(EmbeddedShaders::name##format)}})
#define SURFACE_PROGRAM(program,name) SURFACE_CODE(program,name,SPIRV,Vulkan); \
    SURFACE_CODE(program,name,DXIL,Direct3D12); SURFACE_CODE(program,name,MSL,Apple)
        if(ref.LocalID==Precision+100) {
            SURFACE_PROGRAM(color.Vertex,PrecisionVertex);
            SURFACE_PROGRAM(color.SkinnedVertex,PrecisionSkin);
        } else {
            SURFACE_PROGRAM(color.Vertex,TestVertex);
            SURFACE_PROGRAM(color.SkinnedVertex,TestSkin);
        }
        auto depth=color;depth.Name=depth.LightMode="DepthOnly";
        SURFACE_PROGRAM(color.Fragment,TestColor);
        SURFACE_PROGRAM(depth.Fragment,TestDepth);
#undef SURFACE_PROGRAM
#undef SURFACE_CODE
        data.Passes={std::move(color),std::move(depth)};
        return true;
    }
};

struct Part {
    IGameObject* Object;
    IMeshRendererComponent* Renderer;
    ISkinnedMeshRendererComponent* Skin;
    void Weight(unsigned channel,float value) const {
        if(!Renderer->SetMorphWeight(channel,value))throw std::runtime_error("Morph: "+Renderer->GetAppearanceError());
    }
    void Pose(float x) const {
        Mat4 pose;
        pose(0,0)=1.25f;pose(1,1)=.75f;pose(0,3)=x;
        Require(Skin&&Skin->SetSkinPose({&pose,1}),"Cannot set pose");
    }
};

struct Probe {
    IGRuntime& Runtime;
    IRuntimeViewport& Viewport;
    Provider& Resources;
    RenderView Scene(float height=4) const {
        RenderView view;
        view.Scene=Runtime.CreateScene("Surface test");
        Require(view.Scene!=nullptr,"Cannot create scene");
        view.DrawGrid=false;view.ClearColor={0,0,0,1};
        view.Camera.Projection.Projection=CameraProjection::Orthographic;
        view.Camera.Projection.OrthographicHeight=height;
        view.Camera.Projection.NearPlane=.1f;view.Camera.Projection.FarPlane=30;
        view.Camera.Position={0,0,5};
        Require(TryMakeLookAt(view.Camera.Position,{0,0,0},{0,1,0},view.Camera.View),"Invalid camera");
        return view;
    }
    Part Add(const RenderView& view,MeshRenderData mesh,unsigned material=Inspect,Vector3 position={}) const {
        const bool skin=!mesh.Bones.empty();
        Resources.Meshes.push_back(std::move(mesh));
        auto* object=view.Scene->CreateGameObject("Mesh");
        object->GetTransform()->SetLocalPosition(position);
        object->AddComponent<IMeshComponent>()->SetMesh({Guid,Resources.Meshes.size()});
        auto* renderer=object->AddComponent<IMeshRendererComponent>();
        Require(renderer->SetMaterials({{Guid,material}}),"Cannot bind material");
        Part part{object,renderer,nullptr};
        if(skin) {
            part.Skin=object->AddComponent<ISkinnedMeshRendererComponent>();
            part.Pose(.125f);
        }
        return part;
    }
    Pixels Read(const RenderView& view) const {
        if(!Viewport.Render(view)||!Viewport.GetLastError().empty())
            throw std::runtime_error("Render: "+Viewport.GetLastError());
        Pixels image;
        std::string error;
        if(!Viewport.ReadPixels(image,error))throw std::runtime_error("Readback: "+error);
        Require(image.size()==Side*Side*4,"Incomplete readback");
        return image;
    }
    const RenderStatistics& Stats() const {return Viewport.GetStatistics();}
    void Hit(const RenderView& v,const Part& part,Vector3 p) const {
        const auto id=part.Object->GetInstanceID();
        SceneRaycastHit hit;
        Require(Viewport.Raycast(v.Scene,{{p.X,p.Y,4},{0,0,-1}},hit)&&hit.ObjectID==id&&
            std::abs(hit.Position.Z-p.Z)<1e-4,"Pick missed expected triangle/depth");
        WorldBounds box;
        Require(Viewport.GetWorldBounds(v.Scene,id,box)&&box.Min().X<=p.X+1e-5&&box.Max().X>=p.X-1e-5&&
            box.Min().Z<=p.Z+1e-5&&box.Max().Z>=p.Z-1e-5,"Bounds exclude sampled point");
    }
};

inline void Same(const Pixels& actual,const Pixels& expected,const std::string& label) {
    Require(actual.size()==expected.size(),label+": image dimensions differ");
    unsigned lit=0;
    for(std::size_t i=0;i<actual.size();++i) {
        if(i%4!=3&&expected[i])++lit;
        if(std::abs(int(actual[i])-int(expected[i]))>1)
            throw std::runtime_error(label+": byte "+std::to_string(i)+" actual "+
                std::to_string(actual[i])+" expected "+std::to_string(expected[i]));
    }
    Require(lit>32,label+": empty reference");
}
} // namespace SurfaceFixture
