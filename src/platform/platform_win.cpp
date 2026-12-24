#include "platform/platform.h"

#include <windows.h>
#include <audioclient.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mmdeviceapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <format>
#include <thread>

#include <wrl/client.h>

#include "app/media_types.h"
#include "app/util.h"
#include "platform/associations_win.h"

namespace ps::platform {
namespace {
std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}
std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::string system_message(DWORD code) {
    wchar_t buf[512]{};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, buf, 512, nullptr);
    return std::format("{} ({})", narrow(buf), code);
}
std::wstring known_folder(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}
std::wstring exe_path_w() {
    std::wstring s(32768, L'\0');
    s.resize(GetModuleFileNameW(nullptr, s.data(), DWORD(s.size())));
    return s;
}
}  // namespace

double process_age_ms() {
    static const uint64_t created = [] {
        FILETIME c{}, e{}, k{}, u{};
        GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
        return (uint64_t(c.dwHighDateTime) << 32) | c.dwLowDateTime;
    }();
    FILETIME now{};
    GetSystemTimePreciseAsFileTime(&now);
    return double(((uint64_t(now.dwHighDateTime) << 32) | now.dwLowDateTime) - created) / 10000.0;
}

std::string exe_path() { return narrow(exe_path_w()); }

std::string data_dir() {
    wchar_t buf[32768];
    const DWORD n = GetEnvironmentVariableW(L"PREMIER_SLOP_DATA_DIR", buf, 32768);
    if (n > 0 && n < 32768) return narrow(buf);
    return narrow(known_folder(FOLDERID_LocalAppData) + L"\\premier-slop");
}

uint64_t available_memory() {
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? m.ullAvailPhys : 0;
}

std::string gpu_id() {
    std::string out;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return out;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; factory->EnumAdapters1(i, a.ReleaseAndGetAddressOf()) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        LARGE_INTEGER v{};
        a->CheckInterfaceSupport(__uuidof(IDXGIDevice), &v);
        out += std::format("{:x}:{:x}:{:x} ", d.VendorId, d.DeviceId, uint64_t(v.QuadPart));
    }
    return out;
}

bool rename_no_replace(const std::string& from, const std::string& to) {
    return MoveFileExW(widen(from).c_str(), widen(to).c_str(), 0) != 0;
}

void show_in_folder(const std::string& path) {
    // The shell may need a moment to open a window, so the UI does not wait for it.
    std::thread([w = to_path(path).make_preferred().wstring()] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return;
        if (PIDLIST_ABSOLUTE id = ILCreateFromPathW(w.c_str())) {
            SHOpenFolderAndSelectItems(id, 0, nullptr, 0);
            ILFree(id);
        }
        CoUninitialize();
    }).detach();
}

std::string absolute_path(const std::string& path) {
    const std::wstring w = widen(path);
    const DWORD n = GetFullPathNameW(w.c_str(), 0, nullptr, nullptr);
    if (n == 0) return path;
    std::wstring out(n, L'\0');
    out.resize(GetFullPathNameW(w.c_str(), n, out.data(), nullptr));
    return narrow(out);
}

std::string ui_font_path() { return narrow(known_folder(FOLDERID_Fonts) + L"\\segoeui.ttf"); }
std::string icon_font_path() { return narrow(known_folder(FOLDERID_Fonts) + L"\\segmdl2.ttf"); }

int compare_names(const std::string& a, const std::string& b) {
    return StrCmpLogicalW(widen(a).c_str(), widen(b).c_str());
}

void* load_library(const std::string& path, std::string& error) {
    HMODULE m = LoadLibraryExW(widen(path).c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!m) error = system_message(GetLastError());
    return m;
}
void* library_symbol(void* library, const char* name) {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(library), name));
}

// ---------------------------------------------------------------- warm-up

using Microsoft::WRL::ComPtr;

struct WarmUp::Impl {
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE shown = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::thread audio, video, opengl;
};

