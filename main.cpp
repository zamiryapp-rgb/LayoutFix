// LayoutFix 2: автовиправлення розкладки EN <-> UK для Windows 10/11.
// Набраний текст не записується на диск і нікуди не передається.
// Мережа використовується лише тоді, коли в меню натиснуто «Перевірити оновлення».
//
// Потоки:
//   головний  - значок у треї, меню, файли зі словами;
//   hook      - перехоплення клавіш, поточне слово, рішення (мікросекунди);
//   worker    - заміна тексту й перемикання мови з перевіркою результату.
// Поки worker працює, нові натискання притримуються і потім програються по черзі.
#define SECURITY_WIN32
#include <windows.h>
#include <shellapi.h>
#include <initguid.h>
#include <uiautomation.h>
#include <security.h>
#include <atomic>
#include <deque>
#include <mutex>
#include <condition_variable>
#include <set>
#include <thread>
#include <winhttp.h>
#include <bcrypt.h>
#include "core.h"
#include "version.h"

static const ULONG_PTR MAGIC = 0x4C464958;  // позначка власного вводу
static const UINT WM_DONE = WM_APP + 1, WM_WORDS = WM_APP + 2, WM_TRAY = WM_APP + 3, WM_REFRESH = WM_APP + 4;
static const wchar_t* APP = L"LayoutFix";

static HWND g_main;
static std::atomic<DWORD> g_hookThread{0};
static std::atomic<bool> g_enabled{true}, g_busy{false}, g_diag{false};
static std::wstring g_dir, g_exe;
static bool g_elevated;

static WStr u16(const std::wstring& s) { return WStr(s.begin(), s.end()); }
static int prim(HKL h) { return (int)((UINT_PTR)h & 0x3FF); }

// ---------------------------------------------------------------- вікна та розкладки
struct Target { HWND root = 0, focus = 0; DWORD tid = 0; std::wstring cls; };

static std::wstring className(HWND h) { wchar_t b[128] = L""; GetClassNameW(h, b, 128); return b; }

static Target target() {
    Target t;
    t.root = GetForegroundWindow();
    if (!t.root) return t;
    t.focus = t.root;
    t.cls = className(t.root);
    GUITHREADINFO g{sizeof g};
    if (GetGUIThreadInfo(0, &g) && g.hwndFocus) t.focus = g.hwndFocus;  // 0 = активний потік
    if (t.focus == t.root && t.cls == L"ApplicationFrameWindow")        // програми з Microsoft Store
        if (HWND c = FindWindowExW(t.root, 0, L"Windows.UI.Core.CoreWindow", 0)) t.focus = c;
    HWND owner = t.focus;
    if (t.cls == L"ConsoleWindowClass")  // консоль: Windows називає потік програми, а не вікна
        if (HWND ime = ImmGetDefaultIMEWnd(t.root)) owner = ime;
    t.tid = GetWindowThreadProcessId(owner, 0);
    return t;
}

static bool isPassword(HWND h) {
    return className(h).find(L"Edit") != std::wstring::npos && (GetWindowLongW(h, GWL_STYLE) & ES_PASSWORD);
}

struct Key { DWORD vk, scan; bool shift, caps, altgr; };

#ifndef LF_TEST
static HKL current(const Target& t) { return GetKeyboardLayout(t.tid); }
static std::vector<HKL> layouts() {
    HKL a[32]; int n = GetKeyboardLayoutList(32, a);
    return std::vector<HKL>(a, a + (n > 0 ? n : 0));
}
static std::wstring render(const std::vector<Key>& keys, HKL hkl) {
    std::wstring out;
    for (auto& k : keys) {
        BYTE st[256] = {};
        if (k.shift) st[VK_SHIFT] = 0x80;
        if (k.caps) st[VK_CAPITAL] = 1;
        if (k.altgr) st[VK_CONTROL] = st[VK_MENU] = 0x80;
        wchar_t b[8];
        UINT vk = MapVirtualKeyExW(k.scan, MAPVK_VSC_TO_VK_EX, hkl);
        int n = ToUnicodeEx(vk ? vk : k.vk, k.scan, st, b, 8, 4, hkl);
        if (n < 0) n = 1;
        out.append(b, n);
    }
    return out;
}
static bool ignoreInjected(DWORD flags) { return flags & LLKHF_INJECTED; }
#else
#include "testlayout.h"
#endif

static HKL g_last[2];  // останні вживані розкладки EN та UK (їх може бути кілька)
static HKL layoutFor(int lang) {
    HKL pref = g_last[lang == L_UK], found = 0;
    for (HKL h : layouts()) if (prim(h) == lang) { if (h == pref) return h; if (!found) found = h; }
    return found;
}

