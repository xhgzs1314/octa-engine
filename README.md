# OctaEngine

轻量级三维引擎内核。采用 C++17、OpenGL 3.3 Core 与后端无关 RHI 抽象，运行时配置/脚本语言为自研 qot。当前目标平台为 Windows（Win32 + WGL）。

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
- `bin/scene_module_alt.dll`：由 `assets/scripts/scene_alt.qot` 生成的热重载验证用 ALT 配置模块。

`mingw32-make clean` 删除上述产物及 `build/scene_gen.cpp`、`build/scene_alt_gen.cpp`。

## 启动与参数

主程序默认从可执行文件所在目录加载 `scene_module.dll` 与 `octa_bridge.dll`，与启动时的工作目录无关。qot 脚本通过 `ffi_load("octa_bridge.dll")` 命中同一桥模块并回传配置；宿主校验必需键及可选键的取值范围后，将配置应用于窗口、相机、纹理与 HDR/MSAA 后处理链。模块加载前会复制到临时文件，源模块文件不被锁定，可在运行中替换/重编。

```
octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test] [--help]
```

| 参数 | 说明 |
| --- | --- |
| `--frames N` | 渲染 N 帧后退出；缺省时运行至窗口关闭或按下 ESC |
| `--script PATH` | 指定 qot 脚本模块路径；缺省为可执行文件目录下的 `scene_module.dll` |
| `--hot-reload` | 每帧节流轮询源模块文件指纹，变化时热重载配置与逐帧回调；重载成功后应用新配置（标题/清屏色/相机/转速/纹理格数/离屏尺寸与 MSAA/后处理参数） |
| `--verify` | 执行确定性渲染与像素回读校验、HDR/MSAA/bloom 效果链、instancing/归一化属性、压缩/浮点纹理与采样器对象、逐帧回调、热重载成功/失败路径、不完整 FBO 强制失败分支与 RHI 负例检查 |
| `--self-test` | 执行 CPU 侧数学、输入状态与轨道相机断言，不创建窗口 |
| `--help` | 打印参数说明 |

窗口交互：左键拖拽调整轨道相机方位，滚轮调整观察距离，ESC 关闭窗口。窗口尺寸变化时按初始缩放比重建离屏帧缓冲（保留当前 MSAA 档位）。

## 目录结构

```
src/core/       类型定义、日志、数学库、帧级输入状态
src/platform/   Win32 窗口与 WGL 上下文、路径/临时文件工具
src/rhi/        后端无关 RHI 接口
src/rhi/gl/     OpenGL 3.3 Core 实现与 GL 函数加载器
src/script/     qot 模块宿主、场景运行时（逐帧回调/热重载/配置校验）、宿主桥 DLL 源码
assets/scripts/ qot 场景脚本（scene.qot 主配置与逐帧回调；scene_alt.qot 热重载 ALT 配置）
build/          生成的 qot C++ 中间源
bin/            可执行程序与动态库
```

## 架构约定

- `src/rhi/rhi.h` 不暴露 OpenGL 或 Win32 类型；句柄、资源描述符与绘制接口均为后端无关定义。
- 窗口创建、消息循环、上下文管理与缓冲交换由 `platform::Window` 负责；GPU 资源与渲染状态由 `rhi::Device` 负责。
- GPU 资源以句柄管理，槽位在销毁后可复用；`shutdown()` 按依赖顺序释放全部存活资源。
- 顶点属性支持 f32 与归一化/整数类型（`Byte/UByte/Short/UShort/Int/UInt` 及 `*Norm` 变体），支持 `instance_divisor` 实例流（`bind_instance_buffer`）与 `draw_instanced` / `draw_indexed_instanced`。
- 纹理支持 RGB8/RGBA8、RGBA16F/RGBA32F 浮点格式、RGTC1_RED/RGTC2_RG 压缩格式；采样器对象（`create_sampler`/`bind_sampler`）可覆盖纹理自身过滤/环绕参数。
- 帧缓冲支持 RGBA8/RGB8/RGBA16F/RGBA32F 颜色纹理附件、可选深度、1/2/4/8 倍 MSAA（多重采样 renderbuffer + `resolve_framebuffer` 解析）与 `depth=false` 无深度目标；`FramebufferDesc::force_incomplete` 为验证用测试钩子，强制走 `CheckFramebufferStatus != COMPLETE` 失败与清理分支。
- 渲染管线为 HDR 多效果链：场景渲染至 RGBA16F 目标（`render.msaa > 1` 时先渲染到多重采样目标再解析），随后亮部提取（半分辨率）→ 水平高斯模糊 → 垂直高斯模糊 → 合成（HDR + bloom → exposure → Reinhard 色调映射 → 暗角）输出默认帧缓冲；全部后处理参数通过 std140 UBO `PostParams` 传递，采样统一使用 Linear+ClampToEdge 采样器对象。
- 输入状态由平台窗口在 `pump_events()` 中注入 `InputState`，包含按下、边沿、鼠标位移与滚轮增量；窗口失焦时清空状态。

