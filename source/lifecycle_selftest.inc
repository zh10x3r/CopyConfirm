namespace {
struct LifecycleFixture {
    Snapshot snapshot;
    unsigned additions{}, versions{}, focusReturns{}, menus{}, shown{};
    unsigned readsToChange{};
    bool shellReady{}, menuAnchored{};
    int dialogAnswer{IDNO};
    std::wstring dialogText, startupText;
};
LifecycleFixture* lifecycle{};

BOOL WINAPI TestLifecycleTray(DWORD command, PNOTIFYICONDATAW icon) {
    if (!icon || !icon->hWnd || icon->uID != 1) return FALSE;
    if (command == NIM_ADD) {
        ++lifecycle->additions;
        return lifecycle->shellReady;
    }
    if (command == NIM_SETVERSION && icon->uVersion == NOTIFYICON_VERSION_4) ++lifecycle->versions;
    if (command == NIM_SETFOCUS) ++lifecycle->focusReturns;
    return lifecycle->shellReady;
}

HRESULT WINAPI TestIconRect(const NOTIFYICONIDENTIFIER* icon, RECT* bounds) {
    if (!icon || !icon->hWnd || icon->uID != 1) return E_INVALIDARG;
    *bounds = {-425, 812, -395, 842};
    return S_OK;
}

BOOL WINAPI TestCancelTrayMenu(HMENU, UINT flags, int x, int y, HWND, LPTPMPARAMS placement) {
    ++lifecycle->menus;
    lifecycle->menuAnchored = x == -410 && y == 827 && (flags & TPM_RETURNCMD) &&
        placement && placement->rcExclude.left == -425 && placement->rcExclude.bottom == 842;
    // The native menu's return value after Escape.
    return FALSE;
}

BOOL WINAPI TestTrayNoActivate(HWND) { return TRUE; }

BOOL WINAPI TestLifecycleShowWindow(HWND window, int command) {
    if (command == SW_SHOWNOACTIVATE) {
        ++lifecycle->shown;
        return TRUE;
    }
    return ShowWindow(window, command);
}

int WINAPI TestLifecycleMessageBox(HWND, LPCWSTR message, LPCWSTR, UINT) {
    lifecycle->dialogText = message;
    return lifecycle->dialogAnswer;
}

HRESULT TestStartupNotificationFailure(const wchar_t* message) {
    lifecycle->startupText = message;
    return E_FAIL;
}

int RunLifecycleTests(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    bool tookForeground = false;
    const auto check = [&](const char* name, bool passed) {
        if (WindowPid(GetForegroundWindow()) == GetCurrentProcessId()) tookForeground = true;
        tests.push_back({name, passed, 0});
    };
    const DWORD clipboard = GetClipboardSequenceNumber();
    const auto ini = ExecutablePath() + L".lifecycle-" + std::to_wstring(GetCurrentProcessId()) + L".ini";
    const auto diagnostics = ini + L".diagnostics.log";
    const PopupSettings preferences{77, 37};
    check("legacy_ini_created_with_chinese_and_popup_preferences",
        SaveLanguage(ini, Language::Chinese) && SavePopupSettings(ini, preferences));
    check("legacy_ini_without_mode_defaults_to_metadata_and_preserves_other_preferences",
        LoadConfirmationMode(ini) == ConfirmationMode::Metadata && LoadLanguage(ini) == Language::Chinese &&
        LoadPopupSettings(ini) == preferences);

    LifecycleFixture fixture;
    lifecycle = &fixture;
    AppServices services;
    services.notifyIcon = TestLifecycleTray;
    services.iconRect = TestIconRect;
    services.trackMenu = TestCancelTrayMenu;
    services.activate = TestTrayNoActivate;
    services.showWindow = TestLifecycleShowWindow;
    services.messageBox = TestLifecycleMessageBox;
    services.startupNotification = TestStartupNotificationFailure;
    services.snapshot = [] {
        if (lifecycle->readsToChange && --lifecycle->readsToChange == 0)
            ++lifecycle->snapshot.sequence;
        return lifecycle->snapshot;
    };
    App app(ini, StartupRunKey, services);
    WNDCLASSW windowClass{};
    windowClass.hInstance = appInstance;
    windowClass.lpfnWndProc = MainWindowProc;
    windowClass.lpszClassName = L"CopyConfirm.HiddenLifecycleTest";
    const bool registered = RegisterClassW(&windowClass) != 0;
    HWND window = registered ? CreateWindowExW(WS_EX_NOACTIVATE, windowClass.lpszClassName, L"",
        WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, appInstance, &app) : nullptr;
    const bool initialized = window && app.Initialize(window);
    check("hidden_app_can_start_when_initial_tray_registration_fails",
        initialized && !IsWindowVisible(window) && fixture.additions == 1 && !fixture.versions);
    if (initialized) {
        auto send = [&](UINT message, WPARAM wParam = 0, LPARAM lParam = 0) {
            return SendMessageW(window, message, wParam, lParam);
        };
        fixture.shellReady = true;
        send(WM_TIMER, TrayRetryTimer);
        check("tray_icon_is_registered_when_explorer_becomes_ready", fixture.additions == 2 && fixture.versions == 1);
        const auto taskbar = RegisterWindowMessageW(L"TaskbarCreated");
        fixture.shellReady = false;
        send(taskbar);
        for (int i = 0; i < 9; ++i) send(WM_TIMER, TrayRetryTimer);
        check("tray_retries_stop_after_five_attempts", fixture.additions == 8 && fixture.versions == 1);
        fixture.shellReady = true;
        send(taskbar);
        check("taskbar_created_restores_icon_and_version_after_explorer_restart",
            taskbar && fixture.additions == 9 && fixture.versions == 2);
        send(TrayMessage, 0, MAKELPARAM(NIN_KEYSELECT, 1));
        check("keyboard_menu_uses_tray_icon_bounds", fixture.menus == 1 && fixture.menuAnchored);
        check("escape_result_returns_focus_to_the_tray_using_nim_setfocus", fixture.focusReturns == 1);

        app.ShowStartupNotification();
        char trace[192]{};
        DWORD bytes{};
        {
            Handle file(CreateFileW(diagnostics.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (file) ReadFile(file.Get(), trace, sizeof(trace) - 1, &bytes, nullptr);
        }
        const std::string log(trace, bytes);
        constexpr char prefix[] = "startup_notification_failed error=0x80004005 elapsed_ms=";
        const auto end = log.find('\n');
        check("startup_notification_failure_records_localized_attempt_and_diagnostics_only",
            fixture.startupText == Text(Language::Chinese).startupNotice && log.starts_with(prefix) &&
            end == log.size() - 1 && end > sizeof(prefix) - 1 &&
            log.find_first_not_of("0123456789", sizeof(prefix) - 1) == end);

        const auto origin = IdentifyWindow(window);
        fixture.snapshot = {10, origin.pid, origin, true, true};
        auto copy = [&](DWORD baseline, Tick time = GetTickCount64()) {
            const auto id = latestAttempt.fetch_add(1) + 1;
            send(CopyMessage, 0, reinterpret_cast<LPARAM>(new CopyEvent{id, time, baseline, origin.pid, origin.handle}));
        };
        copy(9);
        send(WM_CLIPBOARDUPDATE);
        check("startup_notification_failure_does_not_prevent_single_confirmation_on_first_snapshot",
            fixture.shown == 1);
        copy(10);
        const auto cut = latestAttempt.fetch_add(1) + 1;
        fixture.snapshot.sequence = 11;
        send(WM_CLIPBOARDUPDATE);
        send(CutMessage, static_cast<WPARAM>(cut));
        check("failed_copy_then_cut_does_not_show_a_popup_even_when_update_arrives_first", fixture.shown == 1);

        copy(11);
        const HWND other = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP,
            -1600, 0, 10, 10, nullptr, nullptr, appInstance, nullptr);
        if (other) {
            send(ForegroundMessage, reinterpret_cast<WPARAM>(other), GetTickCount());
            send(ForegroundMessage, reinterpret_cast<WPARAM>(window), GetTickCount());
        }
        fixture.snapshot.sequence = 12;
        send(WM_CLIPBOARDUPDATE);
        check("different_window_of_same_process_invalidates_attempt_even_after_switch_back",
            other && WindowPid(other) == origin.pid && fixture.shown == 1);
        if (other) DestroyWindow(other);

        // Allow a new attempt to start after the foreground events' tick.
        Sleep(25);
        copy(12);
        send(WM_COMMAND, PauseCommand);
        fixture.snapshot.sequence = 13;
        send(WM_CLIPBOARDUPDATE);
        send(WM_COMMAND, PauseCommand);
        send(WM_CLIPBOARDUPDATE);
        check("pausing_and_resuming_discards_pending_confirmation", fixture.shown == 1);

        copy(13);
        send(WM_POWERBROADCAST, PBT_APMSUSPEND);
        fixture.snapshot.sequence = 14;
        send(WM_CLIPBOARDUPDATE);
        send(WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC);
        send(WM_CLIPBOARDUPDATE);
        copy(14);
        fixture.snapshot.sequence = 15;
        send(WM_CLIPBOARDUPDATE);
        check("suspend_discards_old_attempt_and_resume_accepts_a_new_one", fixture.shown == 2);
        fixture.snapshot.sequence = 16;
        fixture.readsToChange = 2;
        copy(15);
        check("app_rechecks_clipboard_after_painting_before_showing", fixture.shown == 2);
        send(WM_CLIPBOARDUPDATE);
        check("app_can_confirm_a_new_sequence_after_discarding_a_stale_pending_popup", fixture.shown == 3);

        send(WM_COMMAND, FirstSchemeCommand + 2);
        check("scheme_selection_changes_only_appearance_and_does_not_claim_a_copy",
            app.CurrentScheme() == 2 && LoadColorScheme(ini) == 2 && fixture.shown == 3 &&
            LoadPopupSettings(ini) == preferences && LoadLanguage(ini) == Language::Chinese);
        const bool madeReadOnly = SetFileAttributesW(ini.c_str(), FILE_ATTRIBUTE_READONLY) != FALSE;
        send(WM_COMMAND, FirstSchemeCommand + 1);
        check("scheme_save_failure_reports_error_and_preserves_active_and_saved_scheme",
            madeReadOnly && app.CurrentScheme() == 2 && LoadColorScheme(ini) == 2 &&
            fixture.dialogText == Text(Language::Chinese).schemeSaveError);
        send(WM_COMMAND, EnglishCommand);
        check("language_save_failure_keeps_saved_choice_and_reports_error",
            madeReadOnly && app.CurrentLanguage() == Language::Chinese && LoadLanguage(ini) == Language::Chinese &&
            fixture.dialogText == Text(Language::Chinese).languageSaveError);
        const bool restored = SetFileAttributesW(ini.c_str(), FILE_ATTRIBUTE_NORMAL) != FALSE;
        send(WM_COMMAND, EnglishCommand);
        check("language_change_can_be_saved_after_write_access_is_restored",
            restored && app.CurrentLanguage() == Language::English && LoadLanguage(ini) == Language::English);

        send(WM_COMMAND, StrictModeCommand);
        check("strict_mode_requires_opt_in_with_localized_explanation",
            LoadConfirmationMode(ini) == ConfirmationMode::Metadata &&
            fixture.dialogText == Text(Language::English).strictExplanation);
        fixture.dialogAnswer = IDYES;
        send(WM_COMMAND, StrictModeCommand);
        check("strict_mode_preference_survives_reload_without_changing_other_preferences",
            LoadConfirmationMode(ini) == ConfirmationMode::Strict && LoadLanguage(ini) == Language::English &&
            LoadPopupSettings(ini) == preferences && LoadColorScheme(ini) == 2);
        send(WM_COMMAND, StrictModeCommand);
        check("strict_mode_can_be_turned_off_and_reloaded_as_metadata",
            LoadConfirmationMode(ini) == ConfirmationMode::Metadata);
    }
    if (window) DestroyWindow(window);
    if (registered) UnregisterClassW(windowClass.lpszClassName, appInstance);
    DeleteFileW(ini.c_str());
    DeleteFileW(diagnostics.c_str());
    lifecycle = nullptr;
    check("lifecycle_fixture_did_not_take_foreground_focus",
        !tookForeground && WindowPid(GetForegroundWindow()) != GetCurrentProcessId());
    return FinishTests(reportPath, tests, false, 0, clipboard == GetClipboardSequenceNumber(),
        "native_hidden_windows_with_simulated_shell_power_and_clipboard_events");
}
}
