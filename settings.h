// Вікно налаштувань (усе діє одразу) і вікно довідки, яке відкривається під час першого запуску.
#pragma once
static int g_capBtn;  // яка кнопка чекає на клавішу
static HFONT g_font;
static const wchar_t* HINT = L"Щоб змінити, натисніть кнопку, а потім нову клавішу чи сполучення.";

static void fillList(HWND h, int i) {
    auto set = readWords(i); std::vector<WStr> v(set.begin(), set.end()); std::sort(v.begin(), v.end());
    HWND l = GetDlgItem(h, C_LIST0 + i); SendMessageW(l, LB_RESETCONTENT, 0, 0);
    for (auto& w : v) SendMessageW(l, LB_ADDSTRING, 0, (LPARAM)wide(w).c_str());
    EnableWindow(GetDlgItem(h, C_DEL0 + i), FALSE);
}
static void showKeys(HWND h) {
    for (int i = 0; i < K_COUNT; i++) SetDlgItemTextW(h, C_KEY0 + i, hotName(g_keys[i]).c_str());
}
static void stopCapture(HWND h, const wchar_t* hint) { g_capture = false; g_capBtn = 0; showKeys(h); SetDlgItemTextW(h, C_HINT, hint); }

static void fillApps(HWND box) {  // програми, відкриті зараз
    std::set<std::wstring> names;
    EnumWindows([](HWND w, LPARAM l) -> BOOL {
        DWORD pid = 0; GetWindowThreadProcessId(w, &pid);
        if (IsWindowVisible(w) && GetWindowTextLengthW(w) && pid != GetCurrentProcessId() && !(GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)) {
            std::wstring n = lower(processName(w)); if (n != L"?") ((std::set<std::wstring>*)l)->insert(n);
        }
        return TRUE;
    }, (LPARAM)&names);
    SendMessageW(box, CB_RESETCONTENT, 0, 0);
    for (auto& n : names) SendMessageW(box, CB_ADDSTRING, 0, (LPARAM)n.c_str());
}

