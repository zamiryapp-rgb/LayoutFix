// LayoutFix 2: автовиправлення розкладки EN <-> UK <-> RU для Windows 10/11.
// Набраний текст не записується на диск і нікуди не передається.
// Мережа використовується лише для оновлень: раз на добу (можна вимкнути в меню) або вручну.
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
#include <commctrl.h>
#include <winhttp.h>
#include <bcrypt.h>
#include "core.h"
#include "version.h"

static const ULONG_PTR MAGIC = 0x4C464958;  // позначка власного вводу
static const UINT WM_DONE = WM_APP + 1, WM_WORDS = WM_APP + 2, WM_TRAY = WM_APP + 3, WM_REFRESH = WM_APP + 4, WM_HOTCAP = WM_APP + 7;
static const wchar_t* APP = L"LayoutFix";

static HWND g_main;
static std::atomic<DWORD> g_hookThread{0};
static std::atomic<bool> g_enabled{true}, g_busy{false}, g_diag{false};
static std::wstring g_dir, g_exe;
static bool g_elevated;

static WStr u16(const std::wstring& s) { return WStr(s.begin(), s.end()); }
static std::wstring wide(const WStr& s) { return std::wstring(s.begin(), s.end()); }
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

// ---------------------------------------------------------------- налаштування (settings.ini)
struct Hot { DWORD vk; int mods; };  // mods: 1 Ctrl, 2 Alt, 4 Shift, 8 Win; vk 0 = немає
enum { K_UNDO, K_PAUSE, K_CONVERT, K_CASE, K_COUNT };
static const struct { const wchar_t *ini, *title; Hot def; } KEYS[K_COUNT] = {
    {L"UndoKey", L"Скасувати виправлення", {VK_F1, 0}}, {L"PauseKey", L"Пауза / продовжити", {VK_F2, 0}},
    {L"ConvertKey", L"Змінити розкладку тексту", {VK_F8, 0}}, {L"CaseKey", L"Змінити регістр тексту", {VK_F8, 4}}};
static std::atomic<Hot> g_keys[K_COUNT];
static std::atomic<bool> g_russian{false}, g_typos{false}, g_welcomed{false}, g_autoUpdate{true}, g_capture{false};
static std::atomic<HWND> g_dlg{0}, g_hello{0};  // вікна налаштувань і довідки
static std::mutex g_lastMx;
static std::wstring g_lastOld, g_lastNew;  // останнє виправлення, для пункту меню; лише в пам'яті

static std::wstring hotName(Hot h) {
    if (!h.vk) return L"немає";
    std::wstring s;
    if (h.mods & 1) s += L"Ctrl+";
    if (h.mods & 2) s += L"Alt+";
    if (h.mods & 4) s += L"Shift+";
    if (h.mods & 8) s += L"Win+";
    if (h.vk >= VK_F1 && h.vk <= VK_F24) return s + L"F" + std::to_wstring(h.vk - VK_F1 + 1);
    if ((h.vk >= '0' && h.vk <= '9') || (h.vk >= 'A' && h.vk <= 'Z')) return s + (wchar_t)h.vk;
    if (h.vk == VK_PAUSE) return s + L"Pause";
    if (h.vk == VK_SCROLL) return s + L"Scroll Lock";
    if (h.vk == VK_INSERT) return s + L"Insert";
    wchar_t b[64] = L""; UINT sc = MapVirtualKeyW(h.vk, MAPVK_VK_TO_VSC);
    bool ext = (h.vk >= VK_PRIOR && h.vk <= VK_DOWN) || h.vk == VK_DELETE;
    if (GetKeyNameTextW(sc << 16 | (ext ? 1 << 24 : 0), b, 64) > 0) return s + b;
    return s + L"клавіша " + std::to_wstring(h.vk);
}
static bool hotAllowed(Hot h) {  // звичайна літера без Ctrl чи Alt заважала б набирати текст
    if (h.mods & (1 | 2 | 8)) return true;
    return (h.vk >= VK_F1 && h.vk <= VK_F24) || h.vk == VK_PAUSE || h.vk == VK_SCROLL || h.vk == VK_INSERT;
}
static bool sameHot(Hot a, Hot b) { return a.vk && a.vk == b.vk && a.mods == b.mods; }
static void loadSettings() {
    std::wstring f = g_dir + L"settings.ini";
    for (int i = 0; i < K_COUNT; i++) {
        Hot d = KEYS[i].def;
        int v = GetPrivateProfileIntW(L"LayoutFix", KEYS[i].ini, d.vk | d.mods << 8, f.c_str());
        Hot h{(DWORD)(v & 255), v >> 8 & 15};
        if (h.vk && !hotAllowed(h)) h = d;
        for (int j = 0; j < i; j++) if (sameHot(h, g_keys[j])) h = Hot{0, 0};  // клавішу вже зайнято раніше
        g_keys[i] = h;
    }
    auto flag = [&](const wchar_t* n, int def) { return GetPrivateProfileIntW(L"LayoutFix", n, def, f.c_str()) != 0; };
    g_autoUpdate = flag(L"AutoUpdate", 1); g_russian = flag(L"Russian", 0); g_typos = flag(L"Typos", 0); g_welcomed = flag(L"Welcomed", 0);
}
static bool saveSettings() {
    std::wstring f = g_dir + L"settings.ini"; bool ok = true;
    auto put = [&](const wchar_t* n, int v) { ok &= WritePrivateProfileStringW(L"LayoutFix", n, std::to_wstring(v).c_str(), f.c_str()) != 0; };
    for (int i = 0; i < K_COUNT; i++) { Hot h = g_keys[i]; put(KEYS[i].ini, h.vk | h.mods << 8); }
    put(L"Russian", g_russian); put(L"AutoUpdate", g_autoUpdate); put(L"Typos", g_typos); put(L"Welcomed", g_welcomed);
    return ok;
}

