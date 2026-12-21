#pragma once
#include "VegetationTestGeometry.h"
#include "JsonCpp/json.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace VegetationBenchmark {
using namespace GRuntime;
namespace fs = std::filesystem;

inline void Require(bool ok,const std::string& message) {
    if(!ok) throw std::runtime_error(message);
}
inline Json::Value ReadJson(const fs::path& path) {
    std::ifstream input(path,std::ios::binary);
    Require(bool(input),"Cannot open "+path.string());
    Json::Value result;
    std::string error;
    const bool parsed=Json::parseFromStream(Json::CharReaderBuilder{},input,&result,&error);
    Require(parsed,"Invalid JSON in "+path.string()+": "+error);
    return result;
}

// Nine leaning blades, each a quad and a pointed tip. Keep the full workload
// of 81 independent 48-byte vertices, 81 UInt32 indices and one Lit section.
inline MeshRenderData MakeGrassMesh() {
    using VegetationTestGeometry::Append;
    MeshRenderData mesh;
    mesh.VertexStride=48;mesh.UVOffset=24;mesh.ColorOffset=32;
    Vector3 lo{},hi{};
    for(int blade=0;blade<9;++blade) {
        const int column=blade%3-1,row=blade/3-1;
        // Adjacent blades meet at their bases so even at field scale some
        // foreground pixels have four flat neighbours for precision checks.
        const float x=column*.18f,z=row*.10f;
        const float height=.40f+.04f*row;
        const float lean=column*.045f,side=row<0?-1.f:1.f;
        const auto vertex=[&](float u,float v) {
            const Vector3 p{x+lean*v+(u-.5f)*(.18f+.045f*v),height*v,z+side*.75f*height*v};
            lo={std::min(lo.X,p.X),std::min(lo.Y,p.Y),std::min(lo.Z,p.Z)};
            hi={std::max(hi.X,p.X),std::max(hi.Y,p.Y),std::max(hi.Z,p.Z)};
            const float shade=row<0?.8f:1.f;
            for(float value:{p.X,p.Y,p.Z,0.f,.6f,-side*.8f,u,v,shade,shade,shade,1.f})
                Append(mesh.Bytes,std::bit_cast<std::uint32_t>(value));
            ++mesh.VertexCount;
        };
        const float left=side>0?0.f:1.f,right=1.f-left;
        vertex(left,0);vertex(left,.6f);vertex(right,0);
        vertex(right,0);vertex(left,.6f);vertex(right,.6f);
        vertex(left,.6f);vertex(.5f,1);vertex(right,.6f);
    }
    mesh.IndexOffset=mesh.Bytes.size();
    mesh.IndexCount=mesh.VertexCount;
    for(unsigned i=0;i<mesh.VertexCount;++i)Append(mesh.Bytes,i);
    mesh.Sections={{0,mesh.IndexCount,0}};
    mesh.LocalBounds={(lo+hi)*.5f,(hi-lo)*.5f};
    return mesh;
}

class Assets final:public IRuntimeResourceProvider {
public:
    // Stable identities are shared by the writer and the cold-open process.
    const ResourceReference GrassMesh{"4f6fab80591f440fa9c73881ea2ba745",1};
    const ResourceReference GrassMaterial{"9a269cc783504b6185d854dec3b52f2e",1};
    const ResourceReference DenseMesh{"b02f1b5ae167463a9a24c7ed9ba1565c",1};
    static constexpr unsigned Rings=64;
    Bounds GrassBounds() const {return _Grass.LocalBounds;}
    std::uint64_t GetRevision() const override {return 1;}
    bool LoadMesh(const ResourceReference& ref,MeshRenderData& out,std::string& error) override {
        if(ref==GrassMesh){out=_Grass;return true;}
        if(ref==DenseMesh){out=VegetationTestGeometry::RoundedMesh(Rings);return true;}
        out={};error="Unknown vegetation mesh "+ref.Guid;return false;
    }
    bool LoadMaterial(const ResourceReference& ref,MaterialRenderData& out,std::string& error) override {
        out={};
        if(ref!=GrassMaterial){error="Unknown vegetation material "+ref.Guid;return false;}
        out.ShadingModel=MaterialShadingModel::Lit;
        out.BaseColor={.18f,.52f,.08f,1};
        out.Roughness=.85f;
        out.DoubleSided=true;
        out.EnableGPUInstancing=true;
        return true;
    }
    bool LoadTexture(const ResourceReference& ref,TextureRenderData& out,std::string& error) override {
        out={};error="Vegetation benchmark has no texture "+ref.Guid;return false;
    }
private:
    const MeshRenderData _Grass=MakeGrassMesh();
};
}
