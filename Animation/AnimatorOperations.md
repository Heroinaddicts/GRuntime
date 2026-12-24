# Animator 显式操作观察与播放状态恢复

当前接口使用 Runtime ABI 11 和脚本模块 ABI 21。

## 目标与边界

同一帧连续两次成功调用 `Play("Idle")`，观察者必须收到两条相同的操作。第一次操作后立即 `Seek`、再 `Pause`，也要按提交顺序分别收到原始参数。录像工具可以按调用顺序保存这些值，编辑工具可以单独读取最终状态。

Runtime 负责本地 Animator 调用、观察与静默状态恢复。Framework 统一负责动作同步、身份映射、传输、回放策略与状态恢复时机。Runtime 不解释使用方身份，不维护业务序号、网络时钟或消息队列。现有属性观察仍可合并，用于提示调用方刷新快照。属性标记、播放时钟和动画标记事件都无法还原每次显式调用。

## 公开签名

[RuntimeAnimationApi.h](../Api/RuntimeAnimationApi.h) 在 `GRuntime` 命名空间定义以下类型。每个事件值拥有自己的字符串和资源引用。

```cpp
enum class AnimatorOperationKind {
    Play, PlayClip, CrossFade, Pause, Resume, Stop, Seek,
    SetSpeed, SetLoop, SetLayerWeight,
    SetFloat, SetInt, SetBool, SetTrigger, ResetTrigger,
    SetClipPlaybackPlaying, SeekClip, StopClip
};

struct AnimatorOperation {
    AnimatorOperationKind Kind{};
    std::uint64_t SceneID{}, ObjectID{}, ComponentInstanceID{};
    std::uint32_t LayerIndex{};
    std::string Name;
    ResourceReference Clip;
    float Seconds{}, NormalizedTime{}, Speed{1}, Weight{};
    double Value{};
    bool Loop{}, Playing{};
};

class GRUNTIME_PUBLIC_TYPE IRuntimeAnimatorOperationObserver {
public:
    virtual ~IRuntimeAnimatorOperationObserver() = default;
    virtual void OnAnimatorOperation(const AnimatorOperation&) = 0;
};
```

[GRuntimeApi.h](../Api/GRuntimeApi.h) 中的 `IGRuntime` 提供以下两个成员。每个 Runtime 实例有独立的观察者集合。

```cpp
virtual bool RegisterAnimatorOperationObserver(
    IRuntimeAnimatorOperationObserver*) = 0;
virtual void UnregisterAnimatorOperationObserver(
    IRuntimeAnimatorOperationObserver*) = 0;
```

## 事件值

`SceneID`、`ObjectID`、`ComponentInstanceID` 是成功提交时的本地实例标识。对象尚未挂入场景时 `SceneID` 为 0。标识不延长对象生命周期。组件移除后在同一对象上重新添加，使用新的组件实例标识。接收方只读取下表指定字段，其余字段保持结构默认值。

| 操作 | 有效参数 |
| --- | --- |
| `Play` | `Name`、`NormalizedTime`、`LayerIndex` |
| `CrossFade` | `Name`、`Seconds`（过渡时长）、`NormalizedTime`（目标起点）、`LayerIndex` |
| `Seek` | `Seconds`、`LayerIndex` |
| `PlayClip` | `Clip`、`Seconds`、`Speed`、`Loop` |
| `SetClipPlaybackPlaying`、`SeekClip` | 分别使用 `Playing`、`Seconds` |
| `SetSpeed`、`SetLoop` | 分别使用 `Speed`、`Loop` |
| `SetLayerWeight` | `LayerIndex`、`Weight` |
| `SetFloat`、`SetInt`、`SetBool` | `Name`、`Value`。按操作类型解释为 float、int32 或布尔值 0/1 |
| `SetTrigger`、`ResetTrigger` | `Name`，由 `Kind` 区分设置与重置 |
| `Pause`、`Resume`、`Stop`、`StopClip` | 无附加参数 |

保留调用时传入的层号、默认状态的空名称、直接片段的原始秒数及速度。同步层解析、归一化、循环和裁剪只影响实际求值。`Clip` 仅保存 `Guid` 和 `LocalID`。操作无时间戳、序号或资源内容。

## 成功、顺序与生存期

