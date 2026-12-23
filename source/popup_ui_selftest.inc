// Uses the actual dialog resources, procedures, INI APIs and layered window.
// Only modality, visible overlay show, and the tray icon are suppressed.
namespace {
enum class Exercise { CancelEnglish, SaveChinese, ReopenSameApp, ReopenChinese, RestoreAndSave, Unwritable };
Exercise nextExercise{};
HWND form{}, toast{};
INT_PTR dismissed{};
bool toastShown{};
bool popupTookForeground{};
std::vector<TestCase> results;
std::wstring iniPath;

void ObserveFixtureFocus() {
    if (WindowPid(GetForegroundWindow()) == GetCurrentProcessId()) popupTookForeground = true;
}

void Check(const char* name, bool passes) {
    ObserveFixtureFocus();
    results.push_back({name, passes, 0});
}
std::wstring ControlText(HWND window, int id = 0) {
    wchar_t text[256]{};
    GetWindowTextW(id ? GetDlgItem(window, id) : window, text, _countof(text));
    return text;
}
void Press(HWND dialog, int id) {
    SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED),
        reinterpret_cast<LPARAM>(GetDlgItem(dialog, id)));
}
void Pump(DWORD milliseconds) {
    const auto start = GetTickCount64();
    do {
        ObserveFixtureFocus();
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(3);
    } while (GetTickCount64() - start < milliseconds);
}
bool LayoutFits(HWND window, int field) {
    const HWND control = GetDlgItem(window, field);
    HDC dc = GetDC(control);
    if (!dc) return false;
    const auto previous = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0)));
    RECT client{}, needed{};
    GetClientRect(control, &client);
    needed.right = client.right;
    const auto text = ControlText(window, field);
    DrawTextW(dc, text.c_str(), -1, &needed, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    if (previous) SelectObject(dc, previous);
    ReleaseDC(control, dc);
    return needed.right <= client.right && needed.bottom <= client.bottom;
}