static HKL g_last[3];        // останні вживані розкладки EN, UK, RU (кожної може бути кілька)
static int g_lastCyr = L_UK; // якою кирилицею писали востаннє
static int slot(int lang) { return lang == L_EN ? 0 : lang == L_UK ? 1 : 2; }
static bool ours(int lang) { return lang == L_EN || lang == L_UK || (lang == L_RU && g_russian); }
static HKL layoutFor(int lang) {
    HKL pref = g_last[slot(lang)], found = 0;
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
enum JobKind { J_TYPE, J_CONVERT, J_CASE };  // замінити набране; змінити розкладку чи регістр виділеного
struct Job { Target t; size_t erase; std::wstring text; DWORD delim; HKL hkl; bool hot = false; JobKind kind = J_TYPE; int cyr = L_UK; bool capsOff = false, capsOn = false; };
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

static void tapInsert(std::vector<INPUT>& v, WORD mod) {  // Ctrl+Insert копіює, Shift+Insert вставляє (безпечно і в консолі)
    std::vector<INPUT> m, k; push(m, mod, 0); push(k, VK_INSERT, 0);
    for (auto& i : k) i.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    v.push_back(m[0]); v.insert(v.end(), k.begin(), k.end()); v.push_back(m[1]);
}
static void sendAll(std::vector<INPUT>& v) { if (!v.empty()) SendInput((UINT)v.size(), v.data(), sizeof(INPUT)); }

static bool waitLang(const Target& t, int lang, int ms) {
    for (int i = 0; i <= ms; i += 8) { if (prim(current(t)) == lang) return true; Sleep(8); }
    return false;
}

static std::wstring processName(HWND h) {
    if (className(h) == L"ApplicationFrameWindow")  // програми з Microsoft Store: справжній процес у внутрішнього вікна
        if (HWND c = FindWindowExW(h, 0, L"Windows.UI.Core.CoreWindow", 0)) h = c;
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

// ---------------------------------------------------------------- виділений текст
static bool openClip() { for (int i = 0; i < 20; i++) { if (OpenClipboard(g_main)) return true; Sleep(10); } return false; }

struct ClipCopy {  // вміст буфера обміну користувача, щоб потім повернути
    std::vector<std::pair<UINT, std::string>> items;
    bool save() {
        if (!openClip()) return false;
        size_t total = 0; bool ok = true;
        for (UINT f = 0; (f = EnumClipboardFormats(f)) != 0;) {
            if (f == CF_BITMAP || f == CF_PALETTE || f == CF_METAFILEPICT || f == CF_ENHMETAFILE || f == CF_OWNERDISPLAY || (f >= 0x80 && f <= 0x8F) || (f >= 0x200 && f <= 0x3FF)) continue;
            HANDLE h = GetClipboardData(f); SIZE_T n = h ? GlobalSize(h) : 0;
            if (!n) continue;
            if ((total += n) > (64u << 20)) { ok = false; break; }  // завелике: краще нічого не чіпати
            if (void* p = GlobalLock(h)) { items.push_back({f, std::string((char*)p, n)}); GlobalUnlock(h); }
        }
        CloseClipboard();
        return ok;
    }
    static void put(UINT f, const void* d, size_t n) {
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, n); if (!g) return;
        memcpy(GlobalLock(g), d, n); GlobalUnlock(g);
        if (!SetClipboardData(f, g)) GlobalFree(g);
    }
    static void hide() {  // не додавати це в журнал буфера обміну (Win+V)
        DWORD zero = 0;
        put(RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing"), &zero, 4);
        put(RegisterClipboardFormatW(L"CanIncludeInClipboardHistory"), &zero, 4);
    }
    void restore() {
        if (!openClip()) return;
        EmptyClipboard();
        for (auto& i : items) put(i.first, i.second.data(), i.second.size());
        if (!items.empty()) hide();
        CloseClipboard();
    }
};

// Те саме, але клавішами іншої розкладки: кожен символ окремо.
static std::wstring convertText(const std::wstring& s, HKL src, HKL dst) {
    std::vector<std::pair<wchar_t, wchar_t>> map;
    for (bool sh : {false, true}) for (DWORD sc = 2; sc <= 53; sc++) {
        if (sc == 14 || sc == 15 || sc == 28 || sc == 29 || sc == 42) continue;
        std::vector<Key> k{{MapVirtualKeyExW(sc, MAPVK_VSC_TO_VK, src), sc, sh, false, false}};
        std::wstring a = render(k, src), b = render(k, dst);
        if (a.size() == 1 && b.size() == 1) map.push_back({a[0], b[0]});
    }
    std::wstring r;
    for (wchar_t c : s) {
        wchar_t x = c == 0x2019 || c == 0x2BC ? L'\'' : c, y = c;
        for (auto& m : map) if (m.first == x) { y = m.second; break; }
        r += y;
    }
    return r;
}

static HKL changeSelection(const Job& j, bool& capsOff) {  // повертає розкладку, на яку перемкнути, або 0
    ClipCopy keep;
    if (!keep.save()) return 0;
    DWORD seq = GetClipboardSequenceNumber();
    std::vector<INPUT> v; tapInsert(v, VK_LCONTROL); sendAll(v);
    for (int i = 0; i < 45 && GetClipboardSequenceNumber() == seq; i++) Sleep(10);
    if (GetClipboardSequenceNumber() == seq) return 0;  // нічого не виділено, буфер не змінився
    Sleep(20);
    std::wstring s; bool lineCopy = false;
    if (openClip()) {
        if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) if (auto* p = (const wchar_t*)GlobalLock(h)) { s.assign(p, wcsnlen(p, GlobalSize(h) / 2)); GlobalUnlock(h); }
        lineCopy = IsClipboardFormatAvailable(RegisterClipboardFormatW(L"vscode-editor-data"));
        CloseClipboard();
    }
    bool excel = j.t.cls == L"XLMAIN";
    if (excel) while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r')) s.pop_back();
    bool nl = s.find_first_of(L"\r\n") != s.npos, tab = s.find(L'\t') != s.npos;
    // VS Code без виділення копіює весь рядок; в Excel діапазон клітинок одним текстом не замінити
    if (s.empty() || s.size() > 100000 || (lineCopy && s.back() == L'\n') || (excel && (nl || tab))) { keep.restore(); return 0; }
    HKL to = 0; std::wstring out;
    if (j.kind == J_CASE) out = wide(Engine::nextCase(u16(s), &capsOff));
    else {
        size_t la = 0, cy = 0; bool uk = false, ru = false;
        for (char16_t c : u16(s)) {
            char16_t l = low(c); la += latin(l); cy += cyr(l);
            if (l == u'і' || l == u'ї' || l == u'є' || l == u'ґ') uk = true;
            if (l == u'ы' || l == u'ъ' || l == u'э' || l == u'ё') ru = true;
        }
        int src = la >= cy ? L_EN : uk ? L_UK : ru && ours(L_RU) ? L_RU : j.cyr, dst = src == L_EN ? j.cyr : L_EN;
        HKL a = layoutFor(src), b = layoutFor(dst);
        if (la + cy && a && b) { out = convertText(s, a, b); to = b; }
    }
    if (out.empty() || out == s) { keep.restore(); return 0; }
    v.clear();
    if (!nl && !tab && out.size() <= 1000) {
        for (wchar_t c : out) push(v, 0, c);
        sendAll(v);
    } else if (openClip()) {  // кілька рядків: вставити, бо набраний Enter міг би надіслати повідомлення
        EmptyClipboard(); ClipCopy::put(CF_UNICODETEXT, out.c_str(), (out.size() + 1) * 2); ClipCopy::hide(); CloseClipboard();
        tapInsert(v, VK_LSHIFT); sendAll(v); Sleep(350);
    }
    keep.restore();
    return to;
}

static std::atomic<bool> g_capsCleared{false};
static void worker() {
    for (;;) {
        Job j;
        { std::unique_lock<std::mutex> l(g_mx); g_cv.wait(l, [] { return !g_jobs.empty(); }); j = g_jobs.front(); g_jobs.pop_front(); }
        std::vector<INPUT> v;
        // Якщо затиснуті Ctrl, Alt чи Win (сполучення), спершу їх відпустити. Shift - лише після гарячої клавіші.
        auto dn = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
        if (dn(VK_MENU) || dn(VK_LWIN) || dn(VK_RWIN)) push(v, 0xE8, 0);  // щоб Alt не відкрив меню програми
        for (WORD k : {VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN, VK_LSHIFT, VK_RSHIFT})
            if (dn(k) && (j.hot || (k != VK_LSHIFT && k != VK_RSHIFT))) {
                INPUT i{}; i.type = INPUT_KEYBOARD; i.ki.wVk = k; i.ki.wScan = (WORD)MapVirtualKeyW(k, MAPVK_VK_TO_VSC);
                i.ki.dwFlags = KEYEVENTF_KEYUP | (k == VK_LCONTROL || k == VK_LMENU || k == VK_LSHIFT || k == VK_RSHIFT ? 0 : KEYEVENTF_EXTENDEDKEY);
                i.ki.dwExtraInfo = MAGIC; v.push_back(i);
            }
        if (j.kind == J_TYPE) {
            for (size_t i = 0; i < j.erase; i++) push(v, VK_BACK, 0);
            for (wchar_t c : j.text) push(v, 0, c);
            if (j.delim) push(v, (WORD)j.delim, 0);
            sendAll(v);  // одним пакетом, щоб нічого не вклинилося
            switchLang(j.t, j.hkl);
        } else {
            sendAll(v);
            if (HKL to = changeSelection(j, j.capsOff)) switchLang(j.t, to);
        }
        if (j.capsOff && j.capsOn) { v.clear(); push(v, VK_CAPITAL, 0); sendAll(v); g_capsCleared = true; }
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
static std::set<std::wstring> g_apps;       // програми, де нічого не робити (малими літерами)
static bool g_skipApp;                      // активна саме така програма
static std::deque<Ev> g_held;
static HHOOK g_kb;
static bool g_noMid;      // після F1 не чіпати це слово
static bool g_manual;     // слово змінено вручну: теж не чіпати, але й у винятки не додавати
static HKL g_midSrc;      // слово вже виправлене посередині; тут попередня розкладка
struct Last { bool on = false; Target t; std::wstring old, neu; HKL src = 0; } g_undo;

static void reset(bool frag) { g_buf.clear(); g_prev.clear(); g_frag = frag; g_undo.on = g_noMid = g_manual = false; g_midSrc = 0; }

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

static std::unordered_set<WStr> g_session;  // скасовані слова, діють до перезапуску
static void except(const std::wstring& w) { WStr c = Engine::core(u16(w)); g_session.insert(c); E_->exceptions.insert(c); }
static void remember(const std::wstring& o, const std::wstring& n) { std::lock_guard<std::mutex> l(g_lastMx); g_lastOld = o; g_lastNew = n; }
static int curMods() { return (g_ctrl ? 1 : 0) | (g_alt ? 2 : 0) | (g_shift ? 4 : 0) | (g_win ? 8 : 0); }
static bool isHot(const Ev& e, Hot h) { return h.vk && e.vk == h.vk && curMods() == h.mods; }

// Варіанти слова в інших увімкнених розкладках.
static std::vector<Engine::Cand> candidates(const std::vector<Key>& keys, int lang) {
    std::vector<Engine::Cand> c;
    for (int dst : {L_UK, L_RU, L_EN})
        if (dst != lang && ours(dst)) if (HKL h = layoutFor(dst)) c.push_back({dst, u16(render(keys, h))});
    return c;
}

static std::wstring lower(std::wstring s) { CharLowerBuffW(&s[0], (DWORD)s.size()); return s; }

// Гаряча клавіша для щойно набраного слова або, якщо його немає, для виділеного тексту.
static void manual(JobKind kind) {
    Target t = target();
    if (isPassword(t.focus) || passwordState() == 1) return;
    HKL cur = current(t); int lang = prim(cur); g_undo.on = false;
    bool ended = g_buf.empty();  // слово вже закінчене пробілом
    std::vector<Key> keys = ended ? g_prev : g_buf;
    Job j; j.t = t; j.hot = true; j.kind = kind; j.cyr = ours(g_lastCyr) ? g_lastCyr : L_UK; j.hkl = cur; j.capsOn = g_caps;
    if (keys.empty() || lang != g_wordLang || !ours(lang)) { reset(true); submit(j); return; }
    std::wstring now = render(keys, cur), out;
    if (now.size() != keys.size()) { reset(true); return; }
    if (kind == J_CONVERT) {
        HKL h = layoutFor(lang == L_EN ? j.cyr : L_EN);
        out = h ? render(keys, h) : L"";
        if (out.empty()) return;
        j.hkl = h; g_wordLang = prim(h); if (g_wordLang != L_EN) g_lastCyr = g_wordLang;
    } else {
        out = wide(Engine::nextCase(u16(now), &j.capsOff));
        for (size_t i = 0; i < keys.size(); i++) if (out[i] != now[i]) { keys[i].shift = isUp(out[i]); keys[i].caps = false; }
        if (render(keys, cur) != out) { reset(true); keys.clear(); }
    }
    g_midSrc = 0; g_noMid = g_manual = true;  // людина вирішила сама: до кінця слова не втручатися
    (ended ? g_prev : g_buf) = keys;
    j.kind = J_TYPE; j.erase = now.size() + ended; j.text = out; j.delim = ended ? VK_SPACE : 0;
    submit(j);
}

// true: клавішу не пропускати далі.
static bool handle(const Ev& e) {
    trackMods(e);
    if (!e.down || isMod(e.vk)) return false;
    if (g_capture) {  // вікно налаштувань чекає на нову гарячу клавішу
        PostMessageW(g_dlg, WM_HOTCAP, e.vk, curMods());
        return true;
    }
    if (g_dlg && GetForegroundWindow() == g_dlg) { reset(false); return false; }  // у своєму вікні нічого не виправляти
    HWND root = GetForegroundWindow();
    if (root != g_window) {
        reset(false); g_window = root;
        g_skipApp = !g_apps.empty() && g_apps.count(lower(processName(root)));
    }
    if (g_skipApp) return false;
    if (isHot(e, g_keys[K_PAUSE])) {
        g_enabled = !g_enabled; reset(false);
        PostMessageW(g_main, WM_REFRESH, 0, 0);
        return true;
    }
    if (isHot(e, g_keys[K_CONVERT])) { manual(J_CONVERT); return true; }  // ці дві працюють і на паузі
    if (isHot(e, g_keys[K_CASE])) { manual(J_CASE); return true; }
    if (!g_enabled) return false;

    if (isHot(e, g_keys[K_UNDO])) {
        if (g_midSrc && !g_buf.empty()) {  // слово ще не закінчене: повернути й не чіпати до кінця
            Target t = target(); HKL src = g_midSrc;
            std::wstring now = render(g_buf, current(t)), was = render(g_buf, src);
            g_noMid = true; g_midSrc = 0; g_wordLang = prim(src);
            remember(was, now);
            submit(Job{t, now.size(), was, 0, src, true});
            return true;
        }
        if (g_undo.on) {
            Last u = g_undo;
            except(u.old);
            reset(false);
            submit(Job{u.t, u.neu.size() + 1, u.old, VK_SPACE, u.src, true});
            return true;
        }
        // Скасовувати нічого: F1 віддаємо програмі, а сполучення (Ctrl+Q) ні, щоб не закрити її випадково.
        if (g_keys[K_UNDO].load().mods) return true;
    }
    bool altgr = g_ralt;
    if ((g_ctrl || g_alt || g_win) && !altgr) {
        if (e.vk != VK_SPACE) reset(true);
        return false;
    }
    if (e.vk == VK_SPACE || e.vk == VK_RETURN || e.vk == VK_TAB) {
        std::vector<Key> keys = g_buf; bool frag = g_frag, keep = g_noMid, byHand = g_manual; HKL midSrc = g_midSrc;
        reset(false);
        if (e.vk == VK_SPACE) { g_prev = keys; g_prevFrag = frag; }
        if (keys.empty()) return false;
        Target t = target();
        HKL cur = current(t); int lang = prim(cur);
        if (lang != g_wordLang) { g_prev.clear(); return false; }  // мову змінили посеред слова
        if (isPassword(t.focus) || passwordState() == 1) return false;
        std::wstring old = render(keys, cur);
        if (byHand) return false;
        if (keep) { except(old); remember(old, L""); return false; }
        if (!ours(lang)) return false;
        auto cand = candidates(keys, lang);
        int best = E_->choose(u16(old), cand, lang, g_lastCyr, false, frag);
        if (best >= 0) {
            HKL h = layoutFor(cand[best].lang); std::wstring neu = wide(cand[best].text);
            if (e.vk == VK_SPACE) { g_undo.on = true; g_undo.t = t; g_undo.old = old; g_undo.neu = neu; g_undo.src = cur; }
            remember(old, neu);
            g_wordLang = cand[best].lang;
            if (g_wordLang != L_EN) g_lastCyr = g_wordLang;
            submit(Job{t, old.size(), neu, e.vk, h});
            return true;
        }
        if (midSrc) remember(render(keys, midSrc), old);
        if (midSrc && e.vk == VK_SPACE) {  // щоб F1 спрацював і для слова, виправленого посередині
            g_undo.on = true; g_undo.t = t; g_undo.old = render(keys, midSrc); g_undo.neu = old; g_undo.src = midSrc;
        }
        // Лише після пробілу: Enter часто надсилає повідомлення, і скасувати вже не вийшло б.
        WStr good;
        if (g_typos && e.vk == VK_SPACE && !frag && E_->fixTypo(u16(old), lang, good)) {
            g_prev.clear();  // натиснуті клавіші вже не відповідають тексту
            g_undo.on = true; g_undo.t = t; g_undo.old = old; g_undo.neu = wide(good); g_undo.src = cur;
            remember(old, wide(good));
            submit(Job{t, old.size(), wide(good), VK_SPACE, cur});
            return true;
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
            if (ours(g_wordLang)) { g_last[slot(g_wordLang)] = cur; if (g_wordLang != L_EN) g_lastCyr = g_wordLang; }
        }
        g_buf.push_back({e.vk, e.scan, g_shift, g_caps, altgr});
        if (g_buf.size() > 60) { reset(true); return false; }
        // Неможливе для цієї мови сполучення: виправити одразу, не чекаючи пробілу.
        int lang = prim(cur);
        if (g_buf.size() >= 4 && !g_frag && !g_noMid && !g_midSrc && lang == g_wordLang && ours(lang) && passwordState() == 0) {
            std::wstring old = render(g_buf, cur);
            auto cand = candidates(g_buf, lang);
            for (size_t i = cand.size(); i--;) if (cand[i].text.size() != g_buf.size()) cand.erase(cand.begin() + i);
            int best = old.size() == g_buf.size() ? E_->choose(u16(old), cand, lang, g_lastCyr, true) : -1;
            if (best >= 0) {
                Target t = target();
                if (isPassword(t.focus)) return false;
                g_midSrc = cur; g_wordLang = cand[best].lang;
                submit(Job{t, old.size() - 1, wide(cand[best].text), 0, layoutFor(g_wordLang)});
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
        if (!m.hwnd && m.message == WM_DONE) { if (g_capsCleared.exchange(false)) g_caps = false; g_busy = false; replay(); }
        else if (!m.hwnd && m.message == WM_WORDS) {
            auto* p = (std::unordered_set<WStr>*)m.wParam;
            E_->words = p[0]; E_->exceptions = p[1]; E_->exceptions.insert(g_session.begin(), g_session.end());
            g_apps.clear(); for (auto& a : p[2]) g_apps.insert(wide(a));
            g_window = 0; delete[] p;
        } else if (!m.hwnd && m.message == WM_TIMER) {
            // Windows може мовчки зняти перехоплення, тому регулярно ставимо його заново.
            // Запобіжник: клавіатура ніколи не притримується довше ніж 2,5 с.
            if (g_busy && GetTickCount() - g_busySince > 2500) { g_busy = false; replay(); }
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

static std::unordered_set<WStr> g_appList;  // те саме, що g_apps, для головного потоку
static std::wstring g_lastApp;              // остання програма, у якій працювали
static bool g_appActive;
static void refresh(bool force = false) {
    static int lang = -1; static bool en, blocked, told, skip; static HWND last;
    HWND root = GetForegroundWindow();
    if (root && root != last) {
        last = root;
        std::wstring p = lower(processName(root)), c = className(root); DWORD pid = 0; GetWindowThreadProcessId(root, &pid);
        g_appActive = g_appList.count(u16(p)) != 0;
        if (pid != GetCurrentProcessId() && c != L"Shell_TrayWnd" && c != L"NotifyIconOverflowWindow" && c != L"TopLevelWindowForOverflowXamlIsland" && c != L"Progman" && c != L"WorkerW" && p != L"?")
            g_lastApp = p;
        bool b = !g_elevated && windowElevated(root);
        if (b != blocked) { blocked = b; force = true; }
        if (b && !told) { told = true; balloon(L"Це вікно запущене від адміністратора, тому виправлення тут не працює. Увімкніть у меню значка «Працювати й у вікнах адміністратора»."); }
    }
    int l = root ? prim(current(target())) : lang;
    if (!l) l = lang > 0 ? lang : L_EN;
    bool sk = root && g_appActive;
    if (!force && l == lang && en == g_enabled && sk == skip) return;
    lang = l; en = g_enabled; skip = sk;
    HICON old = g_nid.hIcon;
    g_nid.hIcon = makeIcon(lang, en && !blocked && !skip);
    g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    lstrcpynW(g_nid.szTip, !en ? L"LayoutFix: пауза" : blocked ? L"LayoutFix: вікно адміністратора, немає доступу" : skip ? L"LayoutFix: вимкнено для цієї програми" : L"LayoutFix: працює", 128);
    if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid)) Shell_NotifyIconW(NIM_ADD, &g_nid);
    if (old) DestroyIcon(old);
}

static WStr norm(int i, const std::wstring& s) {  // 0, 1: слова; 2: назва файлу програми
    if (i < 2) return Engine::core(u16(s));
    size_t a = s.find_first_not_of(L" \t\""), b = s.find_last_not_of(L" \t\"");
    if (a == s.npos) return WStr();
    std::wstring r = lower(s.substr(a, b - a + 1)); size_t sl = r.find_last_of(L"\\/");
    if (sl != r.npos) r = r.substr(sl + 1);
    if (!r.empty() && r.find(L'.') == r.npos) r += L".exe";
    return u16(r);
}
static std::unordered_set<WStr> readWords(int i) {
    const wchar_t* names[3] = {L"words.txt", L"exceptions.txt", L"apps.txt"};
    std::wstring path = g_dir + names[i];
    std::unordered_set<WStr> r;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, 0, OPEN_EXISTING, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return r;
    std::string s(std::min<DWORD>(GetFileSize(f, 0), 4 << 20), 0); DWORD n = 0; ReadFile(f, &s[0], (DWORD)s.size(), &n, 0); CloseHandle(f); s.resize(n);
    std::wstring w(s.size() + 1, 0); w.resize(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], (int)w.size()));
    w += L'\n'; std::wstring line;
    for (wchar_t c : w) {
        if (c == 0xFEFF || c == L'\r' || (i < 2 && (c == L' ' || c == L'\t'))) continue;
        if (c != L'\n') { line += c; continue; }
        if (!line.empty() && line[0] != L'#') r.insert(norm(i, line));
        line.clear();
    }
    r.erase(WStr());
    return r;
}

static std::wstring listFile(int i) { return g_dir + (i == 2 ? L"apps.txt" : i ? L"exceptions.txt" : L"words.txt"); }
static void reloadWords() {  // файли перечитуються самі, щойно їх збережено
    static ULONGLONG seen[3] = {1, 1, 1}; bool ch = false;
    for (int i = 0; i < 3; i++) {
        WIN32_FILE_ATTRIBUTE_DATA a{}; GetFileAttributesExW(listFile(i).c_str(), GetFileExInfoStandard, &a);
        ULONGLONG t = (ULONGLONG)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
        if (t != seen[i]) { seen[i] = t; ch = true; }
    }
    if (!ch) return;
    auto* s = new std::unordered_set<WStr>[3]{readWords(0), readWords(1), readWords(2)};
    g_appList = s[2]; g_appActive = g_appList.count(u16(lower(processName(GetForegroundWindow())))) != 0;
    if (!PostThreadMessageW(g_hookThread, WM_WORDS, (WPARAM)s, 0)) { delete[] s; seen[0] = seen[1] = seen[2] = 1; }
}

static bool writeWords(int i, const std::unordered_set<WStr>& set) {
    std::vector<WStr> v(set.begin(), set.end()); std::sort(v.begin(), v.end());
    std::wstring w = i == 2 ? L"\xFEFF# Програми, де LayoutFix не працює\r\n" : i ? L"\xFEFF# Слова, які не треба виправляти\r\n" : L"\xFEFF# Мої слова\r\n";
    for (auto& x : v) w += wide(x) + L"\r\n";
    std::string u(w.size() * 3 + 1, 0); u.resize(WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &u[0], (int)u.size(), 0, 0));
    std::wstring p = listFile(i), tmp = p + L".tmp"; DWORD n = 0;
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = WriteFile(f, u.data(), (DWORD)u.size(), &n, 0) && n == u.size(); CloseHandle(f);
    ok = ok && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING);
    if (ok) reloadWords();
    return ok;
}
// Додати слово до одного списку (і прибрати з іншого, щоб вони не сперечалися).
static bool addWord(int i, const std::wstring& word) {
    WStr c = norm(i, word);
    if (c.empty()) return false;
    auto a = readWords(i); a.insert(c);
    if (i < 2) { auto b = readWords(!i); if (b.erase(c)) writeWords(!i, b); }
    return writeWords(i, a);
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

enum { C_KEY0 = 201, C_RU = 206, C_TYPO, C_LIST0 = 210, C_EDIT0 = 220, C_ADD0 = 230, C_DEL0 = 240, C_HINT = 250 };
static const wchar_t* DENIED = L"Не вдалося зберегти: немає дозволу на запис у теку програми.";
static void setRussian(bool on) {
    g_russian = on;
    if (!saveSettings()) balloon(DENIED);
    else if (on && !layoutFor(L_RU)) balloon(L"Російську ввімкнено, але такої розкладки немає у Windows. Додайте її: Параметри → Час і мова → Мова та регіон.");
    if (g_dlg) CheckDlgButton(g_dlg, C_RU, on ? BST_CHECKED : BST_UNCHECKED);
}
static void setTypos(bool on) {
    g_typos = on;
    if (!saveSettings()) balloon(DENIED);
    if (g_dlg) CheckDlgButton(g_dlg, C_TYPO, on ? BST_CHECKED : BST_UNCHECKED);
}
#include "settings.h"

static void startUpdate(bool silent);
static std::atomic<bool> g_updating{false}, g_ready{false}, g_installNow{false};
static void menu(HWND h) {
    bool as = runKey() || taskExists();
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, g_enabled ? MF_CHECKED : 0, 1, (L"Увімкнено" + (g_keys[K_PAUSE].load().vk ? L"\t" + hotName(g_keys[K_PAUSE]) : std::wstring())).c_str());
    AppendMenuW(m, g_russian ? MF_CHECKED : 0, 11, L"Російська мова");
    AppendMenuW(m, g_typos ? MF_CHECKED : 0, 14, L"Виправляти одруківки");
    AppendMenuW(m, as ? MF_CHECKED : 0, 2, L"Запускати разом із Windows");
    AppendMenuW(m, g_elevated ? MF_CHECKED | MF_GRAYED : 0, 3, L"Працювати й у вікнах адміністратора");
    AppendMenuW(m, MF_SEPARATOR, 0, 0);
    std::wstring lo, ln; { std::lock_guard<std::mutex> l(g_lastMx); lo = g_lastOld; ln = g_lastNew; }
    auto show = [](std::wstring x) { std::wstring r; for (wchar_t ch : x) { r += ch; if (ch == L'&') r += ch; } return r; };
    if (!lo.empty()) AppendMenuW(m, 0, 8, (L"Більше не виправляти «" + show(lo) + (ln.empty() ? L"»" : L"» → «" + show(ln) + L"»")).c_str());
    AppendMenuW(m, 0, 4, L"Додати своє слово…");
    AppendMenuW(m, 0, 5, L"Додати виняток…");
    std::wstring app = g_lastApp; bool appOff = g_appList.count(u16(app)) != 0;
    if (!app.empty()) AppendMenuW(m, appOff ? MF_CHECKED : 0, 15, (L"Не працювати в «" + show(app) + L"»").c_str());
    AppendMenuW(m, 0, 10, L"Налаштування…");
    AppendMenuW(m, 0, 16, L"Довідка");
    AppendMenuW(m, g_diag ? MF_CHECKED : 0, 6, L"Діагностика (без тексту)");
    AppendMenuW(m, MF_SEPARATOR, 0, 0);
    AppendMenuW(m, g_autoUpdate ? MF_CHECKED : 0, 12, L"Оновлювати автоматично");
    if (g_ready) AppendMenuW(m, 0, 13, L"Встановити оновлення зараз");
    else AppendMenuW(m, g_updating ? MF_GRAYED : 0, 7, L"Перевірити оновлення (версія " LF_VERSION_W L")");
    AppendMenuW(m, 0, 9, L"Вихід");
    POINT p; GetCursorPos(&p); SetForegroundWindow(h);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, 0);
    DestroyMenu(m);
    if (c == 1) { g_enabled = !g_enabled; refresh(); }
    if (c == 2) setAutostart(!as);
    if (c == 3 && (INT_PTR)ShellExecuteW(0, L"runas", g_exe.c_str(), L"/restart", 0, SW_SHOW) > 32) DestroyWindow(h);
    if (c == 4) openSettings(1);
    if (c == 5) openSettings(2);
    if (c == 10) openSettings(0);
    if (c == 11) setRussian(!g_russian);
    if (c == 14) setTypos(!g_typos);
    if (c == 15) {
        auto set = readWords(2); if (appOff) set.erase(u16(app)); else set.insert(u16(app));
        if (!writeWords(2, set)) balloon(DENIED);
        if (g_dlg) fillList(g_dlg, 2);
    }
    if (c == 16) openWelcome();
    if (c == 8) {
        std::wstring t = L"Слово «" + lo + L"» більше не виправлятиметься.";
        balloon(addWord(1, lo) ? t.c_str() : DENIED);
        std::lock_guard<std::mutex> l(g_lastMx); g_lastOld.clear();
    }
    if (c == 6) { g_diag = !g_diag; if (g_diag) balloon(L"Записую у diagnostics.txt лише назви програм і результат перемикання, без тексту."); }
    if (c == 7) startUpdate(false);
    if (c == 12) { g_autoUpdate = !g_autoUpdate; if (!saveSettings()) balloon(DENIED); }
    if (c == 13) g_installNow = true;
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

static ULONGLONG g_nextCheck;  // коли перевіряти самостійно
static std::atomic<bool> g_retry{false};  // не було інтернету: спробувати за годину
#ifdef LF_TEST
static const DWORD IDLE_MS = 3000;
#else
static const DWORD IDLE_MS = 60000;
#endif
static DWORD idleMs() { LASTINPUTINFO i{sizeof i}; return GetLastInputInfo(&i) ? GetTickCount() - i.dwTime : 0; }

// silent: фонове оновлення без запитань. Встановлює, коли хвилину не чіпали клавіатуру й мишу.
static void updateBody(bool silent) {
    auto note = [silent](const wchar_t* t) { if (!silent) ::note(t); };
    // version.txt: "2.2.0 <sha256 файлу LayoutFix2.exe>"
    std::string info, exe;
    if (!httpGet(LF_URL L"/latest/download/version.txt", info, 4096)) { g_retry = true; return note(L"Не вдалося перевірити оновлення. Перевірте інтернет і спробуйте пізніше."); }
    size_t sp = info.find(' ');
    std::string ver = info.substr(0, sp), sum = sp == info.npos ? "" : info.substr(sp + 1, 64);
    int a[3], b[3];
    if (!parseVersion(ver, a) || !parseVersion(LF_VERSION, b) || sum.size() != 64) return note(L"Отримано незрозумілу відповідь про оновлення. Нічого не змінено.");
    if (!std::lexicographical_compare(b, b + 3, a, a + 3)) return note(L"У вас найновіша версія " LF_VERSION_W L".");
    std::wstring wv(ver.begin(), ver.end());
#ifndef LF_TEST
    if (!silent && MessageBoxW(0, (L"Доступна версія " + wv + L" (у вас " LF_VERSION_W L").\n\nЗавантажити й перезапустити програму?").c_str(), APP, MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND | MB_TOPMOST) != IDYES) return;
#endif
    note(L"Завантажую оновлення…");
    if (!httpGet(LF_URL L"/download/v" + wv + L"/LayoutFix2.exe", exe, 100u << 20)) return note(L"Не вдалося завантажити оновлення. Працює попередня версія.");
    if (sha256(exe) != sum || exe.compare(0, 2, "MZ")) return note(L"Завантажений файл пошкоджений. Працює попередня версія.");
    if (silent) {
        g_ready = true;
        while (g_autoUpdate && !g_installNow && (idleMs() < IDLE_MS || g_dlg || g_hello || g_capture)) Sleep(1000);
        g_ready = false;
        if (!g_autoUpdate && !g_installNow) return;
    }
    std::wstring neu = g_exe + L".new", old = g_exe + L".old"; DWORD w = 0;
    HANDLE f = CreateFileW(neu.c_str(), GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, exe.data(), (DWORD)exe.size(), &w, 0) && w == exe.size();
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    // Запущений exe не можна перезаписати, але можна перейменувати.
    if (!ok || !MoveFileExW(g_exe.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(neu.c_str());
        return ::note(L"Є нова версія, але немає дозволу на запис у теку програми. Перенесіть її в іншу теку, наприклад у Документи.");
    }
    STARTUPINFOW si{sizeof si}; PROCESS_INFORMATION pi; std::wstring cmd = L"\"" + g_exe + L"\" /restart /updated" + (g_enabled ? L"" : L" /paused");
    if (!MoveFileExW(neu.c_str(), g_exe.c_str(), 0) || !CreateProcessW(g_exe.c_str(), &cmd[0], 0, 0, 0, 0, 0, g_dir.c_str(), &si, &pi)) {
        MoveFileExW(old.c_str(), g_exe.c_str(), MOVEFILE_REPLACE_EXISTING); DeleteFileW(neu.c_str());
        return note(L"Не вдалося запустити нову версію (можливо, завадив антивірус). Повернуто попередню.");
    }
    // Нова версія чекає, поки ця закриється. Якщо вона одразу впала, повертаємо попередню.
    bool dead = WaitForSingleObject(pi.hProcess, 3000) == WAIT_OBJECT_0;
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
    if (dead) {
        MoveFileExW(g_exe.c_str(), neu.c_str(), MOVEFILE_REPLACE_EXISTING);
        MoveFileExW(old.c_str(), g_exe.c_str(), MOVEFILE_REPLACE_EXISTING); DeleteFileW(neu.c_str());
        return note(L"Нова версія не запустилася. Повернуто попередню.");
    }
    PostMessageW(g_main, WM_BYE, 0, 0);
}
static void startUpdate(bool silent) {
    if (g_updating.exchange(true)) return;
    g_installNow = false;
    std::thread([silent] { updateBody(silent); g_updating = false; }).detach();
}
static void autoUpdate() {  // викликається кожні 2 с
    ULONGLONG now = GetTickCount64();
    if (!g_nextCheck) g_nextCheck = now + 2 * 60 * 1000;  // після запуску дати Windows завантажитися
    if (g_retry.exchange(false)) g_nextCheck = now + 3600 * 1000;
    if (!g_autoUpdate || now < g_nextCheck) return;
    g_nextCheck = now + 24ull * 3600 * 1000;
    startUpdate(true);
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
                autoUpdate();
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

    loadSettings();
    if (wcsstr(args, L"/paused")) g_enabled = false;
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
    if (wcsstr(args, L"/updated")) balloon(L"Оновлено до версії " LF_VERSION_W L". Що нового: меню значка → «Довідка».");
    if (!g_welcomed) {
        g_welcomed = true; saveSettings();
        if (!wcsstr(args, L"/updated")) openWelcome();
    }
    SetTimer(g_main, 1, 250, 0); SetTimer(g_main, 2, 2000, 0);
#ifdef LF_TEST
    if (wcsstr(args, L"/update") && !wcsstr(args, L"/updated")) startUpdate(false);
    if (wcsstr(args, L"/auto")) g_nextCheck = 1;
    if (wcsstr(args, L"/settings")) openSettings(0);
#endif
    MSG m;
    while (GetMessageW(&m, 0, 0, 0) > 0) {
        if ((g_dlg && IsDialogMessageW(g_dlg, &m)) || (g_hello && IsDialogMessageW(g_hello, &m))) continue;
        TranslateMessage(&m); DispatchMessageW(&m);
    }
    PostThreadMessageW(g_hookThread, WM_QUIT, 0, 0); Sleep(50);
    ExitProcess(0);
}
