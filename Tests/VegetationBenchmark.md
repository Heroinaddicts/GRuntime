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
