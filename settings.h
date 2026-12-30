// Вікно налаштувань: гарячі клавіші, російська мова, списки слів. Усе діє одразу.
#pragma once
static int g_capBtn;  // яка кнопка чекає на клавішу
static HFONT g_font;
static const wchar_t* HINT = L"Щоб змінити, натисніть кнопку, а потім нову клавішу чи сполучення.";

static void fillList(HWND h, int i) {
    auto set = readWords(listFile(i)); std::vector<WStr> v(set.begin(), set.end()); std::sort(v.begin(), v.end());
    HWND l = GetDlgItem(h, C_LIST0 + i); SendMessageW(l, LB_RESETCONTENT, 0, 0);
    for (auto& w : v) SendMessageW(l, LB_ADDSTRING, 0, (LPARAM)wide(w).c_str());
    EnableWindow(GetDlgItem(h, C_DEL0 + i), FALSE);
}
static void showKeys(HWND h) {
    SetDlgItemTextW(h, C_UNDO, hotName(g_undoKey).c_str()); SetDlgItemTextW(h, C_PAUSE, hotName(g_pauseKey).c_str());
}
static void stopCapture(HWND h, const wchar_t* hint) { g_capture = false; g_capBtn = 0; showKeys(h); SetDlgItemTextW(h, C_HINT, hint); }

static LRESULT CALLBACK setProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    const wchar_t* DENIED = L"Не вдалося зберегти: немає дозволу на запис у теку програми.";
    switch (m) {
        case WM_COMMAND: {
            int id = LOWORD(w), code = HIWORD(w);
            if (id == IDOK) {  // Enter у полі додає слово
                HWND f = GetFocus();
                for (int i : {0, 1}) if (f == GetDlgItem(h, C_EDIT0 + i)) SendMessageW(h, WM_COMMAND, C_ADD0 + i, 0);
                return 0;
            }
            if (id == IDCANCEL) { DestroyWindow(h); return 0; }
            if ((id == C_UNDO || id == C_PAUSE) && code == BN_CLICKED) {
                stopCapture(h, L"Натисніть нову клавішу. Delete: без клавіші, Esc: залишити як є.");
                g_capBtn = id; SetDlgItemTextW(h, id, L"Натисніть…"); g_capture = true;
                return 0;
            }
            if (id == C_RU) {
                setRussian(IsDlgButtonChecked(h, C_RU) == BST_CHECKED);
                return 0;
            }
            for (int i : {0, 1}) {
                if (id == C_LIST0 + i && code == LBN_SELCHANGE)
                    EnableWindow(GetDlgItem(h, C_DEL0 + i), SendDlgItemMessageW(h, id, LB_GETCURSEL, 0, 0) != LB_ERR);
                if (id == C_ADD0 + i) {
                    wchar_t b[128] = L""; GetDlgItemTextW(h, C_EDIT0 + i, b, 128);
                    if (!Engine::core(u16(b)).empty()) {
                        if (addWord(i, b)) SetDlgItemTextW(h, C_EDIT0 + i, L""); else MessageBoxW(h, DENIED, APP, MB_ICONWARNING);
                        fillList(h, 0); fillList(h, 1);
                    }
                    SetFocus(GetDlgItem(h, C_EDIT0 + i));
                }
                if (id == C_DEL0 + i) {
                    LRESULT s = SendDlgItemMessageW(h, C_LIST0 + i, LB_GETCURSEL, 0, 0); wchar_t b[256] = L"";
                    if (s == LB_ERR || SendDlgItemMessageW(h, C_LIST0 + i, LB_GETTEXTLEN, s, 0) > 250) return 0;
                    SendDlgItemMessageW(h, C_LIST0 + i, LB_GETTEXT, s, (LPARAM)b);
                    auto set = readWords(listFile(i)); set.erase(Engine::core(u16(b)));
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
            auto &me = g_capBtn == C_UNDO ? g_undoKey : g_pauseKey, &other = g_capBtn == C_UNDO ? g_pauseKey : g_undoKey;
            Hot o = other;
            if (k.vk && !hotAllowed(k)) { SetDlgItemTextW(h, C_HINT, L"Літери й цифри можна лише разом із Ctrl, Alt або Win. Спробуйте ще раз."); return 0; }
            if (k.vk && o.vk == k.vk && o.mods == k.mods) { SetDlgItemTextW(h, C_HINT, L"Ця клавіша вже зайнята іншою дією. Спробуйте ще раз."); return 0; }
            me = k;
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
    add(L"STATIC", L"Скасувати останнє виправлення", SS_CENTERIMAGE, 16, 16, 230, 26, 0);
    add(L"BUTTON", L"", WS_TABSTOP, 256, 16, 200, 26, C_UNDO);
    add(L"STATIC", L"Пауза / продовжити", SS_CENTERIMAGE, 16, 48, 230, 26, 0);
    add(L"BUTTON", L"", WS_TABSTOP, 256, 48, 200, 26, C_PAUSE);
    add(L"STATIC", HINT, 0, 16, 82, 440, 32, C_HINT);
    add(L"BUTTON", L"Російська мова (розкладка має бути додана у Windows)", BS_AUTOCHECKBOX | WS_TABSTOP, 16, 118, 440, 22, C_RU);
    const wchar_t* head[2] = {L"Мої слова: завжди розпізнавати", L"Винятки: ніколи не виправляти"};
    for (int i : {0, 1}) {
        int x = 16 + i * 228;
        add(L"STATIC", head[i], 0, x, 154, 212, 18, 0);
        add(L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x, 176, 128, 24, C_EDIT0 + i, WS_EX_CLIENTEDGE);
        SendDlgItemMessageW(h, C_EDIT0 + i, EM_SETLIMITTEXT, 60, 0);
        add(L"BUTTON", L"Додати", WS_TABSTOP, x + 134, 175, 78, 26, C_ADD0 + i);
        add(L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, x, 208, 212, 150, C_LIST0 + i, WS_EX_CLIENTEDGE);
        add(L"BUTTON", L"Видалити вибране", WS_TABSTOP, x, 366, 212, 26, C_DEL0 + i);
    }
    add(L"BUTTON", L"Закрити", WS_TABSTOP, 356, 406, 100, 28, IDCANCEL);
    RECT r{0, 0, S(472), S(448)}; AdjustWindowRectExForDpi(&r, GetWindowLongW(h, GWL_STYLE), 0, WS_EX_CONTROLPARENT, dpi);
    int cx = r.right - r.left, cy = r.bottom - r.top; RECT& a = mi.rcWork;
    SetWindowPos(h, 0, (a.left + a.right - cx) / 2, (a.top + a.bottom - cy) / 2, cx, cy, SWP_NOZORDER);
    CheckDlgButton(h, C_RU, g_russian ? BST_CHECKED : BST_UNCHECKED);
    showKeys(h); fillList(h, 0); fillList(h, 1);
    g_dlg = h;
    ShowWindow(h, SW_SHOW); SetForegroundWindow(h);
    SetFocus(GetDlgItem(h, focus ? C_EDIT0 + focus - 1 : C_UNDO));
}
