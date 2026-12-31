// 最小实测程序：金币值（初始 100），只校验其是否被篡改。
// 编译：mingw32-make security-test   （仅 2 个 cpp，秒级，不进入 all/不跑回归）
// 运行：bin\security_test.exe [--frames N]；开 Cheat Engine 附加本进程 PID 改动任一 cell 即可观察。
#include "security/sealed.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace octa;
using namespace octa::security;

int main(int argc, char **argv)
{
    i32 max_frames = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            max_frames = static_cast<i32>(std::atoi(argv[++i]));
        }
    }

    SealedState<i32> gold;
    gold.init(100);
    std::uintptr_t cells[SealedState<i32>::kCells] = {};
    gold.cell_addresses(cells, SealedState<i32>::kCells);

    std::printf("[gold-test] pid=%u gold=100 cells=%zu quorum=%zu\n",
                static_cast<u32>(GetCurrentProcessId()),
                static_cast<std::size_t>(SealedState<i32>::kCells),
                static_cast<std::size_t>(SealedState<i32>::kQuorum));
    for (std::size_t i = 0; i < SealedState<i32>::kCells; ++i) {
        std::printf("[gold-test]   cell[%zu]=0x%llX\n", i,
                    static_cast<unsigned long long>(cells[i]));
    }
    std::fflush(stdout);

    for (i32 frame = 0;; ++frame) {
        bool tampered = false, unrecoverable = false;
        const i32 value = gold.get(tampered, &unrecoverable);
        std::printf("[gold-test] f=%d gold=%d tampered=%d unrecoverable=%d healed=%u\n",
                    frame, value, tampered ? 1 : 0, unrecoverable ? 1 : 0,
                    gold.recovered_count());
        std::fflush(stdout);
        if ((frame % 5) == 0) gold.rotate();
        if (max_frames > 0 && frame + 1 >= max_frames) break;
        Sleep(200);
    }
    return 0;
}
