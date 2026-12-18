// MaxPayneMusic.asi - in-game music menu for Max Payne 3 (single-player)
// Press the hotkey (default F10, change it in MaxPayneMusic.ini) to open/close the menu. Put music files in a "MaxPayneMusic" folder
// next to MaxPayne3.exe (mp3, wav, wma, wmv, m4a supported by Windows MCI).
//
// Build as a 32-bit DLL renamed to .asi (see build.bat).

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <mmsystem.h>
#include <algorithm>
#include <cwctype>
#include <cstdlib>
#include <string>
#include <vector>

static int HOTKEY_VK = VK_F10;
static std::wstring g_keyName = L"F10";

// Turns "F9", "INSERT", "M", "0x79" ... into a virtual-key code (0 = unknown).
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

// Reads MaxPayneMusic.ini (created with defaults if missing).
static void LoadConfig(const std::wstring& ini) {
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringW(L"Settings", L"Key", L"F10", ini.c_str());
    }
    wchar_t buf[64] = {};
    GetPrivateProfileStringW(L"Settings", L"Key", L"F10", buf, 64, ini.c_str());
    int vk = ParseKey(buf);
    if (vk) { HOTKEY_VK = vk; g_keyName = buf; }
}

enum {
    ID_LIST = 100, ID_PLAY, ID_PAUSE, ID_STOP, ID_PREV, ID_NEXT,
    ID_VOL, ID_SHUFFLE, ID_LABEL, ID_REFRESH, ID_TIMER = 1
};

static HWND g_wnd, g_list, g_label, g_vol, g_shuffle;
static HWND g_gameWnd;
static std::vector<std::wstring> g_tracks;
static std::wstring g_dir;
static int g_cur = -1;
static bool g_open = false, g_paused = false;
static int g_volume = 600;  // 0..1000

static void Mci(const std::wstring& cmd, HWND notify = nullptr) {
    mciSendStringW(cmd.c_str(), nullptr, 0, notify);
}

