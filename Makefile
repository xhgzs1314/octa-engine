.DEFAULT_GOAL := all

CXX = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -fsigned-char -MMD -MP -Isrc
# OCTA_SHADOW_AUTO=1 为所有 TU 开启 -finstrument-functions 零源码改动影子栈插桩
# （需包含 security 模块以链接 __cyg_profile_func_enter/exit；cfi.cpp 自身排除插桩）
AUTO_INSTR_FLAGS = $(if $(filter 1,$(OCTA_SHADOW_AUTO)),-finstrument-functions -finstrument-functions-exclude-file-list=src/security/cfi.cpp,)
AUTO_MINIMAL_HOOK_SRC = $(if $(filter 1,$(OCTA_SHADOW_AUTO)),src/security/cfi.cpp src/security/hash.cpp,)
LDFLAGS = -lopengl32 -lgdi32 -luser32 -lwindowscodecs -lole32 -lz -lws2_32 -lwinmm
AR = ar

# qot 编译器与运行时（可按环境覆盖）；OCTA_WITH_QOT=0 时不生成 qot 脚本模块产物
QOT_ROOT ?= E:/QGuoat-jsq/QGuoat/qotc
QOTC ?= $(QOT_ROOT)/qotc.exe
QOT_RUNTIME ?= $(QOT_ROOT)/runtime
OCTA_WITH_QOT ?= 1

# Qt 风格可选模块配置：OCTA_MODULES=core,platform,rhi 或 OCTA_DISABLE=editor,app,verify
# 也可先 `make config` 落盘 build/config.mk 作为默认配置
OCTA_MODULES ?=
OCTA_DISABLE ?=
OCTA_CONFIG ?= build/config.mk
-include $(OCTA_CONFIG)
OCTA_CFG_ARGS = $(if $(OCTA_MODULES),--modules $(OCTA_MODULES)) $(if $(OCTA_DISABLE),--disable $(OCTA_DISABLE))
$(shell python tools/octa_modules.py $(OCTA_CFG_ARGS) --emit-mk build/modules.mk)
include build/modules.mk

BRIDGE_SRC = src/script/host_bridge.cpp
LIB_SRC = $(OCTA_SRCS)
LIB_OBJS = $(patsubst %.cpp,build/obj/%.o,$(notdir $(LIB_SRC)))
vpath %.cpp $(sort $(dir $(LIB_SRC)))
LIB = build/libocta.a
MINIMAL_LIBS = build/libocta_core.a build/libocta_platform.a build/libocta_rhi.a