// ---------------------------------------------------------------- поля пароля
// На початку кожного слова окремий потік питає у Windows, чи це поле пароля (працює і в браузерах).
// Клавіатуру це не затримує. Стан: -1 ще невідомо, 0 звичайне поле, 1 пароль.
static std::atomic<unsigned> g_pwWant{0}, g_pwDone{0};
static std::atomic<int> g_pwState{-1};
static HANDLE g_pwEvent;
static void askPassword() { ++g_pwWant; SetEvent(g_pwEvent); }
static int passwordState() { return g_pwDone == g_pwWant ? g_pwState.load() : -1; }
static void passwordThread() {
#ifndef LF_TEST
    CoInitializeEx(0, COINIT_MULTITHREADED);
    IUIAutomation* ui = 0;
    CoCreateInstance(CLSID_CUIAutomation, 0, CLSCTX_INPROC_SERVER, IID_IUIAutomation, (void**)&ui);
#endif
    for (;;) {
        WaitForSingleObject(g_pwEvent, INFINITE);
        unsigned want = g_pwWant; int st = -1;
#ifdef LF_TEST
        st = GetPropW(GetForegroundWindow(), L"LFPWD") ? 1 : 0;
#else
        IUIAutomationElement* e = 0; BOOL b = 0;
        if (ui && SUCCEEDED(ui->GetFocusedElement(&e)) && e) {
            if (SUCCEEDED(e->get_CurrentIsPassword(&b))) st = b ? 1 : 0;
            e->Release();
        }
#endif
        g_pwState = st; g_pwDone = want;
    }
}

// ---------------------------------------------------------------- worker
struct Job { Target t; size_t erase; std::wstring text; DWORD delim; HKL hkl; };
static std::mutex g_mx;
static std::condition_variable g_cv;
static std::deque<Job> g_jobs;

static void push(std::vector<INPUT>& v, WORD vk, WORD ch) {
    for (DWORD up : {0, KEYEVENTF_KEYUP}) {
        INPUT i{}; i.type = INPUT_KEYBOARD;
        i.ki.wVk = vk; i.ki.wScan = ch ? ch : (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        i.ki.dwFlags = (ch ? KEYEVENTF_UNICODE : 0) | up;
        i.ki.dwExtraInfo = MAGIC;
        v.push_back(i);
    }
}

static bool waitLang(const Target& t, int lang, int ms) {
    for (int i = 0; i <= ms; i += 8) { if (prim(current(t)) == lang) return true; Sleep(8); }
    return false;
}

static std::wstring processName(HWND h) {
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    wchar_t b[MAX_PATH] = L"?"; DWORD n = MAX_PATH;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid)) {
        QueryFullProcessImageNameW(p, 0, b, &n); CloseHandle(p);
    }
    std::wstring s = b; size_t i = s.rfind(L'\\');
    return i == s.npos ? s : s.substr(i + 1);
}

// Діагностика: програма, тип вікна, спосіб перемикання. Без набраного тексту.
static void diag(const Target& t, const char* what, DWORD ms) {
    if (!g_diag) return;
    std::wstring s = processName(t.root) + L" | " + t.cls + L" | " + className(t.focus);
    char u[1024]; int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, u, 1024, 0, 0);
    if (n <= 0) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char line[1300]; n = wsprintfA(line, "%02d:%02d:%02d | %s | %s | %u ms\r\n", st.wHour, st.wMinute, st.wSecond, u, what, ms);
    HANDLE f = CreateFileW((g_dir + L"diagnostics.txt").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, 0, OPEN_ALWAYS, 0, 0);
    if (f != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(f, line, n, &w, 0); CloseHandle(f); }
}

static void switchLang(const Target& t, HKL hkl) {
    static std::set<std::wstring> stubborn;  // вікна, які ігнорують звичайний запит
    int lang = prim(hkl); DWORD t0 = GetTickCount();
    if (prim(current(t)) == lang) { diag(t, "already", 0); return; }
    if (!stubborn.count(t.cls)) {  // два способи одразу не змішуємо: вони можуть перемкнути мову двічі
        PostMessageW(t.focus, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)hkl);
        if (t.root != t.focus) PostMessageW(t.root, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)hkl);
        if (waitLang(t, lang, 300)) { diag(t, "request", GetTickCount() - t0); return; }
        DWORD_PTR r;  // дочекатися, поки повільне вікно розбере свою чергу
        SendMessageTimeoutW(t.focus, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 300, &r);
        if (prim(current(t)) == lang) { diag(t, "request-slow", GetTickCount() - t0); return; }
        stubborn.insert(t.cls);
    }
    // Запасний спосіб: системне Win+Пробіл. Після повного кола повертаємось туди, де були.
    for (size_t i = 0, n = layouts().size(); i < n && n > 1; i++) {
        std::vector<INPUT> v, sp;
        push(v, VK_LWIN, 0); push(sp, VK_SPACE, 0);
        v.insert(v.begin() + 1, sp.begin(), sp.end());
        SendInput((UINT)v.size(), v.data(), sizeof(INPUT));
        if (waitLang(t, lang, 120)) { diag(t, "win+space", GetTickCount() - t0); return; }
    }
    diag(t, "FAILED", GetTickCount() - t0);
}

static void worker() {
    for (;;) {
        Job j;
        { std::unique_lock<std::mutex> l(g_mx); g_cv.wait(l, [] { return !g_jobs.empty(); }); j = g_jobs.front(); g_jobs.pop_front(); }
        std::vector<INPUT> v;
        for (size_t i = 0; i < j.erase; i++) push(v, VK_BACK, 0);
        for (wchar_t c : j.text) push(v, 0, c);
        if (j.delim) push(v, (WORD)j.delim, 0);
        SendInput((UINT)v.size(), v.data(), sizeof(INPUT));  // одним пакетом, щоб нічого не вклинилося
        switchLang(j.t, j.hkl);
        PostThreadMessageW(g_hookThread, WM_DONE, 0, 0);
        PostMessageW(g_main, WM_REFRESH, 0, 0);
    }
}

