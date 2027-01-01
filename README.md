# OctaEngine

轻量级三维引擎内核。**主开发语言为 C++17**，开发者直接用 C++ 引擎 API 开发，无需 qot 或桥 DLL；qot 保留为次选配置/脚本层（配置键提交、白名单命令、逐帧回调覆盖），不拥有资源、场景实体树或 GPU 生命周期。渲染后端为 OpenGL 3.3 Core + 后端无关 RHI 抽象，当前平台为 Windows（Win32 + WGL）。

## 环境要求

- MinGW-w64（g++ 11.4.0 或兼容版本，C++17）
- GNU Make（Windows 下 `mingw32-make`）
- 静态链接 `-lz`（zlib，用于 zip/gzip 资源包）、`-lwindowscodecs -lole32`（WIC 图像解码）、`-lws2_32`（Winsock2，`src/net/` 网络原语）、`-lwinmm`（WinMM，`src/audio/` 音频输出）
- qot 工具链（仅构建 qot 次选模块需要）：默认 `E:/QGuoat-jsq/QGuoat/qotc`，可由 `QOT_ROOT` / `QOTC` / `QOT_RUNTIME` 覆盖

## 构建

```
mingw32-make clean && mingw32-make -j4
```

qot 工具链为可选项：未部署 qot 时使用 `mingw32-make -j4 OCTA_WITH_QOT=0 all`（跳过 qot 脚本模块产物，`OCTA_WITH_QOT` 默认为 1）。按需编译模块静态库：`mingw32-make -j4 OCTA_MODULES=core,platform,rhi`（依赖闭包自动补齐；也可用 `OCTA_DISABLE=<模块列表>` 排除）。

产物：

| 产物 | 说明 |
| --- | --- |
| `build/libocta.a` | 全模块聚合静态库（配置/命令/帧时钟、完整 ECS、VFS/图像/OBJ/资源注册表、BIH/视锥/CubeWorld/PVS/光照烘焙/渐进遮挡、Scene/SceneManager/Renderer/DeferredRenderer、编辑器/undo/prefab/UI、.octascene、安全与防作弊原语、Win32/GL 后端） |
| `build/libocta_<mod>.a` | 23 个按模块拆分的静态库（`core/ecs/platform/rhi/world/resource/script/scene/io/render/editor/i18n/security/gameplay/net/texcodec/audio/parse/video/particle/config/app/verify`），供按需链接 |
| `bin/octa.exe` | 主程序（C++ 主路径 + 可选 qot 次选，含 `--security-lab` 手动试验台） |
| `bin/octa_cpp_demo.exe` | 纯 C++ API 示例，完全不加载 qot/桥 DLL |
| `bin/octa_minimal.exe` | 最小模块示例，仅链接 `core+platform+rhi` |
| `bin/security_test.exe` | 金币篡改**最小实测**（初始 100，只校验是否被篡改；`mingw32-make security-test` 仅编 2 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/gameplay_test.exe` | 玩法/AI/武器原语独立测试（`mingw32-make gameplay-test` 仅编 4 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/net_test.exe` | 网络/服务端权威、持久化/路由与玩法桥接原语独立测试（`mingw32-make net-test` 仅编 13 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/texcodec_test.exe` | 压缩纹理编码器独立测试（`mingw32-make texcodec-test` 仅编 4 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/video_test.exe` | 视频帧源原语独立测试（`mingw32-make video-test` 仅编 6 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/particle_test.exe` | 粒子原语独立测试 + GL 离屏效果验证（含 GPU 粒子模拟与点精灵，`mingw32-make particle-test` 仅编 9 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/platform_test.exe` | 平台强化独立测试（`mingw32-make platform-test` 仅编 7 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/audio_test.exe` | 音频子模块独立测试（`mingw32-make audio-test` 仅编 3 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/parse_test.exe` | 词法/语法原语独立测试（`mingw32-make parse-test` 仅编 3 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/config_test.exe` | 声明式配置/热重载/场景与 UI 布局独立测试（`mingw32-make config-test` 仅编 36 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/i18n_test.exe` | 多语言与中文渲染独立测试（`mingw32-make i18n-test` 仅编 13 源，不进入 `all`、不依赖 `verify`/聚合库） |
| `bin/engine_opt_test.exe` | 优化轮独立测试（配置动态键持久化与升级、资源路径别名、MD2 clip、OBJ 大网格基准、GoldSrc BSP v30 合成解析与 ResourceRegistry 接入、内存纹理注册、球扫掠/角色台阶碰撞、字体多尺寸光栅化与 UI 圆角/描边原语、Win32 指针锁定、C++ 场景 API；`mingw32-make engine-opt-test`，不进入 `all`、不碰 `--verify`） |
| `bin/octa_bridge.dll` | qot 宿主桥 C ABI 动态库 |
| `bin/scene_module.dll` / `bin/scene_module_alt.dll` | qot 场景脚本模块（主配置与热重载 ALT 配置） |

### 可选模块编译

按需只编译用到的模块及其传递依赖，模块表与依赖 DAG 单一事实源在 `tools/octa_modules.py`（生成 `build/modules.mk` 与 `build/config.mk`，请勿手改生成文件）：

```
mingw32-make modules                                   # 列出 23 个模块与依赖
mingw32-make OCTA_MODULES=core,platform,rhi            # 只编译这 3 个模块（自动闭包）
mingw32-make OCTA_DISABLE=editor,app,verify            # 排除指定模块及其依赖者
mingw32-make config OCTA_MODULES=core,platform,rhi     # 落盘 build/config.mk 作为默认配置
mingw32-make minimal                                   # 构建 bin/octa_minimal.exe
mingw32-make module-rhi                                # 仅构建 rhi 模块库
mingw32-make security-test                             # 独立编译金币篡改最小实测（见下）
mingw32-make gameplay-test                             # 独立编译玩法原语测试（见下）
mingw32-make net-test                                  # 独立编译网络/服务端权威原语测试（见下）
mingw32-make texcodec-test                             # 独立编译压缩纹理编码器测试（见下）
mingw32-make platform-test                             # 独立编译平台强化测试（见下）
mingw32-make audio-test                                # 独立编译音频子模块测试（见下）
mingw32-make parse-test                                # 独立编译词法/语法原语测试（见下）
mingw32-make video-test                                # 独立编译视频帧源原语测试（见下）
mingw32-make particle-test                             # 独立编译粒子原语与效果测试（见下）
mingw32-make config-test                               # 独立编译声明式配置与热重载测试（见下）
mingw32-make i18n-test                                 # 独立编译多语言与中文渲染测试（见下）
mingw32-make OCTA_SHADOW_AUTO=1 -j4                    # 可选：全 TU 零源码改动自动插桩构建
mingw32-make clean-all                                 # 额外清理 build/config.mk 与 build/modules.mk
```

例如 `OCTA_MODULES=core,platform,rhi` 时只编译 9 个 `.o`（不编译 world/render/editor/app），生成 `build/libocta_core.a`、`build/libocta_platform.a`、`build/libocta_rhi.a` 与 `bin/octa_minimal.exe`。新增源文件需同步登记到 `tools/octa_modules.py` 的模块表。全量校验命令（`--verify` / `--verify-engine`）需默认全模块配置（无 `build/config.mk` 或 `OCTA_MODULES` 含 `verify`）。编译规则 `-MMD -MP -MT` 的头文件依赖增量构建保持有效。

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

`app::Engine` 单一持有 `ConfigRegistry` / `CommandRegistry` / `FrameClock` / `Vfs` / `ResourceRegistry` / `scene::SceneManager`（默认 `main` 场景）/ `editor::Editor` / `render::LegacyScene` / `render::DeferredRenderer`（按 `render.deferred` 懒初始化）/ `platform::Window` / `rhi::Device` / 可选 `script::SceneRuntime`；所有 GPU 与系统资源以 RAII 成对释放，无全局可变状态。`Engine::load_world_file` 加载 `.ogz`（Z-up→Y-up 自动旋转、内置 lightmap/PVS），`Engine::set_cube_slot_texture(slot, name)` 为 `cube_mat_<slot>` 绑定漫反射贴图；`Engine::create_scene` / `switch_scene` / `destroy_scene` 提供 C++ 原生多场景管理（非初始 scenes 默认启用实体渲染）；`Engine::render_scene_view(SceneViewDesc, w, h)` 在默认 framebuffer 上以独立 eye/target/fov/near/far 视锥叠加渲染指定场景实体（`clear_depth_first` 先只清深度，配合 `Device::clear_depth` 原语，典型用途第一人称视图模型/后视镜）；`Engine::save_cfg(path, include_dynamic)` 与 `ConfigRegistry::write_cfg(path, include_dynamic)` 可持久化动态配置键。`render.deferred 1` 启用延迟渲染链路（G-buffer MRT 3×RGBA16F + 深度纹理、法线贴图、方向光阴影深度贴图 + 3×3 PCF、≤8 点光源、ACES/Reinhard 合成），`render.shadows` 控制阴影；`Engine::last_gpu_frame_ms()` / `DeferredStats::gpu_ms` 提供 GPU 计时。

### Cube 世界 / PVS / 光照烘焙主链

`Engine` 持有 `CubeWorld` / `Pvs` / `LightmapSet` / `LightmapBaker` / `VisibilityScheduler` 与图集纹理；设置 cube 世界后 `run_frame` 在 forward（`render.deferred 0`）与延迟（`render.deferred 1`）两条主链上均消费它：