OUT = bin/octa.exe
CPP_DEMO_OUT = bin/octa_cpp_demo.exe
MINIMAL_OUT = bin/octa_minimal.exe
SECURITY_TEST_OUT = bin/security_test.exe
SECURITY_TEST_SRC = test/security_tests.cpp src/security/hash.cpp
SECURITY_TEST_HDR = src/security/sealed.h src/security/hash.h
GAMEPLAY_TEST_OUT = bin/gameplay_test.exe
GAMEPLAY_TEST_SRC = test/gameplay_test.cpp src/gameplay/ai.cpp src/gameplay/gameplay.cpp src/gameplay/nav.cpp
GAMEPLAY_TEST_HDR = src/gameplay/ai.h src/gameplay/gameplay.h src/gameplay/nav.h
NET_TEST_OUT = bin/net_test.exe
NET_TEST_SRC = test/net_test.cpp src/net/net.cpp src/net/sync.cpp src/net/persistence.cpp src/net/router.cpp src/net/gameplay_bridge.cpp src/gameplay/gameplay.cpp src/gameplay/ai.cpp src/gameplay/nav.cpp src/resource/vfs.cpp src/platform/file_lock.cpp src/security/hash.cpp src/core/log.cpp
NET_TEST_HDR = src/net/net.h src/net/persistence.h src/net/router.h src/net/gameplay_bridge.h src/gameplay/gameplay.h src/gameplay/ai.h src/gameplay/nav.h src/resource/vfs.h src/platform/file_lock.h src/security/hash.h
TEXCODEC_TEST_OUT = bin/texcodec_test.exe
TEXCODEC_TEST_SRC = test/texcodec_test.cpp src/texcodec/texcodec.cpp src/texcodec/bc7.cpp src/texcodec/astc.cpp
TEXCODEC_TEST_HDR = src/texcodec/texcodec.h src/texcodec/bc7_tables.inc src/texcodec/astc_tables.inc
PLATFORM_TEST_OUT = bin/platform_test.exe
PLATFORM_TEST_SRC = test/platform_test.cpp src/platform/paths.cpp src/platform/process.cpp src/platform/system.cpp src/platform/filesystem.cpp src/platform/win32_window.cpp src/core/log.cpp
PLATFORM_TEST_HDR = src/platform/window.h src/platform/paths.h src/platform/process.h src/platform/system.h src/platform/filesystem.h
AUDIO_TEST_OUT = bin/audio_test.exe
AUDIO_TEST_SRC = test/audio_test.cpp src/audio/audio_core.cpp src/audio/audio_device.cpp
AUDIO_TEST_HDR = src/audio/audio.h
PARSE_TEST_OUT = bin/parse_test.exe
PARSE_TEST_SRC = test/parse_test.cpp src/parse/lex.cpp src/parse/parse.cpp
PARSE_TEST_HDR = src/parse/lex.h src/parse/parse.h
VIDEO_TEST_OUT = bin/video_test.exe
VIDEO_TEST_SRC = test/video_test.cpp src/video/video.cpp src/video/player.cpp src/resource/image.cpp src/resource/vfs.cpp src/core/log.cpp
VIDEO_TEST_HDR = src/video/video.h src/resource/image.h src/resource/vfs.h
PARTICLE_TEST_OUT = bin/particle_test.exe
PARTICLE_TEST_SRC = test/particle_test.cpp src/particle/particle.cpp src/particle/particle_io.cpp src/particle/particle_gpu.cpp src/particle/particle_renderer.cpp src/rhi/gl/gl_device.cpp src/rhi/gl/gl_loader.cpp src/platform/win32_window.cpp src/core/log.cpp
PARTICLE_TEST_HDR = src/particle/particle.h src/particle/particle_io.h src/particle/particle_gpu.h src/particle/particle_renderer.h src/particle/particle_point_shaders.h src/rhi/rhi.h
CONFIG_TEST_OUT = bin/config_test.exe
CONFIG_TEST_SRC = test/config_test.cpp src/core/cfg_doc.cpp src/core/config.cpp src/core/log.cpp src/config/hot_reload.cpp src/config/scene_layout.cpp src/config/ui_layout.cpp src/platform/paths.cpp src/platform/filesystem.cpp src/platform/win32_window.cpp src/platform/win32_font.cpp src/scene/scene.cpp src/ecs/ecs.cpp src/resource/resource_registry.cpp src/resource/vfs.cpp src/resource/obj_loader.cpp src/resource/image.cpp src/resource/animated_mesh.cpp src/resource/animation.cpp src/resource/md2_loader.cpp src/resource/md3_loader.cpp src/resource/md5_loader.cpp src/resource/iqm_loader.cpp src/resource/smd_loader.cpp src/rhi/gl/gl_device.cpp src/rhi/gl/gl_loader.cpp src/world/bih.cpp src/world/frustum.cpp src/world/cube_world.cpp src/world/lightmap.cpp src/world/pvs.cpp src/world/visibility.cpp src/world/ogz_loader.cpp src/render/renderer.cpp src/editor/ui.cpp src/editor/font.cpp
CONFIG_TEST_HDR = src/core/cfg_doc.h src/core/config.h src/config/hot_reload.h src/config/scene_layout.h src/config/ui_layout.h src/rhi/rhi.h src/editor/font.h src/editor/ui.h
I18N_TEST_OUT = bin/i18n_test.exe
I18N_TEST_SRC = test/i18n_test.cpp src/i18n/localization.cpp src/config/ui_layout.cpp src/core/cfg_doc.cpp src/core/config.cpp src/core/log.cpp src/editor/font.cpp src/editor/ui.cpp src/platform/win32_font.cpp src/platform/win32_window.cpp src/platform/paths.cpp src/platform/filesystem.cpp src/rhi/gl/gl_device.cpp src/rhi/gl/gl_loader.cpp
I18N_TEST_HDR = src/i18n/localization.h src/config/ui_layout.h src/core/utf8.h src/editor/font.h src/editor/ui.h src/platform/font.h src/rhi/rhi.h
ENGINE_OPT_TEST_OUT = bin/engine_opt_test.exe
ENGINE_OPT_TEST_SRC = test/engine_opt_test.cpp
ENGINE_OPT_TEST_HDR = src/core/config.h src/resource/md2_loader.h src/resource/obj_loader.h src/resource/resource_registry.h src/world/bih.h src/world/character.h src/app/engine.h src/platform/window.h
BRIDGE_OUT = bin/octa_bridge.dll
QOT_SRC = assets/scripts/scene.qot
QOT_GEN = build/scene_gen.cpp
QOT_OUT = bin/scene_module.dll
QOT_ALT_SRC = assets/scripts/scene_alt.qot
QOT_ALT_GEN = build/scene_alt_gen.cpp
QOT_ALT_OUT = bin/scene_module_alt.dll