static LRESULT CALLBACK setProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_COMMAND: {
            int id = LOWORD(w), code = HIWORD(w);
            if (id == IDOK) {  // Enter у полі додає слово
                HWND f = GetFocus();
                for (int i : {0, 1, 2}) if (f == GetDlgItem(h, C_EDIT0 + i) || GetParent(f) == GetDlgItem(h, C_EDIT0 + i)) SendMessageW(h, WM_COMMAND, C_ADD0 + i, 0);
                return 0;
            }
            if (id == IDCANCEL) { DestroyWindow(h); return 0; }
            if (id >= C_KEY0 && id < C_KEY0 + K_COUNT && code == BN_CLICKED) {
                stopCapture(h, L"Натисніть нову клавішу. Delete: без клавіші, Esc: залишити як є.");
                g_capBtn = id; SetDlgItemTextW(h, id, L"Натисніть…"); g_capture = true;
                return 0;
            }
            if (id == C_RU) {
                setRussian(IsDlgButtonChecked(h, C_RU) == BST_CHECKED);
                return 0;
            }
            if (id == C_TYPO) { setTypos(IsDlgButtonChecked(h, C_TYPO) == BST_CHECKED); return 0; }
            if (id == C_EDIT0 + 2 && code == CBN_DROPDOWN) { fillApps(GetDlgItem(h, id)); return 0; }
            for (int i : {0, 1, 2}) {
                if (id == C_LIST0 + i && code == LBN_SELCHANGE)
                    EnableWindow(GetDlgItem(h, C_DEL0 + i), SendDlgItemMessageW(h, id, LB_GETCURSEL, 0, 0) != LB_ERR);
                if (id == C_ADD0 + i) {
                    wchar_t b[128] = L""; GetDlgItemTextW(h, C_EDIT0 + i, b, 128);
                    if (!norm(i, b).empty()) {
                        if (addWord(i, b)) SetDlgItemTextW(h, C_EDIT0 + i, L""); else MessageBoxW(h, DENIED, APP, MB_ICONWARNING);
                        for (int k : {0, 1, 2}) fillList(h, k);
                    }
                    SetFocus(GetDlgItem(h, C_EDIT0 + i));
                }
                if (id == C_DEL0 + i) {
                    LRESULT s = SendDlgItemMessageW(h, C_LIST0 + i, LB_GETCURSEL, 0, 0); wchar_t b[256] = L"";
                    if (s == LB_ERR || SendDlgItemMessageW(h, C_LIST0 + i, LB_GETTEXTLEN, s, 0) > 250) return 0;
                    SendDlgItemMessageW(h, C_LIST0 + i, LB_GETTEXT, s, (LPARAM)b);
                    auto set = readWords(i); set.erase(norm(i, b));
                    if (!writeWords(i, set)) MessageBoxW(h, DENIED, APP, MB_ICONWARNING);
                    fillList(h, i);
                    SetFocus(GetDlgItem(h, C_EDIT0 + i));
                }
            }
            return 0;
        }
        case WM_HOTCAP: {
            if (!g_capBtn) return 0;
            Hot k{(DWORD)w, (int)l};
            if (k.vk == VK_ESCAPE && !k.mods) { stopCapture(h, HINT); return 0; }
            if ((k.vk == VK_DELETE || k.vk == VK_BACK) && !k.mods) k = Hot{0, 0};
            if (k.vk && !hotAllowed(k)) { SetDlgItemTextW(h, C_HINT, L"Літери й цифри можна лише разом із Ctrl, Alt або Win. Спробуйте ще раз."); return 0; }
            bool busy = false; for (int i = 0; i < K_COUNT; i++) busy |= C_KEY0 + i != g_capBtn && sameHot(k, g_keys[i]);
            if (busy) { SetDlgItemTextW(h, C_HINT, L"Ця клавіша вже зайнята іншою дією. Спробуйте ще раз."); return 0; }
            g_keys[g_capBtn - C_KEY0] = k;
            stopCapture(h, saveSettings() ? L"Збережено." : DENIED);
            return 0;
        }
        case WM_ACTIVATE: if (LOWORD(w) == WA_INACTIVE && g_capture) stopCapture(h, HINT); return 0;
        case WM_CLOSE: DestroyWindow(h); return 0;
        case WM_DESTROY: g_capture = false; g_capBtn = 0; g_dlg = 0; if (g_font) DeleteObject(g_font); g_font = 0; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// focus: 0 - загалом, 1 - поле "мої слова", 2 - поле винятків