```cpp
octa::world::CubeWorld cw(4);  // extent=16
cw.set_cube(5, 1, 5, octa::world::CubeKind::Solid, 1);
octa::world::BakeLight sun;
sun.dir = {0.4f, -0.9f, 0.2f}; sun.intensity = 1.2f;
engine.set_cube_world(cw, {sun});
engine.config().set_float("render.cube_direction_maps", 1);
engine.config().set_float("render.cube_bounce_passes", 2);
engine.bake_world_lightmaps();
engine.set_dynamic_occluders({{{2.0f, 4.0f, 2.0f}, {6.0f, 5.0f, 6.0f}}});  // 运行时动态遮挡体
engine.rebuild_world_lighting({{{0.0f, 0.0f, 0.0f}, {3.0f, 16.0f, 16.0f}}});  // 局部增量重烘焙
// 也可直接加载真实 .ogz（只读，复用其内置 lightmap，direct UV）：
// engine.load_world_file("E:/.../complex.ogz");
```

光照烘焙支持方向光/点光 DDA 阴影射线、上半球天空可见度/反弹、`direction_maps`（主光方向图）、`bounce_passes`（0..4 pass 多反弹 radiosity）、常量面塌缩与内容去重、512² 二叉打包图集；`LightmapBaker::rebuild_dirty` 仅重算脏包围盒相交面并只上传 dirty atlas。PVS 为视线格 + 实心盒轴对齐合并的保守体素束，支持动态遮挡体；`VisibilityScheduler` 融合 PVS 静态位集、动态遮挡体与 `OcclusionQuery` 池做跳帧/分帧预算渐进剔除。延迟链通过 `DeferredRenderer::set_cube_binding` 把 cube 世界同时绘制进阴影深度图与 G-buffer。

## 命令行

