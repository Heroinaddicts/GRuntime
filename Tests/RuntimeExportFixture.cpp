#include "GRuntimeExport.h"
#include <cstdlib>

// 仅供加载器测试，明确不实现场景/对象业务，不进入发布动态库。
class ExportFixture final : public GRuntime::IGRuntime {
public:
    GRuntime::IRuntimeViewport* CreateViewport(const GRuntime::NativeWindow&,GRuntime::IRuntimeResourceProvider*,std::string&) override {return nullptr;}
    GRuntime::IRuntimeViewport* CreateOffscreenRenderer(std::uint32_t,std::uint32_t,GRuntime::IRuntimeResourceProvider*,std::string&) override {return nullptr;}
    GRuntime::IScene* CreateScene(const std::string&) override { return nullptr; }
    bool DestroyScene(GRuntime::IScene*) override { return false; }
    std::size_t GetSceneCount() const override { return 0; }
    GRuntime::IScene* GetScene(std::size_t) const override { return nullptr; }
    GRuntime::IGameObject* QueryGameObject(std::uint64_t) const override { return nullptr; }
    const GRuntime::RuntimeProjectSettings& GetProjectSettings() const override {return Settings;}
    bool CanApplyProjectSettings(const GRuntime::RuntimeProjectSettings& value,std::string& error) const override {return GRuntime::ValidateProjectSettings(value,error);}
    bool SetProjectSettings(const GRuntime::RuntimeProjectSettings& value,std::string& error) override {if(!CanApplyProjectSettings(value,error))return false;Settings=value;return true;}
    GRuntime::IGameObject* FindGameObjectWithTag(const std::string&,const GRuntime::IScene*) const override {return nullptr;}
    std::vector<GRuntime::IGameObject*> FindGameObjectsWithTag(const std::string&,const GRuntime::IScene*) const override {return {};}
    GRuntime::RuntimeProjectSettings Settings;
    bool RegisterListener(GRuntime::IRuntimeListener*) override { return false; }
    void UnregisterListener(GRuntime::IRuntimeListener*) override {}
    bool RegisterAnimatorOperationObserver(GRuntime::IRuntimeAnimatorOperationObserver*) override { return false; }
    void UnregisterAnimatorOperationObserver(GRuntime::IRuntimeAnimatorOperationObserver*) override {}
    bool IsExecuting() const override { return false; }
    bool BeginConstruction(std::string& error) override { error.clear();return true; }
    bool EndConstruction(std::string& error) override { error.clear();return true; }
    bool EndFrame(std::string& error) override { error.clear();return true; }
    void AdvanceFrame(float,std::uint32_t,float) override {}
    void Update(float) override {}
    void Render() override {}
};

extern "C" GRUNTIME_API unsigned
GRUNTIME_CALL GetGRuntimeAbiVersion() noexcept {
#if defined(GAMESPROUT_TEST_MISMATCHED_SDK)
    return GRuntime::RuntimeABIVersion - 1u;
#else
    return GRuntime::RuntimeABIVersion;
#endif
}

#if defined(_WIN32) && defined(_MSC_VER) && !defined(GRUNTIME_STATIC_LINK)
extern "C" GRUNTIME_API unsigned
GRUNTIME_CALL GetGRuntimeMsvcAbi() noexcept {
#if defined(GAMESPROUT_TEST_MISMATCHED_ABI)
    return GRuntime::RuntimeMsvcAbi ^ 2u;
#else
    return GRuntime::RuntimeMsvcAbi;
#endif
}
#endif

extern "C" GRUNTIME_API GRuntime::IGRuntime*
GRUNTIME_CALL CreateGRuntime() noexcept {
#if defined(GAMESPROUT_TEST_MISMATCHED_ABI) || defined(GAMESPROUT_TEST_MISMATCHED_SDK)
    // ABI validation must reject this library before the factory is called.
    std::abort();
#elif defined(GAMESPROUT_TEST_NULL_FACTORY)
    return nullptr;
#else
    try { return new ExportFixture(); }
    catch (...) { return nullptr; }
#endif
}