static void openSettings(int focus) {
    if (HWND d = g_dlg) {
        ShowWindow(d, SW_RESTORE); SetForegroundWindow(d); if (focus) SetFocus(GetDlgItem(d, C_EDIT0 + focus - 1));
        return;
    }
    HINSTANCE inst = GetModuleHandleW(0);
    static bool reg = false;
    if (!reg) {
        INITCOMMONCONTROLSEX ic{sizeof ic, ICC_STANDARD_CLASSES}; InitCommonControlsEx(&ic);
        WNDCLASSW wc{}; wc.lpfnWndProc = setProc; wc.hInstance = inst; wc.lpszClassName = L"LayoutFixSettings";
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.hCursor = LoadCursorW(0, IDC_ARROW); wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        reg = RegisterClassW(&wc) != 0;
    }
    POINT p; GetCursorPos(&p); MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, L"LayoutFixSettings", L"LayoutFix: налаштування", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                             mi.rcWork.left + 40, mi.rcWork.top + 40, 100, 100, 0, 0, inst, 0);
    if (!h) return;
    int dpi = GetDpiForWindow(h); if (!dpi) dpi = 96;
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    g_font = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD st, int x, int y, int cx, int cy, int id, DWORD ex = 0) {
        HWND c = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(cx), S(cy), h, (HMENU)(INT_PTR)id, inst, 0);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, 0); return c;
    };
    for (int i = 0; i < K_COUNT; i++) {
        int x = 16 + i / 2 * 350, y = 16 + i % 2 * 34;
        add(L"STATIC", KEYS[i].title, SS_CENTERIMAGE, x, y, 180, 26, 0);
        add(L"BUTTON", L"", WS_TABSTOP, x + 184, y, 140, 26, C_KEY0 + i);
    }
    add(L"STATIC", HINT, 0, 16, 86, 674, 18, C_HINT);
    add(L"BUTTON", L"Російська мова (розкладка має бути у Windows)", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 114, 330, 22, C_RU);
    add(L"BUTTON", L"Виправляти одруківки після пробілу", BS_AUTOCHECKBOX | WS_TABSTOP, 366, 114, 324, 22, C_TYPO);
    const wchar_t* head[3] = {L"Мої слова: завжди розпізнавати", L"Винятки: ніколи не виправляти", L"Програми, де не працювати"};
    for (int i : {0, 1, 2}) {
        int x = 16 + i * 230;
        add(L"STATIC", head[i], 0, x, 152, 214, 18, 0);
        if (i < 2) { add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x, 174, 130, 24, C_EDIT0 + i, WS_EX_CLIENTEDGE); SendDlgItemMessageW(h, C_EDIT0 + i, EM_SETLIMITTEXT, 60, 0); }
        else add(L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, x, 174, 130, 260, C_EDIT0 + i);
        add(L"BUTTON", L"Додати", WS_TABSTOP, x + 136, 173, 78, 26, C_ADD0 + i);
        add(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, x, 206, 214, 150, C_LIST0 + i, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"Видалити вибране", WS_TABSTOP, x, 364, 214, 26, C_DEL0 + i);
    }
    add(L"BUTTON", L"Закрити", WS_TABSTOP, 590, 406, 100, 28, IDCANCEL);
    RECT r{0, 0, S(706), S(448)}; AdjustWindowRectExForDpi(&r, GetWindowLongW(h, GWL_STYLE), 0, WS_EX_CONTROLPARENT, dpi);
    int cx = r.right - r.left, cy = r.bottom - r.top; RECT& a = mi.rcWork;
    SetWindowPos(h, 0, (a.left + a.right - cx) / 2, (a.top + a.bottom - cy) / 2, cx, cy, SWP_NOZORDER);
    CheckDlgButton(h, C_RU, g_russian ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, C_TYPO, g_typos ? BST_CHECKED : BST_UNCHECKED);
    showKeys(h); for (int i : {0, 1, 2}) fillList(h, i);
    g_dlg = h;
    ShowWindow(h, SW_SHOW); SetForegroundWindow(h);
    SetFocus(GetDlgItem(h, focus ? C_EDIT0 + focus - 1 : C_KEY0));
}

// ---------------------------------------------------------------- довідка
enum { W_AUTO = 301, W_TYPO, W_RU, W_SET, W_TRY };
static HFONT g_wfont, g_wbold;
static bool runKey(); static bool taskExists(); static void setAutostart(bool on);

