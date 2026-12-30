# 渲染对象快照

每个视口独立保存上次提取的场景版本、绘制顺序、变换分支和资源绑定。场景变更立即记录，先调用设置接口再直接渲染也能取得当前状态。一个视口读取变更不会消耗其他视口的记录。

## 为单次窗口绘制指定最早提交时刻

宿主包含 [RuntimeSubmissionTiming.h](../Api/RuntimeSubmissionTiming.h)，从存活的窗口视口借用 `IRuntimeSubmissionTiming`。由宿主用同一进程的 `std::chrono::steady_clock` 计算绝对时刻，在窗口和 Runtime 所属线程的空闲点调用。离屏视口不提供该扩展。旧版 Runtime 返回空指针时，可直接沿用普通绘制。

```cpp
#include "RuntimeRenderApi.h"
#include "RuntimeSubmissionTiming.h"

bool RenderOnce(GRuntime::IRuntimeViewport& viewport, const GRuntime::RenderView& view,
                std::chrono::steady_clock::time_point earliestSubmit) {
    if (auto* timing = dynamic_cast<GRuntime::IRuntimeSubmissionTiming*>(&viewport))
        return timing->RenderScheduled(view, earliestSubmit);
    return viewport.Render(view);
}
```

在获取窗口帧前检查时刻。超过当前时刻 100 毫秒时返回 `false`，可从 `GetLastError()` 读取原因。绘制完成并结束最后一个渲染通道后，若时刻尚未到达，调用线程在持有窗口帧的情况下阻塞等待，到达后才向设备提交。过期时刻不额外等待。指定的时刻只约束本次提交，实际显示仍受交换链、系统调度和设备负载影响。`RenderView::WaitForSurface` 与 `IPresentationControl` 继续各自控制取帧和呈现模式。普通 `Render` 不读取提交时刻。

表面暂时不可用且命令成功取消时，返回 `true`，统计宽高为零。录制失败时立即清理，已取得的窗口帧仍按设备契约提交释放。设备提交本身失败时可能已经等到指定时刻。失败返回 `false`，不要为同一帧再调用一次普通绘制。下一次调用不继承时刻。

桌面构建运行 `ctest --test-dir <build> -C Release -R "^Runtime\.OffscreenSubmission$" --output-on-failure`。用例以模拟表面记录渲染通道结束和提交时刻，验证正常等待、过期、超限、表面不可用、取帧失败、录制与提交失败、恢复普通绘制及离屏隔离，无需真实窗口。仅服务器构建不编入窗口扩展及相关等待。

## 显式预热渲染资源

调用方包含 `RuntimeRenderPreload.h`，从存活的 `IGRuntime*` 用 `dynamic_cast<GRuntime::IRenderResourcePreloader*>` 查询可选能力。调用方选择清单、时机和失败处理。应在绑定资源提供器、创建使用它的视口后，在 Runtime 所属线程调用 `RequestRenderPreload`。脚本回调可以提交清单，无需重入渲染。没有图形视口时可继续使用常规按需路径。

请求按值复制整批资源标识。空清单、未知类别、空 Guid、零 LocalID 和无效内置网格会导致整批拒绝，原队列保持不变。返回成功只表示入队。替换或解除提供器会取消待处理请求，关闭最后一个对应视口会释放队列和共享缓存。清屏、仅 UI、零尺寸和不可用的表面不消耗队列。

下一个可绘制的三维场景帧会在资源修订同步后、提取绘制对象前同步准备清单。首次加载和上传可能较慢，宜由调用方在进入交互前安排这一帧。准备不会创建节点，也不会扫描场景。普通和植被网格共用原始几何，同批请求合并并按需生成植被 LOD。蒙皮网格复用已有顶点和索引流，动态姿态仍按帧更新。内置材质准备实际使用的贴图，自定义材质准备着色器程序和反射列出的纹理。依赖实际网格与绘制状态的自定义顶点布局和管线仍在绘制时确定。

同一 Runtime、设备、提供器的视口复用同一份资源。已开始上传的纹理可从当前行继续。显式请求与逐帧限额的预测预取分开计量。加载失败会写入执行视口的 `GetLastError()`，本次预热产生的失败项不会阻止常规按需加载。网格和纹理使用独立的设备上传，场景命令提交失败仍按原规则返回失败，已经成功上传的资源保留。已完成的清单不会定期重放。后续修订按既有缓存规则失效，可按需加载或再次显式请求。缓存不保证操作系统将数据锁定在物理显存中。

启用帧计时时查看 `render/preload_resources`。同批的 `render/preload_items` 和 `render/preload_failures` 统计去重后的请求与失败项。`render/preload_mesh_uploads`、`render/preload_lod_uploads`、`render/preload_texture_uploads` 统计新准备成功的原始网格、派生几何和纹理数量。`render/preload_material_loads` 和 `render/preload_shader_loads` 统计首次成功载入的材质与程序。相同修订下重复请求，新增加载和上传数应为零。可用 `Runtime.RenderPreloadQueue`、`Runtime.OffscreenSubmission` 和 `Runtime.SharedRenderResourcesGPU` 分别核对入队、设备失败及多视口像素。