```
octa [--frames N] [--script PATH] [--hot-reload] [--verify] [--self-test] [--verify-engine]
     [--no-script] [--editor] [--cfg PATH] [--scene PATH] [--layout PATH] [--ui PATH]
     [--assets DIR] [--log PATH] [--ogz PATH | --cube-world PATH] [--cube-demo]
     [--security-lab] [--help]
octa_cpp_demo [--frames N] [--scene PATH] [--cfg PATH] [--assets DIR] [--help]
octa_minimal [--frames N] [--help]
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
| `--hot-reload` | 节流轮询 cfg / `.octascene` / `.octalayout` / `.ui`（及 qot 源模块）指纹，变化即热重载，失败回滚旧状态 |
| `--layout PATH` | 加载 `.octalayout` 声明式场景布局（与 `--hot-reload` 配合可改文件即生效） |
| `--ui PATH` | 加载 `.ui` 声明式 UI 文案/配色/布局 |
| `--verify` | 确定性渲染回读 + RHI 负例 + 资源/BIH/场景/格式/引擎全量校验；配合 `--no-script` 时不加载 qot/桥 DLL，仅跑 C++/GL 断言 |
| `--verify-engine` | 独立进程内 C++ 图形 + 场景/实体/编辑器/预制体命令成功路径校验（`--verify` 会自动拉起并检查） |
| `--self-test` | 纯 CPU 数学/配置/命令/帧时钟/BIH/视锥/输入断言，不创建窗口 |
| `--ogz PATH` / `--cube-world PATH` | 配合 `--no-script`：只读加载 `.ogz` 地图并复用内置 lightmap（direct UV）渲染 |
| `--cube-demo` | 配合 `--no-script`：构建内置 cube 世界（PVS + 烘焙图集 + 渐进遮挡）演示；可与 `--cfg` 配合启用 `render.deferred 1` |
| `--security-lab` | 安全原语手动试验台（独立 CPU 循环，不加载 qot/窗口/GL），打印 PID 与各试验目标地址供 Cheat Engine 附加实测；`--frames N` 限制帧数 |

## 核心模块

| 目录 | 职责 |
| --- | --- |
| `src/core/` | 类型、日志（文件+环形缓冲）、数学（`vec2/3/4`、`Aabb`、`Ray`、`Plane`、`mat4::invert`、射线求交、量化向量）、`CfgDoc`（TOML 风格配置文档/事务提交）、`ConfigRegistry`、`CommandRegistry`、`FrameClock`、`InputState` |
| `src/config/` | 声明式配置与热重载：`HotReloadManager`（内容指纹轮询、`@include` 依赖、原子回滚）、`SceneLayout`（`.octalayout` 场景布局/原子替换/文本导出）、`UiLayout`（`.ui` 文案/配色/锚点布局） |
| `src/platform/` | 可插拔 `WindowBackend` 接口 + 默认 Win32/WGL 实现、系统/CPU 信息（CPUID 品牌/核心/SIMD/内存/OS）、`Window::set_pointer_lock`（Win32 隐藏光标/裁剪客户区/中心回绕相对鼠标位移，失焦恢复）、`SteadyClock` 单调计时、路径规范化与相对路径、`DirectoryIterator` 目录枚举、`FileWatcher` 变化轮询、`run_process` 同步与 `AsyncProcess` 非阻塞子进程、路径/临时文件/默认资源根工具 |
| `src/rhi/` / `src/rhi/gl/` | 后端无关 RHI 接口与 GL 3.3 Core 实现（buffer/纹理/采样器/FBO/**MRT 最多 4 颜色附件**/**Depth24 可采样深度纹理附件与深度专用目标**/MSAA/UBO/instancing/像素回读/索引偏移绘制/**缓冲回读 `read_buffer`**/**Transform Feedback（捕获 varying + begin/end + 光栅化丢弃）**/**点精灵（`point_size_from_shader`/`max_point_size`）**/**混合模式 BlendMode**/**遮挡查询**/**GPU 计时查询（阻塞 + 非阻塞结果）**/**RGTC1/RGTC2 与 BC1_RGB/BC3_RGBA/BC7_RGBA/ASTC_4x4_RGBA 压缩纹理上传（glCompressedTexImage2D，按扩展能力查询，默认不支持时明确拒绝；`TextureDesc::cpu_decode` 可显式提供 CPU 解码回退为 RGBA8）**/`supports_texture_format` 原生能力查询） |
| `src/ecs/` | 完整 ECS：代际实体、类型化组件池（稳定指针/多组件查询 `each<Ts...>`/`entities_with`）、组件类型注册表、系统调度（优先级/启用/运行计数）、父子层级（防环/子索引）、事件订阅发送 |
| `src/world/` | `Bih`（步长访问外部顶点、最长轴划分、迭代遍历、Möller–Trumbore、球体连续扫掠 `sphere_cast`）、`CharacterController`（竖直胶囊角色原语：CCD 防薄墙穿透、法线滑动、`step_height` 台阶跨越、地面/天花板接触）、`Frustum`（5 平面 + near/far、可见性与距离桶）、`CubeWorld`（八叉树/DDA/面剔除/水草天空）、`Pvs`（视线格 + 实心盒轴对齐合并 + 保守体素束 + 动态遮挡体 + 位集去重）、`VisibilityScheduler`（PVS + 动态遮挡 + `OcclusionQuery` 跳帧预算渐进剔除）、`.ogz` 只读解析（含内置 lightmap 直连 UV）、`lightmap`（`LightmapSet` 多图集 + 方向图 + 多反弹 radiosity + 常量塌缩/去重 + `LightmapBaker` 全量/增量重烘焙）、`LightmappedCubeMesh` |
| `src/resource/` | `Vfs`（目录 + zip/gzip 包挂载、路径规范化、CRC32、`resolve` 仅解析挂载）、`ImageData`（WIC 解 PNG/JPEG/BMP/GIF/TIFF + 自写 TGA，统一为自底向上 RGBA8）、`ObjLoader`（v/vt/vn/f、负索引、`o/g/usemtl` VSlot 分组、ngon 三角化；快速扫描 + 法线/顶点哈希缓存）、`BspLoader`（GoldSrc BSP v30 原生解析：`load_bsp` 产出 `BspData{entities 键值对实体表, textures 内嵌 miptex RGBA + 槽名归一化, geometry MeshData(plane 法线 + texinfo UV + fan 三角化)}`，全 lump 偏移/长度/计数边界校验与明确错误串，version≠30/截断/越界拒绝；`ResourceRegistry` 按 `.bsp` 扩展名接入，`MeshResource::bsp` 供玩法消费实体，`register_texture_pixels` 内存像素注册纹理原语）、`ResourceRegistry`（缓存、同路径多名称别名复用、占位回退、重载回滚、mtime+size+FNV-1a 轮询；材质可选 `normal_map`/`normal_strength`）、MD2 帧名 clip 分段与按 clip 采样（`md2_clips`/`load_md2_clip`，`AnimatedMeshData::frame_clips`，`sample_animated_mesh` 支持 clip 名） |
| `src/scene/` | `Scene`（底层 `ecs::World`，保留旧 API + `world()`/`world_matrix`/父子层级 + 自定义组件 codec 注册 `register_custom_component`）、稳定 `EntityId`（槽+代际）、`Transform`/组件（含 `InstanceGroupComponent`：变换 + 可选逐实例 tint/emissive）、`world_bounds`、`build_render_list`（视锥裁剪+排序）、`build_instance_batches`（实例组按 mesh submesh 与材质分段；可选逐实例视锥与距离剔除）、`raycast`（世界变换 + BIH）；`SceneManager`（命名多场景/切换/销毁规则） |
| `src/editor/` | 编辑器核心：`Editor`（选择/工具/编辑操作自动 undo/快捷键/射线拾取）、`UndoStack` + `SceneState` 精确快照恢复（含自定义 ECS 组件）、`.octaprefab` v2 版本化二进制（mesh/camera/light/animation/instance-group/自定义组件/父子，兼容 v1 读取/CRC）、即时模式 2D UI（`UiDrawList`：rect/panel/rect_outline/rounded_rect（图集四分之一圆角掩码）/text/`text_width`；文本按最终像素尺寸原生光栅化 1:1 绘制并整数对位，任意 scale 无重采样模糊；`UiRenderer` 批渲染/`UiContext` 命中点击） |
| `src/io/` | `.octascene` v2 版本化二进制格式（magic `OCTA` + version + 32B 头 + 节表 + 小端显式读写 + CRC32，节 `META`/`ENTITIES`/`MATERIALS`；v2 追加 parent/Animation/自定义组件，兼容 v1 读取） |
| `src/render/` | HDR 场景 + 可选 MSAA 解析，多级 bloom（4 级降采样 1/2→1/16 + 3 级升采样叠加），`post.tonemap`（0=Reinhard、1=ACES Filmic、2=Linear）+ 暗角，std140 UBO `PostParams`；格式回退链、着色器行号诊断、渲染列表消费、`render_instance_batches`（实例组 `draw_indexed_instanced`，实例流含模型矩阵 + tint + emissive，超 4096 实例自动分块）；`render_cube_world`（图集 lightmap `cube_lit_lm` + 方向图 + PVS 真实面剔除 + `VisibilityScheduler` 渐进遮挡）；`DeferredRenderer`（G-buffer MRT 3×RGBA16F + 深度纹理、法线贴图、阴影深度贴图 + PCF、≤8 点光源、合成；阴影/G-buffer 同时覆盖 `AnimationComponent` 动态网格、实例批（含逐实例 tint/emissive 与法线贴图）与 `DeferredCubeBinding` cube 世界） |
| `src/script/` | qot 宿主、C ABI 桥、桥 cvar/命令接入（次选） |
| `src/security/` | 安全 & 防作弊原语（独立模块，详见「安全 & 防作弊原语」）：`hash`（`mac64`/`block_digest`/`Entropy`）、`IntegrityGuard` 分块滚动哈希、`PageSentinel` 页哨兵+VEH、`DebugRegisterProbe` DR7/调试器探针、`SealedState` 随机分片+多异址备份+quorum 多数表决自愈、`DecoyField` 蜜罐诱饵、`ShadowCall` 显式守卫与 `-finstrument-functions` 自动插桩、`OpaquePredicate`、`SecurityMonitor` 信誉评分与策略建议、`TimingProbe` 稳健异常、`EnvironmentProbe` 白名单+基线+加权置信度 |
| `src/gameplay/` | 玩法 / AI / 武器原语（独立纯 CPU 模块，仅依赖 `core`，详见「游戏玩法 / AI / 武器原语」）：`WeaponSpec` 数据表 + Hitscan/Projectile/Bouncer、`GameplayWorld` 代际句柄/投射物/爆炸/护甲/击杀重生/`life_sequence`、固定子步 `step_movement`、`AiBrain` 状态栈/感知/瞄准/意图、`AiSquad` 编队槽位/分离力/意图合成、`WaypointGraph` + A*（代际戳+软障碍）+ `UniformGridIndex` 可插拔空间索引、`CollisionWorld` 内置 AABB 网格广相碰撞（`ray`/`resolve`/`can_occupy`/`provider`）、`GameRules` 计分与模式钩子；全部策略点可覆盖 |
| `src/net/` | 网络 / 服务端权威 / 持久化与跨服路由原语（独立纯 CPU 模块，依赖 `core`/`platform`/`resource`/`security`/`gameplay`，接口不含 Win32 类型，详见「网络 / 服务端权威与压缩纹理原语」）：`UdpSocket` 非阻塞回环收发、`Packet` 显式小端线格式、`ReliableChannel`（ack/ack_bits/重传/去重/有序与无序交付）、`Peer`/`NetHost`（server/client 握手/心跳/RTT/超时/事件环/钩子）、`DeltaEncoder`（基线快照+位掩码增量+varint 序列化）、`ServerAuthority`（输入校验/权威模拟/预测和解/`restore`）、`persistence`（`WorldState`/`Snapshot` 版本化二进制 + CRC32 + 可选 `mac64` 认证、`MemoryStore`/`VfsStore` 原子替换与 `platform::FileLock` 跨进程独占锁、`Wal` 与 `StateJournal` 原子提交/回滚/崩溃恢复）、`router`（区域/房间路由表、订阅、`NetHost` 真实转发、`HandoffTicket` MAC+nonce 防重放与 pending 会话持久化）、`gameplay_bridge`（稳定代际句柄、完整武器/投射物/AI 编解码与扩展快照、`SnapshotJitterBuffer`/`SnapshotHistory` 抖动缓冲与回滚重放、`GameplayAuthority`）、HTTP/1.1 解析与 WebSocket RFC6455 握手/帧编解码 |
| `src/texcodec/` | 通用压缩纹理 CPU 编码器（独立纯 CPU 模块，仅依赖 `core`，详见「网络 / 服务端权威与压缩纹理原语」）：`BC1`/`BC2`/`BC3`/`ETC1`/`ETC2_RGB8` 4×4、`BC7` 4×4、`ASTC_4x4`/`ASTC_5x5`/`ASTC_6x6` 块编码与解码（ASTC 解码覆盖 LDR 全模式：1–4 分区/混合端点格式/双平面/权重网格降采样/全部 LDR CEM 与量化档位；编码覆盖 1–3 分区/双平面/全部 LDR CEM）、`Registry` 可插拔块编码器钩子、非块整数倍尺寸边缘补齐、容量与坏块校验 |
| `src/audio/` | 音频子模块（独立纯 CPU 原语 + 可插拔设备，详见「平台与音频原语」）：`AudioBuffer` PCM16、`Resampler`、`WavLoader`/`WavWriter`、`Synth` 波形与 ADSR、`AudioMixer` 多声部混音/声像/淡入淡出/距离衰减、`AudioHooks` 可覆盖、`WinMmAudioDevice`/`NullAudioDevice`、`AudioEngine` |
| `src/video/` | 视频帧源与解码原语（独立模块，依赖 `core`/`resource`，详见「视频帧源原语」）：`VideoFrame`（RGBA8/RGB24/YUV420P/YUV422P/YUV444P/NV12）、`FrameSource`、`ImageSequenceSource`、`Y4mSource`（YUV4MPEG2 C420/C422/C444）、`MjpegAviSource`（RIFF AVI MJPG 帧经资源解码器或 `decode_override`）、`SyntheticFrameSource`、转换器（YUV 布局→RGBA8 BT.601/709 × Limited/Full + 线性色度、RGBA8→各 YUV 布局、RGB24↔RGBA8、任意布局缩放/裁剪）、`VideoHooks`（解码/后处理/时钟可覆盖）、`VideoPlayer`（帧钟同步/循环/丢帧/倍速/seek）、`VideoOutput`/`NullVideoOutput`/`CallbackVideoOutput` |
| `src/particle/` | 粒子原语（独立模块，CPU 核心/序列化仅依赖 `core`、GPU 粒子/渲染接入依赖 `rhi`，详见「粒子原语」）：`ParticlePool` 固定容量代际池、`Emitter`（9 种形状/速率/爆发/散布/随机区间/池满挂起补发）、`step_simulation` 固定子步 + 重力/阻尼/`ForceField`（Directional/Radial/Vortex）、碰撞（`PlaneCollision`/`SphereCollision`/`BoxCollision`/`ParticleCollisionSet` 与对应 `collide_*`）、`ParticleHooks`（`rand01`/`emit`/`on_spawn`/`on_force`/`collide`/`on_death`/`render_visible` 可覆盖）、`build_particle_instances`（插值/视锥与距离剔除/排序/统计）、`particle_io`（`ParticleEffect` 版本化二进制 + CRC32 序列化/文件读写）、`particle_gpu`（`GpuParticleSystem`：Transform Feedback 固定子步模拟 + 力场 UBO、双缓冲 ping-pong、点精灵渲染、`readback`/`readback_to_pool`）、`ParticleRenderer`（RHI 实例化 billboard 与点精灵两条路径 + 软圆/纹理/亮度 + Alpha/Additive/Premultiplied/Multiply 混合 + 可选受光/阴影，`ParticleRenderHooks` 可接管） |
| `src/parse/` | 词法/语法组合原语（独立纯 CPU 模块，仅依赖 `core`，详见「词法 / 语法解析原语」）：`Source`（UTF-8 解码/换行归一化/行表）、`Diag`/`DiagSink`、`Token`/`Lexer`（流式单步 + 物化、字符类表、关键字哈希、操作符最长匹配、可配置规则）、`Ast` arena（Slot 值池）、`TokenStream`（物化/lexer 直驱 + 窗口内回溯）、`ParserBase` 递归下降原语、`BinaryOpTable` + Pratt 优先级爬升、panic 恢复与深度保护 |
| `src/app/` / `src/verify/` | `Engine` 门面（多场景、按场景保留 Editor/undo + 渲染模式、Deferred、双计时器非阻塞 GPU 帧计时、共享 cvar 注册/SceneConfig 读写 helper、cube 世界/PVS/图集/烘焙器/渐进遮挡主链，关键入口默认接入影子栈守卫）、demo 场景与自动化验证（含子进程 `--verify-engine`；不含安全模块测试） |
| `examples/` / `tools/` / `test/` | `cpp_demo.cpp`（纯 C++ 全模块 API）、`minimal_demo.cpp`（仅 `core+platform+rhi`）；`octa_modules.py`（可选模块表与依赖 DAG 生成器）、`gen_anim_assets.py`（动画测试资产生成）；`test/security_tests.cpp`（金币篡改最小实测）、`test/gameplay_test.cpp`（玩法原语独立测试）、`test/net_test.cpp`（网络原语独立测试）、`test/texcodec_test.cpp`（压缩纹理独立测试）、`test/platform_test.cpp`（平台强化独立测试）、`test/audio_test.cpp`（音频子模块独立测试）、`test/parse_test.cpp`（词法/语法原语独立测试）、`test/video_test.cpp`（视频帧源独立测试）、`test/particle_test.cpp`（粒子原语与 GL 效果独立测试） |
| `assets/` | `models/cube.obj`（双 VSlot）、`textures/checker.png`（WIC 测试）、`scripts/*.qot` |

## 配置与命令（单一事实源）

`ConfigRegistry` 注册 int/float/string/bool 变量，支持 min/max 钳制、ReadOnly、Persist 持久化窗口（`write_cfg`/`exec_cfg`）、Override 栈、`on_change`、`register_dynamic`（游戏自有键免改引擎源码；支持显式类型/范围/`Dynamic|Persist` 注册，并允许后续显式注册升级按文本推断的 Dynamic 键且保留兼容当前值）、`reset_to_default`/`reset_all` 与两阶段事务提交（`apply_doc`/`exec_cfg_text`，失败不改任何旧值也不触发回调）。主要 cvar：`window.*`、`clear.*`、`camera.*`、`cube.speed`、`texture.cells`、`render.{width,height,msaa,deferred,shadows,shadow_size,normal_maps}`、`render.cube_{pvs,occlusion,direction_maps,bounce_passes}`、`render.instance_max_distance`（0=不限）、`post.{vignette,bloom,threshold,exposure,tonemap}`、`frame.{vignette,cube_speed_mult}`（逐帧覆盖，不落盘）、`hot_reload.interval`、`resource.auto_poll`、只读 `engine.version`。

`CommandRegistry` 仅暴露白名单命令：`quit`、`echo`、`help`、`config.write`、`config.reload [path]`、`scene.load`、`scene.save`、`scene.reload [path]`、`layout.load/save/reload [path]`、`ui.load/reload [path]`、`scene.create/switch/destroy/list`（多场景）、`texture.reload`、`script.reload`、`entity.create/destroy/move/select`、`editor.undo/redo`、`prefab.save/spawn`、`world.load`（加载 `.ogz`）、`world.bake`（全量图集烘焙）、`world.pvs`（重算 PVS）、`world.dirty x0 y0 z0 x1 y1 z1`（局部增量重烘焙，需图形/场景初始化）。签名 `i/f/s/b/v`、引号/转义分词、参数校验；不做 alias/字节码 VM。

## 声明式配置与热重载

场景布局、UI 文案与游戏调优均可用人类可编辑文本表达，改动文件即热重载，无需重新编译。配置文件支持 `[section]`、`[[array_table]]`、`key = value`、行内表 `{...}`、数组 `[...]`、`#`/`//` 注释、引号转义、bool/int/float/string/vec2/vec3/vec4/十六进制颜色、点号路径、`@include "file"`（相对路径、循环与深度保护）并兼容旧 `key value` 行；`CfgDoc::apply_to` 两阶段提交，任一未知键或越界值都会拒绝并保留旧值。

- `.octalayout`：`[scene]` 相机/清屏色、`[[material]]` VSlot、`[[texture]]`/`[[mesh]]` 预加载、`[[entity]]` 名称/网格/变换/材质覆盖/颜色/自发光/相机/点光/动画/父子/instances 实例组。
- `.ui`：`[ui.palette]` 配色、`[ui.text]` 文案模板、`[[ui.label]]`/`[[ui.button]]`/`[[ui.panel]]` 布局（支持 `anchor = left/center/right`、`stretch_width`）。
- `HotReloadManager`：按内容指纹（FNV-1a + 长度）节流轮询主文件与 `@include` 依赖，解析或应用失败自动保留上一份有效内容；可覆盖指纹、加载与应用回调，`parse_doc = false` 时支持二进制文件（如 `.octascene`）。
- `Engine`：`--cfg`/`--scene`/`--layout`/`--ui` 与 `--hot-reload` 直接接入上述服务；`Engine::poll_hot_reload(now)`、`Engine::watch_config/watch_scene/watch_layout/watch_ui`、`Engine::load_layout/save_layout/load_ui` 及对应命令由 C++ 调用。

```cpp
octa::ConfigRegistry cfg;
octa::CfgDoc doc;
doc.load_file("game.cfg");
doc.apply_to(cfg, true);                 // 允许自动注册游戏自有键，失败不改旧值

octa::config::HotReloadManager hot(0.12);
hot.add_file("game.cfg", octa::config::make_config_hooks(cfg, true, true));
hot.poll(clock_now_sec);

octa::config::SceneLayout layout;
layout.load("arena.octalayout", &engine.resources());
layout.apply(engine.scene(), engine.scene_meta());
hot.add_file("arena.octalayout", layout.make_hooks(engine.scene(), engine.scene_meta(),
                                                   &engine.resources()));
std::string text = octa::config::SceneLayout::dump_scene(engine.scene(), engine.scene_meta());

octa::config::UiLayout ui;
ui.load("arena.ui");
ui.emit(ui_draw, "menu.", static_cast<f32>(width));
std::string clicked = ui.hit_button(input, "menu.", static_cast<f32>(width));
```

验证与主线分离：`test/arena/bin/octa_range.exe --verify-config` 在临时副本上自动验证布局/配置/UI 热重载、坏文件回滚与 `@include` 依赖更新；独立测试 `mingw32-make config-test && bin\config_test.exe` 覆盖文档解析/诊断/事务/依赖/场景与 UI 布局。

## qot 次选接口

`scene.qot` 通过 FFI 调用 `octa_bridge.dll`：`octa_bridge_set_number/string`（写入 `ConfigRegistry`，越界/只读被拒且旧值保留）、`octa_bridge_log`、`octa_bridge_get_number`（读宿主逐帧状态）、`octa_bridge_set_cvar_num/str`、`octa_bridge_get_cvar_num/str`、`octa_bridge_exec`（白名单命令）、`octa_bridge_set_host_number`。逐帧回调约定模块仅定义一个无捕获闭包 `on_frame_cb`，返回转速倍率并可通过 `frame.vignette` 覆盖当前帧暗角（不落盘）。热重载以文件大小 + FNV-1a 指纹检测，失败时保留旧模块与旧配置。qot 路径共用 `ConfigRegistry` 单一事实源，`--cfg` 在脚本配置之后应用并覆盖，热重载后重新应用。

## 安全 & 防作弊原语

独立可选模块 `src/security/`，统一入口 `#include "security/security.h"`。只提供原语与策略建议（`SecurityMonitor::policy()` 不执行终止/踢出），不接管进程生命周期，也不依赖 qot：

- **多点同时篡改自愈**：`SealedState<T>` 默认 3 个随机 XOR 分片 + 5 个异址掩码备份交错存储，逻辑角色与盐/摘要一起加密，每次 `rotate()` 重排槽位映射；读取时以 `mac64` 值指纹 + 多数表决（`quorum = 3`）选出可信值并完整重建全部分片与备份，可自愈任意个分片 + ≤2 个备份被同时改写；超过阈值时 `get(tampered, &unrecoverable)` 明确标记不可恢复并返回零值而非被污染值。`cell_addresses()` / `shard_addresses()` / `backup_addresses()` 供本地试验台定位。
- **影子栈零手动插桩**：`Engine::exec_command` 与 `Engine::run_frame` 默认接入 `OCTA_SHADOW_CALL()`，使用 Engine 即有核心路径守卫；若需全 TU 零源码改动插桩，构建或编译目标 TU 时加 `-finstrument-functions`（`mingw32-make OCTA_SHADOW_AUTO=1`），由 `__cyg_profile_func_enter/exit` 自动维护 thread_local 影子栈，`AutoShadow::calls()` / `AutoShadow::mismatch_count()` 可观测（钩子仅用内联位运算，不递归；需包含 `security` 模块）。
- **启发式误报抑制**：`EnvironmentProbe::set_policy(HeuristicPolicy)` 配置白名单模块/窗口名与权重阈值，`capture_baseline()` 记录进程固有模块/窗口与 RWX 页数，`scan()` 返回 `assessment_score` 与 `assessment`（`Clean`/`Observation`/`Suspicious`/`HighConfidence`）。单一弱特征只作 `Observation` 记录、不扣分不告警；仅多维组合证据达阈值才判 `Suspicious`，私有 RWX 页只统计相对基线增量。

其余原语：`IntegrityGuard`（分块滚动哈希 + 乱序扫描表 + 块偏移定位）、`PageSentinel`（`PAGE_GUARD` + VEH 记录访问 PC/线程，RAII 恢复）、`DebugRegisterProbe`（DR0–DR3/DR7 与调试器三路探针）、`DecoyField`（蜜罐诱饵 + 异址镜像）、`TimingProbe`（中位数+MAD 异常）、`OpaquePredicate`（运行时熵恒真谓词）。

安全原语验证与主线**完全分离**，不并入 `--self-test` / `--verify`：

```
mingw32-make security-test && bin\security_test.exe [--frames N]
bin\octa.exe --security-lab
```

`test/security_tests.cpp` 只编 2 源（测试文件 + `src/security/hash.cpp`），给一个初始 100 的金币值，逐帧校验 `tampered`/`unrecoverable`/`healed` 并打印 PID 与 8 个 cell 地址供 Cheat Engine 附加实测（改动 ≤2 个备份时自愈、超出 quorum 时拒收污染值）；`--security-lab` 为全原语手动试验台，逐项 CE 清单见 `docs/DEVLOG.md`。

## 游戏玩法 / AI / 武器原语

独立可选模块 `src/gameplay/`（仅依赖 `core`，纯 CPU，无 RHI/Scene/qot 耦合），统一入口 `#include "gameplay/gameplay.h"`、`"gameplay/ai.h"`、`"gameplay/nav.h"`。**只提供原语与可覆盖钩子**，不封装成封闭 GameManager：默认实现是可替换的保底策略，开发者通过替换钩子即可改写伤害/命中/发射/AI 决策/选枪/碰撞/计分/随机源，无需改动引擎源码。

- `WeaponSpec` + `GameplayWorld`：数据表驱动武器（射速/伤害/扩散/弹速/射线数/射程/装填/弹夹/爆炸半径/击退/TTL/自伤），Hitscan（多射线圆柱命中聚合）/ Projectile（扫掠推进）/ Bouncer（反弹）三类弹道；护甲吸收、爆炸线性衰减、`life_sequence` 防重生误伤、事件环 `events()`；句柄从 1 起（0 为 `kInvalidHandle`），有上限与 NaN/dt/越界防护。
- `step_movement(Combatant&, const MoveIntent&, dt, CollisionProvider, MovementParams)`：固定子步（默认 5ms，上限保护）、地面/空中摩擦指数 lerp、重力/跳跃、台阶探测、墙面法线投影滑动；世界几何与可占空间由 `CollisionProvider` 回调注入，玩家与 AI 共用同一 `MoveIntent`。
- `AiBrain` / `AiAgent`：状态栈（Wait/Patrol/Pursue/Interest/Defend，压栈/弹栈/回退）+ 感知（视距/FOV/阵营/遮挡射线）+ 兴趣评分 + 按 skill 平滑转向与瞄准抖动；只输出意图到 `Combatant::intent`，不隐式驱动物理或 `World::update`。
- `WaypointGraph` + `AvoidSet`：A*（代际戳避免每次搜索清全图、二叉堆、软障碍只影响单次搜索不修改图）；可选 `UniformGridIndex` 通过 `set_spatial_index()` 加速 `closest()`（ring 扩展 + 搜索预算退化，结果与线性严格一致，图变动后 `rebuild()`）。
- `CollisionWorld`：内置静态 AABB 碰撞（代际句柄 + 均匀网格广相 + 大跨度退化全表扫描 + 上限保护），`ray` / `resolve`（最浅轴法线投影滑动、多盒迭代）/ `can_occupy`（台阶探测），`provider()` 直接注入 `GameplayWorld` 与 `step_movement`；也可替换为自定义 `CollisionProvider`（如接入 `world::CubeWorld` 的 DDA）。
- `AiSquad` + `formation_slots`：环形/楔形/线形槽位生成、锚点、同队分离力 `separation`、`steer_to` 意图合成；不隐式驱动物理，可在 `AiHooks::decide` 中零源码改动接入。
- `GameRules`：击杀/死亡/比分/团队/重生计时/分数上限，`frag_value` / `can_spawn` 模式钩子可覆盖。

```cpp
octa::gameplay::GameplayWorld w;
octa::gameplay::GameplayHooks hooks;
hooks.on_damage = [](void *, GameplayWorld &, u32, u32, f32 amount, const vec3 &) {
    return amount * 2.0f;   // 不改引擎源码即可改写伤害规则
};
w.set_hooks(hooks);
const u32 gun = w.add_weapon(spec);
const u32 a = w.add_actor(actor_a);
const u32 b = w.add_actor(actor_b);
w.fire(a, gun, {1, 0, 0});
w.update(dt);
```

验证与主线**完全分离**，不并入 `--self-test` / `--verify`：

```
mingw32-make gameplay-test && bin\gameplay_test.exe
```

`test/gameplay_test.cpp` 仅编 4 源（测试 + `src/gameplay/*.cpp`），不进入 `all`、不跑全量/回归、不链接 `build/libocta.a`、不写入 `build/obj`。

## 网络 / 服务端权威与压缩纹理原语

两个独立纯 CPU 模块（`src/net/` 依赖 `core`/`resource`/`gameplay`，`src/texcodec/` 仅依赖 `core`；不耦合 RHI/Scene/qot，不进入主链 `--verify`/`--self-test`，由各自独立测试目标回归）：

- `src/net/`（入口 `#include "net/net.h"`，平台实现隐藏在 `.cpp`，接口不含 Win32 类型）：`UdpSocket` / `TcpSocket` / `TcpListener` 非阻塞收发与 RAII 关闭；`Packet` 19 字节显式小端头（magic/version/kind/channel/seq/ack/ack_bits，含 `Fragment`）；`ReliableChannel` 滑动窗口重传、32 位 ack_bits、去重与有序/无序交付；`NetHost` server/client 握手、心跳 RTT、超时、多 peer 上限与事件环，超 `NetConfig::mtu` 消息自动可靠分片/重组（14 字节分片头、上限 64 片、超时清理）、`probe_mtu` 通过 Ping/Pong 探测 `PeerStats::mtu`、`NetHooks`（`validate_connect`/`on_connect`/`on_disconnect`/`on_packet`/`seal_packet`/`open_packet` 可覆盖，后两者在 wire 层注入加密/认证）。`DeltaEncoder` 做基线快照 + 位掩码字段增量 + varint 序列化；`ServerAuthority` 提供输入校验、权威 step、预测与 `reconcile` 和解，`AuthHooks`（`validate_input`/`step_simulation`/`on_mismatch` 可覆盖），内置纯函数 `KinematicSimulation` 可直接接入。`HttpMessage`、`WebSocketFrame`、`ws_server_handshake` 与 `WebSocketEndpoint` 提供 HTTP/1.1 解析、RFC6455 服务端握手、TCP 粘包缓冲、mask 校验、ping/pong 与 close 完整浏览器接入闭环。不引入 ENet/SDL 等第三方硬依赖。
- 服务端持久化与跨服路由（`#include "net/persistence.h"` / `"net/router.h"` / `"net/gameplay_bridge.h"`）：`WorldState`（tick + 有序 KV 条目）与 `Snapshot` 版本化小端帧（magic/version/长度/IEEE CRC32 + 可选 `mac64` 密钥认证，坏块、降级与尾随字节明确拒绝）；`SnapshotStore` 抽象（`read`/`write`/`exists`/`lock`/`unlock`/`atomic_write`）+ `MemoryStore` + `VfsStore`（注入 `resource::Vfs*`，临时文件原子替换与 `platform::FileLock` 跨进程独占锁），`PersistenceHooks`（`encode_state`/`decode_state`/`mac_key`/`on_commit`/`on_rollback`/`on_recover`）可替换状态编解码与回调；`Wal`（单调递增 seq 的 Put/Delete 帧日志 + `replay`）与 `StateJournal`（`stage`/`commit`/`rollback`/`save`/`recover`，先 WAL 后快照，任一失败恢复旧快照与旧 WAL）。`RouteTable`（区域/房间注册、负载与最轻节点选择）、`SubscriptionRegistry`、`Router::route`/`publish`/`forward`/`poll`（经 `NetHost` 真实 UDP 可靠转发）、`HandoffTicket` 版本化票据（CRC32 + 可选 `mac64` + nonce 防重放 + 过期检查）、`save_pending`/`load_pending` 迁移会话与已用 nonce 持久化、`begin_migration`/`complete_handoff`/`complete_migration`/`cancel_migration`，`RouterHooks` 可覆盖目标选择、授权、票据编解码与转发/迁移通知。`GameplayBridgeHooks` 与 `GameplayAuthority` 将稳定代际句柄的 `GameplayWorld` ↔ `Snapshot` 量化映射、扩展快照与完整武器/投射物/`AiBrain` 编解码、`InputCommand` ↔ `MoveIntent`、`ServerAuthority` 权威模拟/预测/和解、`SnapshotJitterBuffer` 抖动缓冲、`SnapshotHistory` 与 `rewind_and_replay` 延迟补偿、与 `WorldState`/`HandoffTicket` 串成闭环。

- `src/texcodec/`（入口 `#include "texcodec/texcodec.h"`）：`Format::BC1`/`BC2`/`BC3`/`ETC1`/`ETC2_RGB8`/`BC7` 4×4 与 `ASTC_4x4`/`ASTC_5x5`/`ASTC_6x6` 块编码与解码（BC2 DXT3 显式 4-bit alpha、ETC2_RGB8 兼容 ETC1 编码；BC7 解码支持全部 8 种模式，编码覆盖 1/2/3 子集分区 + 模式 4/5/6 + p-bit 与最小二乘端点量化；ASTC 为 LDR 配置：解码支持 void-extent、全块模式/权重网格降采样与全部权重量化档位、1–4 分区（含混合端点格式）、双平面权重、全部 LDR CEM（亮度/亮度+alpha/RGB/RGBA 的 direct、base+offset、base+scale）；编码覆盖 4x4/5x5/6x6、1–3 分区、单/双平面与全部 LDR CEM），按块尺寸补齐边缘像素，输出容量与坏块严格校验；`Registry` 支持 `register_format`/`reset_format` 在零源码改动下替换任意格式块编码器（4x4 用经典块回调，非 4x4 用 `encode_rect`/`decode_rect`）。`BC1`/`BC3`/`BC7`/`ASTC_4x4` 的 `encode()` 输出可经 `rhi::TextureFormat::BC1_RGB` / `BC3_RGBA` / `BC7_RGBA` / `ASTC_4x4_RGBA` 由 GL 后端 `glCompressedTexImage2D` 上传，`Device::supports_texture_format()` 查询原生扩展能力；不支持时默认明确拒绝，提供 `TextureDesc::cpu_decode` 回调时可显式回退为 CPU 解码后的 RGBA8 上传（不改变原生能力查询结果）。

```cpp
octa::net::NetHost server(octa::net::HostMode::Server);
server.start(0);
octa::net::NetHost client(octa::net::HostMode::Client);
octa::net::NetAddr addr = octa::net::NetAddr::loopback(server.local_port());
client.start(0, &addr);
client.connect(addr);
std::vector<octa::net::NetEvent> events;
client.send(1, "hello", 5, octa::net::Channel::ReliableOrdered);
server.tick(now, events); client.tick(now, events);

std::vector<u8> compressed;
octa::texcodec::encode(octa::texcodec::Format::BC3,
                       octa::texcodec::ImageView{rgba.data(), w, h}, compressed);
octa::rhi::TextureDesc td{w, h, octa::rhi::TextureFormat::BC3_RGBA};
td.data = compressed.data();  // 4 的倍数尺寸；GL 后端 glCompressedTexImage2D 上传
octa::rhi::TextureHandle tex = device->create_texture(td);

// WebSocket 服务端闭环（浏览器接入）
octa::net::TcpListener listener;
listener.open(0);
octa::net::TcpSocket conn;
listener.accept(conn);
octa::net::WebSocketEndpoint ws(std::move(conn));
octa::net::HttpMessage upgrade;
ws.accept_handshake(upgrade);
octa::net::WebSocketFrame frame;
ws.recv_frame(frame);
```

验证与主线**完全分离**：

```
mingw32-make net-test && bin\net_test.exe
mingw32-make texcodec-test && bin\texcodec_test.exe
```

`test/net_test.cpp` 仅编 9 源（测试 + `src/net/*.cpp` + `src/gameplay/gameplay.cpp` + `src/resource/vfs.cpp` + `src/core/log.cpp`，链接 `-lws2_32 -lz`），`test/texcodec_test.cpp` 仅编 4 源（测试 + `src/texcodec/*.cpp`）；两者不进入 `all`、不跑全量/回归、不链接 `build/libocta.a`、不写入 `build/obj`。

## 词法 / 语法解析原语

独立纯 CPU 模块 `src/parse/`（仅依赖 `core`，无异常、无全局状态，不进入主链 `--verify`/`--self-test`，由 `parse-test` 独立目标回归）。提供 lexer + parser 两级组合原语，用于构建 DSL/配置语言/表达式求值的前端；全部为原语与可覆盖配置，约等于手写递归下降的可控性与性能：

- `Source`：UTF-8 严格解码为码点数组、换行归一化（CRLF/CR→LF）、码点↔字节映射与行表；`from_text`/`load_file`，非法编码明确拒绝。
- `Diag`/`DiagSink`：错误/警告收集（行/列/码点），上限可配，不中断。
- `Token`/`Lexer`：流式 `next(Token&)` 单步推进（零分配，token 文本零拷贝指向源缓冲）或 `tokenize()` 物化；`LexerConfig` 可配置关键字表、操作符表（最长匹配优先，支持非 ASCII 码点）、注释样式（`//` `/* */` `#` `--`）、标识符规则（内置或自定义谓词）、数字字面量（十/十六/八/二进制、指数、溢出报错并置 `overflow` 标志）、字符串转义映射表（可覆盖/禁用，坏转义报错）、未知字符策略；实现为字符类表 + FNV 关键字哈希 + 操作符首码点分桶。
- `Ast`：arena 节点池，`Slot` 8 字节值（Node/List/Str/Int/Float/Bool），字符串/数值池分离，`register_kind` 注册节点类型与字段数。
- `TokenStream`：物化 `VectorStream` 或 `LiveStream`（lexer 直驱、按需读取并保留已读 token），两者均支持任意前瞻与任意回溯。
- `ParserBase`：`peek`/`advance`/`accept`/`expect`/`mark`/`rollback`/`sync_to` 递归下降原语与递归深度保护；错误进 `DiagSink`，全程无异常。
- `BinaryOpTable` + `parse_binary_pratt`：迭代式优先级爬升（左结合 O(1) 栈深、右结合受深度保护），运算符优先级/结合性表可注册可覆盖；处理器提供模板版（零间接开销）与 `std::function` 版。