static LRESULT CALLBACK helloProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COMMAND) {
        int id = LOWORD(w); bool on = IsDlgButtonChecked(h, id) == BST_CHECKED;
        if (id == W_AUTO) setAutostart(on);
        if (id == W_TYPO) setTypos(on);
        if (id == W_RU) setRussian(on);
        if (id == W_SET) { openSettings(0); DestroyWindow(h); return 0; }
        if (id == IDCANCEL || (id == IDOK && GetFocus() != GetDlgItem(h, W_TRY))) DestroyWindow(h);
        return 0;
    }
    if (m == WM_CTLCOLORSTATIC) { SetBkMode((HDC)w, TRANSPARENT); return (LRESULT)GetSysColorBrush(COLOR_WINDOW); }
    if (m == WM_DESTROY) { g_hello = 0; DeleteObject(g_wfont); DeleteObject(g_wbold); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void openWelcome() {
    if (HWND w = g_hello) { SetForegroundWindow(w); return; }
    HINSTANCE inst = GetModuleHandleW(0); static bool reg = false;
    if (!reg) {
        INITCOMMONCONTROLSEX ic{sizeof ic, ICC_STANDARD_CLASSES}; InitCommonControlsEx(&ic);
        WNDCLASSW wc{}; wc.lpfnWndProc = helloProc; wc.hInstance = inst; wc.lpszClassName = L"LayoutFixWelcome";
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); wc.hCursor = LoadCursorW(0, IDC_ARROW); wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
        reg = RegisterClassW(&wc) != 0;
    }
    POINT p; GetCursorPos(&p); MONITORINFO mi{sizeof mi}; GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi);
    HWND h = CreateWindowExW(WS_EX_CONTROLPARENT, L"LayoutFixWelcome", L"LayoutFix " LF_VERSION_W, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                             mi.rcWork.left + 40, mi.rcWork.top + 40, 100, 100, 0, 0, inst, 0);
    if (!h) return;
    int dpi = GetDpiForWindow(h); if (!dpi) dpi = 96;
    auto S = [dpi](int v) { return MulDiv(v, dpi, 96); };
    auto font = [&](int px, int weight) { return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI"); };
    g_wfont = font(13, FW_NORMAL); g_wbold = font(18, FW_SEMIBOLD);
    auto add = [&](const wchar_t* cls, const std::wstring& text, DWORD st, int x, int y, int cx, int cy, int id, DWORD ex = 0, bool bold = false) {
        HWND c = CreateWindowExW(ex, cls, text.c_str(), WS_CHILD | WS_VISIBLE | st, S(x), S(y), S(cx), S(cy), h, (HMENU)(INT_PTR)id, inst, 0);
        SendMessageW(c, WM_SETFONT, (WPARAM)(bold ? g_wbold : g_wfont), 0); return c;
    };
    int y = 20;
    add(L"STATIC", L"Текст не в тій розкладці виправляється сам", 0, 24, y, 472, 28, 0, 0, true); y += 36;
    add(L"STATIC", L"Спробуйте: наберіть тут ghbdsn і натисніть пробіл.", 0, 24, y, 472, 20, 0); y += 24;
    add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, 24, y, 472, 28, W_TRY, WS_EX_CLIENTEDGE); y += 44;
    const wchar_t* what[K_COUNT] = {L"скасувати останнє виправлення", L"пауза і продовження роботи",
                                    L"змінити розкладку останнього слова або виділеного тексту", L"змінити регістр: пРИВІТ → Привіт"};
    for (int i = 0; i < K_COUNT; i++) if (g_keys[i].load().vk) {
        add(L"STATIC", hotName(g_keys[i]), 0, 24, y, 96, 20, 0); add(L"STATIC", what[i], 0, 124, y, 372, 20, 0); y += 24;
    }
    y += 8;
    add(L"STATIC", L"Решта в меню: клацніть правою кнопкою прапорець біля годинника. Перед введенням пароля краще ввімкнути паузу.", 0, 24, y, 472, 40, 0); y += 50;
    add(L"BUTTON", L"Запускати разом із Windows", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 472, 22, W_AUTO); y += 26;
    add(L"BUTTON", L"Виправляти одруківки", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 472, 22, W_TYPO); y += 26;
    add(L"BUTTON", L"Російська мова", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, 472, 22, W_RU); y += 40;
    add(L"BUTTON", L"Налаштування…", WS_TABSTOP, 24, y, 130, 30, W_SET); add(L"BUTTON", L"Готово", BS_DEFPUSHBUTTON | WS_TABSTOP, 396, y, 100, 30, IDCANCEL); y += 48;
    CheckDlgButton(h, W_AUTO, runKey() || taskExists() ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(h, W_TYPO, g_typos ? BST_CHECKED : BST_UNCHECKED); CheckDlgButton(h, W_RU, g_russian ? BST_CHECKED : BST_UNCHECKED);
    RECT r{0, 0, S(520), S(y)}; AdjustWindowRectExForDpi(&r, GetWindowLongW(h, GWL_STYLE), 0, WS_EX_CONTROLPARENT, dpi);
    int cx = r.right - r.left, cy = r.bottom - r.top; RECT& a = mi.rcWork;
    SetWindowPos(h, 0, (a.left + a.right - cx) / 2, (a.top + a.bottom - cy) / 2, cx, cy, SWP_NOZORDER);
    g_hello = h; ShowWindow(h, SW_SHOW); SetForegroundWindow(h); SetFocus(GetDlgItem(h, W_TRY));
}
