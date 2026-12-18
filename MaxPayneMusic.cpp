// MaxPayneMusic.asi - in-game overlay music player for Max Payne 3 (single-player)
// Hooks DirectX 11 Present and draws a Dear ImGui menu on top of the game.
//
// - Press the hotkey (default F10, change it in MaxPayneMusic.ini) to open/close the menu.
// - Put music files in a "MaxPayneMusic" folder next to MaxPayne3.exe
//   (mp3, wav, wma, wmv, m4a are supported through Windows MCI).
// - Set the game's graphics API to DirectX 11, otherwise nothing is drawn.
//
// Build: 32-bit DLL renamed to .asi (see build.yml, it downloads ImGui + MinHook).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <mmsystem.h>
#include <algorithm>
#include <cstdlib>
#include <cwctype>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "MinHook.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ---------------------------------------------------------------- state
struct Track { std::wstring path; std::string name; };

static int          g_hotkey = VK_F10;
static std::wstring g_keyName = L"F10";
static std::string  g_keyNameA = "F10";

static bool g_show = false, g_imguiReady = false, g_unicodeWnd = true;
static HWND g_hwnd = nullptr;
static WNDPROC g_origProc = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;

static std::vector<Track> g_tracks;
static std::wstring g_dir;
static int  g_cur = -1, g_sel = -1;
static bool g_open = false, g_paused = false, g_shuffle = false;
static int  g_volume = 60;  // 0..100
static bool g_scrollToSel = false;
static bool g_volKeysAlways = true;  // numpad +/- change volume even when the menu is closed
static std::string g_status = "Select a track and press Play";

// ---------------------------------------------------------------- helpers
static void Mci(const std::wstring& cmd) { mciSendStringW(cmd.c_str(), nullptr, 0, nullptr); }

static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

static std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

// "F9", "INSERT", "M", "0x79" ... -> virtual-key code (0 = unknown)
static int ParseKey(std::wstring s) {
    size_t a = s.find_first_not_of(L" \t"), b = s.find_last_not_of(L" \t");
    if (a == std::wstring::npos) return 0;
    s = s.substr(a, b - a + 1);
    for (auto& c : s) c = (wchar_t)towupper(c);
    if (s.size() > 2 && s[0] == L'0' && s[1] == L'X') return (int)wcstol(s.c_str(), nullptr, 16);
    if (s.size() == 1 && ((s[0] >= L'A' && s[0] <= L'Z') || (s[0] >= L'0' && s[0] <= L'9'))) return s[0];
    if (s[0] == L'F' && s.size() > 1) {
        int n = _wtoi(s.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    struct K { const wchar_t* n; int vk; } names[] = {
        { L"INSERT", VK_INSERT }, { L"DELETE", VK_DELETE }, { L"HOME", VK_HOME }, { L"END", VK_END },
        { L"PAGEUP", VK_PRIOR }, { L"PAGEDOWN", VK_NEXT }, { L"TAB", VK_TAB }, { L"BACKSPACE", VK_BACK },
        { L"PAUSE", VK_PAUSE }, { L"SCROLLLOCK", VK_SCROLL }, { L"NUMLOCK", VK_NUMLOCK },
        { L"NUMPAD0", VK_NUMPAD0 }, { L"NUMPAD1", VK_NUMPAD1 }, { L"NUMPAD2", VK_NUMPAD2 },
        { L"NUMPAD3", VK_NUMPAD3 }, { L"NUMPAD4", VK_NUMPAD4 }, { L"NUMPAD5", VK_NUMPAD5 },
        { L"NUMPAD6", VK_NUMPAD6 }, { L"NUMPAD7", VK_NUMPAD7 }, { L"NUMPAD8", VK_NUMPAD8 },
        { L"NUMPAD9", VK_NUMPAD9 }, { L"UP", VK_UP }, { L"DOWN", VK_DOWN }, { L"LEFT", VK_LEFT },
        { L"RIGHT", VK_RIGHT }, { L"TILDE", VK_OEM_3 }, { L"GRAVE", VK_OEM_3 } };
    for (auto& k : names) if (s == k.n) return k.vk;
    return 0;
}

static void LoadConfig(const std::wstring& ini) {
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringW(L"Settings", L"Key", L"F10", ini.c_str());
        WritePrivateProfileStringW(L"Settings", L"VolumeKeysAlways", L"1", ini.c_str());
    }
    g_volKeysAlways = GetPrivateProfileIntW(L"Settings", L"VolumeKeysAlways", 1, ini.c_str()) != 0;
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"Settings", L"Key", L"F10", buf, 64, ini.c_str());
    int vk = ParseKey(buf);
    if (vk) { g_hotkey = vk; g_keyName = buf; g_keyNameA = Narrow(buf); }
}