BOOL WINAPI TestEndDialog(HWND window, INT_PTR result) {
    if (window != form) return FALSE;
    dismissed = result;
    return TRUE;
}
BOOL WINAPI TestShowWindow(HWND window, int command) {
    if (command == SW_SHOWNOACTIVATE) { toast = window; toastShown = true; return TRUE; }
    if (window == toast && command == SW_HIDE) toastShown = false;
    return ShowWindow(window, command);
}
INT_PTR WINAPI TestDialogBox(HINSTANCE instance, LPCWSTR name, HWND owner, DLGPROC callback, LPARAM param) {
    // A hidden modeless dialog can activate when Windows assigns its first edit control
    // focus. Keep only this test host non-activating, just like its hidden owner.
    static DLGPROC dialogProc;
    dialogProc = callback;
    form = CreateDialogParamW(instance, name, owner, [](HWND dialog, UINT message, WPARAM w, LPARAM l) -> INT_PTR {
        if (message == WM_INITDIALOG)
            SetWindowLongPtrW(dialog, GWL_EXSTYLE, GetWindowLongPtrW(dialog, GWL_EXSTYLE) | WS_EX_NOACTIVATE);
        return dialogProc(dialog, message, w, l);
    }, param);
    if (!form) { Check("native_dialog_resource_can_be_opened", false); return IDCANCEL; }
    Check("native_dialog_remains_hidden_during_test", !IsWindowVisible(form));
    dismissed = 0;
    if (nextExercise == Exercise::CancelEnglish) {
        Check("first_run_dialog_and_buttons_are_english",
            ControlText(form) == L"Popup Settings" && ControlText(form, IDC_POPUP_GAP_LABEL) == L"Bottom Gap (0–300 px)" &&
            ControlText(form, IDC_POPUP_DURATION_LABEL) == L"Popup Duration (0.5–5.0 s)" &&
            ControlText(form, IDC_POPUP_PREVIEW) == L"Preview" && ControlText(form, IDC_POPUP_RESTORE) == L"Restore Defaults" &&
            ControlText(form, IDOK) == L"OK" && ControlText(form, IDCANCEL) == L"Cancel" && LayoutFits(form, IDC_POPUP_GAP_HELP));
        Check("native_dialog_shows_legacy_defaults", ControlText(form, IDC_POPUP_GAP) == L"32" &&
            ControlText(form, IDC_POPUP_DURATION) == L"1.3");
        SetDlgItemTextW(form, IDC_POPUP_DURATION, L"5.1");
        Press(form, IDOK);
        Check("wrong_duration_shows_english_error_without_committing", !dismissed &&
            ControlText(form, IDC_POPUP_STATUS) == EnglishPopupLabels.invalidDuration &&
            LoadPopupSettings(iniPath) == PopupSettings{});
        SetDlgItemTextW(form, IDC_POPUP_GAP, L"0");
        SetDlgItemTextW(form, IDC_POPUP_DURATION, L"0.6");
        SendDlgItemMessageW(form, IDC_POPUP_DURATION, WM_KEYDOWN, VK_DOWN, 0);
        Check("native_duration_arrow_changes_by_one_tenth",
            ControlText(form, IDC_POPUP_DURATION) == L"0.5");
        SetDlgItemTextW(form, IDC_POPUP_DURATION, L"0.5");
        Press(form, IDC_POPUP_PREVIEW);
        MONITORINFO monitor{sizeof(monitor)};
        RECT overlay{};
        const bool positioned = toastShown && GetWindowRect(toast, &overlay) &&
            GetMonitorInfoW(MonitorFromWindow(form, MONITOR_DEFAULTTONEAREST), &monitor) &&
            overlay.bottom == monitor.rcWork.bottom && overlay.top >= monitor.rcWork.top;
        Check("real_layered_preview_aligns_zero_gap_with_work_area", positioned);
        SendMessageW(owner, WM_CLIPBOARDUPDATE, 0, 0);
        Pump(300);
        Check("half_second_preview_survives_early_timer_and_clipboard_update", toastShown && !IsWindowVisible(toast));
        Pump(330);
        Check("half_second_preview_expires_via_real_timer", !toastShown);
        Press(form, IDCANCEL);
        Check("cancel_and_preview_do_not_save_settings", dismissed == IDCANCEL &&
            GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES);
    } else if (nextExercise == Exercise::SaveChinese) {
        Check("chinese_dialog_labels_and_buttons_are_localized", ControlText(form) == L"提示设置" &&
            ControlText(form, IDC_POPUP_GAP_LABEL) == L"底边距离（0–300 像素）" &&
            ControlText(form, IDC_POPUP_DURATION_LABEL) == L"弹窗时长（0.5–5.0 秒）" &&
            ControlText(form, IDC_POPUP_PREVIEW) == L"预览" && ControlText(form, IDC_POPUP_RESTORE) == L"恢复默认" &&
            ControlText(form, IDOK) == L"确定" && ControlText(form, IDCANCEL) == L"取消" && LayoutFits(form, IDC_POPUP_GAP_HELP));
        SetDlgItemTextW(form, IDC_POPUP_GAP, L"301");
        Press(form, IDC_POPUP_PREVIEW);
        Check("invalid_gap_shows_chinese_error", !dismissed && ControlText(form, IDC_POPUP_STATUS) ==
            ChinesePopupLabels.invalidGap && !toastShown);
        Press(form, IDC_POPUP_RESTORE);
        Check("restore_defaults_updates_fields_without_closing", !dismissed &&
            ControlText(form, IDC_POPUP_GAP) == L"32" && ControlText(form, IDC_POPUP_DURATION) == L"1.3");
        SetDlgItemTextW(form, IDC_POPUP_GAP, L"76");
        SendDlgItemMessageW(form, IDC_POPUP_GAP, WM_KEYDOWN, VK_UP, 0);
        Check("native_distance_arrow_changes_by_one_pixel", ControlText(form, IDC_POPUP_GAP) == L"77");
        SetDlgItemTextW(form, IDC_POPUP_GAP, L"77");
        SetDlgItemTextW(form, IDC_POPUP_DURATION, L"5");
        Press(form, IDC_POPUP_PREVIEW);
        Pump(4350);
        Check("five_second_preview_remains_visible_until_near_expiry", toastShown);
        Pump(850);
        Check("five_second_preview_expires_via_real_timer", !toastShown);
        Press(form, IDOK);
        Check("ok_saves_both_fields_and_keeps_chinese_language", dismissed == IDOK &&
            LoadPopupSettings(iniPath) == PopupSettings{77, 50} && LoadLanguage(iniPath) == Language::Chinese);
    } else if (nextExercise == Exercise::ReopenSameApp || nextExercise == Exercise::ReopenChinese) {
        Check(nextExercise == Exercise::ReopenSameApp ? "saved_settings_apply_to_the_current_app" :
            "reopening_a_new_app_loads_saved_popup_settings", ControlText(form) == L"提示设置" &&
            ControlText(form, IDC_POPUP_GAP) == L"77" && ControlText(form, IDC_POPUP_DURATION) == L"5.0");
        Press(form, IDC_POPUP_RESTORE);
        Press(form, IDCANCEL);
        Check("cancel_after_restore_keeps_last_saved_settings", dismissed == IDCANCEL &&
            LoadPopupSettings(iniPath) == PopupSettings{77, 50});
    } else if (nextExercise == Exercise::RestoreAndSave) {
        Press(form, IDC_POPUP_RESTORE);
        Press(form, IDOK);
        Check("restore_and_ok_saves_original_settings", dismissed == IDOK &&
            LoadPopupSettings(iniPath) == PopupSettings{} && LoadLanguage(iniPath) == Language::Chinese);
    } else {
        Press(form, IDOK);
        Check("unwritable_settings_show_error_without_dismissing", !dismissed &&
            ControlText(form, IDC_POPUP_STATUS) == EnglishPopupLabels.saveError);
        Press(form, IDCANCEL);
    }
    DestroyWindow(form);
    form = nullptr;
    return dismissed ? dismissed : IDCANCEL;
}