// ---------------------------------------------------------------- hook
struct Ev { DWORD vk, scan, flags; bool down; };
static Engine* E_;
static std::vector<Key> g_buf, g_prev;
static bool g_frag, g_prevFrag, g_caps, g_shift, g_ctrl, g_alt, g_ralt, g_win;
static int g_wordLang;
static HWND g_window;
static std::deque<Ev> g_held;
static HHOOK g_kb;
static bool g_noMid;      // після F1 не чіпати це слово
static HKL g_midSrc;      // слово вже виправлене посередині; тут попередня розкладка
struct Last { bool on = false; Target t; std::wstring old, neu; HKL src = 0; } g_undo;

static void reset(bool frag) { g_buf.clear(); g_prev.clear(); g_frag = frag; g_undo.on = g_noMid = false; g_midSrc = 0; }

static DWORD g_busySince;
static void submit(Job j) {
    g_busySince = GetTickCount();
    g_busy = true;
    { std::lock_guard<std::mutex> l(g_mx); g_jobs.push_back(std::move(j)); }
    g_cv.notify_one();
}

static void trackMods(const Ev& e) {
    switch (e.vk) {
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: g_shift = e.down; break;
        case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: g_ctrl = e.down; break;
        case VK_RMENU: g_ralt = e.down; g_alt = e.down; break;
        case VK_MENU: case VK_LMENU: g_alt = e.down; break;
        case VK_LWIN: case VK_RWIN: g_win = e.down; break;
        case VK_CAPITAL: if (e.down) g_caps = !g_caps; break;
    }
}
static bool isMod(DWORD v) {
    return v == VK_SHIFT || v == VK_CONTROL || v == VK_MENU || (v >= VK_LSHIFT && v <= VK_RMENU) || v == VK_LWIN || v == VK_RWIN || v == VK_CAPITAL;
}

// true: клавішу не пропускати далі.
static bool handle(const Ev& e) {
    trackMods(e);
    if (!e.down || isMod(e.vk)) return false;
    if (e.vk == VK_F2 && !g_shift && !g_ctrl && !g_alt && !g_win) {
        g_enabled = !g_enabled; reset(false);
        PostMessageW(g_main, WM_REFRESH, 0, 0);
        return true;
    }
    if (!g_enabled) return false;
    HWND root = GetForegroundWindow();
    if (root != g_window) { reset(false); g_window = root; }

    if (e.vk == VK_F1 && !g_shift && !g_ctrl && !g_alt && !g_win) {
        if (g_midSrc && !g_buf.empty()) {  // слово ще не закінчене: повернути й не чіпати до кінця
            Target t = target(); HKL src = g_midSrc;
            std::wstring now = render(g_buf, current(t)), was = render(g_buf, src);
            g_noMid = true; g_midSrc = 0; g_wordLang = prim(src);
            submit(Job{t, now.size(), was, 0, src});
            return true;
        }
        if (g_undo.on) {
            Last u = g_undo;
            E_->exceptions.insert(Engine::core(u16(u.old)));  // до перезапуску програми
            reset(false);
            submit(Job{u.t, u.neu.size() + 1, u.old, VK_SPACE, u.src});
            return true;
        }
    }
    bool altgr = g_ralt;
    if ((g_ctrl || g_alt || g_win) && !altgr) {
        if (e.vk != VK_SPACE) reset(true);
        return false;
    }
    if (e.vk == VK_SPACE || e.vk == VK_RETURN || e.vk == VK_TAB) {
        std::vector<Key> keys = g_buf; bool frag = g_frag, keep = g_noMid; HKL midSrc = g_midSrc;
        reset(false);
        if (e.vk == VK_SPACE) { g_prev = keys; g_prevFrag = frag; }
        if (keys.empty()) return false;
        Target t = target();
        HKL cur = current(t); int lang = prim(cur);
        if (lang != g_wordLang) { g_prev.clear(); return false; }  // мову змінили посеред слова
        if (isPassword(t.focus) || passwordState() == 1) return false;
        std::wstring old = render(keys, cur);
        if (keep) { E_->exceptions.insert(Engine::core(u16(old))); return false; }
        for (int dst : {L_UK, L_EN}) {
            if (dst == lang || (dst == L_UK && lang != L_EN)) continue;
            if (lang != L_EN && lang != L_UK && lang != L_RU) continue;
            HKL h = layoutFor(dst);
            if (!h) continue;
            std::wstring neu = render(keys, h);
            if (!E_->shouldFix(u16(old), u16(neu), lang, dst, frag)) continue;
            if (e.vk == VK_SPACE) { g_undo.on = true; g_undo.t = t; g_undo.old = old; g_undo.neu = neu; g_undo.src = cur; }
            g_wordLang = dst;
            submit(Job{t, old.size(), neu, e.vk, h});
            return true;
        }
        if (midSrc && e.vk == VK_SPACE) {  // щоб F1 спрацював і для слова, виправленого посередині
            g_undo.on = true; g_undo.t = t; g_undo.old = render(keys, midSrc); g_undo.neu = old; g_undo.src = midSrc;
        }
        return false;
    }
    g_undo.on = false;
    if (e.vk == VK_BACK) {
        if (!g_buf.empty()) g_buf.pop_back();
        else if (!g_prev.empty()) { g_buf.swap(g_prev); g_prev.clear(); g_frag = g_prevFrag; }
        else g_frag = true;
        return false;
    }
    g_prev.clear();
    bool ext = e.flags & LLKHF_EXTENDED;
    if (!ext && ((e.vk >= '0' && e.vk <= 'Z') || (e.vk >= VK_OEM_1 && e.vk <= VK_OEM_102))) {
        HKL cur = current(target());
        if (g_buf.empty()) {
            g_wordLang = prim(cur);
            askPassword();
            if (g_wordLang == L_EN || g_wordLang == L_UK) g_last[g_wordLang == L_UK] = cur;
        }
        g_buf.push_back({e.vk, e.scan, g_shift, g_caps, altgr});
        if (g_buf.size() > 60) { reset(true); return false; }
        // Неможливе для цієї мови сполучення: виправити одразу, не чекаючи пробілу.
        int lang = prim(cur), dst = lang == L_EN ? L_UK : L_EN;
        if (g_buf.size() >= 4 && !g_frag && !g_noMid && !g_midSrc && lang == g_wordLang && (lang == L_EN || lang == L_UK) && passwordState() == 0) {
            HKL h = layoutFor(dst);
            std::wstring old = render(g_buf, cur), neu = h ? render(g_buf, h) : L"";
            if (h && old.size() == g_buf.size() && neu.size() == g_buf.size() && E_->shouldFixPrefix(u16(old), u16(neu), lang, dst)) {
                Target t = target();
                if (isPassword(t.focus)) return false;
                g_midSrc = cur; g_wordLang = dst;
                submit(Job{t, old.size() - 1, neu, 0, h});
                return true;
            }
        }
    } else if (e.vk >= VK_F1 && e.vk <= VK_F24) {
    } else reset(true);  // стрілки, Home, Delete, цифровий блок
    return false;
}

