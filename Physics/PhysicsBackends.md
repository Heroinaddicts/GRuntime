# 选择运行时物理后端

每个 `IGRuntime` 有一份 [RuntimeProjectSettings](../Api/RuntimeProjectSettings.h)。新建设置的 `PhysicsBackend` 取公开常量 `GRuntime::DefaultPhysicsBackend`。它由编译目标决定，macOS 选 `PhysicsBackend::Jolt`，其他平台（包括 Windows、Linux、iOS）选 `PhysicsBackend::PhysX`，使用 NVIDIA PhysX 的 CPU 实现。已保存的有效项目选择保持原值。同一进程可以同时保有两种 Runtime 实例。同一实例的全部场景、碰撞调试和网格烹制共用一次选择。

## 加载与停止播放后切换

1. 宿主解析项目设置以及本次加载的覆盖值，向 Runtime 传入最终枚举。Runtime 不读写项目文件或进程参数。
2. 在所属线程、无回调或构造操作的安全点调用 [SetProjectSettings](../Api/GRuntimeApi.h)。沿用平台默认值时也要检查返回值。`CanApplyProjectSettings` 预检整份设置和目标后端的实际可用性，保留正在使用的物理世界与设置。`ValidateProjectSettings` 仅验证值，无法判断当前 SDK 的可用性。
3. 非法枚举、未编入或初始化失败都会返回 `false` 并写入 `error`，原有标签、层、渲染和物理设置保持不变。调用方应停止本次加载并展示原因。裁剪构建不改变平台默认值。若未编入默认引擎，首次使用前必须显式选择可用后端。例如 Windows 只编入 Jolt 时，新设置仍默认 PhysX，直接应用会失败。
4. 播放期间即使在两帧之间也不能换后端。先完成 `EndExecution`，在同一实例上修改设置副本并调用 `SetProjectSettings`。已使用场景查询、同步、碰撞线框或离线烹制器的实例也可直接切换。成功后 `GetProjectSettings()` 立即返回新值，无需重开。
5. 提交时退役旧物理世界、接触、烹制缓存和未送达的物理步错误。保留场景、未保存的变换与组件配置、对象标识和碰撞订阅。各视口下次绘制碰撞线框时淘汰旧后端几何，渲染网格可继续复用。新世界在同步、查询或播放时按需创建，提交设置本身不会遍历场景重新烹制。只修改其他设置时保留已有物理系统。

用 `IPhysicsBackendProbe` 可单独检查后端是否编入且能启动。探测成功时清空错误，失败时给出原因。它只创建临时探测世界，不修改当前项目设置、物理世界和缓存。通过探测不代表当前执行时机允许切换，提交前仍需检查实际设置结果。只在需要确认候选值时调用，避免按帧轮询。接口借用自 Runtime，不能跨实例销毁持有。

下面的示例区分独立探测与为当前实例选定后端两个操作。

```cpp
#include "GRuntimeApi.h"
#include <string>

bool ProbeCandidate(const GRuntime::IGRuntime& runtime, GRuntime::PhysicsBackend backend,
                   std::string& error) {
    const auto* probe = dynamic_cast<const GRuntime::IPhysicsBackendProbe*>(&runtime);
    if (!probe) {
        error = "Physics backend probe unavailable";
        return false;
    }
    return probe->IsPhysicsBackendAvailable(backend, error);
}

bool PrepareCooking(GRuntime::IGRuntime& runtime, GRuntime::PhysicsBackend backend,
                    GRuntime::MeshCollisionCooker& cooker, std::string& error) {
    cooker = {};
    auto settings = runtime.GetProjectSettings();
    settings.PhysicsBackend = backend;
    if (!runtime.SetProjectSettings(settings, error))
        return false;
    cooker = runtime.GetMeshCollisionCooker();
    if (!cooker.Cook || !cooker.Format) {
        error = "Selected physics backend has no available mesh cooker";
        return false;
    }
    return true;
}
```

## 烹制与恢复