static std::wstring BaseName(const std::wstring& p) {
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

static void SetLabel(const std::wstring& t) { SetWindowTextW(g_label, t.c_str()); }

static void ScanTracks() {
    g_tracks.clear();
    SendMessageW(g_list, LB_RESETCONTENT, 0, 0);
    const wchar_t* exts[] = { L"mp3", L"wav", L"wma", L"wmv", L"m4a" };
    for (auto e : exts) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((g_dir + L"\\*." + e).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                g_tracks.push_back(g_dir + L"\\" + fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(g_tracks.begin(), g_tracks.end());
    for (auto& t : g_tracks)
        SendMessageW(g_list, LB_ADDSTRING, 0, (LPARAM)BaseName(t).c_str());
    if (g_tracks.empty()) SetLabel(L"No music found in the MaxPayneMusic folder");
}

static void ApplyVolume() {
    if (g_open) Mci(L"setaudio bgm volume to " + std::to_wstring(g_volume));
}

static void StopTrack() {
    Mci(L"close bgm");
    g_open = false;
    g_paused = false;
}

static void PlayTrack(int i) {
    if (i < 0 || i >= (int)g_tracks.size()) return;
    StopTrack();
    g_cur = i;
    Mci(L"open \"" + g_tracks[i] + L"\" type mpegvideo alias bgm");
    g_open = true;
    ApplyVolume();
    Mci(L"play bgm notify", g_wnd);  // MM_MCINOTIFY arrives when the track ends
    SendMessageW(g_list, LB_SETCURSEL, i, 0);
    SetLabel(L"Playing: " + BaseName(g_tracks[i]));
}

static void NextTrack(int dir) {
    int n = (int)g_tracks.size();
    if (!n) return;
    int next;
    if (SendMessageW(g_shuffle, BM_GETCHECK, 0, 0) == BST_CHECKED && n > 1) {
        do { next = GetTickCount() % n; } while (next == g_cur);
    } else {
        next = ((g_cur < 0 ? 0 : g_cur) + dir + n) % n;
    }
    PlayTrack(next);
}

static void TogglePause() {
    if (!g_open) return;
    if (g_paused) { Mci(L"resume bgm"); SetLabel(L"Playing: " + BaseName(g_tracks[g_cur])); }
    else          { Mci(L"pause bgm");  SetLabel(L"Paused: "  + BaseName(g_tracks[g_cur])); }
    g_paused = !g_paused;
}

static void ShowMenu(bool show) {
    if (show) {
        g_gameWnd = GetForegroundWindow();
        ShowWindow(g_wnd, SW_SHOW);
        SetForegroundWindow(g_wnd);
    } else {
        ShowWindow(g_wnd, SW_HIDE);
        if (g_gameWnd && IsWindow(g_gameWnd)) SetForegroundWindow(g_gameWnd);
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CREATE: {
        HINSTANCE hi = GetModuleHandleW(nullptr);
        g_label = CreateWindowW(L"STATIC", L"Select a track", WS_CHILD | WS_VISIBLE,
                                10, 8, 320, 18, h, (HMENU)ID_LABEL, hi, nullptr);
        g_list = CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                               10, 30, 320, 180, h, (HMENU)ID_LIST, hi, nullptr);
        struct B { int id; const wchar_t* t; int x; } bs[] = {
            { ID_PREV, L"<<", 10 }, { ID_PLAY, L"Play", 62 }, { ID_PAUSE, L"Pause", 130 },
            { ID_STOP, L"Stop", 198 }, { ID_NEXT, L">>", 266 } };
        for (auto& b : bs)
            CreateWindowW(L"BUTTON", b.t, WS_CHILD | WS_VISIBLE, b.x, 218, (b.id == ID_PREV || b.id == ID_NEXT) ? 64 : 62, 26, h, (HMENU)(INT_PTR)b.id, hi, nullptr);
        CreateWindowW(L"STATIC", L"Volume", WS_CHILD | WS_VISIBLE, 10, 256, 50, 18, h, nullptr, hi, nullptr);
        g_vol = CreateWindowW(TRACKBAR_CLASSW, L"", WS_CHILD | WS_VISIBLE | TBS_NOTICKS,
                              62, 252, 268, 26, h, (HMENU)ID_VOL, hi, nullptr);
        SendMessageW(g_vol, TBM_SETRANGE, TRUE, MAKELPARAM(0, 1000));
        SendMessageW(g_vol, TBM_SETPOS, TRUE, g_volume);
        g_shuffle = CreateWindowW(L"BUTTON", L"Shuffle", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                  10, 284, 90, 20, h, (HMENU)ID_SHUFFLE, hi, nullptr);
        CreateWindowW(L"BUTTON", L"Rescan", WS_CHILD | WS_VISIBLE, 266, 282, 64, 24, h, (HMENU)ID_REFRESH, hi, nullptr);
        std::wstring hint = g_keyName + L" = show / hide menu";
        CreateWindowW(L"STATIC", hint.c_str(), WS_CHILD | WS_VISIBLE, 110, 286, 150, 18, h, nullptr, hi, nullptr);
        HFONT f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        EnumChildWindows(h, [](HWND c, LPARAM fnt) -> BOOL { SendMessageW(c, WM_SETFONT, fnt, TRUE); return TRUE; }, (LPARAM)f);
        SetTimer(h, ID_TIMER, 40, nullptr);
        return 0;
    }
    case WM_TIMER: {
        static bool wasDown = false;
        bool down = (GetAsyncKeyState(HOTKEY_VK) & 0x8000) != 0;
        if (down && !wasDown) ShowMenu(!IsWindowVisible(h));
        wasDown = down;
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_LIST:
            if (HIWORD(w) == LBN_DBLCLK) PlayTrack((int)SendMessageW(g_list, LB_GETCURSEL, 0, 0));
            break;
        case ID_PLAY: {
            int s = (int)SendMessageW(g_list, LB_GETCURSEL, 0, 0);
            if (s != LB_ERR) PlayTrack(s); else if (!g_tracks.empty()) PlayTrack(0);
            break;
        }
        case ID_PAUSE:   TogglePause(); break;
        case ID_STOP:    StopTrack(); SetLabel(L"Stopped"); break;
        case ID_NEXT:    NextTrack(+1); break;
        case ID_PREV:    NextTrack(-1); break;
        case ID_REFRESH: ScanTracks(); break;
        }
        return 0;
    case WM_HSCROLL:
        if ((HWND)l == g_vol) {
            g_volume = (int)SendMessageW(g_vol, TBM_GETPOS, 0, 0);
            ApplyVolume();
        }
        return 0;
    case MM_MCINOTIFY:
        if (w == MCI_NOTIFY_SUCCESSFUL) NextTrack(+1);  // auto-advance
        return 0;
    case WM_CLOSE:
        ShowMenu(false);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI MenuThread(LPVOID) {
    // Folder = <dir of the .asi>\MaxPayneMusic
    wchar_t path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&MenuThread, &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring asiDir = path;
    asiDir = asiDir.substr(0, asiDir.find_last_of(L"\\/"));
    g_dir = asiDir + L"\\MaxPayneMusic";
    CreateDirectoryW(g_dir.c_str(), nullptr);
    LoadConfig(asiDir + L"\\MaxPayneMusic.ini");

    INITCOMMONCONTROLSEX ic = { sizeof(ic), ICC_BAR_CLASSES };
    InitCommonControlsEx(&ic);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MP3MusicMenu";
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    g_wnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Max Payne 3 - Music",
                            WS_POPUP | WS_CAPTION | WS_SYSMENU, 60, 60, 352, 350,
                            nullptr, nullptr, wc.hInstance, nullptr);
    ScanTracks();

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE mod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(mod);
        CreateThread(nullptr, 0, MenuThread, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        mciSendStringW(L"close bgm", nullptr, 0, nullptr);
    }
    return TRUE;
}