## 多级纹理上传

资源提供器可直接实现 `IRuntimeResourceProvider::ResolveTexturePrefetch`，通过 `TexturePrefetchSource` 提供不可变文件的绝对路径与布局。需要直接使用内存产物时，独立实现 `ITextureUploadSourceProvider`，通过 `ResolveTextureUploadSource` 返回 `TextureUploadSource`。它复用相同布局，`ArtifactBytes` 与文件路径必须且只能提供一种。运行时只在提供器所属线程解析来源，有扩展时只调用扩展。解析失败、描述无效或抛出异常时，所需纹理走同步 `LoadTexture`，不重复调用另一个解析入口。

内存来源须保持完整产物的字节不变，直到最后一份共享租约释放。预取和按需上传共用这份数据，无需再打开文件或复制整份像素。发布、修订失效或取消时释放渲染器持有的租约。同步回退仍由提供器保证与本次修订的数据一致。

预热、同步加载和预测预取沿用相同的子资源布局校验。渲染器按 mip 和层的原始顺序提取整行范围，保留各级偏移与行距，直接借用提供器的像素。一次只有一个行段时沿用单段上传。多个行段交给同一次 `IDevice::UploadTextureBatch`，后端可根据传输空间分批提交。

`RenderView::EnableTexturePrefetch` 默认关闭。开启后，视锥外符合条件的材质只在对象原点距当前视口相机不超过 80 米时参与近邻预测。文件与内存来源使用相同的距离判断，共用缓存的视口各自判断。使用方需要提前准备更远的资源时，可用 `IRenderResourcePreloader` 提交明确的资源清单。可见性、LOD 和阴影裁剪独立于该距离。

预测预取每帧仍以 8 MiB 为限，包含行内填充。剩余预算不足一整行时保留当前层和行号。显式预热接手续传时只上传尚未完成的行。设备报告失败后，运行时丢弃可能写入部分数据的目标，保留诊断。所需纹理可通过原同步路径在新目标上重试。整张纹理及采样器准备成功后才能共享。

`Runtime.TextureUpload` 对照串行结果检查多级、立方体、带填充的行、跨帧续传和越界拒绝。`Runtime.OffscreenSubmission` 检查预热与同步回退同时失败后丢弃目标和同修订重试。`Runtime.SharedRenderResourcesGPU` 通过来源查询次数、上传统计和读回像素核对混合来源下两个视口的 80 米预测边界、远处资源的显式预热和未完成上传的接续。

## 挂接和显隐

- 变换、网格资源和渲染器的变更记录保留最近 4096 项。另用一份同容量的记录保存网格挂接、资源和渲染器变更，避免大量骨骼变换挤掉这些记录。
- 变换记录不足时，渲染器只对记录中的对象更新网格、材质和显隐，刷新可见及活动网格的变换，按单元处理植被。如果第二份记录也不足，则检查全部已知绘制对象。缺失挂接记录的旧视口需要重新提取整个场景。
- 新对象按场景树的先序位置插入。合并时同步维护变换分支、蒙皮索引、植被实例、流式单元和 GPU 常驻位置。正交、透视、平面反射以及不同层掩码的视口分别筛选。
- 对只含内置变换、网格、网格渲染器以及可选蒙皮渲染器的节点，视口可保留隐藏时的绘制位置。隐藏网格不参加颜色与阴影绘制，也不采样隐藏蒙皮。再次显示时使用当前变换和当前骨骼姿态。
- 子树通过 `SetActive` 显隐时，需要确认所有网格都能保留位置。遇到光源、植被或无法保留的网格，回到结构更新路径。渲染器的 `SetVisible`、移除对象、换父级、改变兄弟顺序和资源代次变化仍会使相关快照失效。
- 相机、脚本、刚体和碰撞体的属性变更只记录当前对象的变换分支，保留物理表现复位对后代的影响。没有网格渲染器的节点增删这些组件也走这条路径。带网格渲染器的节点增删组件仍需核对隐藏时能否保留绘制位置，因此按结构变更处理。相机投影继续取自本帧传入的视图，改变剔除掩码会重新提取。
- 对只含内置变换、网格、网格渲染器以及可选蒙皮渲染器的节点，换层时记录对象 ID。各视口独立检查最终图层与本视口掩码。已提取的对象仍在掩码内时，修改绘制图层并重新准备批次和阴影，继续使用常驻变换。已排除的对象仍在掩码外时跳过。旧绘制位置和新掩码不符、变换无效或缺失图层记录时重新提取。平面反射也必须检查自己的掩码。只修改兄弟顺序仍走结构更新，以保留场景顺序。

## 方向光投影体裁剪

