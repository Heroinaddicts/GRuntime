# 子树销毁与骨骼读取验证

## 生命周期

从公开脚本字段读回组件指针时，Runtime 首次按地址查找才建立地址到对象 ID 的索引。后续按组件及原生实例的真实生命周期增删。查找时从对象 ID 重新取得节点，检查驻留状态并核对当前组件列表。查询不会调用传入地址上的方法。原生实例停止派发后，失效处理仍能把实例地址解析为包装组件，直到引用清理完成。索引分配失败时回退到现场检索。

销毁仍然逐节点、逐组件失效并执行释放回调。脚本可以直接给字段赋值，释放回调也可能改写下一节点的引用。按字段声明递归筛选对象或组件引用后，仍要重新读取相关原生值。命中后才解析容器内的路径，恢复时保留作者身份及其余叶子的当前值。未注册脚本仍从保存的值检查引用。

裸地址本身没有代际信息。如果内存已经复用，调用方不能靠裸地址区分新旧实例。延迟操作应保存对象和组件实例 ID，并在操作前重新解析。

## 复跑

在隔离目录以 `GRUNTIME_BUILD_TESTS=ON` 配置 Release 构建，指定独立的 `GAMESPROUT_SDK_DIRECTORY` 和 `GRUNTIME_OUTPUT_DIRECTORY`。使用同架构的 GRHI 和 SDL3。下面的 PowerShell 命令中，`$build` 为 CMake 构建目录，`$tests` 为测试程序目录，`$sdk` 为待测 Runtime 动态库目录。

```powershell
cmake --build $build --config Release --parallel 2 --target RuntimeReferenceDestructionChecks RuntimeRecursiveScriptChecks RuntimeScriptObjectReferenceChecks RuntimeDetachedObjectChecks RuntimeAnimationChecks RuntimeSkinningChecks
ctest --test-dir $build -C Release --output-on-failure -R '^Runtime\.(ReferenceDestruction|RecursiveScriptFields|ScriptObjectReferences|DetachedObjects|Animation|SkinningGPU)$'
& "$tests/RuntimeReferenceDestructionChecks.exe" $sdk --benchmark
& "$tests/RuntimeAnimationChecks.exe" $sdk --benchmark
```

- `Runtime.ReferenceDestruction` 检查释放顺序、回调内改指、嵌套引用、停放与恢复、失效地址和无关字段读取次数。常规测试不对墙钟时间设通过阈值。
- 首个基准先计时无脚本的 2049 节点子树，再保留 20000 个背景节点，每批销毁 97 个节点、289 个组件。首批单列以观察按需索引建立的成本，后续五批独立计时。只计销毁调用，输出三类字段读取次数。基准模式允许未优化的库读取更多字段，仍核验实际引用和回调结果。
- 第二个基准按网格顺序读回 32、64、128 个骨骼的矩阵，每组分别正序和逆序，每个数值为 1500 次读回的平均微秒数。另检验重复路径、缺失路径、重绑、分离和重新挂载。读取时只在当前批次内提示下一个路径位置，逐项验证路径和对象所属场景，网格顺序与绑定顺序不一致时仍可查找。
- 比较两个版本时复用同一测试程序和依赖，按 A、B、B、A 顺序单进程串行采样并分组报告中位数。GPU 回读由 `Runtime.SkinningGPU` 等独立测试验证。

## 多骨架采样与读回

对象 ID 按 32 个槽位分组，索引只分配有活对象的页。查找用完整 ID 的页号和槽号，删除时先清槽，最后一个对象离开即回收整页。枚举和销毁保持 ID 升序。稠密骨架可共享同一页，如果只保留分散的单个对象，每页仍要容纳 32 个指针。索引只保存 Runtime 当前登记的对象，驻留、父链和场景检查仍由原调用点完成。

内置 Transform 在动画、物理和表现位姿变化时使用已有的属主状态通知视口与观察者。覆盖蒙皮矩阵时，字节完全相同的输入可直接复用。变化的输入在复制前逐个检查有限值。ARM64 的向量路径检查全部 16 个分量，拒绝正负无穷和 NaN，失败不发布部分矩阵。

- `Runtime.PoseWorkload` 从公开接口创建独立骨架，核对控制器和直放片段的变化、骨骼世界矩阵与蒙皮读回、同值覆盖、无效输入及清除覆盖后的恢复。另检验跨页删除、重新创建和场景停放。
- `Runtime.TransformCacheAndSuspendedTicks` 直接核验稀疏 ID、页边界、最大 ID、遍历间增删其他节点以及释放次序。
- `RuntimePoseWorkloadChecks <SDK 目录> --benchmark` 每组创建 192 套独立骨架，每套 32 个关节。两条播放路径分别预热 2 帧、记录 40 帧，输出每帧整批 Seek、按 ID 读回、绑定蒙皮及清空后首次覆盖提交的毫秒数。最后 80 帧分别记录已覆盖时末骨改变和整份矩阵相同的提交成本。读回摘要用于相同平台和编译选项下逐位对照，不设置跨平台固定哈希或时间阈值。

该用例仅覆盖 CPU 路径。使用方可能直接覆盖矩阵，也可能读取绑定后的蒙皮矩阵，应按实际调用路径解释各列，不能将所有列相加估计应用帧耗时。

## 按需计时

Windows 进程可追加 `--frame-timing=<绝对路径前缀>`。Runtime CSV 中的 `lifecycle/destroy_subtree` 覆盖整个销毁请求，`lifecycle/invalidate_object` 和 `lifecycle/release_components` 分别记录节点对象引用失效与组件释放。后者包含 `lifecycle/invalidate_component`，嵌套时长不能相加。`lifecycle/released_components` 记录每个节点待释放的组件数，`lifecycle/index_component_addresses` 记录索引建立。关闭记录后再测端到端耗时，避免逐项写入干扰结果。