// ---------------------------------------------------------------- music
static void ScanTracks() {
    g_tracks.clear();
    g_sel = -1;
    const wchar_t* exts[] = { L"mp3", L"wav", L"wma", L"wmv", L"m4a" };
    for (auto e : exts) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((g_dir + L"\\*." + e).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                Track t;
                t.path = g_dir + L"\\" + fd.cFileName;
                t.name = Narrow(fd.cFileName);
                g_tracks.push_back(t);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(g_tracks.begin(), g_tracks.end(), [](const Track& a, const Track& b) { return a.path < b.path; });
    if (g_tracks.empty()) g_status = "No music found in the MaxPayneMusic folder";
}

static void ApplyVolume() {
    if (g_open) Mci(L"setaudio bgm volume to " + std::to_wstring(g_volume * 10));
}

static void ChangeVolume(int delta) {
    g_volume = std::max(0, std::min(100, g_volume + delta));
    ApplyVolume();
}

static void StopPlayback() {
    Mci(L"close bgm");
    g_open = false;
    g_paused = false;
    g_status = "Stopped";
}

static void PlayTrack(int i) {
    if (i < 0 || i >= (int)g_tracks.size()) return;
    Mci(L"close bgm");
    g_cur = i;
    g_sel = i;
    Mci(L"open \"" + g_tracks[i].path + L"\" type mpegvideo alias bgm");
    g_open = true;
    g_paused = false;
    ApplyVolume();
    Mci(L"play bgm");
    g_status = "Playing: " + g_tracks[i].name;
}

static void NextTrack(int dir) {
    int n = (int)g_tracks.size();
    if (!n) return;
    int next;
    if (g_shuffle && n > 1) {
        do { next = std::rand() % n; } while (next == g_cur);
    } else {
        next = ((g_cur < 0 ? 0 : g_cur) + dir + n) % n;
    }
    PlayTrack(next);
}

static void TogglePause() {
    if (!g_open || g_cur < 0) return;
    if (g_paused) { Mci(L"resume bgm"); g_status = "Playing: " + g_tracks[g_cur].name; }
    else          { Mci(L"pause bgm");  g_status = "Paused: "  + g_tracks[g_cur].name; }
    g_paused = !g_paused;
}

static void CheckTrackEnd() {
    static ULONGLONG last = 0;
    ULONGLONG now = GetTickCount64();
    if (now - last < 500) return;
    last = now;
    if (!g_open || g_paused) return;
    wchar_t buf[64] = {};
    mciSendStringW(L"status bgm mode", buf, 64, nullptr);
    if (wcscmp(buf, L"stopped") == 0) NextTrack(+1);  // auto-advance
}

// ---------------------------------------------------------------- menu
static void DrawMenu() {
    ImGui::SetNextWindowSize(ImVec2(430, 380), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(60, 60), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Max Payne 3 - Music", &g_show)) {
        ImGui::TextWrapped("%s", g_status.c_str());
        ImGui::Separator();

        ImGui::BeginChild("tracks", ImVec2(0, 200), true);
        for (int i = 0; i < (int)g_tracks.size(); i++) {
            ImGui::PushID(i);
            if (g_scrollToSel && i == g_sel) { ImGui::SetScrollHereY(); g_scrollToSel = false; }
            if (ImGui::Selectable(g_tracks[i].name.c_str(), i == g_sel, ImGuiSelectableFlags_AllowDoubleClick)) {
                g_sel = i;
                if (ImGui::IsMouseDoubleClicked(0)) PlayTrack(i);
            }
            ImGui::PopID();
        }
        ImGui::EndChild();

        if (ImGui::Button("<<")) NextTrack(-1);
        ImGui::SameLine();
        if (ImGui::Button("Play")) PlayTrack(g_sel >= 0 ? g_sel : 0);
        ImGui::SameLine();
        if (ImGui::Button(g_paused ? "Resume" : "Pause")) TogglePause();
        ImGui::SameLine();
        if (ImGui::Button("Stop")) StopPlayback();
        ImGui::SameLine();
        if (ImGui::Button(">>")) NextTrack(+1);

        if (ImGui::Button("Vol -")) ChangeVolume(-5);
        ImGui::SameLine();
        if (ImGui::Button("Vol +")) ChangeVolume(+5);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        if (ImGui::SliderInt("Volume", &g_volume, 0, 100)) ApplyVolume();
        ImGui::Checkbox("Shuffle", &g_shuffle);
        ImGui::SameLine();
        if (ImGui::Button("Rescan")) ScanTracks();
        ImGui::TextDisabled("%s = show / hide menu", g_keyNameA.c_str());
        ImGui::TextDisabled("Numpad (NumLock on): 8/2 move, 5 play, 4/6 prev/next,");
        ImGui::TextDisabled("0 pause, . stop, + / - volume, * shuffle");
    }
    ImGui::End();
}

// ---------------------------------------------------------------- hooks
typedef HRESULT(__stdcall* PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT(__stdcall* ResizeFn)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
typedef BOOL(WINAPI* SetCursorPosFn)(int, int);
typedef BOOL(WINAPI* ClipCursorFn)(const RECT*);

static PresentFn oPresent = nullptr;
static ResizeFn oResize = nullptr;
static SetCursorPosFn oSetCursorPos = nullptr;
static ClipCursorFn oClipCursor = nullptr;

static BOOL WINAPI hkSetCursorPos(int x, int y) {
    if (g_show) return TRUE;  // stop the game recentering the mouse while the menu is open
    return oSetCursorPos(x, y);
}

static BOOL WINAPI hkClipCursor(const RECT* r) {
    if (g_show) return oClipCursor(nullptr);
    return oClipCursor(r);
}

static LRESULT CALLBACK HookedProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (g_show) {
        ImGui_ImplWin32_WndProcHandler(h, m, w, l);
        bool block = false;
        switch (m) {
        case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK: case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK: case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
        case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_CHAR:
            block = true;  // key/button releases still reach the game so nothing gets stuck
            break;
        case WM_INPUT: {
            RAWINPUTHEADER hd = {};
            UINT sz = sizeof(hd);
            if (GetRawInputData((HRAWINPUT)l, RID_HEADER, &hd, &sz, sizeof(hd)) != (UINT)-1 && hd.dwType == RIM_TYPEMOUSE)
                block = true;
            break;
        }
        }
        if (block) return g_unicodeWnd ? DefWindowProcW(h, m, w, l) : DefWindowProcA(h, m, w, l);
    }
    return g_unicodeWnd ? CallWindowProcW(g_origProc, h, m, w, l) : CallWindowProcA(g_origProc, h, m, w, l);
}

static void PollHotkey() {
    static bool was = false;
    bool down = (GetAsyncKeyState(g_hotkey) & 0x8000) != 0;
    if (down && !was && GetForegroundWindow() == g_hwnd) {
        g_show = !g_show;
        if (g_show) ClipCursor(nullptr);
        ImGui::GetIO().MouseDrawCursor = g_show;
    }
    was = down;
}

static bool KeyPressed(int vk) {
    static bool state[256] = {};
    bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
    bool pressed = down && !state[vk & 0xFF];
    state[vk & 0xFF] = down;
    return pressed;
}

static void MoveSelection(int dir) {
    int n = (int)g_tracks.size();
    if (!n) return;
    g_sel = (g_sel < 0) ? (dir > 0 ? 0 : n - 1) : (g_sel + dir + n) % n;
    g_scrollToSel = true;
}

static void NumpadControls() {
    // Read every key each frame so the edge detection stays correct.
    bool up = KeyPressed(VK_NUMPAD8), down = KeyPressed(VK_NUMPAD2);
    bool play = KeyPressed(VK_NUMPAD5), prev = KeyPressed(VK_NUMPAD4), next = KeyPressed(VK_NUMPAD6);
    bool pause = KeyPressed(VK_NUMPAD0), stop = KeyPressed(VK_DECIMAL), shuf = KeyPressed(VK_MULTIPLY);
    bool volUp = KeyPressed(VK_ADD), volDown = KeyPressed(VK_SUBTRACT);

    if (GetForegroundWindow() != g_hwnd) return;

    if (g_show || g_volKeysAlways) {
        if (volUp) ChangeVolume(+5);
        if (volDown) ChangeVolume(-5);
    }
    if (!g_show) return;

    if (up) MoveSelection(-1);
    if (down) MoveSelection(+1);
    if (play) PlayTrack(g_sel >= 0 ? g_sel : 0);
    if (prev) NextTrack(-1);
    if (next) NextTrack(+1);
    if (pause) TogglePause();
    if (stop) StopPlayback();
    if (shuf) g_shuffle = !g_shuffle;
}

static HRESULT __stdcall hkPresent(IDXGISwapChain* sc, UINT sync, UINT flags) {
    if (!g_imguiReady) {
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_dev)) && g_dev) {
            g_dev->GetImmediateContext(&g_ctx);
            DXGI_SWAP_CHAIN_DESC d = {};
            sc->GetDesc(&d);
            g_hwnd = d.OutputWindow;

            IMGUI_CHECKVERSION();
            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.IniFilename = nullptr;
            ImGui::StyleColorsDark();
            ImGui_ImplWin32_Init(g_hwnd);
            ImGui_ImplDX11_Init(g_dev, g_ctx);

            g_unicodeWnd = IsWindowUnicode(g_hwnd) != FALSE;
            g_origProc = g_unicodeWnd
                ? (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)HookedProc)
                : (WNDPROC)SetWindowLongPtrA(g_hwnd, GWLP_WNDPROC, (LONG_PTR)HookedProc);
            g_imguiReady = true;
        }
    }

    if (g_imguiReady) {
        PollHotkey();
        NumpadControls();
        CheckTrackEnd();

        if (g_show) {
            ID3D11Texture2D* bb = nullptr;
            if (SUCCEEDED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb)) && bb) {
                ID3D11RenderTargetView* rtv = nullptr;
                g_dev->CreateRenderTargetView(bb, nullptr, &rtv);
                bb->Release();
                if (rtv) {
                    ImGui_ImplDX11_NewFrame();
                    ImGui_ImplWin32_NewFrame();
                    ImGui::NewFrame();
                    DrawMenu();
                    if (!g_show) ImGui::GetIO().MouseDrawCursor = false;  // closed with the X button
                    ImGui::Render();
                    g_ctx->OMSetRenderTargets(1, &rtv, nullptr);
                    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
                    rtv->Release();
                }
            }
        }
    }
    return oPresent(sc, sync, flags);
}

