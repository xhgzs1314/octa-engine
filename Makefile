CXX = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -fsigned-char -MMD -MP -Isrc
LDFLAGS = -lopengl32 -lgdi32 -luser32 -lwindowscodecs -lole32 -lz
AR = ar

# qot 编译器与运行时（可按环境覆盖）
QOT_ROOT ?= E:/QGuoat-jsq/QGuoat/qotc
QOTC ?= $(QOT_ROOT)/qotc.exe
QOT_RUNTIME ?= $(QOT_ROOT)/runtime

BRIDGE_SRC = src/script/host_bridge.cpp
LIB_SRC = $(filter-out $(BRIDGE_SRC) src/main.cpp,$(wildcard src/*.cpp src/*/*.cpp src/*/*/*.cpp))
LIB_OBJS = $(patsubst %.cpp,build/obj/%.o,$(notdir $(LIB_SRC)))
vpath %.cpp $(sort $(dir $(LIB_SRC)))
LIB = build/libocta.a

OUT = bin/octa.exe
CPP_DEMO_OUT = bin/octa_cpp_demo.exe
BRIDGE_OUT = bin/octa_bridge.dll
QOT_SRC = assets/scripts/scene.qot
QOT_GEN = build/scene_gen.cpp
QOT_OUT = bin/scene_module.dll
QOT_ALT_SRC = assets/scripts/scene_alt.qot
QOT_ALT_GEN = build/scene_alt_gen.cpp
QOT_ALT_OUT = bin/scene_module_alt.dll

.PHONY: all clean

all: $(BRIDGE_OUT) $(QOT_GEN) $(QOT_OUT) $(QOT_ALT_GEN) $(QOT_ALT_OUT) $(LIB) $(OUT) $(CPP_DEMO_OUT)

build/obj/%.o: %.cpp
	@if not exist build\obj mkdir build\obj
	$(CXX) $(CXXFLAGS) -MT "$@" -c $< -o "$(subst /,\,$(@))"

$(LIB): $(LIB_OBJS)
	@if not exist build mkdir build
	$(AR) rcs "$(subst /,\,$(LIB))" $(LIB_OBJS)

$(OUT): src/main.cpp $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) src/main.cpp $(LIB) $(LDFLAGS) -o "$(subst /,\,$(OUT))"

$(CPP_DEMO_OUT): examples/cpp_demo.cpp $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) examples/cpp_demo.cpp $(LIB) $(LDFLAGS) -o "$(subst /,\,$(CPP_DEMO_OUT))"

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

clean:
	@if exist "$(subst /,\,$(OUT))" del /q "$(subst /,\,$(OUT))"
	@if exist "$(subst /,\,$(CPP_DEMO_OUT))" del /q "$(subst /,\,$(CPP_DEMO_OUT))"
	@if exist "$(subst /,\,$(BRIDGE_OUT))" del /q "$(subst /,\,$(BRIDGE_OUT))"
	@if exist "$(subst /,\,$(QOT_OUT))" del /q "$(subst /,\,$(QOT_OUT))"
	@if exist "$(subst /,\,$(QOT_ALT_OUT))" del /q "$(subst /,\,$(QOT_ALT_OUT))"
	@if exist "$(subst /,\,$(QOT_GEN))" del /q "$(subst /,\,$(QOT_GEN))"
	@if exist "$(subst /,\,$(QOT_ALT_GEN))" del /q "$(subst /,\,$(QOT_ALT_GEN))"
	@if exist "$(subst /,\,$(LIB))" del /q "$(subst /,\,$(LIB))"
	@if exist "build\obj" rmdir /s /q "build\obj"

-include $(patsubst %.cpp,build/obj/%.d,$(notdir $(LIB_SRC)))