static void replay() {  // програти натискання, що надійшли під час заміни
    while (!g_busy && !g_held.empty()) {
        Ev e = g_held.front();
        bool eat = handle(e);
        if (!eat) {
            INPUT i{}; i.type = INPUT_KEYBOARD;
            i.ki.wVk = (WORD)e.vk; i.ki.wScan = (WORD)e.scan;
            i.ki.dwFlags = (e.flags & LLKHF_EXTENDED ? KEYEVENTF_EXTENDEDKEY : 0) | (e.down ? 0 : KEYEVENTF_KEYUP);
            i.ki.dwExtraInfo = MAGIC;
            SendInput(1, &i, sizeof i);
        }
        g_held.pop_front();
    }
}

static LRESULT CALLBACK onKey(int code, WPARAM w, LPARAM l) {
    if (code == HC_ACTION) {
        auto* k = (KBDLLHOOKSTRUCT*)l;
        if (k->dwExtraInfo != MAGIC && !ignoreInjected(k->flags) && k->vkCode != VK_PACKET) {
            Ev e{k->vkCode, k->scanCode, k->flags, w == WM_KEYDOWN || w == WM_SYSKEYDOWN};
            if (g_busy || !g_held.empty()) { g_held.push_back(e); return 1; }
            auto dn = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };
            g_shift = dn(VK_SHIFT); g_ctrl = dn(VK_CONTROL); g_alt = dn(VK_MENU); g_ralt = dn(VK_RMENU);
            g_win = dn(VK_LWIN) || dn(VK_RWIN);
            if (handle(e)) return 1;
        }
    }
    return CallNextHookEx(0, code, w, l);
}

static LRESULT CALLBACK rawProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_INPUT) {
        RAWINPUT r; UINT n = sizeof r;
        if (GetRawInputData((HRAWINPUT)l, RID_INPUT, &r, &n, sizeof(RAWINPUTHEADER)) != (UINT)-1 && r.header.dwType == RIM_TYPEMOUSE &&
            (r.data.mouse.usButtonFlags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_MIDDLE_BUTTON_DOWN)))
            reset(false);
    }
    return DefWindowProcW(h, m, w, l);
}

static void hookThread() {
    MSG m; PeekMessageW(&m, 0, WM_USER, WM_USER, PM_NOREMOVE);  // створити чергу повідомлень
    g_hookThread = GetCurrentThreadId();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    HINSTANCE inst = GetModuleHandleW(0);
    WNDCLASSW wc{}; wc.lpfnWndProc = rawProc; wc.hInstance = inst; wc.lpszClassName = L"LayoutFixRaw"; RegisterClassW(&wc);
    HWND raw = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, 0, inst, 0);
    RAWINPUTDEVICE d{1, 2, RIDEV_INPUTSINK, raw}; RegisterRawInputDevices(&d, 1, sizeof d);  // кліки миші
    g_caps = GetKeyState(VK_CAPITAL) & 1;
    g_kb = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, inst, 0);
    SetTimer(0, 0, 500, 0); DWORD hooked = GetTickCount();
    while (GetMessageW(&m, 0, 0, 0) > 0) {
        if (!m.hwnd && m.message == WM_DONE) { g_busy = false; replay(); }
        else if (!m.hwnd && m.message == WM_WORDS) {
            auto* p = (std::unordered_set<WStr>*)m.wParam;
            E_->words = p[0]; E_->exceptions = p[1]; delete[] p;
        } else if (!m.hwnd && m.message == WM_TIMER) {
            // Windows може мовчки зняти перехоплення, тому регулярно ставимо його заново.
            // Запобіжник: клавіатура ніколи не притримується довше ніж 1,5 с.
            if (g_busy && GetTickCount() - g_busySince > 1500) { g_busy = false; replay(); }
            if (!g_busy && g_held.empty() && GetTickCount() - hooked > 15000) {
                hooked = GetTickCount();
                g_caps = GetKeyState(VK_CAPITAL) & 1;
                if (HHOOK n = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, inst, 0)) { UnhookWindowsHookEx(g_kb); g_kb = n; }
            }
        } else DispatchMessageW(&m);
    }
    UnhookWindowsHookEx(g_kb);
}