namespace {
bool nvidia_shows_desktop() {
    DISPLAY_DEVICEW d{};
    d.cb = sizeof d;
    for (DWORD i = 0; EnumDisplayDevicesW(nullptr, i, &d, 0); ++i)
        if (d.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) return wcsstr(d.DeviceID, L"VEN_10DE") != nullptr;
    return false;
}

// libmpv decodes with NVDEC there. cuInit works once per process and takes about 75 ms.
void wake_cuda() {
    const HMODULE cuda = LoadLibraryExW(L"nvcuda.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (const auto init = cuda ? reinterpret_cast<int(__stdcall*)(unsigned)>(GetProcAddress(cuda, "cuInit")) : nullptr) init(0);
    LoadLibraryExW(L"nvcuvid.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

struct Wgl {
    const HMODULE dll = LoadLibraryExW(L"opengl32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    template <class F> F get(const char* name) const { return dll ? reinterpret_cast<F>(GetProcAddress(dll, name)) : nullptr; }
    HGLRC(WINAPI* create)(HDC) = get<HGLRC(WINAPI*)(HDC)>("wglCreateContext");
    BOOL(WINAPI* make_current)(HDC, HGLRC) = get<BOOL(WINAPI*)(HDC, HGLRC)>("wglMakeCurrent");
    BOOL(WINAPI* destroy)(HGLRC) = get<BOOL(WINAPI*)(HGLRC)>("wglDeleteContext");
    PROC(WINAPI* proc)(LPCSTR) = get<PROC(WINAPI*)(LPCSTR)>("wglGetProcAddress");
    bool ok() const { return create && make_current && destroy && proc; }
};
const Wgl& wgl() {
    static const Wgl api;
    return api;
}

// The first call in a process loads the driver.
bool set_pixel_format(HDC dc) {
    PIXELFORMATDESCRIPTOR want{};
    want.nSize = sizeof want;
    want.nVersion = 1;
    want.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    want.cColorBits = 24;
    const int format = ChoosePixelFormat(dc, &want);
    return format && SetPixelFormat(dc, format, &want);
}

// The first context is much slower than the next ones, so it is made here as well.
void wake_opengl() {
    if (!wgl().ok()) return;
    const HWND window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 8, 8, nullptr, nullptr, nullptr, nullptr);
    if (!window) return;
    const HDC dc = GetDC(window);
    if (set_pixel_format(dc))
        if (const HGLRC context = wgl().create(dc)) {
            wgl().make_current(dc, context);
            wgl().make_current(nullptr, nullptr);
            wgl().destroy(context);
        }
    ReleaseDC(window, dc);
    DestroyWindow(window);
}
}  // namespace

// Every failure here is harmless: libmpv reports real problems when it opens the devices itself.
WarmUp::WarmUp() : impl_(std::make_unique<Impl>()) {
    // The OpenGL and D3D11 parts of the NVIDIA driver both ask for a system folder while they load. The first
    // such question in a process takes a lock, and together with the lock of the DLL loader this hangs the
    // process for good (driver 616.92). After one question from here the lock is not needed any more.
    known_folder(FOLDERID_LocalAppData);
    HANDLE done = impl_->done;
    impl_->opengl = std::thread(wake_opengl);
    impl_->audio = std::thread([done] {
        if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
        {
            ComPtr<IMMDeviceEnumerator> devices;
            ComPtr<IMMDevice> device;
            ComPtr<IAudioClient> client;
            WAVEFORMATEX* format = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&devices))) &&
                SUCCEEDED(devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client)) &&
                SUCCEEDED(client->GetMixFormat(&format))) {
                client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 0, 0, format, nullptr);
                CoTaskMemFree(format);
            }
            WaitForSingleObject(done, INFINITE);
        }
        CoUninitialize();
    });
    impl_->video = std::thread([done, shown = impl_->shown] {
        if (nvidia_shows_desktop()) {
            wake_cuda();
            // Only the editor needs D3D11 then, and loading it now would slow OpenGL down.
            const HANDLE any[] = {done, shown};
            if (WaitForMultipleObjects(2, any, FALSE, INFINITE) == WAIT_OBJECT_0) return;
        }
        // Loaded by hand: d3d11.dll must not become a start-up dependency of the program.
        HMODULE dll = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto create = dll ? reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(GetProcAddress(dll, "D3D11CreateDevice")) : nullptr;
        ComPtr<ID3D11Device> device;
        if (create)
            create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0,
                   D3D11_SDK_VERSION, &device, nullptr, nullptr);
        WaitForSingleObject(done, INFINITE);
    });
}
WarmUp::~WarmUp() {
    SetEvent(impl_->done);
    impl_->audio.join();
    impl_->video.join();
    impl_->opengl.join();
    CloseHandle(impl_->done);
    CloseHandle(impl_->shown);
}
void WarmUp::first_frame_shown() { SetEvent(impl_->shown); }

// ---------------------------------------------------------------- OpenGL context

struct GlContext::Impl {
    HWND window = nullptr;
    HDC dc = nullptr;
    HGLRC context = nullptr;
};
namespace {
thread_local GlContext* current_context = nullptr;
}

