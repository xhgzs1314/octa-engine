#include "platform/filesystem.h"
#include "platform/paths.h"
#include "platform/process.h"
#include "platform/system.h"
#include "platform/window.h"

#include <chrono>
#include <direct.h>
#include <cstdio>
#include <limits>
#include <cstring>
#include <string>
#include <thread>

using namespace octa;
using namespace octa::platform;

static int g_total = 0;
static int g_failed = 0;
#define CHECK(...)                                                                       \
    do {                                                                                 \
        ++g_total;                                                                       \
        if (!(__VA_ARGS__)) {                                                            \
            ++g_failed;                                                                  \
            std::printf("  FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                 \
        }                                                                                \
    } while (0)

class MockBackend final : public WindowBackend {
public:
    bool create(const WindowDesc &desc) override
    {
        created = true;
        width_ = desc.width;
        height_ = desc.height;
        title_ = desc.title ? desc.title : "";
        return true;
    }
    void destroy() override { created = false; }
    bool pump_events() override { ++pumps; input_.begin_frame(); return !closed_; }
    void swap_buffers() override { ++swaps; }
    bool make_context_current() override { return created; }
    bool set_vsync(bool enabled) override { vsync_ = enabled; return true; }
    u32 width() const override { return width_; }
    u32 height() const override { return height_; }
    bool should_close() const override { return closed_; }
    void request_close() override { closed_ = true; }
    void set_title(const char *t) override { title_ = t ? t : ""; }
    const InputState &input() const override { return input_; }
    void *native_handle() const override { return const_cast<void *>(static_cast<const void *>(&tag)); }

    bool created = false;
    bool closed_ = false;
    bool vsync_ = false;
    u32 width_ = 0, height_ = 0;
    u32 pumps = 0, swaps = 0;
    u32 tag = 0xABCD;
    std::string title_;
    InputState input_;
};

static void test_window_backend()
{
    MockBackend mock;
    Window w;
    CHECK(w.set_backend(&mock));
    WindowDesc desc;
    desc.width = 640;
    desc.height = 480;
    desc.vsync = true;
    desc.title = "custom";
    CHECK(w.create(desc));
    CHECK(mock.created && w.width() == 640 && w.height() == 480);
    CHECK(w.make_context_current() && w.set_vsync(false) && !mock.vsync_);
    CHECK(w.pump_events() && mock.pumps == 1);
    w.swap_buffers();
    CHECK(mock.swaps == 1);
    w.set_title("changed");
    CHECK(mock.title_ == "changed");
    CHECK(w.native_handle() == &mock.tag);
    CHECK(!w.should_close());
    w.request_close();
    CHECK(w.should_close() && !w.pump_events());
    w.destroy();
    CHECK(!mock.created);

    MockBackend mock2;
    WindowDesc desc2;
    desc2.backend = &mock2;
    desc2.width = 320;
    CHECK(w.create(desc2));
    CHECK(mock2.created && w.width() == 320);
    w.destroy();
    CHECK(w.set_backend(nullptr));
}

static void test_system_info()
{
    const SystemInfo &si = system_info();
    CHECK(si.os_name == "Windows" || si.os_name == "POSIX");
    CHECK(si.cpu.logical_cores >= 1 && si.cpu.physical_cores >= 1);
    CHECK(si.physical_memory_bytes > 0);
    CHECK(si.cpu.sse2);
    SystemInfo fresh = query_system_info();
    CHECK(fresh.cpu.logical_cores == si.cpu.logical_cores);

    SteadyClock clock;
    u64 t0 = clock.now_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    u64 t1 = clock.now_ns();
    CHECK(t1 >= t0);
    CHECK(clock.elapsed_ns(t0) >= 1000000ull);
    CHECK(clock.now_sec() > 0.0);
    CHECK(clock.elapsed_sec(t0) > 0.0);
}

static void test_paths()
{
    CHECK(normalize_path("a/b/../c/./d.txt") == "a\\c\\d.txt");
    CHECK(normalize_path("C:/dir//sub/../file") == "C:\\dir\\file");
    CHECK(normalize_path("") == "");
    CHECK(normalize_path("./") == ".");
    CHECK(relative_path("C:\\a\\b", "C:\\a\\b\\c\\d.txt") == "c\\d.txt");
    CHECK(relative_path("C:\\a\\b\\c", "C:\\a\\x.txt") == "..\\..\\x.txt");
    CHECK(relative_path("C:\\a", "D:\\b") == "D:\\b");
    CHECK(!executable_dir().empty());
    CHECK(!temp_dir().empty());
    std::string tmp = temp_file_path("octa_plat", 7, ".tmp");
    CHECK(tmp.find("octa_plat") != std::string::npos);
    CHECK(!quote_arg("a b").empty());
}

static void test_filesystem()
{
    std::string dir = join_path(temp_dir(), "octa_platform_test_dir");
    std::string sub = join_path(dir, "sub");
    std::string f1 = join_path(dir, "alpha.txt");
    std::string f2 = join_path(sub, "beta.bin");
    std::string f3 = join_path(dir, "gamma.TXT");
    std::remove(f1.c_str());
    std::remove(f2.c_str());
    std::remove(f3.c_str());
    _rmdir(sub.c_str());
    _rmdir(dir.c_str());
    CHECK(_mkdir(dir.c_str()) == 0);
    CHECK(_mkdir(sub.c_str()) == 0);
    auto write_file = [](const std::string &path, const char *text) {
        std::FILE *f = std::fopen(path.c_str(), "wb");
        if (!f) return false;
        std::fwrite(text, 1, std::strlen(text), f);
        std::fclose(f);
        return true;
    };
    CHECK(write_file(f1, "hello"));
    CHECK(write_file(f2, "binary"));
    CHECK(write_file(f3, "UPPER"));

    auto top = enum_directory(dir, false);
    CHECK(top.size() == 3);
    auto txt = enum_directory(dir, false, ".txt");
    CHECK(txt.size() == 2);
    auto all = enum_directory(dir, true);
    CHECK(all.size() == 4);
    auto multi = enum_directory(dir, false, ".txt;.bin");
    CHECK(multi.size() == 2);
    auto rec_multi = enum_directory(dir, true, ".TXT;.BIN");
    CHECK(rec_multi.size() == 3);

    FileWatcher watcher(dir, 0.1, false, ".txt");
    CHECK(watcher.snapshot().size() == 2);
    std::vector<FileChange> changes;
    CHECK(watcher.poll(1.0, changes) == 0);
    CHECK(write_file(f1, "hello-world-longer"));
    CHECK(watcher.poll(1.015, changes) == 0);  // 节流
    CHECK(watcher.poll(2.0, changes) >= 1);
    bool modified = false;
    for (auto &c : changes) if (c.type == FileChange::Type::Modified && c.path == f1) modified = true;
    CHECK(modified);
    changes.clear();
    CHECK(write_file(join_path(dir, "delta.txt"), "new"));
    CHECK(watcher.poll(3.0, changes) >= 1);
    bool added = false;
    for (auto &c : changes) if (c.type == FileChange::Type::Added) added = true;
    CHECK(added);
    changes.clear();
    CHECK(std::remove(f1.c_str()) == 0);
    CHECK(watcher.poll(4.0, changes) >= 1);
    bool removed = false;
    for (auto &c : changes) if (c.type == FileChange::Type::Removed && c.path == f1) removed = true;
    CHECK(removed);

    std::remove(f1.c_str());
    std::remove(f2.c_str());
    std::remove(f3.c_str());
    std::remove(join_path(dir, "delta.txt").c_str());
    _rmdir(sub.c_str());
    _rmdir(dir.c_str());
}

static void test_async_process()
{
    AsyncProcess p;
    CHECK(!p.is_running());
    CHECK(!p.start("", ""));
    std::string cmd = join_path(temp_dir(), "octa_async_test.txt");
    std::remove(cmd.c_str());
    CHECK(p.start("C:\\Windows\\System32\\cmd.exe", "/c exit 7"));
    u32 code = 0;
    CHECK(p.wait(5.0, code));
    CHECK(code == 7);
    CHECK(!p.is_running());
    CHECK(p.poll(code) && code == 7);
    p.close();

    AsyncProcess p2;
    CHECK(p2.start("C:\\Windows\\System32\\cmd.exe", "/c ping -n 6 127.0.0.1 >nul"));
    CHECK(p2.is_running());
    CHECK(!p2.wait(0.05, code));
    CHECK(p2.terminate());
    CHECK(p2.wait(3.0, code));
    AsyncProcess moved = std::move(p2);
    CHECK(!moved.is_running());
    p2.close();

    AsyncProcess p3;
    CHECK(p3.start("C:\\Windows\\System32\\cmd.exe", ""));
    CHECK(p3.terminate());
    CHECK(p3.wait(std::numeric_limits<f64>::quiet_NaN(), code));
    CHECK(!p3.is_running());
}

int main()
{
    test_window_backend();
    test_system_info();
    test_paths();
    test_filesystem();
    test_async_process();
    std::printf("[platform-test] RESULT: %d passed, %d failed\n", g_total - g_failed, g_failed);
    return g_failed ? 1 : 0;
}
