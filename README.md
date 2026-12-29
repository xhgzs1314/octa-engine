# OctaEngine

轻量级三维引擎内核。采用 C++17、OpenGL 3.3 Core 与后端无关 RHI 抽象，运行时配置语言为自研 qot。当前目标平台为 Windows（Win32 + WGL）。

## 环境要求

- MinGW-w64（g++ 11.4.0 或兼容版本，支持 C++17）
- GNU Make（Windows 下命令名为 `mingw32-make`）
- qot 编译器 `qotc.exe` 及其运行时库 `libqotrt_cpp.a`。默认路径为 `E:/QGuoat-jsq/QGuoat/qotc`，可由 Makefile 变量 `QOT_ROOT`、`QOTC`、`QOT_RUNTIME` 覆盖。

## 构建

在项目根目录执行：

```
mingw32-make clean && mingw32-make
```

构建产物：

- `bin/octa.exe`：主程序
- `bin/octa_bridge.dll`：qot 宿主桥 C ABI 动态库
- `bin/scene_module.dll`：由 `assets/scripts/scene.qot` 生成的 qot 脚本模块。先由 `qotc --emit=cpp --dll` 生成中间源 `build/scene_gen.cpp`，再与 `libqotrt_cpp.a` 链接得到该模块。

`mingw32-make clean` 删除上述产物及 `build/scene_gen.cpp`。

## 启动与参数

主程序默认从可执行文件所在目录加载 `scene_module.dll` 与 `octa_bridge.dll`，与启动时的工作目录无关。qot 脚本通过 `ffi_load("octa_bridge.dll")` 命中同一桥模块并回传配置；宿主校验必需键及其取值范围后，将配置应用于窗口、相机与渲染管线。

```
octa [--frames N] [--script PATH] [--verify] [--self-test] [--help]
```

| 参数 | 说明 |
| --- | --- |
| `--frames N` | 渲染 N 帧后退出；缺省时运行至窗口关闭或按下 ESC |
| `--script PATH` | 指定 qot 脚本模块路径；缺省为可执行文件目录下的 `scene_module.dll` |
| `--verify` | 执行确定性渲染与像素回读校验、RHI 负例检查、无深度帧缓冲与离屏尺寸重建检查；依赖脚本配置 |
| `--self-test` | 执行 CPU 侧数学、输入状态与轨道相机断言，不创建窗口 |
| `--help` | 打印参数说明 |

窗口交互：左键拖拽调整轨道相机方位，滚轮调整观察距离，ESC 关闭窗口。窗口尺寸变化时按初始缩放比重建离屏帧缓冲。

## 目录结构

```
src/core/       类型定义、日志、数学库、帧级输入状态
src/platform/   Win32 窗口与 WGL 上下文、路径工具
src/rhi/        后端无关 RHI 接口
src/rhi/gl/     OpenGL 3.3 Core 实现与 GL 函数加载器
src/script/     qot 模块宿主、场景配置校验、宿主桥 DLL 源码
assets/scripts/ qot 场景配置脚本
build/          生成的 qot C++ 中间源
bin/            可执行程序与动态库
```

## 架构约定

- `src/rhi/rhi.h` 不暴露 OpenGL 或 Win32 类型；句柄、资源描述符与绘制接口均为后端无关定义。
- 窗口创建、消息循环、上下文管理与缓冲交换由 `platform::Window` 负责；GPU 资源与渲染状态由 `rhi::Device` 负责。
- GPU 资源以句柄管理，槽位在销毁后可复用；`shutdown()` 按依赖顺序释放全部存活资源。
- 渲染分两阶段：场景渲染至离屏帧缓冲（RGBA8 颜色纹理附件与 24 位深度渲染缓冲），随后以全屏四边形采样该纹理，并读取 std140 UBO 中的暗角参数输出至默认帧缓冲。
- 输入状态由平台窗口在 `pump_events()` 中注入 `InputState`，包含按下、边沿、鼠标位移与滚轮增量；窗口失焦时清空状态。

## 配置脚本接口

`assets/scripts/scene.qot` 通过 FFI 调用宿主桥 DLL 的以下导出函数：

| 导出函数 | 作用 |
| --- | --- |
| `octa_bridge_set_sink` | 宿主注册配置接收回调 |
| `octa_bridge_set_number` | 提交数值配置键 |
| `octa_bridge_set_string` | 提交字符串配置键 |
| `octa_bridge_log` | 向宿主转发脚本日志 |

必需配置键：`window.title`、`window.width`、`window.height`、`clear.r`、`clear.g`、`clear.b`、`clear.a`、`camera.eye.x`、`camera.eye.y`、`camera.eye.z`、`camera.target.x`、`camera.target.y`、`camera.target.z`、`camera.fov_deg`、`cube.speed`、`texture.cells`、`render.width`、`render.height`、`post.vignette`。宿主对整数键、尺寸范围、视场角范围和暗角强度范围执行校验；键缺失或取值越界时启动失败并返回非 0。

## 验证

`--self-test` 覆盖矩阵、向量、perspective/ortho/look_at、InputState 边沿与瞬态清理、轨道相机构造及夹取。`--verify` 覆盖离屏与默认帧缓冲的像素回读、中心与四角亮度比、UBO 暗角生效性、参数与越界负例、无深度帧缓冲及离屏尺寸重建。

## 许可

MIT License，见 `LICENSE`。
