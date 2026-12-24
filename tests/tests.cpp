// Plain test runner: no framework, no window.
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

#include "app/settings.h"
#include "app/util.h"
#include "platform/associations_win.h"
#include "platform/platform.h"
#include "viewer/audio_graph.h"
#include "viewer/folder_list.h"

#include "check.h"

using namespace ps;
namespace fs = std::filesystem;


static fs::path temp_dir() {
    static const fs::path d = [] {
        fs::path p = fs::temp_directory_path() / ("premier-slop-tests-" + std::to_string(GetCurrentProcessId()));
        fs::create_directories(p);
        return p;
    }();
    return d;
}

static void test_settings() {
    Settings s;
    s.volume = 37.5f;
    s.single_instance = false;
    s.window_w = 1600;
    s.maximized = true;
    s.exporting = {true, "av1", "nvenc", 2, false, "mp3"};
    const Settings r = Settings::parse(s.to_json());
    CHECK(r.volume == 37.5f && !r.single_instance && r.mix_audio && r.window_w == 1600 && r.maximized);
    CHECK(r.exporting == s.exporting);
    CHECK(Settings::parse("{\"renderer\": \"a b\", \"quality\": 9}").exporting == ExportSettings{});
    const Settings bad = Settings::parse("{\"volume\": 9999, \"window_w\": \"x\", \"mix_audio\": maybe");
    CHECK(bad.volume == 100.f && bad.window_w == 1280 && bad.mix_audio);
    CHECK(Settings::parse("").window_h == 720);

    const std::string file = to_utf8(temp_dir() / u8"настройки" / "settings.json");
    CHECK(s.save(file) && s.save(file));
    CHECK(Settings::load(file).volume == 37.5f);
}

static void test_audio_graph() {
    CHECK(build_mix_graph({}).empty());
    CHECK(build_mix_graph({1}).empty());
    const std::string g = build_mix_graph({1, 2, 5});
    CHECK(g.starts_with("[aid1][aid2][aid5]amix=inputs=3:normalize=0"));
    CHECK(g.ends_with("[ao]"));
    const auto label = [](const char* handler, const char* title = "") { return describe_track(1, handler, title).label; };
    CHECK(describe_track(0, "mix", "mix").mix && !describe_track(0, "app-1", "mix").mix && !describe_track(0, "Mix", "Mix").mix);
    CHECK(label("mix") == "Микс" && label("other", "other") == "Остальной звук");
    CHECK(label("app-1", "app-1") == "Приложение 1" && label("app-12") == "Приложение 12" && label("app-2", "Discord") == "Discord");
    CHECK(label("mic-1") == "Микрофон 1" && label("mic-2", "Yeti") == "Yeti");
    CHECK(label("app-") == "Дорожка 2: app-" && label("mic-01") == "Дорожка 2: mic-01" && label("app-1x") == "Дорожка 2: app-1x");
    CHECK(label("SoundHandler") == "Дорожка 2" && label("") == "Дорожка 2" && label("SoundHandler", "Chat") == "Дорожка 2: Chat");
}

static void test_folder_list() {
    const fs::path dir = temp_dir() / u8"папка 🎬";
    fs::create_directories(dir / "clip4.mp4");  // a folder that looks like a clip
    for (const char8_t* n : {u8"clip10.mp4", u8"clip2.MKV", u8"clip1.mp4", u8"Ролик.mp4", u8"notes.txt"})
        std::ofstream(dir / n) << "x";
    const auto list = scan_folder(to_utf8(dir / "clip1.mp4"));
    CHECK(list.size() == 4);
    if (list.size() != 4) return;
    auto at = [&](const char8_t* n) { return to_utf8(dir / n); };
    CHECK(list[0] == at(u8"clip1.mp4") && list[1] == at(u8"clip2.MKV") && list[2] == at(u8"clip10.mp4"));
    CHECK(list[3] == at(u8"Ролик.mp4"));

    CHECK(neighbour(list, list[0], 1) == list[1]);
    CHECK(neighbour(list, list[0], -1).empty());
    CHECK(neighbour(list, list[3], 1).empty());
    CHECK(neighbour(list, list[1], 2) == list[3]);
    // clip5 was deleted: neighbours are clip2 and clip10
    CHECK(neighbour(list, at(u8"clip5.mp4"), 1) == list[2]);
    CHECK(neighbour(list, at(u8"clip5.mp4"), -1) == list[1]);
    CHECK(neighbour({}, list[0], 1).empty());
    CHECK(scan_folder(to_utf8(dir / "missing" / "a.mp4")).empty());
}

static void test_single_instance() {
    SetEnvironmentVariableW(L"PREMIER_SLOP_DATA_DIR", temp_dir().c_str());
    std::mutex m;
    std::vector<std::string> got;
    auto count = [&] { std::lock_guard l(m); return got.size(); };
    {
        platform::SingleInstance first, second;
        CHECK(first.claim([&](std::string p) { std::lock_guard l(m); got.push_back(std::move(p)); }));
        CHECK(!second.claim([](std::string) {}));
        for (int i = 0; i < 20; ++i) CHECK(second.forward("C:\\видео\\clip " + std::to_string(i) + ".mp4"));
        CHECK(second.forward(""));
        for (int i = 0; i < 200 && count() < 21; ++i) Sleep(5);
    }
    CHECK(got.size() == 21);
    if (got.size() == 21) CHECK(got[7] == "C:\\видео\\clip 7.mp4" && got[20].empty());
    platform::SingleInstance again;  // the name is free after shutdown
    CHECK(again.claim([](std::string) {}));
}

// Uses a private hive file, the real registry is not touched.
static void test_associations() {
    HKEY root = nullptr;
    const fs::path hive = temp_dir() / "test.hive";
    CHECK(RegLoadAppKeyW(hive.c_str(), &root, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0) == ERROR_SUCCESS);
    if (!root) return;
    auto read = [&](const wchar_t* key, const wchar_t* name) {
        wchar_t buf[512]{};
        DWORD size = sizeof buf;
        return RegGetValueW(root, key, name, RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS
                   ? std::wstring(buf) : std::wstring(L"<none>");
    };
    CHECK(platform::write_associations(root, L"C:\\Мои программы\\p.exe") == ERROR_SUCCESS);
    CHECK(read(L"Software\\Classes\\PremierSlop.Video\\shell\\open\\command", nullptr) ==
          L"\"C:\\Мои программы\\p.exe\" \"%1\"");
    CHECK(read(L"Software\\PremierSlop\\Capabilities\\FileAssociations", L".mkv") == L"PremierSlop.Video");
    CHECK(read(L"Software\\RegisteredApplications", L"premier-slop") == L"Software\\PremierSlop\\Capabilities");
    CHECK(read(L"Software\\Classes\\.mp4\\OpenWithProgids", L"PremierSlop.Video").empty());
    CHECK(platform::remove_associations(root) == ERROR_SUCCESS);
    CHECK(read(L"Software\\RegisteredApplications", L"premier-slop") == L"<none>");
    CHECK(read(L"Software\\Classes\\.mp4\\OpenWithProgids", L"PremierSlop.Video") == L"<none>");
    CHECK(platform::remove_associations(root) == ERROR_SUCCESS);  // repeated removal is fine
    RegCloseKey(root);
}

int main() {
    SetConsoleOutputCP(CP_UTF8);
    test_settings();
    test_audio_graph();
    test_folder_list();
    test_single_instance();
    test_associations();
    std::error_code ec;
    fs::remove_all(temp_dir(), ec);
    std::printf(failures ? "%d check(s) failed\n" : "all tests passed\n", failures);
    return failures != 0;
}