在所属线程获取烹制器。不可用时 `Cook` 为空指针且 `Format` 为零。两个后端使用不同的静态函数和格式标识。可将函数和标识按值交给后台任务，函数不借用原 Runtime，调用期间必须保持动态库已加载。任务自行持有 [MeshCollisionBakeInput](../Api/RuntimeResourceApi.h) 中字节视图的底层存储，分别提供输出和错误字符串。

缓存键必须包含源网格身份、修订和 `Format`。PhysX 网格烹制产物已升至版本 2，保留所有三角形边用于接触生成。版本 1 的三角网格与凸包产物均无法直接恢复，需从源几何重新烹制。调用方使用当前烹制器提供的 `Format` 判断失效，不能把版本号作为缓存键。项目设置格式、Runtime ABI 和脚本 ABI 均未因此改变。切换前已复制的函数仍使用旧后端，已在执行的任务可完成。切换后重新获取烹制器，发布任务结果前复核格式，避免把旧产物发布到新格式的缓存。烹制后分别检查 `Triangle` 与 `Convex`。有效的渲染几何可能不适合其中一种碰撞形状，对应产物允许为空。

[网格碰撞接入](PhysicsMeshColliders.cpp) 只用当前后端恢复产物。若产物不匹配、不可用或变换无法直接表示，按原有资源接口读取源几何并交给当前后端重新烹制。资源提供方明确报告加载失败时，同步或查询失败并传出错误。此路径不改用另一个引擎。

## 场景同步与失效

[物理世界同步](PhysicsWorldSync.cpp)在首次同步时按场景树的广度优先顺序记录刚体和碰撞体所在节点的实例 ID，同时标记这些节点及其祖先。索引包括尚未激活的分支和禁用的组件。每次生成物理请求时仍按当前层级激活状态、组件启用状态及刚体边界确定有效形状。

- [变更处理](RuntimePhysicsSystem.cpp)按节点判断挂接事件。挂接整棵子树会逐节点通知，后续新增物理组件也会单独通知。仅含显示组件的子树挂接、移除、换父、显隐或改层时，沿用已有物理快照。
- 物理组件增删、物理子树挂接、销毁或换父后，下次同步重新遍历场景树建立索引。同级排序变化在下一次完整同步时反映到形状顺序。物理分支启停、碰撞层或组件设置变化可沿用索引，重新生成物理请求。
- 静态变换仍通过祖先依赖定位受影响的刚体。碰撞矩阵、资源提供方及依赖资源修订仍参与快照校验。查询或显式同步遇到无效输入时，修正后可再次调用。固定步内的恢复条件见下文。
- 场景销毁命令实际执行或创作场景被暂存时，立即释放该场景的后端世界、碰撞体双向映射和按碰撞体缓存的网格形状。仅因编辑态查询创建的世界也按此规则处理。共享资源及其他场景的映射继续有效。恢复创作场景后，首次查询或同步按需重建世界。

### 固定步与表现位姿

`RuntimeProjectSettings::SimulationHz` 是每秒固定模拟步数，整数范围为 15 至 120，新建设置默认 60。宿主在所属线程调用 `SetProjectSettings`，成功后从 `GetProjectSettings()` 读取生效值，以 `1.0 / SimulationHz` 秒为一步累计时间，向 `AdvanceFrame` 传入本帧步数和步长。显示帧率可独立选择，Runtime 不另行调度固定步或改写调用方传入的步长。

修改频率须先停止执行并退出回调。执行期间即使在帧间，变更频率的预检和提交也都会失败，保留整份原设置。保持频率不变时，碰撞矩阵等设置仍沿用各自的更新规则。宿主切换频率后应重新建立固定步时钟基准，避免沿用旧步长计算出的插值比例。

此字段从 Runtime ABI 12 和脚本模块 ABI 22 开始生效。即使目标平台上的结构体大小没有变化，旧调用方也未初始化该字段。宿主、Runtime 和原生脚本模块须使用同一版 SDK 重新编译。