```cpp
octa::parse::Source src;
octa::parse::DiagSink sink;
src.from_text("let x = 1 + 2 * f(3);", "cfg", &sink);

octa::parse::LexerConfig cfg;
cfg.keywords = {"let"};
cfg.operators = {"==", "!=", "+", "-", "*", "/"};
octa::parse::Lexer lex(src, cfg, &sink);
octa::parse::LiveStream stream(lex);
octa::parse::ParserBase p(stream, sink);

octa::parse::Ast ast;
const u32 kBinary = ast.register_kind("binary", 3);
// primary/binary 处理器由开发者提供，经 parse_binary_pratt 做优先级爬升
```

验证与主线**完全分离**：

```
mingw32-make parse-test && bin\parse_test.exe
```

`test/parse_test.cpp` 仅编 3 源（测试 + `src/parse/*.cpp`），覆盖 Source/UTF-8/行表、操作符最长匹配（含非 ASCII）、数字与字符串、流式/物化一致性、AST arena、任意回溯、优先级/结合性/一元/括号、panic 恢复、深度保护与端到端迷你语言前端。

## 平台与音频原语

引擎**不做可视化编辑器产品与自动流/一条龙工具链**，只提供稳健、可覆盖的原语，由开发者自行组合成更高上限：

- `src/platform/`（全部平台无关接口，Win32 细节封装在 `.cpp`）：`WindowBackend` 可插拔窗口/上下文后端（`WindowDesc::backend` 或 `Window::set_backend()` 注入，默认 Win32/WGL）、`query_system_info()`/`system_info()`（CPUID 品牌/核心/SIMD/内存/OS）、`SteadyClock` 单调计时、`normalize_path`/`relative_path`、`enum_directory`（递归与 `;` 分隔多扩展名过滤）、`FileWatcher`（mtime+size 轮询变化检测与 `snapshot()` 基线）、`AsyncProcess`（非阻塞子进程与超时等待/终止）。
- `src/audio/`（独立纯 CPU 原语 + 可插拔设备，仅依赖 `core`/`platform`）：`AudioBuffer` PCM16、`resample` 线性插值（1↔2 声道转换）、`load_wav`/`write_wav`/`load_wav_file`（PCM8/PCM16，块边界/RIFF 长度/参数严格校验）、`synth_tone`（Sine/Square/Saw/Triangle/Noise + ADSR）、`AudioMixer`（voice 上限、音量/声像/淡入淡出/循环/2D 距离衰减、`decode()` 资源解码）；`AudioHooks`（`post_mix`/`distance_gain`/`decode_override` 可覆盖）、`NullAudioDevice`（无头验证）、`WinMmAudioDevice`（WinMM `waveOut` 4 缓冲环形队列）、`AudioEngine`（组合 mixer 与 device，`load()`/`update()`）。