static HRESULT __stdcall hkResize(IDXGISwapChain* sc, UINT count, UINT w, UINT h, DXGI_FORMAT fmt, UINT flags) {
    if (g_imguiReady) ImGui_ImplDX11_InvalidateDeviceObjects();
    HRESULT r = oResize(sc, count, w, h, fmt, flags);
    if (g_imguiReady) ImGui_ImplDX11_CreateDeviceObjects();
    return r;
}

// ---------------------------------------------------------------- startup
static bool InstallHooks() {
    // Make a throw-away device + swap chain just to read the vtable addresses.
    WNDCLASSEXW wc = { sizeof(wc), CS_CLASSDC, DefWindowProcW, 0, 0, GetModuleHandleW(nullptr),
                       nullptr, nullptr, nullptr, nullptr, L"MP3MusicDummy", nullptr };
    RegisterClassExW(&wc);
    HWND hw = CreateWindowW(wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 100, 100,
                            nullptr, nullptr, wc.hInstance, nullptr);

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hw;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    D3D_FEATURE_LEVEL fl;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                               D3D11_SDK_VERSION, &sd, &sc, &dev, &fl, &ctx);
    if (FAILED(hr)) {
        DestroyWindow(hw);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return false;
    }

    void** vt = *(void***)sc;
    void* presentAddr = vt[8];
    void* resizeAddr = vt[13];

    sc->Release(); ctx->Release(); dev->Release();
    DestroyWindow(hw);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);

    if (MH_Initialize() != MH_OK) return false;
    MH_CreateHook(presentAddr, (LPVOID)&hkPresent, (LPVOID*)&oPresent);
    MH_CreateHook(resizeAddr, (LPVOID)&hkResize, (LPVOID*)&oResize);
    MH_CreateHookApi(L"user32", "SetCursorPos", (LPVOID)&hkSetCursorPos, (LPVOID*)&oSetCursorPos);
    MH_CreateHookApi(L"user32", "ClipCursor", (LPVOID)&hkClipCursor, (LPVOID*)&oClipCursor);
    return MH_EnableHook(MH_ALL_HOOKS) == MH_OK;
}

static DWORD WINAPI InitThread(LPVOID) {
    wchar_t path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&InitThread, &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring asiDir = path;
    asiDir = asiDir.substr(0, asiDir.find_last_of(L"\\/"));
    g_dir = asiDir + L"\\MaxPayneMusic";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    LoadConfig(asiDir + L"\\MaxPayneMusic.ini");
    std::srand((unsigned)GetTickCount());
    ScanTracks();

    for (int attempt = 0; attempt < 10; attempt++) {
        Sleep(2000);  // give the game time to start up
        if (InstallHooks()) break;
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        mciSendStringW(L"close bgm", nullptr, 0, nullptr);
    }
    return TRUE;
}