// ---------------------------------------------------------------- трей
static HICON makeIcon(int lang, bool active) {
    const int N = 32;
    BITMAPINFO bi{}; bi.bmiHeader = {sizeof(BITMAPINFOHEADER), N, -N, 1, 32, BI_RGB};
    DWORD* px; HDC dc = CreateCompatibleDC(0);
    HBITMAP color = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&px, 0, 0), mask = CreateBitmap(N, N, 1, 1, 0);
    memset(px, 0, N * N * 4);
    for (int y = 4; y < 28; y++) for (int x = 0; x < N; x++) {
        DWORD c = 0x334155;
        if (lang == L_UK) c = y < 16 ? 0x0057B7 : 0xFFD700;
        else if (lang == L_EN) {
            double X = x - 15.5, Y = y - 15.5, d = std::min(fabs(Y - X * .75), fabs(Y + X * .75)) * .8;
            c = 0x012169;
            if (d < 3) c = 0xFFFFFF;
            if (d < 1.2) c = 0xC8102E;
            if (fabs(X) < 5 || fabs(Y) < 5) c = 0xFFFFFF;
            if (fabs(X) < 3 || fabs(Y) < 3) c = 0xC8102E;
        }
        px[y * N + x] = c;
    }
    if (lang != L_UK && lang != L_EN) {
        wchar_t s[8] = L"?"; GetLocaleInfoW(MAKELCID(MAKELANGID(lang, 1), 0), LOCALE_SISO639LANGNAME, s, 8); CharUpperW(s);
        HGDIOBJ ob = SelectObject(dc, color);
        HFONT f = CreateFontW(-18, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
        HGDIOBJ of = SelectObject(dc, f); SetBkMode(dc, TRANSPARENT); SetTextColor(dc, 0xFFFFFF);
        RECT r{0, 4, N, 28}; DrawTextW(dc, s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE); GdiFlush();
        SelectObject(dc, of); SelectObject(dc, ob); DeleteObject(f);
    }
    for (int y = 4; y < 28; y++) for (int x = 0; x < N; x++) {
        DWORD& c = px[y * N + x]; c &= 0xFFFFFF;
        if (!active) { int g = ((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255)) / 10; c = g << 16 | g << 8 | g; }
        c |= 0xFF000000;
    }
    ICONINFO ii{TRUE, 0, 0, mask, color}; HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color); DeleteObject(mask); DeleteDC(dc);
    return ic;
}

static NOTIFYICONDATAW g_nid;
static void balloon(const wchar_t* text) {
    NOTIFYICONDATAW n = g_nid; n.uFlags = NIF_INFO; lstrcpynW(n.szInfo, text, 256); lstrcpynW(n.szInfoTitle, APP, 64);
    n.dwInfoFlags = NIIF_INFO; Shell_NotifyIconW(NIM_MODIFY, &n);
}

static bool windowElevated(HWND h) {
    DWORD pid = 0, n; GetWindowThreadProcessId(h, &pid);
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, 0, pid), tk; bool r = false;
    if (!p) return false;
    TOKEN_ELEVATION te{};
    if (OpenProcessToken(p, TOKEN_QUERY, &tk)) { if (GetTokenInformation(tk, TokenElevation, &te, sizeof te, &n)) r = te.TokenIsElevated; CloseHandle(tk); }
    else r = GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(p);
    return r;
}

static void refresh(bool force = false) {
    static int lang = -1; static bool en, blocked, told; static HWND last;
    HWND root = GetForegroundWindow();
    if (root && root != last) {
        last = root;
        bool b = !g_elevated && windowElevated(root);
        if (b != blocked) { blocked = b; force = true; }
        if (b && !told) { told = true; balloon(L"Це вікно запущене від адміністратора, тому виправлення тут не працює. Увімкніть у меню значка «Працювати й у вікнах адміністратора»."); }
    }
    int l = root ? prim(current(target())) : lang;
    if (!l) l = lang > 0 ? lang : L_EN;
    if (!force && l == lang && en == g_enabled) return;
    lang = l; en = g_enabled;
    HICON old = g_nid.hIcon;
    g_nid.hIcon = makeIcon(lang, en && !blocked);
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    lstrcpynW(g_nid.szTip, !en ? L"LayoutFix: пауза (F2)" : blocked ? L"LayoutFix: вікно адміністратора, немає доступу" : L"LayoutFix: працює", 128);
    if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid)) Shell_NotifyIconW(NIM_ADD, &g_nid);
    if (old) DestroyIcon(old);
}

