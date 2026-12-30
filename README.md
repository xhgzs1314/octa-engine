# OctaEngine

轻量级三维引擎内核。**主开发语言为 C++17**，开发者直接用 C++ 引擎 API 开发，无需 qot 或桥 DLL；qot 保留为次选配置/脚本层（配置键提交、白名单命令、逐帧回调覆盖），不拥有资源、场景实体树或 GPU 生命周期。渲染后端为 OpenGL 3.3 Core + 后端无关 RHI 抽象，当前平台为 Windows（Win32 + WGL）。

## 环境要求

- MinGW-w64（g++ 11.4.0 或兼容版本，C++17）
- GNU Make（Windows 下 `mingw32-make`）
- 静态链接 `-lz`（zlib，用于 zip/gzip 资源包）、`-lwindowscodecs -lole32`（WIC 图像解码）
- qot 工具链（仅构建 qot 次选模块需要）：默认 `E:/QGuoat-jsq/QGuoat/qotc`，可由 `QOT_ROOT` / `QOTC` / `QOT_RUNTIME` 覆盖

## 构建

```
mingw32-make clean && mingw32-make
```

产物：

| 产物 | 说明 |
| --- | --- |
| `build/libocta.a` | 引擎内核静态库（配置/命令/帧时钟、完整 ECS、VFS/图像/OBJ/资源注册表、BIH/视锥、Scene/SceneManager/Renderer/DeferredRenderer、编辑器/undo/prefab/UI、.octascene、Win32/GL 后端） |
| `bin/octa.exe` | 主程序（C++ 主路径 + 可选 qot 次选） |
| `bin/octa_cpp_demo.exe` | 纯 C++ API 示例，完全不加载 qot/桥 DLL |
| `bin/octa_bridge.dll` | qot 宿主桥 C ABI 动态库 |
| `bin/scene_module.dll` / `bin/scene_module_alt.dll` | qot 场景脚本模块（主配置与热重载 ALT 配置） |

## C++ 主开发入口

`examples/cpp_demo.cpp` 演示了不依赖 qot 的完整用法：

```cpp
octa::app::Engine engine;
octa::app::EngineDesc desc;
desc.no_script = true;             // 不加载 qot / octa_bridge.dll
engine.init(desc);
engine.config().set_string("window.title", "My Game");
octa::script::SceneConfig cfg = engine.read_scene_config();
engine.init_graphics(cfg);

const auto *mesh = engine.resources().get_or_load_mesh("cube", "models/cube.obj");
const auto *tex  = engine.resources().get_or_load_texture("checker", "textures/checker.png");
octa::resource::VSlot vs{"mat_front", "textures/checker.png", "textured", 1.0f, {1,1,1,1}};
engine.resources().get_or_load_material("mat_front", vs);

auto e = engine.scene().create_entity("hero");
engine.scene().get_mesh_renderer(e)->mesh_name = "cube";
octa::FrameClock clock;
while (...) {
    auto st = clock.tick();
    engine.resources().poll_changes();
    engine.run_frame(static_cast<float>(st.time_sec));
    engine.window().swap_buffers();
}
engine.shutdown();
```

`app::Engine` 单一持有 `ConfigRegistry` / `CommandRegistry` / `FrameClock` / `Vfs` / `ResourceRegistry` / `scene::SceneManager`（默认 `main` 场景）/ `editor::Editor` / `render::LegacyScene` / `render::DeferredRenderer`（按 `render.deferred` 懒初始化）/ `platform::Window` / `rhi::Device` / 可选 `script::SceneRuntime`；所有 GPU 与系统资源以 RAII 成对释放，无全局可变状态。`render.deferred 1` 启用延迟渲染链路（G-buffer MRT 3×RGBA16F + 深度纹理、法线贴图、方向光阴影深度贴图 + 3×3 PCF、≤8 点光源、ACES/Reinhard 合成），`render.shadows` 控制阴影；`Engine::last_gpu_frame_ms()` / `DeferredStats::gpu_ms` 提供 GPU 计时。

## 命令行

```
octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test] [--verify-engine]
     [--no-script] [--editor] [--cfg PATH] [--scene PATH] [--assets DIR] [--log PATH] [--help]
octa_cpp_demo [--frames N] [--scene PATH] [--cfg PATH] [--assets DIR] [--help]
```