- 在世界属主线程注册、操作、派发和注销。空指针、重复注册、非属主线程或正在关闭的 Runtime 注册失败，返回 `false`。注销未注册者无副作用。观察者归调用方所有，必须在自身销毁或模块卸载前注销。Runtime 关闭时清除订阅和待派发记录。
- 显式调用返回 `true` 时逐次通知，包括成功的相同值写入。返回 `false` 或未成功完成的调用不通知。无返回值的 `Pause`、`Stop`、`StopClip` 和 `SetLoop` 按合法幂等调用逐次通知，`Resume` 仅在准备控制器成功后通知。保留既有方法的失败语义。观察回调异常单独隔离，不能改变已提交操作的结果或阻断其他观察者。
- 成功提交后、返回调用者前，在属主线程同步派发。多个 Animator 共享该 Runtime 内的提交顺序。回调只能读值和暂存结果，禁止重入修改组件或世界。回调中尝试发起同一 Runtime 的播放操作或恢复时，有返回值的接口返回 `false`，无返回值的接口忽略调用。内部辅助调用不产生额外记录。
- 按提交时有效的订阅派发，调用前再确认该订阅仍有效。回调可注销自身或其他观察者。注销后重新注册也不接收旧记录。事件不借用对象、组件或脚本指针。回调参数仅在回调期间有效，需跨帧使用时由观察者复制并根据实例标识检查目标是否仍有效。
- 上层的多操作事务自行保存旧状态、暂存回调中读取的结果，整批成功后再发布。失败时丢弃暂存结果并静默恢复。已经同步送达的独立本地观察通知无法撤回。
- 未注册时只进行必要的重入和订阅存在性判断，不构造事件、不复制名称或资源、不遍历世界、不保留历史。已注册时只为当前显式操作构造值，动画自然推进不逐帧分配操作事件。

## 静默恢复与自动行为

1. 保留 `GetPlaybackState(layer)`、`GetClipPlaybackState()`、`RestorePlaybackState`、`RestoreClipPlaybackState`。控制器参数在第零层，直接片段单独读取。先用 `RestoreClipPlaybackState({})` 静默退出当前片段，恢复控制器各层后再恢复目标活动片段。恢复不触发操作通知、动画标记或根运动，仍允许正常的属性和姿态更新。
2. [RuntimeAnimationData.h](../Api/RuntimeAnimationData.h) 中的 `AnimatorPlaybackState` 与 `AnimationClipPlaybackState` 仅保留播放状态，不含重播计数。内部有效性检查继续防止过期动画回调和根运动提交。属性观察仍可依据 `RuntimePropertyChange::AnimationPlayback` 读取最新快照。
3. 仅在显式操作边界生成通知。`Play`、`CrossFade`、`Resume` 内部停止直接片段时，只记录外部操作。自动过渡、自启、片段自然结束、资源重置、骨骼移除和销毁清理不生成操作。显式调用发生在脚本回调中仍按相同规则通知。
4. `IRuntimeSceneState::WriteSceneNodes` 恢复 Animator 配置和 Runtime 装配预制体内的新 Animator 时，文档中的速度与循环设置保持静默。构造期和恢复后脚本自行发起的操作仍可观察。外部工具直接调用普通设置或播放方法仍按显式操作处理。上层对自己发起的回放负责，不能通过对比状态或相邻操作丢弃重复调用。

## ABI 与独立验收

上述按值返回的结构布局和 `IGRuntime` 虚表有变化。[RuntimeABIVersion](../Api/GRuntimeExport.h) 从 10 升到 11，[ScriptModuleABIVersion](../Api/RuntimeScriptApi.h) 从 20 升到 21。SDK、宿主、工具和脚本模块使用同一套头文件重建。只维护新契约，不增加旧字段读取、占位序号或迁移逻辑。

以下独立用例无需项目、Framework 或图形窗口。

- 同帧同参播放两次，跨 Animator 穿插播放、定位、暂停与继续，检查原始参数、调用次数和顺序。覆盖同步层、空状态名、零时长过渡、直接片段循环、重复设置相同值、触发器设置和重置。
- 无效层、未知状态、非法时钟、错误参数类型、缺失资源及恢复失败都不生成操作。播放切换内部调用和自动过渡不增加条目。
- 两位观察者尝试重入、注销与重注册、回调异常、组件重建、对象销毁、跨世界隔离，检查顺序、实例标识及注销后无回调。
- 控制器、过渡时钟、参数、直接片段及暂停状态往返恢复，检查姿态、标记、根运动与操作静默。场景组件恢复写入速度、循环后，脚本的首次显式播放仍应可观察。
- 无观察者时验证无事件分配与队列增长。同步更新动画、直接片段、脚本模块和动态库 ABI 契约测试，验证当前头文件和宿主装载边界。
