CXX = g++
CXXFLAGS = -std=c++17 -O2 -Wall -Wextra -fsigned-char -I../../src
LDFLAGS = -lopengl32 -lgdi32 -luser32 -lwindowscodecs -lole32 -lz -lws2_32 -lwinmm
LIB = ../../build/libocta.a
OUT = bin/octa_range.exe

.PHONY: all clean run

all: $(OUT)

$(OUT): game.cpp $(LIB)
	@if not exist bin mkdir bin
	$(CXX) $(CXXFLAGS) game.cpp $(LIB) $(LDFLAGS) -o "$(subst /,\,$(OUT))"

$(LIB):
	@echo missing $(LIB) - build it from the repository root with: mingw32-make build/libocta.a
	@exit /b 1

run: $(OUT)
	"$(subst /,\,$(OUT))"

clean:
	@if exist "$(subst /,\,$(OUT))" del /q "$(subst /,\,$(OUT))"