1. 每批同步在栈上保留最近一次成功求得的基本形状坐标系。减去刚体原点后的碰撞体矩阵、刚体旋转、形状旋转和中心偏移逐位相同时才能复用。胶囊朝向另行匹配轴向。每个形状仍独立读取尺寸、材质、层、掩码及触发设置，网格沿用独立的资源和精度校验。
2. [位姿回写](PhysicsTransformSync.cpp)按层级深度和实例 ID 排序。建立完整物理快照时确定顺序，父刚体先于子刚体写回。同一次回写中连续的同父节点可共用父级逆矩阵。姿态变化仍通知渲染和已登记的属性观察者。
3. 世界遍历结束后才开始[接触派发](PhysicsContactDispatch.cpp)。中途失败时停止遍历，仍按原顺序派发前面已完成步进及位姿回写的世界的接触。每个接触分别检查双方的有效性和当前阶段订阅。仅在该侧有订阅时构造回调数据。先执行的回调仍可修改后续订阅或移除组件。

一次固定步中发生物理错误时，`OnAfterFixedStep` 收到 `Success=false`。场景监听器在通知阶段收到 `ComponentType=GRuntime.Physics` 的 `OperationFailed`。事件的 `SceneID`、`ObjectID` 指向失败场景根，`Error` 包含失败阶段、原因、已完成场景、交给派发器的接触记录数和恢复方式。接触记录数不等于订阅者回调次数。连续相同错误只通知一次，固定步结果逐步报告。

- 尚无世界进入后端步进时，初始化或同步失败可在修正输入后继续。未访问的场景保持原状态。
- 若已有世界完成步进，或后端 `Step` 返回失败，暂停本次会话的物理步进、同步和查询。后端失败时无法假定原世界可复用。位姿回写失败时，报告失败对象及此前已回写对象，保留已发布位姿，不交付本世界的接触并报告扣留数量。暂停期间直接显示逻辑位姿，后续固定步仍返回失败，宿主帧时钟和脚本不会自动停止。
- 宿主在回调外调用 `EndExecution` 清除物理会话，修正原因并根据需要恢复游戏状态，再用 `BeginExecution` 重建物理世界。重启不会重放先前接触，也不承诺回滚已执行的脚本或世界。

[固定步测试](../Tests/RuntimeFixedStepChecks.cpp) 覆盖跨世界中断、回写中断、接触时序与重启。[场景释放测试](../Tests/RuntimePhysicsSceneLifetimeChecks.cpp) 在未启动执行会话时循环查询和销毁，并检查暂存与恢复。可运行 `ctest --test-dir <build> -C Release --output-on-failure -R "^Runtime\.(FixedStepEvents|PhysicsSceneLifetime)$"`。

本地物理表现插值由 [IRigidbodyComponent::SetInterpolate](../Api/RuntimePhysicsApi.h) 逐刚体启用。宿主向四参数 [AdvanceFrame](../Api/GRuntimeApi.h) 传入剩余时间与固定步时长的比值，表现位姿在前后两次已完成的物理步之间插值，带一个固定步的显示延迟。用 `GetPresentationWorldMatrix()` 读取表现位姿，`GetWorldMatrix()` 仍返回逻辑位姿。三参数推进直接显示当前状态。

独立的离散位姿样本可交给 [StateSync::PoseBuffer](../Api/RuntimeStateSync.h)。调用方按严格递增的时间步写入，用 `SampleAt` 在相邻样本间取值，超出范围时取最近端点。调用方负责样本生命周期及应用位置，单纯采样不会改动世界或物理状态。

## 独立验证

当前 Runtime ABI 为 13，脚本模块 ABI 为 23。使用同一套头文件重建 SDK、宿主和脚本。以下命令在引擎仓库根目录执行，将 `<build>` 换成独立构建目录的绝对路径，`<grhi>` 换成包含同架构、同配置 GRHI 与 SDL 动态库的 SDK 目录。离线构建可用 `FETCHCONTENT_SOURCE_DIR_GAMESPROUT_JOLT` 和 `FETCHCONTENT_SOURCE_DIR_GAMESPROUT_PHYSX` 指向固定版本源码根目录，分别包含 `Build/CMakeLists.txt` 和 `physx/include`。

