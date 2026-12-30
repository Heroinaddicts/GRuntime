#include "GRuntimeApi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <typeindex>
#include <map>

static void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
static void CheckSimulationHz() {
    const GRuntime::RuntimeProjectSettings defaults;
    Check(defaults.SimulationHz==60,"New settings must default to 60 simulation steps per second");
    auto settings=defaults;
    std::string error;
    for(std::uint32_t hz=15;hz<=120;++hz) {
        settings.SimulationHz=hz;
        error="stale";
        Check(GRuntime::ValidateProjectSettings(settings,error)&&error.empty(),"Valid SimulationHz rejected");
        Check((settings==defaults)==(hz==60),"SimulationHz missing from settings equality");
    }
    for(auto hz:{0u,14u,121u,0xffffffffu}) {
        settings.SimulationHz=hz;
        error.clear();
        Check(!GRuntime::ValidateProjectSettings(settings,error)&&error.find("SimulationHz")!=std::string::npos&&
              settings.SimulationHz==hz,"Invalid SimulationHz was accepted or rewritten");
    }
}
static bool Near(float a, float b) { return std::fabs(a-b) < 0.0002f; }
static void CheckCameraDepth() {
    using namespace GRuntime;
    constexpr float n=.1f, f=10000;
    for(bool perspective : {true,false}) {
        Mat4 p;
        Check(perspective?TryMakePerspective(Pi/3,16.f/9,n,f,p):TryMakeOrthographic(10,16.f/9,n,f,p),
              "Cannot build camera projection");
        double previous=2;
        for(double distance : {double(n),1.,100.,1000.,1000.002,5000.,double(f)}) {
            const auto clip=Mat4d(p)*Vector4d{0,0,-distance,1};
            const double depth=clip.Z/clip.W;
            const double expected=(f-distance)/(f-double(n))*(perspective?n/distance:1.);
            Check(depth<previous && std::fabs(depth-expected)<1e-7,"Depth is not monotonically reversed");
            previous=depth;
            const float storedDepth=static_cast<float>(std::clamp(depth,0.,1.));
            double reconstructed=0;
            Check(TryReconstructViewDepth(p,storedDepth,reconstructed) &&
                  std::fabs(reconstructed-distance)<(perspective?.0005:.002),"D32 axial depth reconstruction failed");
        }
        double untouched=23;
        Check(!TryReconstructViewDepth(p,-.1,untouched)&&!TryReconstructViewDepth(p,1.1,untouched)&&
              !TryReconstructViewDepth(p,std::numeric_limits<double>::quiet_NaN(),untouched)&&untouched==23,
              "Invalid depth changed the output");
        p(2,1)=.25f;
        Check(!TryReconstructViewDepth(p,.5,untouched)&&untouched==23,"Oblique depth needs pixel coordinates");
    }
    Mat4 projection;
    double depth=-1;
    Check(TryMakeOrthographic(8,1,0,500,projection)&&TryReconstructViewDepth(projection,1,depth)&&depth==0,
          "Zero-near orthographic camera failed");
}
static void CheckWorldPrecision() {
    using namespace GRuntime;
    static_assert(!std::is_convertible_v<Vector3d,Vector3> && !std::is_convertible_v<Mat4d,Mat4>);
    static_assert(!std::is_convertible_v<WorldPoint,Vector3d> && !std::is_convertible_v<Vector3d,WorldPoint>);
    constexpr double step=0.0005;
    for (double metres : {0.,10000.,100000.}) {
        const WorldPoint base{metres,-metres,metres};
        const auto parent=RuntimeMath::ComposeTRSd(base-WorldPoint{},{0,0,.70710677f,.70710677f},{2,3,4});
        const auto child=RuntimeMath::ComposeTRSd({step,step,step},{},{1,1,1});
        const auto world=parent*child;
        const auto expected=base+Vector3d{-3*step,2*step,4*step};
        Check((world.Translation()-expected).Length()<1e-8,"Double hierarchy discarded submillimetre translation");
        Mat4d inverse;
        Check(RuntimeMath::TryInverseAffine(parent,inverse),"Double affine inverse failed");
        const auto recovered=inverse.TransformPoint(world.Translation());
        Check((recovered-WorldPoint{step,step,step}).Length()<1e-8,"Inverse lost a small local offset");
        const WorldRay ray{base,{0,-1,0}};
        const WorldBounds bounds{base,{step,step,step}};
        Check(ray.GetPoint(step).Y==bounds.Min().Y && bounds.Max().X==base.X+step,"World ray/bounds were narrowed");
        Mat4d view;
        Check(TryMakeLookAt(base,base+Vector3d{step,0,0},{0,1,0},view),"Double LookAt rejected nearby target");
        const auto mapped=view.TransformPoint(base+Vector3d{step,0,0});
        Check((mapped-WorldPoint{0,0,-step}).Length()<1e-8,"Camera aim lost a nearby target");
    }
    Mat4 unchanged;
    Mat4d large;
    large(0,3)=std::numeric_limits<double>::max();
    Check(!RuntimeMath::TryNarrow(large,unchanged) && unchanged(0,3)==0,"Unrepresentable conversion changed output");
}
template<typename T>
constexpr bool HasPublicComponentLifecycle = requires(T& component) {
    component.OnCreate(nullptr);
    component.OnInitialized(nullptr);
    component.Update(nullptr,0.f);
    component.FixedUpdate(nullptr,0.f);
    component.OnRelease(nullptr);
};
static void CheckVector(GRuntime::Vector3 a, GRuntime::Vector3 b) {
    Check(Near(a.X,b.X) && Near(a.Y,b.Y) && Near(a.Z,b.Z), "Vector mismatch");
}
static void CheckMatrix(const GRuntime::Mat4& a, const GRuntime::Mat4& b) {
    for (std::size_t i=0; i<16; ++i) Check(Near(a.Data[i],b.Data[i]), "Matrix mismatch");
}
static GRuntime::Mat4 Rotation(GRuntime::Quaternion q) {
    GRuntime::Mat4 m;
    m(0,0)=1-2*(q.Y*q.Y+q.Z*q.Z); m(0,1)=2*(q.X*q.Y-q.Z*q.W); m(0,2)=2*(q.X*q.Z+q.Y*q.W);
    m(1,0)=2*(q.X*q.Y+q.Z*q.W); m(1,1)=1-2*(q.X*q.X+q.Z*q.Z); m(1,2)=2*(q.Y*q.Z-q.X*q.W);
    m(2,0)=2*(q.X*q.Z-q.Y*q.W); m(2,1)=2*(q.Y*q.Z+q.X*q.W); m(2,2)=1-2*(q.X*q.X+q.Y*q.Y);
    return m;
}