std::unique_ptr<GlContext> GlContext::create(void* native_window, std::string& error) {
    if (!wgl().ok()) {
        error = "opengl32.dll";
        return nullptr;
    }
    std::unique_ptr<GlContext> c(new GlContext);
    c->impl_ = std::make_unique<Impl>();
    Impl& i = *c->impl_;
    i.window = static_cast<HWND>(native_window);
    i.dc = GetDC(i.window);
    const auto fail = [&](const char* what) {
        error = std::format("{}: {}", what, system_message(GetLastError()));
        return nullptr;
    };
    if (!i.dc || !set_pixel_format(i.dc)) return fail("pixel format");
    // A 3.3 context can only be asked for with another context being current.
    const HGLRC old = wgl().create(i.dc);
    if (!old) return fail("wglCreateContext");
    using CreateAttribs = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
    CreateAttribs create = nullptr;
    if (wgl().make_current(i.dc, old)) create = reinterpret_cast<CreateAttribs>(wgl().proc("wglCreateContextAttribsARB"));
    // WGL_CONTEXT_MAJOR_VERSION, MINOR_VERSION, PROFILE_MASK = CORE
    const int want[] = {0x2091, 3, 0x2092, 3, 0x9126, 1, 0};
    if (create) i.context = create(i.dc, nullptr, want);
    const DWORD code = GetLastError();
    wgl().make_current(nullptr, nullptr);
    wgl().destroy(old);
    current_context = nullptr;
    SetLastError(code);
    if (!i.context) return fail("OpenGL 3.3");
    if (!c->make_current()) return fail("wglMakeCurrent");
    return c;
}
GlContext::~GlContext() {
    if (!impl_) return;
    if (current_context == this) release();
    if (impl_->context) wgl().destroy(impl_->context);
    if (impl_->dc) ReleaseDC(impl_->window, impl_->dc);
}
GlContext* GlContext::current() { return current_context; }
void* GlContext::proc_address(const char* name) {
    // Functions of OpenGL 1.1 are only in the DLL; some drivers return small numbers for them instead of null.
    if (const auto p = reinterpret_cast<intptr_t>(wgl().proc(name)); p > 3 || p < -1) return reinterpret_cast<void*>(p);
    return reinterpret_cast<void*>(GetProcAddress(wgl().dll, name));
}
bool GlContext::make_current() {
    if (!wgl().make_current(impl_->dc, impl_->context)) return false;
    current_context = this;
    return true;
}
void GlContext::release() {
    wgl().make_current(nullptr, nullptr);
    current_context = nullptr;
}
bool GlContext::set_vsync(bool on) {
    const auto set = reinterpret_cast<BOOL(WINAPI*)(int)>(wgl().proc("wglSwapIntervalEXT"));
    return set && set(on ? 1 : 0);
}
void GlContext::swap() { SwapBuffers(impl_->dc); }

// ---------------------------------------------------------------- single instance

struct SingleInstance::Impl {
    std::wstring name;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    HANDLE stop = nullptr;
    std::thread thread;
    std::function<void(std::string)> on_open;

    // Waits for an overlapped operation or for shutdown. Returns false on shutdown, error or timeout.
    bool wait(OVERLAPPED& ov, DWORD& bytes, DWORD timeout) {
        HANDLE h[] = {stop, ov.hEvent};
        if (WaitForMultipleObjects(2, h, FALSE, timeout) != WAIT_OBJECT_0 + 1) {
            CancelIoEx(pipe, &ov);
            GetOverlappedResult(pipe, &ov, &bytes, TRUE);
            return false;
        }
        return GetOverlappedResult(pipe, &ov, &bytes, FALSE) != FALSE;
    }