```cpp
octa::platform::SteadyClock clock;
octa::platform::SystemInfo info = octa::platform::query_system_info();
octa::platform::FileWatcher watcher(octa::platform::default_assets_dir(), 0.1);

octa::audio::AudioEngine engine;
engine.open(nullptr, 44100, 2, 2048);  // WinMM 不可用时自动回退 NullAudioDevice
auto tone = octa::audio::synth_tone(octa::audio::Waveform::Sine, 440.0, 0.5, 44100, 2);
engine.play(tone, 0.8f, -0.3f);
engine.update();
```

验证与主线**完全分离**：

```
mingw32-make platform-test && bin\platform_test.exe
mingw32-make audio-test && bin\audio_test.exe
```

`test/platform_test.cpp` 仅编 7 源（含 `src/platform/*.cpp` 与 `src/core/log.cpp`），`test/audio_test.cpp` 仅编 3 源（测试 + `src/audio/*.cpp`，链接 `-lwinmm`）；两者不进入 `all`、不跑全量/回归、不链接 `build/libocta.a`、不写入 `build/obj`。

## 视频帧源原语

独立模块 `src/video/`（依赖 `core`/`resource`，不耦合 RHI/Scene/qot，不进入主链 `--verify`/`--self-test`，由 `video-test` 独立目标回归）。只提供帧数据、转换与帧钟原语，外部解码器经 `FrameSource` 或 `VideoHooks::decode_override` 注入：