BOOL WINAPI TestPopupTray(DWORD, PNOTIFYICONDATAW) { return TRUE; }

int RunPopupUiTests(const wchar_t* reportPath) {
    const auto clipboard = GetClipboardSequenceNumber();
    iniPath = ExecutablePath() + L".fixture-" + std::to_wstring(GetCurrentProcessId()) + L".ini";
    WNDCLASSEXW testClass{sizeof(testClass)};
    testClass.lpfnWndProc = MainWindowProc;
    testClass.hInstance = appInstance;
    testClass.lpszClassName = L"CopyConfirm.HiddenPopupTest";
    const bool registered = RegisterClassExW(&testClass) != 0;
    Check("popup_test_window_class_registered", registered);
    AppServices services;
    services.notifyIcon = TestPopupTray;
    services.showWindow = TestShowWindow;
    services.popupDialog = {TestDialogBox, TestEndDialog};
    auto testApp = [&](Exercise stage, const std::wstring& path, bool setupToast) {
        nextExercise = stage;
        App app(path, StartupRunKey, services);
        const HWND window = CreateWindowExW(WS_EX_NOACTIVATE, testClass.lpszClassName, L"",
            WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, appInstance, &app);
        if (!window) { Check("hidden_app_window_can_be_opened", false); return; }
        const bool initialized = !setupToast || app.Initialize(window);
        Check("hidden_app_window_can_be_opened", initialized && !IsWindowVisible(window));
        if (initialized) SendMessageW(window, WM_COMMAND, PopupSettingsCommand, 0);
        if (initialized && stage == Exercise::SaveChinese) {
            nextExercise = Exercise::ReopenSameApp;
            SendMessageW(window, WM_COMMAND, PopupSettingsCommand, 0);
        }
        DestroyWindow(window);
        MSG message{};
        PeekMessageW(&message, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
    };
    testApp(Exercise::CancelEnglish, iniPath, true);
    Check("chinese_preview_fixture_uses_a_custom_scheme",
        SaveLanguage(iniPath, Language::Chinese) && SaveColorScheme(iniPath, 3));
    testApp(Exercise::SaveChinese, iniPath, true);
    testApp(Exercise::ReopenChinese, iniPath, false);
    testApp(Exercise::RestoreAndSave, iniPath, false);
    Check("popup_defaults_preserve_selected_color_scheme", LoadColorScheme(iniPath) == 3);
    testApp(Exercise::Unwritable, iniPath + L"\\cannot-create.ini", false);
    DeleteFileW(iniPath.c_str());
    if (registered) UnregisterClassW(testClass.lpszClassName, appInstance);
    ObserveFixtureFocus();
    Check("hidden_popup_fixture_did_not_take_foreground_focus", !popupTookForeground);
    return FinishTests(reportPath, results, false, 0, clipboard == GetClipboardSequenceNumber(),
        "native_dialog_and_layered_popup_hidden_without_clipboard_writes");
}
}