    void run() {
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::string buf(65536, '\0');
        while (WaitForSingleObject(stop, 0) != WAIT_OBJECT_0) {
            DWORD bytes = 0;
            ResetEvent(ov.hEvent);
            bool ok = ConnectNamedPipe(pipe, &ov) != FALSE;
            if (!ok) {
                const DWORD e = GetLastError();
                // NO_DATA: the client has already written its message and left; the message is still readable.
                ok = e == ERROR_PIPE_CONNECTED || e == ERROR_NO_DATA || (e == ERROR_IO_PENDING && wait(ov, bytes, INFINITE));
            }
            if (ok) {
                ResetEvent(ov.hEvent);
                ok = ReadFile(pipe, buf.data(), DWORD(buf.size()), nullptr, &ov) ||
                     GetLastError() == ERROR_IO_PENDING;
                // First byte is a tag so that an empty path is still a message.
                if (ok && wait(ov, bytes, 2000) && bytes >= 1 && buf[0] == 'O')
                    on_open(buf.substr(1, bytes - 1));
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(ov.hEvent);
    }
};

SingleInstance::SingleInstance() : impl_(std::make_unique<Impl>()) {
    DWORD session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &session);
    // The data dir is part of the name: a test run must not talk to the user's own player.
    impl_->name = std::format(L"\\\\.\\pipe\\premier-slop-{}-{:x}", session,
                              std::hash<std::string>{}(data_dir()));
}

SingleInstance::~SingleInstance() {
    if (impl_->thread.joinable()) {
        SetEvent(impl_->stop);
        impl_->thread.join();
    }
    if (impl_->stop) CloseHandle(impl_->stop);
    if (impl_->pipe != INVALID_HANDLE_VALUE) CloseHandle(impl_->pipe);
}

bool SingleInstance::claim(std::function<void(std::string)> on_open) {
    impl_->pipe = CreateNamedPipeW(
        impl_->name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
        PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 65536, 0, nullptr);
    if (impl_->pipe == INVALID_HANDLE_VALUE) return false;
    impl_->on_open = std::move(on_open);
    impl_->stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    impl_->thread = std::thread([this] { impl_->run(); });
    return true;
}

bool SingleInstance::forward(const std::string& path) {
    const std::string msg = "O" + path;
    const ULONGLONG deadline = GetTickCount64() + 1000;
    do {
        HANDLE h = CreateFileW(impl_->name.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            ULONG pid = 0;
            // This process was just started by the user, so it may pass on the right to take focus.
            if (GetNamedPipeServerProcessId(h, &pid)) AllowSetForegroundWindow(pid);
            DWORD written = 0;
            const bool ok = WriteFile(h, msg.data(), DWORD(msg.size()), &written, nullptr) && written == msg.size();
            CloseHandle(h);
            return ok;
        }
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeW(impl_->name.c_str(), 200);
        else Sleep(10);  // the server is between two clients
    } while (GetTickCount64() < deadline);
    return false;
}

// ---------------------------------------------------------------- associations

namespace {
constexpr wchar_t kProgId[] = L"PremierSlop.Video";
constexpr wchar_t kAppKey[] = L"Software\\PremierSlop";
constexpr wchar_t kCapabilities[] = L"Software\\PremierSlop\\Capabilities";

LSTATUS set_string(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    return RegSetKeyValueW(root, key.c_str(), name, REG_SZ, value.c_str(), DWORD((value.size() + 1) * sizeof(wchar_t)));
}
std::wstring open_with_key(const char* ext) {
    return L"Software\\Classes\\." + widen(ext) + L"\\OpenWithProgids";
}
}  // namespace

LSTATUS write_associations(HKEY root, const std::wstring& exe) {
    const std::wstring prog = std::wstring(L"Software\\Classes\\") + kProgId;
    LSTATUS first_error = ERROR_SUCCESS;
    auto set = [&](const std::wstring& key, const wchar_t* name, const std::wstring& value) {
        const LSTATUS s = set_string(root, key, name, value);
        if (s != ERROR_SUCCESS && first_error == ERROR_SUCCESS) first_error = s;
    };
    set(prog, nullptr, L"Видео");
    set(prog + L"\\DefaultIcon", nullptr, L"\"" + exe + L"\",0");
    set(prog + L"\\shell\\open\\command", nullptr, L"\"" + exe + L"\" \"%1\"");
    set(kCapabilities, L"ApplicationName", L"premier-slop");
    set(kCapabilities, L"ApplicationDescription", L"Быстрый видеоплеер с простым редактором");
    for (const char* e : kVideoExtensions) {
        set(std::wstring(kCapabilities) + L"\\FileAssociations", (L"." + widen(e)).c_str(), kProgId);
        set(open_with_key(e), kProgId, L"");
    }
    set(L"Software\\RegisteredApplications", L"premier-slop", kCapabilities);
    return first_error;
}

LSTATUS remove_associations(HKEY root) {
    LSTATUS first_error = ERROR_SUCCESS;
    auto check = [&](LSTATUS s) {
        if (s != ERROR_SUCCESS && s != ERROR_FILE_NOT_FOUND && first_error == ERROR_SUCCESS) first_error = s;
    };
    check(RegDeleteKeyValueW(root, L"Software\\RegisteredApplications", L"premier-slop"));
    for (const char* e : kVideoExtensions)
        check(RegDeleteKeyValueW(root, open_with_key(e).c_str(), kProgId));  // the extension key is shared, keep it
    check(RegDeleteTreeW(root, (std::wstring(L"Software\\Classes\\") + kProgId).c_str()));
    check(RegDeleteTreeW(root, kAppKey));
    return first_error;
}

bool register_associations(std::string& error) {
    const LSTATUS s = write_associations(HKEY_CURRENT_USER, exe_path_w());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (s != ERROR_SUCCESS) error = system_message(DWORD(s));
    return s == ERROR_SUCCESS;
}
bool unregister_associations(std::string& error) {
    const LSTATUS s = remove_associations(HKEY_CURRENT_USER);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    if (s != ERROR_SUCCESS) error = system_message(DWORD(s));
    return s == ERROR_SUCCESS;
}
void open_default_apps_settings() {
    ShellExecuteW(nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr, SW_SHOWNORMAL);
}

}  // namespace ps::platform
