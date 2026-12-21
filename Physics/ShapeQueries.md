# Runtime 场景形状查询

要判断一段路径能否容纳给定体积，使用 [IPhysicsShapeQueries](../Api/RuntimePhysicsApi.h)。
调用方给出独立的球、胶囊或盒子，无需给场景增加对象或刚体。要检查已有刚体按碰撞矩阵能移动多远，使用 `IRigidbodySweep::Sweep`。

## 调用和结果

在 Runtime 所属线程从 `IGRuntime` 借用扩展，Runtime 释放时扩展随之失效。下面的例子检查竖直胶囊沿世界位移的第一个命中，排除指定对象。

```cpp
#include "RuntimePhysicsApi.h"
#include <cstdint>
#include <string>

using namespace GRuntime;

bool FirstContact(IGRuntime& runtime, IScene& scene, WorldPoint center,
                  Vector3d movement, std::uint64_t ignoreObject,
                  PhysicsShapeHit& hit, std::string& error) {
    auto* queries = dynamic_cast<IPhysicsShapeQueries*>(&runtime);
    if (!queries) {
        hit = {};
        error = "Shape queries unavailable";
        return false;
    }
    PhysicsQueryShape shape{center, {}, CapsuleColliderShape{0.3f, 1.8f, PhysicsAxis::Y}};
    PhysicsQuerySettings filter;
    filter.IgnoredObjectIDs.push_back(ignoreObject);
    return queries->CastShape(&scene, shape, movement, hit, filter, error);
}
```

返回 `true` 表示有命中。返回 `false` 时单结果重置为默认值，多结果容器清空。
`error` 为空代表正常未命中，包括掩码为零或所有候选都已失效。非空表示查询失败，应检查调用线程、构建或关闭状态、场景归属、模拟与同步状态、位姿和形状参数。同步失败时还应检查场景内碰撞资源。先修正原因，再重新查询。

## 几何与接触

- [PhysicsQueryShape](../Api/RuntimePhysicsData.h) 的中心和位移使用世界米制双精度值。传入完整位移，方向与长度均有意义。位移和终点必须有限，非零位移也必须能在后端的局部精度内表示。
- 盒子给出三个正的完整边长，球给出正半径。胶囊的完整高度包含两个半球，至少为直径。几何尺寸用米，不继承任何节点缩放。四元数按 XYZW 给出，须有限且可归一化。先确定胶囊局部轴，再应用世界旋转，平移期间朝向固定。
- `OverlapShape` 等价于零位移。初始穿透超过 0.1 毫米才计为重叠。正深度命中在向外移动时仍保留，`InitialOverlap` 为真，`Fraction` 和 `Distance` 为零。单纯相切和沿切线擦过均不计入重叠。从贴合位置向内移动会在比例零命中，此时 `InitialOverlap` 为假。
- `PhysicsShapeHit::Position` 是目标表面的世界接触点，`Normal` 从目标指向查询形状。查询中心到达的位置由起点加位移乘 `Fraction` 得到。`Distance` 和 `PenetrationDepth` 都以米计。
- 换用 `std::vector<PhysicsShapeHit>` 可取全部命中。每个目标碰撞体只保留一项，按位移比例升序、初始穿透深度降序、对象和组件实例号升序排列。单结果取相同顺序的首项，因此重叠查询返回穿透最深的一项。

## 筛选与有效期

`PhysicsQuerySettings` 使用目标碰撞体所属对象的层和触发标记。默认排除第 1 层和触发器。显式掩码独立于项目碰撞矩阵。忽略列表使用本世界当前场景的对象实例号。忽略刚体宿主会排除挂接到该刚体的所有叶碰撞体，独立的后代刚体仍可命中。只忽略某个叶对象会保留同一复合体的其他叶对象。

命中带有场景、对象和组件的运行时实例号。结果是值副本，可在对象销毁后读取数值。若要据此访问组件，调用方须在原 Runtime 重新核对三项身份和当前有效状态。不要把实例号当作跨世界标识、文档 FileID 或持有对象的凭证。

## 同步时序

[Runtime 入口](../RuntimePhysics.cpp) 校验调用上下文，[查询适配](PhysicsQueries.cpp) 负责场景检查、姿态换算、过滤和身份映射。几何求交由 GPhysics 执行。

| 查询时机 | 可见状态 |
| --- | --- |
| 未开始执行 | 按当前场景同步几何，不推进时间，不发布物理事件。 |
| 执行中 | 读取最近一次同步的模拟快照。暂停或尚无有效快照的场景返回错误。启动时首批脚本初始化完成后才准备物理世界。 |
| 固定步前及脚本 FixedUpdate | 已排队的 MoveKinematic 目标仍待处理。查询不会提前执行这些命令。 |
| 成功的固定步后 | 读取本步物理位姿，显示插值不会改变结果。 |

新组件、几何修改、位姿、层和触发标记需等待同步。宿主可在回调和构建范围外调用 `SynchronizePhysics`。已移除、待移除、禁用、离开场景或层级失活的目标立即跳过。同一对象上替换的组件有独立实例号，旧快照不能命中新组件。

## 复验

在已启用 `GRUNTIME_BUILD_TESTS` 的独立 Runtime 构建目录执行以下命令。

```text
cmake --build . --config Release --target RuntimeShapeQueryChecks
ctest -C Release -R "^Runtime\.ShapeQueries$" --output-on-failure
```

[专项测试](../Tests/RuntimeShapeQueryChecks.cpp) 用公开 SDK 创建真实场景，覆盖复合刚体、层与触发器、0 和正负 10/100 公里、旋转和斜向位移、相切与初始重叠、固定步时序、组件替换与销毁、跨世界误用及错误清空。