// 测试实现只存在于测试程序。外部调用仅拿到抽象接口，不能 new IImageComponent。
class Image final : public GRuntime::IImageComponent {
public:
    explicit Image(GRuntime::IGameObject* owner) : IImageComponent(owner) {}
    const std::type_info& GetComponentType() const override { return typeid(GRuntime::IImageComponent); }
    const char* GetTypeName() const override { return "GRuntime.Image"; }
    GRuntime::ResourceReference GetTexture() const override { return Texture; }
    void SetTexture(const GRuntime::ResourceReference& value) override { Texture=value; }
    GRuntime::Color GetColor() const override { return Tint; }
    void SetColor(GRuntime::Color value) override { Tint=value; }
    GRuntime::Rect GetUVRect() const override { return UV; }
    void SetUVRect(const GRuntime::Rect& value) override { UV=value; }
    GRuntime::ResourceReference Texture;
    GRuntime::Color Tint;
    GRuntime::Rect UV{{0,0},{1,1}};
};

class Object final : public GRuntime::IGameObject {
public:
    ~Object() override { for (auto& entry:Components) delete entry.second; }
    std::uint64_t GetInstanceID() const override { return 1; }
    const std::string& GetName() const override { return Name; }
    void SetName(const std::string& name) override { Name=name; }
    std::uint8_t GetLayer() const override {return Layer;}
    bool SetLayer(std::uint8_t value) override {if(value>=32)return false;Layer=value;return true;}
    std::uint64_t GetTagID() const override {return 0;}
    const std::string& GetTag() const override {return Tag;}
    bool SetTagID(std::uint64_t id) override {return id==0;}
    bool SetTag(const std::string& name) override {return name==Tag;}
    bool CompareTag(const std::string& name) const override {return name==Tag;}
    GRuntime::StaticFlags GetStaticFlags() const override {return Static;}
    bool SetStaticFlags(GRuntime::StaticFlags value) override {
        if(!GRuntime::IsValidStaticFlags(value))return false;Static=value;return true;
    }
    GRuntime::IScene* GetScene() const override { return nullptr; }
    IGameObject* Parent() const override { return nullptr; }
    bool SetParent(IGameObject*, bool) override { return false; }
    std::size_t GetChildCount() const override { return 0; }
    IGameObject* GetChild(std::size_t) const override { return nullptr; }
    IGameObject* FindChild(const std::string&) const override { return nullptr; }
    void ForeachChild(const fForeachChildCallback&) const override {}
    bool AddChild(IGameObject*, bool) override { return false; }
    bool RemoveChild(IGameObject*, bool) override { return false; }
    bool SetSiblingIndex(std::size_t) override { return false; }
    void SetActive(bool value) override { Active=value; }
    bool IsActiveSelf() const override { return Active; }
    bool IsActiveInHierarchy() const override { return Active; }
    GRuntime::ITransformComponent* GetTransform() const override { return nullptr; }
    std::size_t GetComponentCount() const override { return Components.size(); }
    GRuntime::IComponent* GetComponentAt(std::size_t index) const override {
        for(const auto& entry:Components) if(index--==0) return entry.second;
        return nullptr;
    }
    void ForeachComponent(const fForeachComponentCallback& callback) const override {
        if(callback) for(const auto& entry:Components) callback(entry.second);
    }
private:
    GRuntime::IComponent* AddComponent(const std::type_info& type) override {
        if(auto* existing=GetComponent(type)) return existing;
        if(type!=typeid(GRuntime::IImageComponent)) return nullptr;
        auto* image=new Image(this);
        Components.emplace(std::type_index(type),image);
        return image;
    }
    GRuntime::IComponent* GetComponent(const std::type_info& type) const override {
        const auto found=Components.find(std::type_index(type));
        return found==Components.end()?nullptr:found->second;
    }
    bool RemoveComponent(const std::type_info& type) override {
        const auto found=Components.find(std::type_index(type));
        if(found==Components.end()) return false;
        delete found->second; Components.erase(found); return true;
    }
    std::string Name;
    std::uint8_t Layer=0;
    GRuntime::StaticFlags Static=GRuntime::StaticFlags::None;
    std::string Tag="Untagged";
    bool Active=true;
    std::map<std::type_index,GRuntime::IComponent*> Components;
};