```text
cmake -S GameSprout/GRuntime -B <build> -DCMAKE_BUILD_TYPE=Release -DGRUNTIME_BUILD_TESTS=ON -DGAMESPROUT_SDK_DIRECTORY=<build>/sdk -DGRUNTIME_OUTPUT_DIRECTORY=<build>/sdk -DGAMESPROUT_GRHI_BINARY_DIRECTORY=<grhi> -DGPHYSICS_ENABLE_JOLT=ON -DGPHYSICS_ENABLE_PHYSX=ON
cmake --build <build> --config Release --target RuntimePhysicsBackendChecks RuntimeColliderDebugChecks RuntimeCapsuleTraversalChecks RuntimePhysicsLeafChecks RuntimeStaticPhysicsChecks
ctest --test-dir <build> -C Release -R "^Runtime\.(PhysicsBackends|StaticPhysicsSynchronization|(PhysicsLeaf|CapsuleTraversal)\.(Jolt|PhysX)|ColliderDebugGPU|ColliderDebugPhysXGPU)$" --no-tests=error --output-on-failure
```

双后端桌面构建应发现八项测试。两项 GPU 检查在无法执行时可能以返回码 77 跳过，请单独记录跳过原因。仅通过 CPU 测试不能确认线框已正确绘制。具体条件见 [CTest 注册](../Tests/CMakeLists.txt)。

[Runtime.PhysicsBackends](../Tests/RuntimePhysicsBackendChecks.cpp) 验证同一实例的 Jolt → PhysX → Jolt、回调重入拒绝、两实例并存、形状和射线命中、落球、烹制器脱离实例和跨格式回退。原生预烹制命中时，三角网格和凸包都不读取源几何。交换后端产物后，各自读取一次源几何，落球仍与地面碰撞。[碰撞线框测试](../Tests/RuntimeColliderDebugChecks.cpp) 还验证同一视口切换后的凸包边、渲染资源复用和离屏像素。

[胶囊跨网格测试](../Tests/RuntimeCapsuleTraversalChecks.cpp) 分后端检查动态胶囊的地面支撑、跨独立网格的平路及上下坡扫掠、固定步位姿和真实墙面阻挡。

[场景树变更测试](../Tests/RuntimePhysicsLeafChecks.cpp) 分后端验证碰撞体增删、父级启停、换父、改层和失败恢复。在 500 个运动刚体和初始 64000 个无物理组件的子节点下，每帧执行六个固定步，分别输出五帧中首步耗时的中位数和后五步平均耗时的中位数。计时不含树编辑和帧尾处理。另在十万节点场景中比较显示子树变动与新增碰撞体后的同步开销。[静态同步测试](../Tests/RuntimeStaticPhysicsChecks.cpp) 覆盖静态变换、混合场景和资源失效。

用 `ctest --test-dir <build> -C Release -V -R "^Runtime\.PhysicsLeaf\.(PhysX|Jolt)$"` 查看同一测试内的 `moving_contacts` 数据。500 个直立胶囊各挂 58 个子孙节点，保留重力和地面接触，关闭所在层的层内碰撞，每步写入水平速度。盒形地面与 7 × 7 块三角网格地面各预热 12 步，再取五组各 12 步的平均耗时中位数。`fixed_ms` 覆盖完整的 `FixedUpdate`，包括通知派发，外部设置速度的时间单独排除。每种地面应收到 30000 次位姿通知。另核对接触持续期间的新增与注销订阅、相对速度、子刚体换父后的世界位姿，以及复合形状不同轴向和偏移。

也可每次只关闭一个后端，重新配置并运行 `Runtime.PhysicsBackends`，确认缺失的后端明确失败。单独配置 `Tests` 消费外部 SDK 时，须传入与该 SDK 一致的两个构建选项。