- `VideoFrame`（RGBA8/RGB24 packed 单平面；YUV420P/YUV422P/YUV444P 三平面；NV12 两平面 Y+交错 UV；带 `linesize`/`plane_offset`/`pts`/`timestamp_sec`，`allocate_frame()` 校验尺寸与溢出）；`FrameSource` 抽象（`next_frame`/`seek`/`reset`/`duration`/`frame_rate`/`width`/`height`）。
- `ImageSequenceSource`：读取帧序列（`ImageSequenceDesc::vfs` 走 `resource::Vfs`，为空则按本地文件路径），复用 `resource::decode_image()`（WIC PNG/JPEG/BMP/GIF/TIFF 与自写 TGA），把自底向上的 `ImageData` 转为顶向下 `VideoFrame`；`expand_sequence_paths()` 生成零填充路径列表。
- `Y4mSource`：YUV4MPEG2 无压缩视频源（`open(path, vfs)` / `open_memory()`；C420 系列/C422/C444，按帧索引 seek）。
- `MjpegAviSource`：RIFF AVI（`hdrl`/`movi`，MJPG 视频流）视频源，帧经 `VideoHooks::decode_override` 或 `resource::decode_image()`（WIC JPEG）解码为 RGBA8；支持 VFS/本地/内存打开与按帧索引 seek。
- `SyntheticFrameSource`：程序测试源（可配置尺寸/帧率/帧数/格式/循环，确定性图案，`render_frame()` 可独立取帧；非 RGBA8/RGB24/YUV420P 布局经 `convert_frame` 生成）。
- 转换原语：`yuv_to_rgba8` / `yuv420p_to_rgba8`（BT.601/BT.709 × Limited/Full，可选线性色度上采样，支持 YUV420P/422P/444P/NV12）、`rgba8_to_yuv`（目标各 YUV 布局，按子采样块平均色度）、`rgb24_to_rgba8`、`rgba8_to_rgb24`、`convert_frame`（含 YUV 布局互转的转换链）、`resize_frame`（Nearest/Bilinear，覆盖 packed 与全部 YUV 布局，NV12 交错 UV 双分量插值）、`crop_frame`（覆盖 packed 与全部 YUV 布局的任意坐标/尺寸，色度最近样本映射）。
- `VideoHooks`：`decode_override(bytes, name, frame)` 接管解码、`post_process(frame)` 输出前后处理/丢弃、`clock_override()` 注入时钟（默认 `steady_clock`）。
- `VideoOutput` 抽象 + `NullVideoOutput`（记录计数与末帧信息）+ `CallbackVideoOutput`（把帧交给调用方回调，便于上屏/上传纹理/转码，不引入 RHI 依赖）；`VideoPlayer`：帧钟同步（`play`/`pause`/`stop`/`seek`/`update(now_sec)`）、循环、丢帧（落后超过 1.5 帧丢弃）、倍速、帧回收/呈现统计。