int main() {
    try {
        CheckSimulationHz();
        static_assert(!HasPublicComponentLifecycle<GRuntime::IComponent>);
        static_assert(sizeof(GRuntime::Vector2)==8);
        static_assert(sizeof(GRuntime::Vector3)==12);
        static_assert(sizeof(GRuntime::Vector4)==16);
        static_assert(sizeof(GRuntime::Mat3)==36);
        static_assert(sizeof(GRuntime::Mat4)==64);
        CheckWorldPrecision();
        static_assert(sizeof(GRuntime::Quaternion)==16);
        static_assert(GRuntime::IsValidStaticFlags(GRuntime::StaticFlags::Everything));
        static_assert((GRuntime::StaticFlags::ContributeGI|GRuntime::StaticFlags::BatchingStatic)!=GRuntime::StaticFlags::None);
        Object implementation;
        GRuntime::IGameObject* object=&implementation;
        auto* image=object->AddComponent<GRuntime::IImageComponent>();
        Check(image && image->GetGameObject()==object, "Factory did not bind owner");
        Check(image==object->GetComponent<GRuntime::IImageComponent>() &&
              image==object->AddComponent<GRuntime::IImageComponent>(), "Interface type lookup/duplicate mismatch");
        Check(!object->AddComponent<GRuntime::IMeshComponent>(), "Unsupported interface created");
        image->SetTexture({"0123456789abcdef0123456789abcdef",7});
        Check(image->GetTexture().LocalID==7, "Resource identity lost");
        Check(object->RemoveComponent<GRuntime::IImageComponent>() &&
              !object->GetComponent<GRuntime::IImageComponent>(), "Component removal failed");

        GRuntime::CoordinateConversion conversion;
        const GRuntime::CoordinateSystem right{
            GRuntime::Handedness::RightHanded,GRuntime::Axis::PositiveY,GRuntime::Axis::NegativeZ,0.01f};
        Check(GRuntime::CoordinateConversion::TryCreate(right,GRuntime::RuntimeCoordinates,conversion), "RH source conversion failed");
        CheckVector(conversion.ConvertPosition({100,200,300}),{1,2,-3});
        CheckVector(conversion.ConvertDirection({0,0,1}),{0,0,-1});
        Check(conversion.ReversesWinding,"Handedness did not flag winding");
        CheckVector(conversion.ConvertBounds({{100,200,300},{10,20,30}}).Extents,{0.1f,0.2f,0.3f});
        const auto convertedPlane=conversion.ConvertPlane({{0,0,1},-300});
        Check(Near(convertedPlane.SignedDistance({1,2,-3}),0),"Plane offset conversion failed");
        const GRuntime::Ray ray{{100,200,300},{0,0,1}};
        const auto convertedRay=conversion.ConvertRay(ray);
        CheckVector(convertedRay.GetPoint(conversion.ConvertDistance(200)),conversion.ConvertPosition(ray.GetPoint(200)));

        // 穷举 48 种合法轴/手性约定的两两换基，检查逆变换、方向、旋转和节点矩阵。
        std::array<GRuntime::CoordinateSystem,48> systems{};
        std::size_t count=0;
        for(int hand=0;hand<2;++hand) for(int up=0;up<6;++up) for(int forward=0;forward<6;++forward) {
            GRuntime::CoordinateSystem system{static_cast<GRuntime::Handedness>(hand),
                static_cast<GRuntime::Axis>(up),static_cast<GRuntime::Axis>(forward),hand==0?1.0f:0.01f};
            if(GRuntime::CoordinateConversion::TryCreate(system,GRuntime::RuntimeCoordinates,conversion)) systems[count++]=system;
        }
        Check(count==48,"Unexpected coordinate combinations");
        GRuntime::Quaternion rotation;
        Check(GRuntime::Quaternion(1,2,3,4).TryNormalize(rotation),"Quaternion normalization failed");
        const auto sourceRotation=Rotation(rotation);
        for(const auto& source:systems) for(const auto& target:systems) {
            GRuntime::CoordinateConversion reverse;
            Check(GRuntime::CoordinateConversion::TryCreate(source,target,conversion) &&
                  GRuntime::CoordinateConversion::TryCreate(target,source,reverse),"Pair conversion failed");
            CheckVector(reverse.ConvertPosition(conversion.ConvertPosition({1,2,3})),{1,2,3});
            CheckVector(reverse.ConvertDirection(conversion.ConvertDirection({4,5,6})),{4,5,6});
            CheckMatrix(conversion.Matrix*conversion.InverseMatrix,GRuntime::Mat4{});
            GRuntime::Quaternion converted;
            Check(conversion.TryConvertRotation(rotation,converted),"Rotation conversion failed");
            CheckMatrix(Rotation(converted),conversion.ConvertTransform(sourceRotation));
            auto local=sourceRotation; local(0,3)=1; local(1,3)=2; local(2,3)=3;
            auto parent=sourceRotation; parent(0,3)=4;
            CheckMatrix(conversion.ConvertTransform(parent*local),conversion.ConvertTransform(parent)*conversion.ConvertTransform(local));
        }
        const auto unchanged=conversion.Matrix;
        auto invalid=GRuntime::RuntimeCoordinates; invalid.Forward=invalid.Up;
        Check(!GRuntime::CoordinateConversion::TryCreate(invalid,GRuntime::RuntimeCoordinates,conversion),"Parallel axes accepted");
        CheckMatrix(unchanged,conversion.Matrix);
        invalid=GRuntime::RuntimeCoordinates; invalid.MetersPerUnit=0;
        Check(!GRuntime::CoordinateConversion::TryCreate(invalid,GRuntime::RuntimeCoordinates,conversion),"Zero unit accepted");

        GRuntime::Mat4 view,projection;
        Check(GRuntime::TryMakeLookAt({0,0,3},{0,0,0},{0,1,0},view),"LookAt failed");
        const auto origin=view*GRuntime::Vector4(0,0,0,1);
        Check(Near(origin.Z,-3)&&Near(origin.W,1),"Camera position mapping failed");
        Check(!GRuntime::TryMakeLookAt({0,0,0},{0,0,0},{0,1,0},view),"Degenerate camera accepted");
        Check(GRuntime::TryMakePerspective(GRuntime::DegreesToRadians(60),1.5f,0.1f,100,projection),"Perspective failed");
        const auto near=projection*GRuntime::Vector4(0,0,-0.1f,1);
        const auto far=projection*GRuntime::Vector4(0,0,-100,1);
        CheckCameraDepth();
        Check(Near(near.Z/near.W,1)&&Near(far.Z/far.W,0),"Reverse camera depth mismatch");
        const auto legacy=GRuntime::AdaptProjection(projection,GRuntime::ClipDepthRange::MinusOneToOne,true);
        const auto legacyNear=legacy*GRuntime::Vector4(0,0,-0.1f,1);
        const auto legacyFar=legacy*GRuntime::Vector4(0,0,-100,1);
        Check(Near(legacyNear.Z/legacyNear.W,1)&&Near(legacyFar.Z/legacyFar.W,-1),"Backend depth adaptation failed");
        Check(!GRuntime::TryMakePerspective(0,1,0.1f,100,projection),"Invalid FOV accepted");
        Check(GRuntime::TryMakeOrthographic(10,2,0.1f,100,projection),"Orthographic failed");
        Check(Near((projection*GRuntime::Vector4(0,0,-.1f,1)).Z,1)&&
              Near((projection*GRuntime::Vector4(0,0,-100,1)).Z,0),"Orthographic reverse depth mismatch");
        const GRuntime::Viewport viewport{{{10,20},{800,600}}};
        CheckVector(viewport.NdcToScreen({-1,1,0}),{10,20,0});
        GRuntime::Vector3 ndc;
        Check(viewport.TryScreenToNdc(viewport.NdcToScreen({0.2f,-0.3f,0.7f}),ndc),"Screen conversion failed");
        CheckVector(ndc,{0.2f,-0.3f,0.7f});
        Check(GRuntime::Vector3(0,0,0).TryNormalize(ndc)==false,"Zero direction normalized");
        std::cout << "PASS abstract component API, resource references, 2304 coordinate pairs, quaternion/transform conversion, projection and screen mapping\n";
        return 0;
    } catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