.PHONY: all clean clean-all modules config minimal module-rhi security-test gameplay-test net-test texcodec-test platform-test audio-test parse-test video-test particle-test config-test i18n-test engine-opt-test

ifeq ($(OCTA_FULL_BUILD),1)
all: $(OCTA_LIBS) $(BRIDGE_OUT) $(if $(filter 1,$(OCTA_WITH_QOT)),$(QOT_GEN) $(QOT_OUT) $(QOT_ALT_GEN) $(QOT_ALT_OUT)) $(LIB) $(OUT) $(CPP_DEMO_OUT) $(MINIMAL_OUT)
else
all: $(OCTA_LIBS) $(if $(filter 1,$(OCTA_MINIMAL_OK)),$(MINIMAL_OUT))
endif

build/obj/%.o: %.cpp
	@if not exist build\obj mkdir build\obj
	$(CXX) $(CXXFLAGS) $(AUTO_INSTR_FLAGS) -MT "$@" -c $< -o "$(subst /,\,$(@))"

$(LIB): $(LIB_OBJS)
	@if not exist build mkdir build
	$(AR) rcs "$(subst /,\,$(LIB))" $(LIB_OBJS)

$(OUT): src/main.cpp $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) src/main.cpp $(LIB) $(LDFLAGS) -o "$(subst /,\,$(OUT))"

$(CPP_DEMO_OUT): examples/cpp_demo.cpp $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) examples/cpp_demo.cpp $(LIB) $(LDFLAGS) -o "$(subst /,\,$(CPP_DEMO_OUT))"

$(MINIMAL_OUT): examples/minimal_demo.cpp $(MINIMAL_LIBS)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(AUTO_INSTR_FLAGS) examples/minimal_demo.cpp $(MINIMAL_LIBS) $(AUTO_MINIMAL_HOOK_SRC) $(LDFLAGS) -o "$(subst /,\,$(MINIMAL_OUT))"

$(BRIDGE_OUT): $(BRIDGE_SRC)
	@if not exist bin mkdir bin
	$(CXX) -std=c++17 -O2 -Wall -Wextra -shared -static-libgcc -static-libstdc++ "$(BRIDGE_SRC)" -o "$(subst /,\,$(BRIDGE_OUT))"

$(QOT_GEN): $(QOT_SRC)
	@if not exist build mkdir build
	"$(subst /,\,$(QOTC))" --in=$(subst /,\,$(QOT_SRC)) --emit=cpp --dll --out=$(subst /,\,$(QOT_GEN))

$(QOT_OUT): $(QOT_GEN)
	@if not exist bin mkdir bin
	$(CXX) -std=c++17 -O2 -shared -static-libgcc -static-libstdc++ -I "$(QOT_RUNTIME)" "$(QOT_GEN)" "$(QOT_RUNTIME)/libqotrt_cpp.a" -o "$(subst /,\,$(QOT_OUT))" -lws2_32 -lsecur32 -lcrypt32