static std::unordered_set<WStr> readWords(const std::wstring& path) {
    std::unordered_set<WStr> r;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return r;
    std::string s(std::min<DWORD>(GetFileSize(f, 0), 4 << 20), 0); DWORD n = 0; ReadFile(f, &s[0], (DWORD)s.size(), &n, 0); CloseHandle(f); s.resize(n);
    std::wstring w(s.size() + 1, 0); w.resize(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], (int)w.size()));
    w += L'\n'; std::wstring line;
    for (wchar_t c : w) {
        if (c == 0xFEFF || c == L'\r' || c == L' ' || c == L'\t') continue;
        if (c != L'\n') { line += c; continue; }
        if (!line.empty() && line[0] != L'#') r.insert(Engine::core(u16(line)));
        line.clear();
    }
    r.erase(WStr());
    return r;
}

static void reloadWords() {  // файли перечитуються самі, щойно їх збережено
    static ULONGLONG seen[2] = {1, 1}; bool ch = false; int i = 0;
    std::wstring names[2] = {g_dir + L"words.txt", g_dir + L"exceptions.txt"};
    for (auto& p : names) {
        WIN32_FILE_ATTRIBUTE_DATA a{}; GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &a);
        ULONGLONG t = (ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
        if (t != seen[i]) { seen[i] = t; ch = true; }
        i++;
    }
    if (!ch) return;
    auto* s = new std::unordered_set<WStr>[2]{readWords(names[0]), readWords(names[1])};
    if (!PostThreadMessageW(g_hookThread, WM_WORDS, (WPARAM)s, 0)) { delete[] s; seen[0] = seen[1] = 1; }
}

static void openList(const wchar_t* name, const wchar_t* head) {
    std::wstring p = g_dir + name;
    HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, 0, CREATE_NEW, 0, 0);
    if (f != INVALID_HANDLE_VALUE) {
        char u[1024]; int n = WideCharToMultiByte(CP_UTF8, 0, head, -1, u, 1024, 0, 0); DWORD w;
        WriteFile(f, "\xEF\xBB\xBF", 3, &w, 0); WriteFile(f, u, n - 1, &w, 0); CloseHandle(f);
    }
    ShellExecuteW(0, L"open", L"notepad.exe", (L"\"" + p + L"\"").c_str(), 0, SW_SHOW);
}

static DWORD run(std::wstring cmd) {
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi; DWORD code = 1;
    if (!CreateProcessW(0, &cmd[0], 0, 0, 0, CREATE_NO_WINDOW, 0, 0, &si, &pi)) return 1;
    if (WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    return code;
}
static const wchar_t* RUNKEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static bool runKey() { DWORD n = 0; return RegGetValueW(HKEY_CURRENT_USER, RUNKEY, APP, RRF_RT_REG_SZ, 0, 0, &n) == 0; }
static bool taskExists() { return run(L"schtasks.exe /Query /TN LayoutFix") == 0; }
static std::wstring xml(const std::wstring& s) {
    std::wstring r; for (wchar_t c : s) { if (c == L'&') r += L"&amp;"; else if (c == L'<') r += L"&lt;"; else if (c == L'>') r += L"&gt;"; else r += c; } return r;
}
static void setAutostart(bool on) {
    bool ok = true;
    if (!on) {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, RUNKEY, APP);
        if (taskExists()) ok = run(L"schtasks.exe /Delete /TN LayoutFix /F") == 0;
    } else if (!g_elevated) {
        std::wstring v = L"\"" + g_exe + L"\"";
        ok = RegSetKeyValueW(HKEY_CURRENT_USER, RUNKEY, APP, REG_SZ, v.c_str(), (DWORD)(v.size() + 1) * 2) == 0;
    } else {  // з правами адміністратора: завдання планувальника, щоб не було запиту при кожному вході
        wchar_t user[256] = L""; ULONG n = 256; GetUserNameExW(NameSamCompatible, user, &n);
        std::wstring u = xml(user), x = L"\xFEFF<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
            L"<Triggers><LogonTrigger><Enabled>true</Enabled><UserId>" + u + L"</UserId></LogonTrigger></Triggers>"
            L"<Principals><Principal id=\"A\"><UserId>" + u + L"</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
            L"<Settings><MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
            L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>4</Priority></Settings>"
            L"<Actions Context=\"A\"><Exec><Command>" + xml(g_exe) + L"</Command></Exec></Actions></Task>";
        std::wstring p = g_dir + L"layoutfix_task.xml"; DWORD w;
        HANDLE f = CreateFileW(p.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        if (f != INVALID_HANDLE_VALUE) { WriteFile(f, x.data(), (DWORD)x.size() * 2, &w, 0); CloseHandle(f); }
        ok = run(L"schtasks.exe /Create /TN LayoutFix /F /XML \"" + p + L"\"") == 0;
        DeleteFileW(p.c_str());
        if (ok) RegDeleteKeyValueW(HKEY_CURRENT_USER, RUNKEY, APP);
    }
    balloon(!ok ? L"Не вдалося змінити автозапуск. Можливо, потрібні права адміністратора." : on ? L"Автозапуск увімкнено." : L"Автозапуск вимкнено.");
}

static void startUpdate();
static std::atomic<bool> g_updating{false};
static void menu(HWND h) {
    bool as = runKey() || taskExists();
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, g_enabled ? MF_CHECKED : 0, 1, L"Увімкнено\tF2");
    AppendMenuW(m, as ? MF_CHECKED : 0, 2, L"Запускати разом із Windows");
    AppendMenuW(m, g_elevated ? MF_CHECKED | MF_GRAYED : 0, 3, L"Працювати й у вікнах адміністратора");
    AppendMenuW(m, MF_SEPARATOR, 0, 0);
    AppendMenuW(m, 0, 4, L"Мої слова…");
    AppendMenuW(m, 0, 5, L"Не виправляти…");
    AppendMenuW(m, g_diag ? MF_CHECKED : 0, 6, L"Діагностика (без тексту)");
    AppendMenuW(m, MF_SEPARATOR, 0, 0);
    AppendMenuW(m, g_updating ? MF_GRAYED : 0, 7, L"Перевірити оновлення (версія " LF_VERSION_W L")");
    AppendMenuW(m, 0, 9, L"Вихід");
    POINT p; GetCursorPos(&p); SetForegroundWindow(h);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, 0);
    DestroyMenu(m);
    if (c == 1) { g_enabled = !g_enabled; refresh(); }
    if (c == 2) setAutostart(!as);
    if (c == 3 && (INT_PTR)ShellExecuteW(0, L"runas", g_exe.c_str(), L"/restart", 0, SW_SHOW) > 32) DestroyWindow(h);
    if (c == 4) openList(L"words.txt", L"# Ваші слова, по одному в рядку. Зміни діють одразу після збереження.\r\n");
    if (c == 5) openList(L"exceptions.txt", L"# Слова, які не треба виправляти, по одному в рядку: так, як ви їх набираєте.\r\n");
    if (c == 6) { g_diag = !g_diag; if (g_diag) balloon(L"Записую у diagnostics.txt лише назви програм і результат перемикання, без тексту."); }
    if (c == 7) startUpdate();
    if (c == 9) DestroyWindow(h);
}