| 参数 | 说明 |
| --- | --- |
| `--frames N` | 渲染 N 帧后退出；缺省运行至窗口关闭或 ESC |
| `--no-script` | C++ 主路径：完全不加载 qot 与 `octa_bridge.dll` |
| `--editor` | 配合 `--no-script`：每帧叠加编辑器 UI（工具栏/实体列表/属性面板 + 位图文字）并消费编辑器快捷键（qot 路径忽略并告警） |
| `--cfg PATH` | 将配置文件读入 `ConfigRegistry`；qot 路径中在脚本配置之后应用并覆盖，热重载后重新应用 |
| `--scene PATH` | 加载 `.octascene` 场景文件，渲染走 `Scene::build_render_list`（Engine 在图形初始化后加载） |
| `--assets DIR` | 资源根目录（默认 `<exe>/../assets` 或 `<exe>/assets`，与 cwd 无关；`--verify` 同样生效） |
| `--log PATH` | 同步写入日志文件（1000 行环形缓冲） |
| `--script PATH` | qot 脚本模块路径（默认 `<exe>/scene_module.dll`） |
| `--hot-reload` | 节流轮询源模块文件指纹，变化时重载配置与逐帧回调 |
| `--verify` | 确定性渲染回读 + RHI 负例 + 资源/BIH/场景/格式/引擎全量校验；配合 `--no-script` 时不加载 qot/桥 DLL，仅跑 C++/GL 断言 |
| `--verify-engine` | 独立进程内 C++ 图形 + 场景/实体/编辑器/预制体命令成功路径校验（`--verify` 会自动拉起并检查） |
| `--self-test` | 纯 CPU 数学/配置/命令/帧时钟/BIH/视锥/输入断言，不创建窗口 |

## 核心模块

| 目录 | 职责 |
| --- | --- |
| `src/core/` | 类型、日志（文件+环形缓冲）、数学（`vec2/3/4`、`Aabb`、`Ray`、`Plane`、`mat4::invert`、射线求交、量化向量）、`ConfigRegistry`、`CommandRegistry`、`FrameClock`、`InputState` |
| `src/platform/` | Win32 窗口与 WGL 上下文、路径/临时文件/默认资源根工具、子进程启动与参数引用转义 |
| `src/rhi/` / `src/rhi/gl/` | 后端无关 RHI 接口与 GL 3.3 Core 实现（buffer/纹理/采样器/FBO/**MRT 最多 4 颜色附件**/**Depth24 可采样深度纹理附件与深度专用目标**/MSAA/UBO/instancing/像素回读/索引偏移绘制/**遮挡查询**/**GPU 计时查询（阻塞 + 非阻塞结果）**） |
| `src/ecs/` | 完整 ECS：代际实体、类型化组件池（稳定指针/多组件查询 `each<Ts...>`/`entities_with`）、组件类型注册表、系统调度（优先级/启用/运行计数）、父子层级（防环/子索引）、事件订阅发送 |
| `src/world/` | `Bih`（步长访问外部顶点、最长轴划分、迭代遍历、Möller–Trumbore）、`Frustum`（5 平面 + near/far、可见性与距离桶）、`CubeWorld`/`.ogz`/`lightmap`/`Pvs` |
| `src/resource/` | `Vfs`（目录 + zip/gzip 包挂载、路径规范化、CRC32）、`ImageData`（WIC 解 PNG/JPEG/BMP/GIF/TIFF + 自写 TGA，统一为自底向上 RGBA8）、`ObjLoader`（v/vt/vn/f、负索引、`o/g/usemtl` VSlot 分组、ngon 三角化）、`ResourceRegistry`（缓存、占位回退、重载回滚、mtime+size+FNV-1a 轮询；材质可选 `normal_map`/`normal_strength`） |
| `src/scene/` | `Scene`（底层 `ecs::World`，保留旧 API + `world()`/`world_matrix`/父子层级 + 自定义组件 codec 注册 `register_custom_component`）、稳定 `EntityId`（槽+代际）、`Transform`/组件、`world_bounds`、`build_render_list`（视锥裁剪+排序）、`raycast`（世界变换 + BIH）；`SceneManager`（命名多场景/切换/销毁规则） |
| `src/editor/` | 编辑器核心：`Editor`（选择/工具/编辑操作自动 undo/快捷键/射线拾取）、`UndoStack` + `SceneState` 精确快照恢复（含自定义 ECS 组件）、`.octaprefab` v2 版本化二进制（mesh/camera/light/animation/instance-group/自定义组件/父子，兼容 v1 读取/CRC）、即时模式 2D UI（`UiDrawList`/5x7 位图字体图集/`UiRenderer` 批渲染/`UiContext` 命中点击） |
| `src/io/` | `.octascene` v2 版本化二进制格式（magic `OCTA` + version + 32B 头 + 节表 + 小端显式读写 + CRC32，节 `META`/`ENTITIES`/`MATERIALS`；v2 追加 parent/Animation/自定义组件，兼容 v1 读取） |
| `src/render/` | HDR 场景 + 可选 MSAA 解析，多级 bloom（4 级降采样 1/2→1/16 + 3 级升采样叠加），`post.tonemap`（0=Reinhard、1=ACES Filmic、2=Linear）+ 暗角，std140 UBO `PostParams`；格式回退链、着色器行号诊断、渲染列表消费；`DeferredRenderer`（G-buffer MRT 3×RGBA16F + 深度纹理、法线贴图、阴影深度贴图 + PCF、≤8 点光源、合成；阴影/G-buffer 同时覆盖 `AnimationComponent` 动态网格） |
| `src/script/` | qot 宿主、C ABI 桥、桥 cvar/命令接入（次选） |
| `src/app/` / `src/verify/` | `Engine` 门面（多场景、按场景保留 Editor/undo + 渲染模式、Deferred、双计时器非阻塞 GPU 帧计时、共享 cvar 注册/SceneConfig 读写 helper）、demo 场景与自动化验证（含子进程 `--verify-engine`） |
| `assets/` | `models/cube.obj`（双 VSlot）、`textures/checker.png`（WIC 测试）、`scripts/*.qot` |