$(QOT_ALT_GEN): $(QOT_ALT_SRC)
	@if not exist build mkdir build
	"$(subst /,\,$(QOTC))" --in=$(subst /,\,$(QOT_ALT_SRC)) --emit=cpp --dll --out=$(subst /,\,$(QOT_ALT_GEN))

$(QOT_ALT_OUT): $(QOT_ALT_GEN)
	@if not exist bin mkdir bin
	$(CXX) -std=c++17 -O2 -shared -static-libgcc -static-libstdc++ -I "$(QOT_RUNTIME)" "$(QOT_ALT_GEN)" "$(QOT_RUNTIME)/libqotrt_cpp.a" -o "$(subst /,\,$(QOT_ALT_OUT))" -lws2_32 -lsecur32 -lcrypt32

modules:
	@python tools/octa_modules.py --list

config:
	@python tools/octa_modules.py $(OCTA_CFG_ARGS) --config "$(OCTA_CONFIG)"
	@echo "module config written to $(OCTA_CONFIG)"

minimal:
	@python tools/octa_modules.py --modules core,platform,rhi --emit-mk build/modules.mk
	@$(MAKE) --no-print-directory -f Makefile OCTA_MODULES=core,platform,rhi $(MINIMAL_OUT)

module-rhi:
	@python tools/octa_modules.py --modules rhi --emit-mk build/modules.mk
	@$(MAKE) --no-print-directory -f Makefile OCTA_MODULES=rhi build/libocta_rhi.a

