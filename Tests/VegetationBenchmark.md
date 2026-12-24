# 万株植被 GPU 基准

## 运行自包含夹具

测试程序用固定的资源标识、网格构造函数和内置 Lit 材质生成数据。只需匹配当前公共头的 Runtime、GRHI 和 SDL 运行库，以及支持真实离屏绘制的图形设备。校验 GPU 初始化、场景冷开、绘制和回读时遇到错误会直接失败。

用现有 Windows ARM64 Release SDK 验证时，先将三份 DLL 复制到独立目录。以下 PowerShell 命令从仓库根目录执行。

```powershell
$root = Join-Path $env:TEMP ("vegetation-" + [guid]::NewGuid().ToString("N"))
$sdk = New-Item -ItemType Directory -Path "$root/sdk"
$build = "$root/build"
$tests = "GameSprout/GRuntime/Tests"
foreach ($dll in "GRuntime.dll","GRHI.dll","SDL3.dll") {
    Copy-Item -LiteralPath "Bin/PlayerTemplate/Windows/$dll" -Destination $sdk.FullName
}
cmake -S $tests -B $build -G "Visual Studio 18 2026" -A ARM64 `
    "-DGRUNTIME_BINARY_DIRECTORY=$sdk" "-DGAMESPROUT_GRHI_BINARY_DIRECTORY=$sdk"