## 配置与命令（单一事实源）

`ConfigRegistry` 注册 int/float/string/bool 变量，支持 min/max 钳制、ReadOnly、Persist 持久化窗口（`write_cfg`/`exec_cfg`）、Override 栈与 `on_change`。主要 cvar：`window.*`、`clear.*`、`camera.*`、`cube.speed`、`texture.cells`、`render.{width,height,msaa,deferred,shadows}`、`post.{vignette,bloom,threshold,exposure,tonemap}`、`frame.{vignette,cube_speed_mult}`（逐帧覆盖，不落盘）、只读 `engine.version`（`M9`）。

`CommandRegistry` 仅暴露白名单命令：`quit`、`echo`、`help`、`config.write`、`config.reload`、`scene.load`、`scene.save`、`scene.create/switch/destroy/list`（多场景）、`texture.reload`、`script.reload`、`entity.create/destroy/move/select`、`editor.undo/redo`、`prefab.save/spawn`（需图形/场景初始化）。签名 `i/f/s/b/v`、引号/转义分词、参数校验；不做 alias/字节码 VM。

## qot 次选接口

`scene.qot` 通过 FFI 调用 `octa_bridge.dll`：`octa_bridge_set_number/string`（写入 `ConfigRegistry`，越界/只读被拒且旧值保留）、`octa_bridge_log`、`octa_bridge_get_number`（读宿主逐帧状态）、`octa_bridge_set_cvar_num/str`、`octa_bridge_get_cvar_num/str`、`octa_bridge_exec`（白名单命令）、`octa_bridge_set_host_number`。逐帧回调约定模块仅定义一个无捕获闭包 `on_frame_cb`，返回转速倍率并可通过 `frame.vignette` 覆盖当前帧暗角（不落盘）。热重载以文件大小 + FNV-1a 指纹检测，失败时保留旧模块与旧配置。qot 路径共用 `ConfigRegistry` 单一事实源，`--cfg` 在脚本配置之后应用并覆盖，热重载后重新应用。

## 验证

- `--self-test`：111 项 PASS 断言（数学/输入/轨道相机/配置/命令/帧时钟/日志/随机 BIH 与视锥/骨骼动画/dual-quat/CubeWorld/lightmap/PVS + 完整 ECS 组件池/多组件查询/系统调度/父子层级与防环/事件、`create_entity_reserved` free-list 一致性、Engine 共享 cvar/SceneConfig helper、prefab v2 编解码与损坏拒绝、UI 绘制列表/字体图集/命中测试、undo 栈标签与深度）。
- `--verify`（qot 模式）：246 项断言；`--no-script --verify`：232 项断言（不加载 qot/桥 DLL，跳过 qot 回调/热重载专属用例）；两者在任意 cwd 下均可通过。覆盖 M5–M9 全部回归与稳固轮新增（`--verify-engine` 子进程 31 项 Engine 图形+命令成功路径、CLI `--scene` 子进程、.octascene v2 parent/Animation/自定义组件与 v1 兼容、unknown codec 拒绝、prefab v2 animation/instance-group/自定义组件与 v1 兼容、undo 快照与 prefab 实例化覆盖自定义组件、deferred 动画阴影 casters、GPU 计时非阻塞结果查询、qot ConfigRegistry 绑定与 `--cfg` 覆盖、进程工具参数引用/空可执行拒绝、资源根 cwd 无关）。
- `--verify-engine`：独立进程 31 项断言（Engine C++ 初始化/图形/资源/多场景与按场景 Editor undo/场景渲染与 legacy 切换/延迟路径/CLI scene save+load/prefab save+spawn/config.write）。

## 许可

MIT License，见 `LICENSE`。