```cpp
octa::video::ImageSequenceSource src;
src.open({&vfs, frames, 24.0});
octa::video::NullVideoOutput out;
octa::video::VideoPlayer player;
player.set_source(&src);
player.set_output(&out);
player.configure({false, false, 1.0});
player.play();
player.update(clock_sec);   // 按外部/钩子时钟推进并呈现到期帧
```

验证与主线**完全分离**：

```
mingw32-make video-test && bin\video_test.exe
```

`test/video_test.cpp` 仅编 6 源（测试 + `src/video/*.cpp` + `src/resource/{image,vfs}.cpp` + `src/core/log.cpp`，链接 `-lwindowscodecs -lole32 -lz`）；覆盖 6 种像素格式、YUV↔RGBA 全布局转换、缩放/裁剪（含任意 YUV 坐标）、图像序列、Y4M（C420/C422/C444）、MJPEG AVI（真实 WIC 编码 JPEG 帧与 `decode_override`）、回调输出与播放器帧钟/丢帧/循环；不进入 `all`、不跑全量/回归、不链接 `build/libocta.a`、不写入 `build/obj`。

## 粒子原语

独立模块 `src/particle/`（CPU 核心 `particle.h/.cpp` 与效果序列化 `particle_io.h/.cpp` 仅依赖 `core`；GPU 粒子 `particle_gpu.h/.cpp` 与渲染接入 `particle_renderer.h/.cpp` 依赖 `rhi`；不耦合 Scene/Engine/qot，不进入主链 `--verify`/`--self-test`，由 `particle-test` 独立目标回归）：

- `ParticlePool`：固定容量、代际 `ParticleHandle`（`index`+`generation`），`spawn/destroy/get/alive/clear/for_each`；容量满计入 `dropped_total`，非法参数计入 `rejected_total`，陈旧/越界句柄失效。
- 发射器 `Emitter`/`EmitterParams`/`emit_step`：速率累积与爆发（单次/周期）、9 种形状（Point/Sphere/SphereShell/Hemisphere/Box/Cone/Disc/Ring/Line）、初速大小与 `spread` 锥角散布、寿命/尺寸/颜色/旋转/自旋随机区间、确定性 PRNG（`seed`）；池满时挂起速率与爆发（上限 `kMaxEmitBacklog`/`kMaxBurstBacklog`），池出现空位后补发。
- 模拟 `step_simulation`：固定子步（`fixed_dt`/`max_substeps` 上限保护）、重力、指数阻尼、`max_speed`、力场 `ForceField`（Directional/Radial/Vortex，支持 `radius` 区域与 `falloff` 衰减）、寿命回收；内置碰撞 `PlaneCollision`/`collide_plane_y`、`SphereCollision`/`collide_sphere`（球外表面/球内壁）、`BoxCollision`/`collide_box`（AABB 外表面/内壁）、`ParticleCollisionSet`/`collide_colliders`（平面+球+盒组合）。
- `ParticleHooks` 可覆盖回调：`rand01`、`emit`（接管发射）、`on_spawn`（修改或拒绝）、`on_force`（覆盖加速度）、`collide`（碰撞注入）、`on_death`（复活或回收）、`render_visible`（实例剔除）。
- 实例构建 `build_particle_instances`：输出 36 字节 `ParticleInstance`（位置/尺寸/旋转/颜色），按寿命进度插值尺寸与颜色，执行钩子/距离/视锥球体剔除、稳定排序（`BackToFront`/`FrontToBack`/`ByAge`/`None`）、`max_instances` 截断与 `ParticleBuildStats` 统计。
- 效果序列化 `particle_io`：`ParticleEffect`（多发射器 + 模拟参数 + 力场列表），版本化二进制（magic `OCTP`、版本号、payload 长度、CRC32），`serialize/deserialize_particle_effect` 与 `save/load_particle_effect`；损坏/截断/错误版本/非法参数明确拒绝且不修改输出。
- 渲染接入 `ParticleRenderer`：RHI 实例化 billboard（`draw_instanced`，深度测试不写深度；预建 Alpha/Additive/Premultiplied/Multiply 四条管线，`ParticleBlendMode` 选用）与点精灵路径（`ParticleRenderParams::point_sprites` + `view`/`projection`/`viewport_height`：顶点着色器写 `gl_PointSize`（世界尺寸按投影缩放与视深度换算并 clamp 到设备最大点尺寸），`gl_PointCoord` 软圆/旋转/纹理，`draw_instanced(Points, 1, count)`）；`ParticleRenderParams` 支持相机 right/up、纹理采样、软圆衰减（`softness`）、亮度倍率（`intensity`）、可选方向光受光（`lit` + 球面伪法线 N·L）与可选阴影（`shadow_depth` 深度纹理 + `light_view_proj` + `shadow_bias`/`shadow_strength`）；`ParticleRenderHooks` 提供 `pre_render`/`render_instances`/`post_render` 接管绘制。建议在 Device 关闭前 `shutdown`；未释放资源随 Device 关闭统一回收，渲染器析构不访问设备。
- GPU 粒子 `particle_gpu`：`GpuParticleState`（5×vec4 = 80 字节：pos+life / vel+age / size_start+size_end+rotation+spin / rgba / drag+gravity_scale+user+flags）与 `gpu_particle_state_valid`/`gpu_particle_state_from_particle`/`gpu_particle_state_to_particle`；`GpuParticleSystem` 以双状态缓冲 ping-pong + Transform Feedback 实现 GPU 固定子步模拟（std140 UBO 传重力/全局阻尼/子步/最大速度与最多 4 个 ForceField，公式与 CPU `step_simulation` 一致，`fixed_dt`/`max_substeps` 拆分与超时丢弃一致，到期粒子冻结）；`upload`/`upload_range`/`set_active_count` 初始/发射/回收，`readback` 经 `read_buffer` 回读状态，`readback_to_pool` 将存活粒子转写 CPU `ParticlePool`；`render_points` 直接以状态缓冲为顶点流绘制点精灵（4 种混合模式，尺寸/距离/寿命 alpha 淡出/旋转/纹理/软圆/强度）。
- RHI 新原语：`PipelineDesc::blend_mode`（`BlendMode::None/Alpha/Additive/Premultiplied/Multiply`，旧 `blend` 布尔兼容）、`Device::read_buffer` 缓冲回读、Transform Feedback（`PipelineDesc::transform_feedback_varyings/_count/_interleaved` + `begin_transform_feedback`/`end_transform_feedback` + `set_rasterizer_discard`）、点精灵（`PipelineDesc::point_size_from_shader` + `Device::max_point_size()`）。

```cpp
octa::particle::ParticlePool pool(4096);
octa::particle::EmitterParams ep;
ep.shape = octa::particle::EmitterShape::Disc;
ep.rate = 200.0f; ep.speed_min = 0.4f; ep.speed_max = 1.1f;
ep.life_min = 0.6f; ep.life_max = 1.1f;
ep.color_start = {1.0f, 0.85f, 0.35f, 0.9f}; ep.color_end = {1.0f, 0.1f, 0.02f, 0.0f};
octa::particle::Emitter em; octa::particle::init_emitter(em, ep);
octa::particle::SimulationParams sp; sp.gravity = {0.0f, 1.5f, 0.0f};
octa::particle::emit_step(em, pool, dt);
octa::particle::step_simulation(pool, sp, nullptr, 0, dt);
std::vector<octa::particle::ParticleInstance> insts;
octa::particle::ParticleRenderOptions opt;
opt.eye = eye; opt.view_proj = &view_proj;
octa::particle::build_particle_instances(pool, opt, insts);
octa::particle::ParticleRenderer renderer;
renderer.init(device, 4096);
octa::particle::ParticleRenderParams rp;
rp.view_proj = view_proj.m; rp.camera_right = cam_right; rp.camera_up = cam_up;
rp.blend = octa::particle::ParticleBlendMode::Additive;   // 可选：Additive/Premultiplied/Multiply
rp.lit = true; rp.light_dir = {0.4f, 0.8f, 0.5f};         // 可选方向光受光
renderer.render(device, insts.data(), (u32)insts.size(), rp);
renderer.shutdown(device);
```

验证与主线**完全分离**：