cmake --build $build --config Release --target RuntimeVegetationGPUChecks --parallel 3
ctest --test-dir $build -C Release -R '^Runtime\.Vegetation10000GPU$' -V --no-tests=error
```

若已启用 `GRUNTIME_BUILD_TESTS`，也可对 Runtime 构建目录执行最后两条命令。CTest 自动先运行 `Runtime.VegetationBenchmarkFixture` 写场景，再启动独立进程运行 `Runtime.Vegetation10000GPU` 冷开场景。测试程序的参数为 `RuntimeVegetationGPUChecks <SDK目录> write|run|capture <场景文件>`。

## 自动植被细节层次与拓扑

[距离选择](../Renderer/RuntimeVegetationDistance.h)使用相机到整株原点的世界空间距离。树干、叶冠等分件共用这个距离，分件的局部偏移和包围盒不改变档位。默认在 60 米与 80 米切换，中间过渡带总宽度由 [LODTransitionWidth](../Api/RuntimeVegetationEffectsApi.h) 控制，默认 4 米。原型中有显式分件范围时改用 [MinDistance 和 MaxDistance](../Api/RuntimeTerrainVegetationApi.h)。单元装载距离、可见性裁剪和上层视野均独立于网格简化。

[生成器](../Renderer/RuntimeVegetationLOD.cpp)只处理无显式范围的普通静态植被网格。[资源准备](../Renderer/RuntimeResources.cpp)对至少 2,048 个三角形的网格尝试从原始数据分别生成中档与远档，目标为 1,440 和 576 面。首次生成和资源修订时需构建临时邻接数据，稳定帧复用已有缓冲及拾取数据。保护接缝可能使面数高于目标。任一档生成、上传或拾取缓存准备失败时保留原网格。

- 连续表面只将内部闭合扇区的顶点折叠到本段相邻的原端点。通过邻接、绕序与 UV 方向检查后才执行折叠，保留开口边、材质边界和由拆分顶点形成的 UV 缝与硬边。
- 同段大量独立小面片按三角形数分组，再沿空间跨度最大的轴分区。每区保留原有完整面片并按局部面积作有限等比补偿，限制在本段包围内。保留原法线、UV、颜色和风权重。不会拼接不同几何岛的顶点。
- 对足够多的分离分量，远档可整簇省去内部的微小紧凑分量。筛选上限为分段对角线的 5%、单簇表面积占比 0.2%、累计占比 2%。触及外包围、跨材质共点及检测到邻近接缝的小簇保留。这个面积上限只约束整簇移除，投影覆盖和纹理透明度仍需单独验收。
- 两个生成档只有在顶点和索引字节、布局计数、材质段范围都相同时才共用一份派生几何。此时中远过渡只提交一次完整覆盖，颜色、阴影与拾取使用一致的几何。逻辑档位统计继续按相机距离计数。

在上面的独立构建目录或启用了 GRUNTIME_BUILD_TESTS 的 Runtime 构建目录中执行以下检查。

```powershell
cmake --build $build --config Release --parallel 2 --target RuntimeVegetationTopologyChecks RuntimeVegetationRenderingChecks RuntimeFoliageCoverageChecks RuntimeInstancingGPUChecks
ctest --test-dir $build -C Release --no-tests=error --output-on-failure -j 1 -R '^Runtime[.](VegetationTopology|VegetationRenderingGPU|FoliageCoverageGPU|AutomaticInstancingGPU)$'
```

[拓扑检查](RuntimeVegetationTopologyChecks.cpp)覆盖分段管面、硬边与 UV 缝、独立卡片和混合网格、相邻小簇、越界与非有限输入，并验证失败时输出不变。[离屏检查](RuntimeVegetationRenderingChecks.cpp)还覆盖不同档和相同档的过渡、阴影、拾取、资源修订与多视口。出现跳过时请单独记录图形设备可用性。

## 判定与统计

- [草丛网格](VegetationBenchmarkAssets.h)含九片草叶，每片三个三角形。每株一个材质段，81 个顶点各含位置、法线、UV 和颜色。100 × 100 株按固定序号铺在 80 × 48 米的 5 × 3 个地块中，每块只有一个植被组件。
- [全场测试](RuntimeVegetationGPUChecks.cpp)使用 960 × 540 正交相机。首帧及完整场景必须看见全部 10,000 株，完整场景须提交 10,000 个实例段、270,000 个三角形，有实例化绘制且总绘制次数不超过 15。禁用各组后可见株数归零，图像必须改变。
- 同步平移根节点和相机到约 −10 公里、100 公里，逐像素比较上下左右颜色一致的内部区域，样本必须包含草叶前景。只将相机再平移 64 米时，驻留实例变换上传量必须为零。部分移出视锥后可见株数应在 0 与 10,000 之间，完全移出后株数、绘制次数和三角形数全部归零。
- 27 个三角形的草丛低于自动简化门槛。计时结束后隐藏草丛，改用两株[双材质段高密度网格](VegetationTestGeometry.h)，每株 16,384 个三角形。透视相机距两株中心点分别为 20、70、90 米，检查原、中、远档各命中两株、画面含前景、提交的三角形数逐档减少。关闭 LOD 后，远处恢复到 32,768 个三角形。

空场景、禁用植被、全场、两次大坐标平移和视锥外场景分别预热 12 帧，再测 6 批，每批 10 帧。每批最后一次 RGBA8 回读等待 GPU 完成，该开销计入耗时。平均毫秒数为总耗时除以 60 帧，FPS 为 1,000 除以平均毫秒数。冷开至首次回读另计，计时数据仅供比较。

`visible_plants` 按植株计数，`instanced_sections` 按实例化提交的网格段计数，`draws` 取 Runtime 的 `RenderStatistics::DrawCalls`，阴影提交单列为 `shadow_draws`。三档 LOD 株数仅统计存在自动简化网格的可见植株。Windows 的 DXGI 列表与 macOS 的 Metal 列表展示可用设备，实际设备由后端选择。

## 独立采集 LOD 对照

使用前述独立构建目录和 CTest 已写好的场景。仅 `capture` 读取 LOD 环境开关，默认为 `on`。每个镜头连续两帧 RGBA8 一致且纹理预取结束后保存全场、空背景、近中远三档及密集网格背景。比较脚本需 NumPy 和 Pillow，输出前景掩码、局部裁剪、红色误差图及 `metrics.json`。

```powershell
$exe = "$build/Release/RuntimeVegetationGPUChecks.exe"
$scene = "$build/VegetationBenchmark/Release/10000.scene"
foreach ($mode in "off","on") {
    $env:GAMESPROUT_VEGETATION_CAPTURE = "$root/frames/$mode"
    $env:GAMESPROUT_VEGETATION_LOD = $mode
    & $exe $sdk.FullName capture $scene
}
python "$tests/CompareVegetationImages.py" "$root/frames/off" "$root/frames/on" "$root/comparison"
```

前景取两版中与各自背景 RGB 有差异的像素并集，RGB MAE 范围为 0–255。SSIM 使用亮度及 11 × 11 高斯窗口（σ=1.5）。核对结果后清理本次创建的独立目录。