方向光先用全部相关投影体拟合级联，再决定每一级需要绘制哪些对象。视口之外的对象仍可能投下可见阴影。多级透视相机在已有的光空间接收区域筛选后，沿光线传播方向检查投影体能否影响当前级联。刚体使用变换后的网格包围，蒙皮使用当前姿态包围，风动植被保留横向位移余量。

光源一侧的深度为零。投影点能遮住接收点时，接收点与投影点的归一化光深度差在零到一之间。将这段深度区间经逆光投影和相机视图变换得到线段，按投影体范围、法线偏移、阴影过滤覆盖范围及浮点误差扩张。只有整个包围都越过相机裁剪面时，才排除对应的线段部分。

每一级用到眼睛的距离选取接收点，内界包含前一级最后十分之一的混合带。沿剩余线段，离眼睛最远的包围角点距离在端点取得最大值。若两个端点都达不到内界，或中心线最近距离大于外界加包围球半径，该级可以跳过此投影体。无法可靠求逆或包围无效时保留原筛选结果。

附加判定只用于原本允许按当前视口裁剪的方向光图集。静态缓存的滚动和局部修补仍保留原覆盖范围。导航复用、借用阴影的平面反射、正交相机和单级投影沿用原路径。投影矩阵、深度拟合、分割距离、采样核和阴影贴图分辨率保持不变。

## 如何核对

帧计时中的 `render/extract_insert_meshes` 是处理新增网格的耗时，`render/inserted_meshes` 是本次插入数。`render/extract_update_journal` 表示消费变更记录，`render/extract_refresh_draws` 表示刷新已有绘制对象。两者失败时可以在同一帧回到 `render/extract_rebuild`。核对时一并查看 `SceneSnapshotRebuilds`、实际像素、拾取命中和变换上传字节数。

每次全量提取会记录一项原因。计数由各视口分别触发，同一帧可以包含多个视口。

| 帧计时项 | 含义 |
| --- | --- |
| `render/rebuild_cold` | 当前没有可用快照，包括首次提取、资源代次变更后的清空 |
| `render/rebuild_view` | 场景、相机剔除掩码或所需静态标记变化 |
| `render/rebuild_structure` | 结构版本变化，或视口缺失挂接记录 |
| `render/rebuild_bindings` | 缓存分支无法按对象 ID 重新绑定 |
| `render/rebuild_refresh` | 增量更新、插入或流式单元的条件不再满足 |

`render/invalidate_*` 统计引发结构失效的节点事件，多次事件可能合并成一次重建。`render/invalidate_renderer` 包括显隐与投影、接影选项变化。`render/visible_changed` 单独计数实际修改了显隐的调用，包括尚未挂接的组件。`render/refresh_non_drawing` 统计按变换分支刷新的非绘制组件事件。仅凭帧内事件总数不能确定某一个视口的重建原因。

`render/refresh_layer` 统计已记录的网格换层。`render/layer_membership_changed` 表示本视口的绘制位置与目标掩码不符，会触发 `render/rebuild_refresh`。`render/invalidate_layer`、`render/invalidate_sibling`、`render/invalidate_static` 和 `render/invalidate_camera` 分别对应走结构更新的图层、兄弟顺序、静态标记和主相机变更。

Windows 下可用 `RuntimeRenderSnapshotGPUChecks.exe <SDK目录> --benchmark --frame-timing=<绝对路径前缀>` 单独复测。场景包含 4096 个网格，32 个在视锥内。预热两帧后逐帧修改另一个节点上刚体的重力系数。把 `--benchmark` 换成 `--benchmark-layer` 可逐帧切换一个可见网格的图层。两种测试都连续 48 帧核对可见实例数，汇总变换上传字节数，并比较首尾像素。取计时文件最后 48 个 `render/extract_scene` 样本，避免计入首次提取和预热。

在开启 `GRUNTIME_BUILD_TESTS` 的桌面构建中运行以下测试。

| CTest 用例 | 验证内容 |
| --- | --- |
| `Runtime.RenderSnapshotsGPU` | 多视口挂接、变换及绑定记录溢出、显隐、删除、非绘制组件、相机裁剪、跨掩码换层与隐藏槽恢复 |
| `Runtime.PlanarReflectionGPU`、`Runtime.LightingGPU` | 主视图与反射视图的图层过滤、网格换层后的光源选择 |
| `Runtime.SkinningGPU` | 隐藏时首次提取、骨骼更新、前插角色后的蒙皮和拾取 |
| `Runtime.ShadowCascadeMath` | 从混合带与过滤边缘反推可遮挡的投影点，检查斜视、缩放、剪切、无效包围和光线方向 |
| `Runtime.DirectionalShadowsGPU` | 离屏刚体与蒙皮对接收面的阴影、不可达级联的调用数、缓存像素、静态投影体挂接、显隐和光源掩码 |
| `Runtime.VegetationRenderingGPU` | 既有植被前插入网格、流式单元进出及与新视口对照 |