```
mingw32-make particle-test && bin\particle_test.exe
bin\particle_test.exe --out-dir build\particle_out   # 可选输出目录（默认 build/particle_test，创建失败回退临时目录）
```

`test/particle_test.cpp` 仅编 9 源（测试 + `src/particle/*.cpp` + `src/rhi/gl/{gl_device,gl_loader}.cpp` + `src/platform/win32_window.cpp` + `src/core/log.cpp`，链接 `-lopengl32 -lgdi32 -luser32`）；覆盖粒子池容量与代际句柄/坏参数拒绝、发射器 9 种形状与速率/爆发/池满挂起补发、固定子步模拟与力场/阻尼/碰撞（平面/球外/球内/盒外/盒内/组合）、全部钩子覆盖、实例构建插值/排序/剔除/统计、效果序列化往返与损坏拒绝，以及真实 GL 离屏 FBO 渲染的像素与统计验证（软圆衰减/对称/混合排序/剔除/纹理/自定义渲染回调/4 种混合模式/受光/阴影/设备先关闭后渲染器析构安全/坏参数拒绝），另覆盖 GPU 粒子（Transform Feedback 模拟与 CPU 逐字段对照：重力/阻尼/最大速度/力场/子步上限、到期冻结、upload/upload_range/回读/`readback_to_pool`、点精灵状态缓冲直接渲染的尺寸/距离/寿命淡出/颜色/纹理/4 混合模式/坏参数、`ParticleRenderer` 点精灵路径与 billboard 覆盖一致性），并输出单粒子、喷泉、火焰、烟花、烟雾与 `gpu_points.ppm` 效果图到 `build/particle_test/*.ppm`；不进入 `all`、不跑全量/回归、不链接 `build/libocta.a`、不写入 `build/obj`。

## 多语言与中文支持

引擎 UI 从 5×7 ASCII 位图升级为 UTF-8 动态字形图集，支持中文等任意 Unicode 文本；本地化与字形来源均为可覆盖原语，不封装封闭管理器：

- `src/core/utf8.h`：`utf8_decode`/`utf8_valid`/`utf8_codepoint_count`/`utf8_encode`，非法序列拒绝或替换为 U+FFFD。
- `src/platform/font.h` + `src/platform/win32_font.cpp`：`FontRasterizer` 抽象与 `create_font_rasterizer(family)` 工厂，Win32 GDI `GetGlyphOutlineW(GGO_GRAY8_BITMAP)` 从系统中文字体光栅化灰度字形/ bearings/advance，自动探测支持中文的字体（非 BMP 走 UTF-16 代理对 TextOutW 路径）。
- `src/editor/font.h/.cpp`：`GlyphProvider` 可覆盖钩子（默认平台字体 + 内置 5×7 ASCII 兜底）、`UiFont` 动态 RGBA8 图集（按码点懒加载、缓存、自动扩容，保留实心白块供 `UiDrawList::rect`）、`UiDrawList::font` 与 `text_width`、`UiRenderer::init(device, UiFontDesc)`/`bind_font(draw)`；未绑定 `font` 时保持原 5×7 ASCII 行为。
- `src/i18n/localization.h/.cpp`（仅依赖 `core`）：`Localization` 支持内置英/中核心词条、UTF-8 `.octalang` 语言包（TOML 风格 `[strings]`，位于 `<assets>/lang/`）、回退链（`zh-CN`→`zh`→`en`）、`tr`/`tr_fmt`/`set_language`/`load_pack`/`load_dir`/`reload`、`LocalizationHooks` 可覆盖加载与缺失策略；`UiLayout::set_text_resolver` 与 `Editor::set_localization` 为文案入口。
- 运行期控制：cvar `ui.language`（默认 `en`）、`ui.font_size`（默认 `10`）、`ui.font_family`（空=自动探测）；命令 `locale.set <code>` / `locale.list`；CLI `--lang en|zh`。`assets/lang/{en,zh}.octalang` 提供编辑器与靶场界面文案。

```cpp
octa::i18n::Localization loc;
loc.load_dir("assets/lang");
loc.set_language("zh");
octa::editor::UiRenderer ui;
ui.init(device, {12.0f, ""});
octa::editor::UiDrawList draw;
ui.bind_font(draw);
draw.text(16.0f, 16.0f, loc.tr("editor.title", "OCTA EDITOR").c_str(),
          {1.0f, 1.0f, 1.0f, 1.0f}, 1.0f);
ui.render(device, draw, width, height);
```

## 开发者平台（dev/）

一站式本地开发平台（Python Flask + 原生前端，`pip install -r dev/requirements.txt` 后 `python dev/run.py` 访问 `http://127.0.0.1:8642`）：

- **控制台**：正在维护的项目数量、环境就绪摘要、引擎状态、当前/最近构建。
- **关于环境**：Python / g++ / mingw32-make / 引擎源码 / 产物 / build 目录 / qot 工具链检测，缺失项给配置引导（不含下载）；引擎与 qot 路径设置。
- **引擎管理**：概览、模块一览（`tools/octa_modules.py --list`）、`bin/` 产物清单。
- **编译排线**：Makefile 目标或自定义命令后台构建、实时增量日志、停止、构建历史与日志落盘。
- **项目管理（轻）**：注册/扫描/运行/构建/编辑/删除本地项目。

独立自测：`python dev/selftest.py`；HTTP 全 API 真实验证：`python dev/verify_http.py`。

## 验证

- `--self-test`：115 项 PASS 断言（数学/输入/轨道相机/配置/命令/帧时钟/日志/随机 BIH 与视锥/骨骼动画/dual-quat/CubeWorld/lightmap/PVS 视线格与保守体素束/动态遮挡/增量烘焙/方向图/多反弹/完整 ECS 组件池/多组件查询/系统调度/父子层级与防环/事件、`create_entity_reserved` free-list 一致性、Engine 共享 cvar/SceneConfig helper、prefab v2 编解码与损坏拒绝、UI 绘制列表/字体图集/命中测试、undo 栈标签与深度）。
- `--verify`（qot 模式）：297 项断言；`--no-script --verify`：283 项断言（不加载 qot/桥 DLL，跳过 qot 回调/热重载专属用例）；两者在任意 cwd 下均可通过。覆盖渲染/RHI 负例、RHI 混合模式（Alpha/Additive/Premultiplied/Multiply 像素回读）、RHI 缓冲回读/Transform Feedback/点精灵（gl_PointSize 尺寸与 gl_PointCoord 像素回读）、资源/BIH/场景/格式、Engine 命令成功路径（`--verify-engine` 子进程）、`.octascene`/`.octaprefab` v2 与 v1 兼容、PVS/光照烘焙/渐进遮挡、实例组渲染（`build_instance_batches` 分段/视锥与距离剔除/逐实例 tint 与 emissive、forward `draw_indexed_instanced` 逐实例 tint 像素回读、>4096 实例分块、deferred G-buffer 实例覆盖与实例法线贴图）、GPU 计时、压缩纹理扩展能力查询（BC7/ASTC 不支持时明确拒绝、支持时原生上传采样；显式 CPU 解码回调回退上传采样）、qot 绑定与 `--cfg` 覆盖、进程工具与资源根。
- `--verify-engine`：独立进程 38 项断言（Engine C++ 初始化/图形/资源/多场景与按场景 Editor undo/场景渲染与 legacy 切换/延迟路径/CLI scene save+load/prefab save+spawn/config.write/cube 世界 forward+deferred 与 `world.pvs`/`world.bake`/`world.dirty`）。
- 独立测试目标（均不进入 `all`、不跑全量/回归、不写入 `build/obj`；除 `engine-opt-test` 链接 `build/libocta.a` 外不链接聚合库）：`security-test`（金币篡改最小实测）、`gameplay-test`、`net-test`、`texcodec-test`、`platform-test`、`audio-test`、`parse-test`、`video-test`、`particle-test`、`config-test`（105 项：文档解析/诊断/序列化、事务与动态键、热重载与依赖、场景/UI 布局）、`i18n-test`（42 项：UTF-8 解码/非法序列、语言包/回退链/切换/重载/钩子、UiLayout 文案解析与重载保持、GDI 中英文字形光栅化、UiFont 缓存/扩容/空格透明/白块、中文 UTF-8 字形数与宽度、离屏 GL 中文像素断言）、`engine-opt-test`（100 项：配置动态键升级与持久化、资源路径别名、MD2 clip、OBJ 大网格基准与负例、GoldSrc BSP v30 合成解析/错误拒绝/ResourceRegistry 接入/内存纹理注册、真实 `.ogz` v32/v33 解析与 Z-up→Y-up 旋转、Bih 球扫掠/CharacterController 薄墙与台阶、字体多尺寸光栅化/像素对位/rounded_rect 与 rect_outline 原语、Win32 指针锁定、C++ 场景 API）。打靶游戏 `test/arena` 端到端验证：`cd test/arena && mingw32-make && bin\octa_range.exe --verify-config`（18 项配置/布局/UI 热重载与回滚验证）。

## 进一步防护（引导）

本模块**不预留内核驱动或 DMA 接口**，范围止于用户态原语：用户态无法阻断内核态读写或外部 DMA 设备的物理内存访问。若业务需要对抗驱动级作弊或 DMA 硬件外挂，应在此原语层之上另行引入：经过签名的内核驱动（进程保护、内存读写过滤、回调监控）、IOMMU / VT-d DMA 重映射与设备白名单、硬件信任根与远程证明、以及服务端权威状态校验（客户端仅作表现）。这些能力属于独立的安全基础设施，本仓库不提供、不承诺。

## 许可

MIT License，见 `LICENSE`。