# 安全模块独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
security-test: $(SECURITY_TEST_SRC) $(SECURITY_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(SECURITY_TEST_SRC) -luser32 -o "$(subst /,\,$(SECURITY_TEST_OUT))"

# 玩法原语独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
gameplay-test: $(GAMEPLAY_TEST_SRC) $(GAMEPLAY_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(GAMEPLAY_TEST_SRC) -o "$(subst /,\,$(GAMEPLAY_TEST_OUT))"

# 网络/服务端权威原语独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
net-test: $(NET_TEST_SRC) $(NET_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(NET_TEST_SRC) -lws2_32 -lz -o "$(subst /,\,$(NET_TEST_OUT))"

# 压缩纹理编码器独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
texcodec-test: $(TEXCODEC_TEST_SRC) $(TEXCODEC_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(TEXCODEC_TEST_SRC) -o "$(subst /,\,$(TEXCODEC_TEST_OUT))"

# 平台强化独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
platform-test: $(PLATFORM_TEST_SRC) $(PLATFORM_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(PLATFORM_TEST_SRC) -lopengl32 -lgdi32 -luser32 -o "$(subst /,\,$(PLATFORM_TEST_OUT))"

# 音频子模块独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
audio-test: $(AUDIO_TEST_SRC) $(AUDIO_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(AUDIO_TEST_SRC) -lwinmm -o "$(subst /,\,$(AUDIO_TEST_OUT))"

# 词法/语法原语独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
parse-test: $(PARSE_TEST_SRC) $(PARSE_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(PARSE_TEST_SRC) -o "$(subst /,\,$(PARSE_TEST_OUT))"

# 视频帧源原语独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
video-test: $(VIDEO_TEST_SRC) $(VIDEO_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(VIDEO_TEST_SRC) -lwindowscodecs -lole32 -lz -o "$(subst /,\,$(VIDEO_TEST_OUT))"

# 粒子原语独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
particle-test: $(PARTICLE_TEST_SRC) $(PARTICLE_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(PARTICLE_TEST_SRC) -lopengl32 -lgdi32 -luser32 -o "$(subst /,\,$(PARTICLE_TEST_OUT))"

# 声明式配置/热重载/场景布局/UI 布局独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
config-test: $(CONFIG_TEST_SRC) $(CONFIG_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(CONFIG_TEST_SRC) -lopengl32 -lgdi32 -luser32 -lwindowscodecs -lole32 -lz -o "$(subst /,\,$(CONFIG_TEST_OUT))"

# 多语言/中文渲染独立测试：不进入 all，不依赖 libocta.a/verify，不写 build/obj
i18n-test: $(I18N_TEST_SRC) $(I18N_TEST_HDR)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(I18N_TEST_SRC) -lopengl32 -lgdi32 -luser32 -o "$(subst /,\,$(I18N_TEST_OUT))"

# 优化轮独立测试（配置动态键/资源别名/OBJ/MD2 clip/碰撞/场景 API）：不进入 all，不碰 --verify
engine-opt-test: $(ENGINE_OPT_TEST_SRC) $(ENGINE_OPT_TEST_HDR) $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) $(ENGINE_OPT_TEST_SRC) $(LIB) $(LDFLAGS) -o "$(subst /,\,$(ENGINE_OPT_TEST_OUT))"

clean:
	@if exist "$(subst /,\,$(OUT))" del /q "$(subst /,\,$(OUT))"
	@if exist "$(subst /,\,$(CPP_DEMO_OUT))" del /q "$(subst /,\,$(CPP_DEMO_OUT))"
	@if exist "$(subst /,\,$(MINIMAL_OUT))" del /q "$(subst /,\,$(MINIMAL_OUT))"
	@if exist "$(subst /,\,$(SECURITY_TEST_OUT))" del /q "$(subst /,\,$(SECURITY_TEST_OUT))"
	@if exist "$(subst /,\,$(GAMEPLAY_TEST_OUT))" del /q "$(subst /,\,$(GAMEPLAY_TEST_OUT))"
	@if exist "$(subst /,\,$(NET_TEST_OUT))" del /q "$(subst /,\,$(NET_TEST_OUT))"
	@if exist "$(subst /,\,$(TEXCODEC_TEST_OUT))" del /q "$(subst /,\,$(TEXCODEC_TEST_OUT))"
	@if exist "$(subst /,\,$(PLATFORM_TEST_OUT))" del /q "$(subst /,\,$(PLATFORM_TEST_OUT))"
	@if exist "$(subst /,\,$(AUDIO_TEST_OUT))" del /q "$(subst /,\,$(AUDIO_TEST_OUT))"
	@if exist "$(subst /,\,$(PARSE_TEST_OUT))" del /q "$(subst /,\,$(PARSE_TEST_OUT))"
	@if exist "$(subst /,\,$(VIDEO_TEST_OUT))" del /q "$(subst /,\,$(VIDEO_TEST_OUT))"
	@if exist "$(subst /,\,$(PARTICLE_TEST_OUT))" del /q "$(subst /,\,$(PARTICLE_TEST_OUT))"
	@if exist "$(subst /,\,$(CONFIG_TEST_OUT))" del /q "$(subst /,\,$(CONFIG_TEST_OUT))"
	@if exist "$(subst /,\,$(I18N_TEST_OUT))" del /q "$(subst /,\,$(I18N_TEST_OUT))"
	@if exist "$(subst /,\,$(ENGINE_OPT_TEST_OUT))" del /q "$(subst /,\,$(ENGINE_OPT_TEST_OUT))"
	@if exist "$(subst /,\,$(BRIDGE_OUT))" del /q "$(subst /,\,$(BRIDGE_OUT))"
	@if exist "$(subst /,\,$(QOT_OUT))" del /q "$(subst /,\,$(QOT_OUT))"
	@if exist "$(subst /,\,$(QOT_ALT_OUT))" del /q "$(subst /,\,$(QOT_ALT_OUT))"
	@if exist "$(subst /,\,$(QOT_GEN))" del /q "$(subst /,\,$(QOT_GEN))"
	@if exist "$(subst /,\,$(QOT_ALT_GEN))" del /q "$(subst /,\,$(QOT_ALT_GEN))"
	@if exist "$(subst /,\,$(LIB))" del /q "$(subst /,\,$(LIB))"
	@if exist "build\libocta_*.a" del /q build\libocta_*.a
	@if exist "build\obj" rmdir /s /q "build\obj"

clean-all: clean
	@if exist "$(subst /,\,$(OCTA_CONFIG))" del /q "$(subst /,\,$(OCTA_CONFIG))"
	@if exist "build\modules.mk" del /q "build\modules.mk"

-include $(patsubst %.cpp,build/obj/%.d,$(notdir $(LIB_SRC)))