// ---------------------------------------------------------------- оновлення
#ifndef LF_URL
#define LF_URL L"https://github.com/zamiryapp-rgb/LayoutFix/releases"
#endif
static const UINT WM_NOTE = WM_APP + 5, WM_BYE = WM_APP + 6;

static bool httpGet(const std::wstring& url, std::string& out, size_t limit) {
    wchar_t host[256], path[1024]; URL_COMPONENTS u{sizeof u};
    u.lpszHostName = host; u.dwHostNameLength = 256; u.lpszUrlPath = path; u.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u)) return false;
    bool ok = false; out.clear();
    HINTERNET s = WinHttpOpen(L"LayoutFix/" LF_VERSION_W, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, 0, 0, 0);
    if (!s) s = WinHttpOpen(L"LayoutFix/" LF_VERSION_W, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, 0, 0, 0);
    if (s) WinHttpSetTimeouts(s, 10000, 10000, 15000, 30000);
    HINTERNET c = s ? WinHttpConnect(s, host, u.nPort, 0) : 0;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, 0, 0, 0, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : 0;
    if (r && WinHttpSendRequest(r, 0, 0, 0, 0, 0, 0) && WinHttpReceiveResponse(r, 0)) {
        DWORD code = 0, n = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, 0, &code, &n, 0);
        if (code == 200) {
            std::vector<char> b(65536);
            for (;;) {
                if (!WinHttpReadData(r, b.data(), (DWORD)b.size(), &n)) break;
                if (!n) { ok = true; break; }
                if (out.size() + n > limit) break;
                out.append(b.data(), n);
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

static std::string sha256(const std::string& d) {
    BCRYPT_ALG_HANDLE a = 0; BCRYPT_HASH_HANDLE h = 0; UCHAR o[32] = {}; std::string r;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, 0, 0)) return r;
    if (!BCryptCreateHash(a, &h, 0, 0, 0, 0, 0)) {
        if (!BCryptHashData(h, (PUCHAR)d.data(), (ULONG)d.size(), 0) && !BCryptFinishHash(h, o, 32, 0))
            for (UCHAR c : o) { char x[3]; wsprintfA(x, "%02x", c); r += x; }
        BCryptDestroyHash(h);
    }
    BCryptCloseAlgorithmProvider(a, 0);
    return r;
}

static bool parseVersion(const std::string& s, int v[3]) {
    int part = 0, digits = 0; v[0] = v[1] = v[2] = 0;
    for (char c : s) {
        if (c >= '0' && c <= '9' && digits < 5) { v[part] = v[part] * 10 + c - '0'; digits++; }
        else if (c == '.' && digits && part < 2) { part++; digits = 0; }
        else return false;
    }
    return part == 2 && digits;
}

static void note(const wchar_t* t) {
#ifdef LF_TEST
    char u[600]; WideCharToMultiByte(CP_UTF8, 0, t, -1, u, 600, 0, 0); puts(u); fflush(stdout);
#endif
    SendMessageW(g_main, WM_NOTE, 0, (LPARAM)t); }