## 配置脚本接口与逐帧回调

`assets/scripts/scene.qot`（以及 `scene_alt.qot`）通过 FFI 调用宿主桥 DLL 的以下导出函数：

| 导出函数 | 作用 |
| --- | --- |
| `octa_bridge_set_sink` | 宿主注册配置/逐帧接收回调 |
| `octa_bridge_set_number` | 提交数值配置键（主块）或逐帧覆盖键（如 `frame.vignette`） |
| `octa_bridge_set_string` | 提交字符串配置键 |
| `octa_bridge_log` | 向宿主转发脚本日志 |
| `octa_bridge_set_host_number` | 宿主每帧写入 `host.time/host.dt/host.frame_index/host.width/host.height` |
| `octa_bridge_get_number` | 脚本读取宿主写入的逐帧状态（未设置返回 0） |

必需配置键：`window.title`、`window.width`、`window.height`、`clear.r`、`clear.g`、`clear.b`、`clear.a`、`camera.eye.x`、`camera.eye.y`、`camera.eye.z`、`camera.target.x`、`camera.target.y`、`camera.target.z`、`camera.fov_deg`、`cube.speed`、`texture.cells`、`render.width`、`render.height`、`post.vignette`。可选键：`render.msaa`（1/2/4/8，默认 4）、`post.bloom`（[0,4]，默认 0.75）、`post.threshold`（[0,4]，默认 0.85）、`post.exposure`（[0.05,8]，默认 1.1）。宿主对整数键、尺寸范围、视场角范围、暗角强度、采样数等执行校验；键缺失或取值越界时启动失败并返回非 0。

逐帧回调约定：模块必须**仅定义一个无捕获闭包**（`scene.qot` 中为 `var on_frame_cb = func(t, dt) -> frame_logic(t, dt);`）。宿主每帧通过 `qot_dll_call` 调用该闭包（索引 0），传入 `t`（秒）与 `dt`（帧间隔秒）：
- 宿主 → qot：闭包参数，以及脚本通过 `octa_bridge_get_number("host.frame_index")` 等读取的逐帧状态；
- qot → 宿主：闭包返回值作为立方体转速倍率（夹取到 [0.05,4]），脚本通过 `octa_bridge_set_number("frame.vignette", v)` 写入的 `frame.vignette` 覆盖当前帧暗角强度。

热重载：`SceneRuntime::reload_if_changed` 以源模块文件大小 + FNV-1a 指纹检测变化，加载临时副本、重跑主块并重校验配置；成功则替换模块与配置并递增重载计数，失败（非法/损坏模块或配置校验失败）保留旧模块与旧配置并记录错误。`--verify` 使用 `scene_module_alt.dll` 验证成功重载、失败保持与恢复重载；Demo 加 `--hot-reload` 可在运行中替换 `bin/scene_module.dll` 观察配置热更新。

## 验证

`--self-test` 覆盖矩阵、向量、perspective/ortho/look_at、InputState 边沿与瞬态清理、轨道相机构造及夹取。

`--verify` 覆盖：HDR 目标浮点回读（存在 >1.0 像素）、bloom 亮部提取/模糊能量、合成输出内容/中心亮度/暗角、bloom 开/关亮度差、帧回调覆盖值接入渲染器；qot 双向逐帧回调确定值；instancing + UByteNorm 归一化属性回读；采样器对象 Linear/Repeat/Clamp 与纹理自身 Nearest 参数对比；RGTC1/RGTC2 压缩纹理块采样；RGBA16F/RGBA32F 浮点纹理上传/采样/浮点回读；MSAA 4x 对角三角形边缘中间像素与解析；不完整 FBO 强制失败及清理后渲染；非法属性布局/采样数/压缩纹理参数等 RHI 负例；`depth=false` 无深度目标；320x200 重建在 samples=1 与 samples=4 两种路径；热重载成功/失败/恢复/卸载。

## 许可

MIT License，见 `LICENSE`。