static void updateBody() {
    // version.txt: "2.2.0 <sha256 файлу LayoutFix2.exe>"
    std::string info, exe;
    if (!httpGet(LF_URL L"/latest/download/version.txt", info, 4096)) return note(L"Не вдалося перевірити оновлення. Перевірте інтернет і спробуйте пізніше.");
    size_t sp = info.find(' ');
    std::string ver = info.substr(0, sp), sum = sp == info.npos ? "" : info.substr(sp + 1, 64);
    int a[3], b[3];
    if (!parseVersion(ver, a) || !parseVersion(LF_VERSION, b) || sum.size() != 64) return note(L"Отримано незрозумілу відповідь про оновлення. Нічого не змінено.");
    if (!std::lexicographical_compare(b, b + 3, a, a + 3)) return note(L"У вас найновіша версія " LF_VERSION_W L".");
    std::wstring wv(ver.begin(), ver.end());
#ifndef LF_TEST
    if (MessageBoxW(0, (L"Доступна версія " + wv + L" (у вас " LF_VERSION_W L").\n\nЗавантажити й перезапустити програму?").c_str(), APP, MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) != IDYES) return;
#endif
    note(L"Завантажую оновлення…");
    if (!httpGet(LF_URL L"/download/v" + wv + L"/LayoutFix2.exe", exe, 100u << 20)) return note(L"Не вдалося завантажити оновлення. Працює попередня версія.");
    if (sha256(exe) != sum || exe.compare(0, 2, "MZ")) return note(L"Завантажений файл пошкоджений. Працює попередня версія.");
    std::wstring neu = g_exe + L".new", old = g_exe + L".old"; DWORD w = 0;
    HANDLE f = CreateFileW(neu.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, exe.data(), (DWORD)exe.size(), &w, 0) && w == exe.size();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    // Запущений exe не можна перезаписати, але можна перейменувати.
    if (!ok || !MoveFileExW(g_exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(neu.c_str());
        return note(L"Немає дозволу на запис у теку програми. Перенесіть її в іншу теку, наприклад у Документи.");
    }
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi; std::wstring cmd = L"\"" + g_exe + L"\" /restart";
    if (!MoveFileExW(neu.c_str(), g_exe.c_str(), 0) || !CreateProcessW(g_exe.c_str(), &cmd[0], 0, 0, 0, 0, 0, g_dir.c_str(), &si, &pi)) {
        MoveFileExW(old.c_str(), g_exe.c_str(), MOVEFILE_REPLACE_EXISTING); DeleteFileW(neu.c_str());
        return note(L"Не вдалося запустити нову версію (можливо, завадив антивірус). Повернуто попередню.");
    }
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    PostMessageW(g_main, WM_BYE, 0, 0);
}
static void startUpdate() {
    if (g_updating.exchange(true)) return;
    std::thread([] { updateBody(); g_updating = false; }).detach();
}

static UINT g_taskbar;
static LRESULT CALLBACK mainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == g_taskbar && g_taskbar) { Shell_NotifyIconW(NIM_ADD, &g_nid); return 0; }
    switch (m) {
        case WM_TIMER: refresh();
            if (w == 2) {
                static int tries = 5;  // прибрати попередню версію після оновлення
                if (tries && DeleteFileW((g_exe + L".old").c_str())) tries = 0; else if (tries) tries--;
                reloadWords();
            }
            return 0;
        case WM_REFRESH: refresh(); return 0;
        case WM_NOTE: balloon((const wchar_t*)l); return 0;
        case WM_BYE: DestroyWindow(h); return 0;
        case WM_TRAY:
            if (l == WM_RBUTTONUP || l == WM_CONTEXTMENU) menu(h);
            if (l == WM_LBUTTONUP) { g_enabled = !g_enabled; refresh(); }
            return 0;
        case WM_DESTROY: Shell_NotifyIconW(NIM_DELETE, &g_nid); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR args, int) {
    HANDLE mx = CreateMutexW(0, 0, L"LayoutFix2_single");
    DWORD wr = WaitForSingleObject(mx, wcsstr(args, L"/restart") ? 6000 : 0);
    if (wr == WAIT_TIMEOUT || !mx) return 0;  // вже запущено
    wchar_t b[MAX_PATH]; GetModuleFileNameW(0, b, MAX_PATH); g_exe = b; g_dir = g_exe.substr(0, g_exe.rfind(L'\\') + 1);
    HANDLE tk; TOKEN_ELEVATION te{}; DWORD n;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tk)) { GetTokenInformation(tk, TokenElevation, &te, sizeof te, &n); g_elevated = te.TokenIsElevated; CloseHandle(tk); }

    E_ = new Engine;
    HRSRC r = FindResourceW(0, MAKEINTRESOURCEW(100), RT_RCDATA);
    if (!r || !E_->dict.load((const uint8_t*)LockResource(LoadResource(0, r)), SizeofResource(0, r))) return 1;

    WNDCLASSW wc{}; wc.lpfnWndProc = mainProc; wc.hInstance = inst; wc.lpszClassName = L"LayoutFixMain"; RegisterClassW(&wc);
    g_main = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, APP, WS_POPUP, 0, 0, 0, 0, 0, 0, inst, 0);
    g_taskbar = RegisterWindowMessageW(L"TaskbarCreated");
    if (g_elevated && g_taskbar) ChangeWindowMessageFilterEx(g_main, g_taskbar, MSGFLT_ALLOW, 0);
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = g_main; g_nid.uID = 1; g_nid.uCallbackMessage = WM_TRAY;
    refresh(true);
    g_pwEvent = CreateEventW(0, 0, 0, 0); std::thread(passwordThread).detach();
    std::thread(hookThread).detach(); std::thread(worker).detach();
    while (!g_hookThread) Sleep(1);
    SetTimer(g_main, 1, 250, 0); SetTimer(g_main, 2, 2000, 0);
#ifdef LF_TEST
    if (wcsstr(args, L"/update")) startUpdate();
#endif
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    PostThreadMessageW(g_hookThread, WM_QUIT, 0, 0); Sleep(50);
    ExitProcess(0);
}
