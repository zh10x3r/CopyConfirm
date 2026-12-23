// Tests create an independent, noninteractive window station before they
// write any clipboard data. They never send keystrokes to the user's desktop.
namespace {
struct TestCase { std::string name; bool passed; DWORD detail; bool skipped{}; };

int FinishTests(const wchar_t* path, const std::vector<TestCase>& cases,
                bool isolated, DWORD stationError = 0, bool originalSequenceUnchanged = true,
                const char* scope = nullptr) {
    unsigned failures{}, skipped{};
    std::string json = "{\n  \"clipboard_scope\": \"" + std::string(scope ? scope : (isolated ?
        "isolated_noninteractive_window_station" : "no_clipboard_writes")) +
        "\",\n  \"station_error\": " + std::to_string(stationError) +
        ",\n  \"original_clipboard_sequence_unchanged\": " +
        (originalSequenceUnchanged ? "true" : "false") + ",\n  \"cases\": [\n";
    for (size_t i = 0; i < cases.size(); ++i) {
        const auto& test = cases[i];
        if (test.skipped) ++skipped;
        else if (!test.passed) ++failures;
        json += "    {\"name\": \"" + test.name + "\", \"passed\": " +
            (test.passed ? "true" : "false") + ", \"detail\": " + std::to_string(test.detail) +
            ", \"skipped\": " + (test.skipped ? "true" : "false") + "}";
        json += i + 1 < cases.size() ? ",\n" : "\n";
    }
    json += "  ],\n  \"passed\": " + std::to_string(cases.size() - failures - skipped) +
        ",\n  \"failed\": " + std::to_string(failures) +
        ",\n  \"skipped\": " + std::to_string(skipped) + "\n}\n";
    Handle output(CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    const DWORD size = static_cast<DWORD>(json.size());
    DWORD written{};
    if (!output || !WriteFile(output.Get(), json.data(), size, &written, nullptr) ||
        written != size || !FlushFileBuffers(output.Get())) return 2;
    return failures ? 1 : 0;
}

#include "copygate_selftest.inc"

bool SetTestText(HWND owner, const wchar_t* text) {
    if (!OpenClipboard(owner)) return false;
    if (!EmptyClipboard()) { CloseClipboard(); return false; }
    const SIZE_T bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void* buffer = memory ? GlobalLock(memory) : nullptr;
    if (!buffer) { if (memory) GlobalFree(memory); CloseClipboard(); return false; }
    std::memcpy(buffer, text, bytes);
    GlobalUnlock(memory);
    const bool success = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    if (!success) GlobalFree(memory);
    CloseClipboard();
    return success;
}

bool delayedRenderAllowed = true;
unsigned delayedRenderRequests{}, clipboardUpdates{};
LRESULT CALLBACK TestSourceProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CLIPBOARDUPDATE) {
        ++clipboardUpdates;
        return 0;
    }
    if (message == WM_RENDERFORMAT && wParam == CF_UNICODETEXT) {
        ++delayedRenderRequests;
        if (delayedRenderAllowed) {
            constexpr wchar_t text[] = L"CopyConfirm delayed rendering test";
            HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, sizeof(text));
            void* buffer = memory ? GlobalLock(memory) : nullptr;
            if (buffer) {
                std::memcpy(buffer, text, sizeof(text)); GlobalUnlock(memory);
                if (!SetClipboardData(CF_UNICODETEXT, memory)) GlobalFree(memory);
            } else if (memory) GlobalFree(memory);
        }
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void PumpTestMessages() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

ProbeResult ProbeWithMessagePump(ProbeTask task, DWORD timeout = static_cast<DWORD>(CopyGate::ProbeBudgetMs),
                                DWORD testDelay = 0, bool cancel = false) {
    latestAttempt.store(task.copy.id);
    const std::wstring desktop = CurrentDesktopPath();
    const ULONGLONG started = GetTickCount64();
    task.queuedAt = started;
    task.deadline = started + CopyGate::DeadlineMs;
    Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stop) return {task.Key(), ProbeStatus::StartFailed, 0, 0, GetLastError()};
    std::atomic<bool> finished{false};
    ProbeResult result;
    std::thread worker([&] { result = RunProbe(task, desktop, stop.Get(), timeout, testDelay); finished.store(true); });
    while (!finished.load()) {
        PumpTestMessages();
        if (cancel && GetTickCount64() - started >= 100) SetEvent(stop.Get());
        Sleep(3);
    }
    worker.join();
    return result;
}

bool IsHiddenTestStation(HWINSTA station) {
    const auto name = ObjectName(station);
    USEROBJECTFLAGS flags{};
    DWORD bytes{};
    return !name.empty() && _wcsicmp(name.c_str(), L"WinSta0") != 0 &&
        GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof(flags), &bytes) &&
        !(flags.dwFlags & WSF_VISIBLE);
}

int RunSelfTests(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    auto check = [&](const char* name, bool passed, DWORD detail = 0) {
        tests.push_back(TestCase{name, passed, detail});
    };
    {
        const RECT workArea{0, 0, 1920, 1040}; // 40 pixels at the bottom are reserved for the taskbar.
        constexpr SIZE canvas{ToastSurface::CanvasWidth, ToastSurface::CanvasHeight};
        constexpr int bottom = ToastSurface::PanelTop + ToastSurface::PanelHeight;
        check("compact_panel_at_100_percent_dpi", ToastSurface::PanelWidth == 94 &&
            ToastSurface::PanelHeight == 34 && ToastSurface::PanelRadius == 10.0f &&
            ToastSurface::IconInset == 10 && ToastSurface::IconDiameter == 20);
        const auto normal = PlaceToast(workArea, canvas, bottom, PopupSettings{}.bottomGap);
        check("default_popup_is_centered_with_original_bottom_gap", normal &&
            normal->position.x * 2 + canvas.cx == workArea.right &&
            normal->position.y + bottom == workArea.bottom - 32 && normal->size.cy == canvas.cy);
        const auto flush = PlaceToast(workArea, canvas, bottom, 0);
        check("zero_gap_crops_shadow_at_the_work_area_bottom", flush &&
            flush->position.y + bottom == workArea.bottom && flush->size.cy == bottom);

        const RECT secondary{-1600, -480, 0, 380};
        const SIZE scaled{MulDiv(canvas.cx, 144, 96), MulDiv(canvas.cy, 144, 96)};
        const auto onSecondary = PlaceToast(secondary, scaled, MulDiv(bottom, 144, 96), MulDiv(80, 144, 96));
        check("popup_gap_scales_on_a_secondary_monitor", onSecondary &&
            onSecondary->position.x == -877 && onSecondary->position.y == 204);
        const auto clamped = PlaceToast({0, 0, 800, 400}, {canvas.cx * 2, canvas.cy * 2},
            bottom * 2, MulDiv(300, 192, 96));
        check("large_gap_does_not_move_popup_above_work_area", clamped && clamped->position.y == 0);

        const DWORD shortest = PopupSettings{0, 5}.DurationMs();
        const DWORD longest = PopupSettings{300, 50}.DurationMs();
        check("short_popup_fades_then_expires_at_half_a_second",
            ToastOpacity(0, shortest) == BYTE{0} && ToastOpacity(120, shortest) == BYTE{255} &&
            ToastOpacity(320, shortest) == BYTE{255} && ToastOpacity(410, shortest) == BYTE{127} &&
            !ToastOpacity(500, shortest));
        check("long_popup_fades_only_near_the_end_of_five_seconds",
            ToastOpacity(4819, longest) == BYTE{255} && ToastOpacity(4910, longest) == BYTE{127} &&
            !ToastOpacity(5000, longest));
        check("popup_input_accepts_range_limits_and_fractional_steps",
            ParseBottomGap(L" 0 ") == 0 && ParseBottomGap(L"300") == 300 &&
            ParsePopupDuration(L"0.5") == 5 && ParsePopupDuration(L"5") == 50 &&
            ParsePopupDuration(L"1,6") == 16);
        check("popup_input_rejects_out_of_range_and_partial_values",
            !ParseBottomGap(L"301") && !ParseBottomGap(L"12px") && !ParseBottomGap(L"-1") &&
            !ParsePopupDuration(L"0.4") && !ParsePopupDuration(L"5.1") && !ParsePopupDuration(L"1.25") &&
            !ParsePopupDuration(L"."));
    }
    CheckCopyGate(tests);

    // Exercise native format handles without changing any clipboard.
    {
        constexpr wchar_t text[] = L"Native text handle 测试";
        HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(text));
        void* buffer = GlobalLock(memory);
        std::memcpy(buffer, text, sizeof(text)); GlobalUnlock(memory);
        check("native_unicode_memory_handle_is_readable", ReadableFormat(CF_UNICODETEXT, memory));
        buffer = GlobalLock(memory); std::memset(buffer, 0, sizeof(text)); GlobalUnlock(memory);
        check("native_empty_unicode_data_is_rejected", !ReadableFormat(CF_UNICODETEXT, memory));
        GlobalFree(memory);
        check("null_clipboard_data_is_rejected", !ReadableFormat(CF_UNICODETEXT, nullptr));
        HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPINFOHEADER) + 16);
        auto* header = static_cast<BITMAPINFOHEADER*>(GlobalLock(dib));
        header->biSize = sizeof(BITMAPINFOHEADER); header->biWidth = 2; header->biHeight = 2;
        header->biPlanes = 1; header->biBitCount = 32; header->biSizeImage = 16;
        GlobalUnlock(dib);
        check("native_bitmap_data_is_readable", ReadableFormat(CF_DIB, dib));
        header = static_cast<BITMAPINFOHEADER*>(GlobalLock(dib)); header->biSize = 0xFFFFFFF;
        GlobalUnlock(dib);
        check("out_of_bounds_bitmap_header_is_rejected", !ReadableFormat(CF_DIB, dib));
        GlobalFree(dib);
        constexpr wchar_t files[] = L"C:\\CopyConfirm.synthetic.txt\0";
        HGLOBAL drop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + sizeof(files));
        auto* dropData = static_cast<DROPFILES*>(GlobalLock(drop));
        dropData->pFiles = sizeof(DROPFILES); dropData->fWide = TRUE;
        std::memcpy(reinterpret_cast<BYTE*>(dropData) + sizeof(DROPFILES), files, sizeof(files));
        GlobalUnlock(drop);
        check("native_file_list_data_is_readable", ReadableFormat(CF_HDROP, drop));
        GlobalFree(drop);
        const ProbeTask task{CopyEvent{1, GetTickCount64(), 1, GetCurrentProcessId(), 1}, 2};
        const ULONGLONG start = GetTickCount64();
        auto probe = ProbeWithMessagePump(task, 150, 4000);
        check("helper_timeout_is_bounded_without_clipboard_writes", probe.status == ProbeStatus::Timeout &&
            GetTickCount64() - start < 1500, probe.error);
        probe = ProbeWithMessagePump(task, 1000, 4000, true);
        check("helper_cancellation_is_prompt_without_clipboard_writes", probe.status == ProbeStatus::Canceled, probe.error);
        const Tick now = GetTickCount64();
        const ProbeTask queued{task.copy, task.candidateSequence, now - CopyGate::QueueBudgetMs,
            now + CopyGate::DeadlineMs};
        Handle stop(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        probe = RunProbe(queued, CurrentDesktopPath(), stop.Get());
        check("expired_queue_request_never_starts_a_helper", stop && probe.status == ProbeStatus::QueueExpired);
    }

    HWINSTA originalStation = GetProcessWindowStation();
    HDESK originalDesktop = GetThreadDesktop(GetCurrentThreadId());
    const DWORD originalSequence = GetClipboardSequenceNumber();
    const auto testName = L"CopyConfirm.Test." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(GetTickCount64());
    Handle testLock(CreateMutexW(nullptr, TRUE, L"Local\\CopyConfirm.IsolatedClipboardTest.1"));
    const bool exclusive = testLock && GetLastError() != ERROR_ALREADY_EXISTS;
    DWORD stationError = exclusive ? ERROR_SUCCESS : ERROR_BUSY;
    // Prefer a new station. An unprivileged process can request the logon
    // session's station instead, provided it is separate, hidden and empty.
    HWINSTA testStation{};
    if (exclusive) {
        testStation = CreateWindowStationW(testName.c_str(), CWF_CREATE_ONLY, WINSTA_ALL_ACCESS, nullptr);
        if (!testStation) testStation = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
        if (!testStation) stationError = GetLastError();
    }
    bool isolated = false;
    HDESK testDesktop{};
    if (testStation) {
        if (!IsHiddenTestStation(testStation) || ObjectName(testStation) == ObjectName(originalStation)) {
            stationError = ERROR_ACCESS_DENIED;
        } else if (!SetProcessWindowStation(testStation)) {
            stationError = GetLastError();
        } else {
            testDesktop = CreateDesktopW(testName.c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
            isolated = testDesktop && SetThreadDesktop(testDesktop);
            if (!isolated) stationError = GetLastError();
            else if (CountClipboardFormats() != 0) {
                isolated = false;
                stationError = ERROR_BUSY;
            }
        }
    }
    if (isolated) check("clipboard_tests_are_isolated_from_visible_desktop", true);
    else tests.push_back({"isolated_clipboard_integration_tests_unavailable", false, stationError, true});
    if (isolated) {
        USEROBJECTFLAGS flags{}; DWORD flagBytes{};
        const bool gotFlags = GetUserObjectInformationW(testStation, UOI_FLAGS, &flags, sizeof(flags), &flagBytes) != FALSE;
        check("test_desktop_is_not_visible", gotFlags && !(flags.dwFlags & WSF_VISIBLE));
        WNDCLASSW windowClass{};
        windowClass.hInstance = appInstance;
        windowClass.lpfnWndProc = TestSourceProc;
        windowClass.lpszClassName = L"CopyConfirm.TestSource";
        RegisterClassW(&windowClass);
        HWND owner = CreateWindowW(windowClass.lpszClassName, L"", WS_OVERLAPPED,
            0, 0, 200, 100, nullptr, nullptr, appInstance, nullptr);
        // The fixture is intentionally narrow. Enable vertical scrolling so
        // WM_PASTE is not rejected when the synthetic text wraps beyond the
        // visible lines; viewport limits are unrelated to clipboard validity.
        HWND edit = CreateWindowW(L"EDIT", L"CopyConfirm native edit copy 测试", WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL,
            0, 0, 100, 40, owner, nullptr, appInstance, nullptr);
        HWND paste = CreateWindowW(L"EDIT", L"", WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL,
            0, 40, 100, 40, owner, nullptr, appInstance, nullptr);
        check("hidden_test_edit_controls_created", owner && edit && paste);
        const DWORD sourcePid = GetCurrentProcessId();
        auto makeTask = [&](DWORD baseline) {
            return ProbeTask{CopyEvent{1, GetTickCount64(), baseline, sourcePid,
                reinterpret_cast<std::uintptr_t>(owner)}, GetClipboardSequenceNumber()};
        };
        if (owner && edit && paste) {
            const bool listener = AddClipboardFormatListener(owner) != FALSE;
            check("isolated_native_clipboard_listener_registered", listener, listener ? 0UL : GetLastError());
            // Direct WM_CHAR commands exercise the native EDIT Ctrl+C / Ctrl+V
            // behavior without delivering any input to the visible desktop.
            struct EditMetadata : WinClipboardMetadata {
                WindowIdentity source;
                WindowIdentity Foreground() const { return source; }
            };
            EditMetadata metadata;
            metadata.source = IdentifyWindow(owner);
            CopyGate nativeGate;
            auto copyAndPaste = [&](std::uint64_t id, const wchar_t* text) {
                SetWindowTextW(edit, text);
                SetWindowTextW(paste, L"");
                SendMessageW(edit, EM_SETSEL, 0, -1);
                const auto baseline = GetClipboardSequenceNumber();
                const Tick now = GetTickCount64();
                nativeGate.Begin({id, now, baseline, sourcePid, reinterpret_cast<std::uintptr_t>(owner)},
                    ConfirmationMode::Metadata);
                const auto initial = nativeGate.Observe(now, ReadMetadataSnapshot(metadata));
                SendMessageW(edit, WM_CHAR, 3, 1);
                SendMessageW(paste, WM_CHAR, 22, 1);
                wchar_t received[160]{};
                GetWindowTextW(paste, received, _countof(received));
                const auto updated = ReadMetadataSnapshot(metadata);
                const auto step = nativeGate.Observe(GetTickCount64(), updated);
                const bool confirmed = step.confirmation &&
                    nativeGate.Confirm(GetTickCount64(), *step.confirmation, id, ReadMetadataSnapshot(metadata));
                return !initial.confirmation && !initial.probe && !step.probe && confirmed && wcscmp(received, text) == 0;
            };
            const unsigned updatesBefore = clipboardUpdates;
            check("test_clipboard_seeded_inside_isolated_station", SetTestText(owner, L"isolated seed"));
            check("native_edit_shortcut_copy_and_immediate_paste_use_only_metadata",
                copyAndPaste(10, L"CopyConfirm native edit copy 测试"));
            const auto firstNativeSequence = GetClipboardSequenceNumber();
            const bool nextCopy = copyAndPaste(11, L"second native copy");
            const auto secondNativeSequence = GetClipboardSequenceNumber();
            const bool lastCopy = copyAndPaste(12, L"third native copy");
            check("successive_native_edit_shortcuts_confirm_in_sequence_and_paste_latest",
                nextCopy && lastCopy && firstNativeSequence != secondNativeSequence &&
                secondNativeSequence != GetClipboardSequenceNumber());
            PumpTestMessages();
            check("native_wm_clipboardupdate_is_delivered", listener && clipboardUpdates > updatesBefore);

            DWORD baseline = GetClipboardSequenceNumber();
            SetWindowTextW(edit, L"CopyConfirm native edit copy 测试");
            SendMessageW(edit, EM_SETSEL, 0, -1);
            SendMessageW(edit, WM_COPY, 0, 0);
            auto task = makeTask(baseline);
            auto probe = ProbeWithMessagePump(task);
            check("actual_edit_copy_is_retrievable_from_helper", probe.status == ProbeStatus::Ok &&
                probe.key == task.Key() && probe.readSequence == GetClipboardSequenceNumber(), probe.error);
            SetWindowTextW(paste, L"");
            SendMessageW(paste, WM_PASTE, 0, 0);
            wchar_t pasted[160]{};
            GetWindowTextW(paste, pasted, 160);
            check("actual_edit_paste_matches_copied_test_text", wcscmp(pasted, L"CopyConfirm native edit copy 测试") == 0,
                static_cast<DWORD>(GetWindowTextLengthW(paste)));
            const DWORD firstSequence = GetClipboardSequenceNumber();
            SendMessageW(edit, WM_COPY, 0, 0);
            probe = ProbeWithMessagePump(makeTask(firstSequence));
            check("copying_identical_text_again_still_confirms", probe.status == ProbeStatus::Ok &&
                probe.readSequence != firstSequence, probe.error);
            task = makeTask(firstSequence);
            const bool held = OpenClipboard(owner) != FALSE;
            if (held) {
                probe = ProbeWithMessagePump(task);
                CloseClipboard();
            }
            check("native_clipboard_reports_busy_while_another_thread_holds_it",
                held && probe.status == ProbeStatus::Busy, probe.error);
            probe = ProbeWithMessagePump(task);
            check("native_read_recovers_after_clipboard_is_released", probe.status == ProbeStatus::Ok, probe.error);
            baseline = GetClipboardSequenceNumber();
            SetTestText(owner, L"wrong-owner-test");
            task = makeTask(baseline); task.copy.sourcePid = sourcePid + 1;
            probe = ProbeWithMessagePump(task);
            check("helper_rejects_different_source_process", probe.status == ProbeStatus::WrongOwner);

            baseline = GetClipboardSequenceNumber();
            OpenClipboard(owner); EmptyClipboard(); CloseClipboard();
            probe = ProbeWithMessagePump(makeTask(baseline));
            check("helper_rejects_empty_clipboard", probe.status == ProbeStatus::NoData);

            baseline = GetClipboardSequenceNumber();
            delayedRenderAllowed = true;
            const unsigned rendersBefore = delayedRenderRequests;
            OpenClipboard(owner); EmptyClipboard(); SetClipboardData(CF_UNICODETEXT, nullptr); CloseClipboard();
            task = makeTask(baseline);
            nativeGate.Begin(task.copy, ConfirmationMode::Metadata);
            const auto metadataStep = nativeGate.Observe(GetTickCount64(), ReadMetadataSnapshot(metadata));
            if (metadataStep.confirmation)
                nativeGate.Confirm(GetTickCount64(), *metadataStep.confirmation, task.copy.id, ReadMetadataSnapshot(metadata));
            check("metadata_mode_does_not_request_native_delayed_rendering",
                !metadataStep.probe && delayedRenderRequests == rendersBefore);
            nativeGate.Begin(task.copy, ConfirmationMode::Strict);
            const auto strictRequest = nativeGate.Observe(GetTickCount64(), ReadMetadataSnapshot(metadata)).probe;
            probe = ProbeWithMessagePump(task);
            check("delayed_text_is_rendered_before_confirmation", probe.status == ProbeStatus::Ok &&
                delayedRenderRequests > rendersBefore && probe.key == task.Key() &&
                probe.readSequence == GetClipboardSequenceNumber(),
                probe.error ? probe.error : static_cast<DWORD>(probe.readSequence != task.candidateSequence));
            if (strictRequest) {
                const auto step = nativeGate.Complete(GetTickCount64(), probe, ReadMetadataSnapshot(metadata));
                check("strict_gate_accepts_delayed_read_only_for_its_post_render_sequence", step.confirmation &&
                    nativeGate.Confirm(GetTickCount64(), *step.confirmation, task.copy.id, ReadMetadataSnapshot(metadata)));
            } else {
                tests.push_back({"strict_gate_requires_new_sequence_before_delayed_read",
                    false, task.candidateSequence == baseline ? 0UL : ERROR_INVALID_DATA,
                    task.candidateSequence == baseline});
            }

            baseline = GetClipboardSequenceNumber();
            delayedRenderAllowed = false;
            OpenClipboard(owner); EmptyClipboard(); SetClipboardData(CF_UNICODETEXT, nullptr); CloseClipboard();
            probe = ProbeWithMessagePump(makeTask(baseline));
            check("failed_delayed_renderer_never_confirms", probe.status != ProbeStatus::Ok);

            baseline = GetClipboardSequenceNumber();
            OpenClipboard(owner); EmptyClipboard();
            const UINT custom = RegisterClipboardFormatW(L"CopyConfirm.Tests.Private");
            HGLOBAL privateData = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 16);
            SetClipboardData(custom, privateData); CloseClipboard();
            probe = ProbeWithMessagePump(makeTask(baseline));
            check("unknown_private_format_is_safely_skipped", probe.status == ProbeStatus::Unsupported);

            baseline = GetClipboardSequenceNumber();
            OpenClipboard(owner); EmptyClipboard();
            HGLOBAL dib = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(BITMAPINFOHEADER) + 16);
            auto* header = static_cast<BITMAPINFOHEADER*>(GlobalLock(dib));
            header->biSize = sizeof(BITMAPINFOHEADER); header->biWidth = 2; header->biHeight = 2;
            header->biPlanes = 1; header->biBitCount = 32; header->biSizeImage = 16;
            GlobalUnlock(dib); SetClipboardData(CF_DIB, dib); CloseClipboard();
            probe = ProbeWithMessagePump(makeTask(baseline));
            check("bitmap_clipboard_data_is_supported", probe.status == ProbeStatus::Ok, probe.error);

            baseline = GetClipboardSequenceNumber();
            OpenClipboard(owner); EmptyClipboard();
            constexpr wchar_t files[] = L"C:\\CopyConfirm.synthetic.txt\0";
            HGLOBAL drop = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + sizeof(files));
            auto* dropData = static_cast<DROPFILES*>(GlobalLock(drop));
            dropData->pFiles = sizeof(DROPFILES); dropData->fWide = TRUE;
            std::memcpy(reinterpret_cast<BYTE*>(dropData) + sizeof(DROPFILES), files, sizeof(files));
            GlobalUnlock(drop); SetClipboardData(CF_HDROP, drop); CloseClipboard();
            probe = ProbeWithMessagePump(makeTask(baseline));
            check("file_list_clipboard_data_is_supported", probe.status == ProbeStatus::Ok, probe.error);

            SetTestText(owner, L"timeout-seed");
            task = makeTask(GetClipboardSequenceNumber() - 1);
            const ULONGLONG timeoutStart = GetTickCount64();
            probe = ProbeWithMessagePump(task, 150, 4000);
            check("slow_helper_is_terminated_at_timeout", probe.status == ProbeStatus::Timeout &&
                GetTickCount64() - timeoutStart < 1500);
            probe = ProbeWithMessagePump(task, 1000, 4000, true);
            check("superseded_helper_is_canceled_promptly", probe.status == ProbeStatus::Canceled);
        }
        if (owner && OpenClipboard(owner)) {
            EmptyClipboard(); CloseClipboard();
        }
        if (paste) DestroyWindow(paste);
        if (edit) DestroyWindow(edit);
        if (owner) RemoveClipboardFormatListener(owner);
        if (owner) DestroyWindow(owner);
        UnregisterClassW(windowClass.lpszClassName, appInstance);
    }
    SetProcessWindowStation(originalStation);
    SetThreadDesktop(originalDesktop);
    if (testDesktop) CloseDesktop(testDesktop);
    if (testStation) CloseWindowStation(testStation);
    if (exclusive) ReleaseMutex(testLock.Get());
    const bool unchanged = originalSequence == GetClipboardSequenceNumber();
    if (isolated) check("original_clipboard_sequence_unchanged", unchanged);
    return FinishTests(reportPath, tests, isolated, stationError, unchanged);
}

int RunReadOnlyProbeTest(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    const DWORD sequence = GetClipboardSequenceNumber();
    HWND owner = GetClipboardOwner();
    const DWORD pid = WindowPid(owner);
    if (!IsHiddenTestStation(GetProcessWindowStation())) {
        tests.push_back({"probe_requires_an_isolated_noninteractive_station", false, 0, true});
    } else if (!sequence || !owner || !pid || CountClipboardFormats() <= 0) {
        tests.push_back({"current_clipboard_has_no_owned_data_to_verify", false, 0, true});
    } else {
        const ProbeTask task{CopyEvent{1, GetTickCount64(), sequence - 1, pid,
            reinterpret_cast<std::uintptr_t>(owner)}, sequence};
        const auto result = ProbeWithMessagePump(task);
        tests.push_back({"current_clipboard_retrieved_in_read_only_helper", result.status == ProbeStatus::Ok,
            result.error ? result.error : static_cast<DWORD>(result.status), false});
    }
    return FinishTests(reportPath, tests, false, 0, sequence == GetClipboardSequenceNumber(),
        "read_only_noninteractive_clipboard");
}

// Check the rasterized Classic White popup as well as the unscaled vector bounds.
// The scan excludes the checkmark, border and shadow.
int CaptionInkWidth(const ToastSurface& surface, int dpi) {
    const auto scaled = [dpi](int value) { return MulDiv(value, dpi, USER_DEFAULT_SCREEN_DPI); };
    int left = surface.width, right = -1;
    for (int x = scaled(35); x < scaled(95); ++x) {
        for (int y = scaled(8); y < scaled(32); ++y) {
            if (GetRValue(GetPixel(surface.Dc(), x, y)) < 160) {
                left = std::min(left, x);
                right = x;
                break;
            }
        }
    }
    return right < left ? 0 : MulDiv(right - left + 1, USER_DEFAULT_SCREEN_DPI, dpi);
}

int RunLanguageTests(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    auto check = [&](const char* name, bool passed, DWORD detail = 0) {
        tests.push_back(TestCase{name, passed, detail});
    };
    check("chinese_startup_notice_is_localized",
        wcscmp(Text(Language::Chinese).startupNotice, L"软件已经开始运行") == 0);
    check("english_startup_notice_is_localized",
        wcscmp(Text(Language::English).startupNotice, L"CopyConfirm is now running") == 0);
    check("english_startup_error_uses_copyconfirm_name",
        wcsstr(Text(Language::English).startupError, L"CopyConfirm") != nullptr &&
        wcsstr(Text(Language::English).startupError, L"HaveICopied") == nullptr);
    check("short_copy_captions_in_both_languages",
        wcscmp(ChineseLabels.copied, L"已复制") == 0 && wcscmp(EnglishLabels.copied, L"Copied") == 0);
    for (const Language language : {Language::Chinese, Language::English}) {
        HMENU menu = BuildTrayMenu(language, false);
        HMENU submenu = menu ? GetSubMenu(menu, 1) : nullptr;
        const bool isEnglish = language == Language::English;
        check(isEnglish ? "english_language_submenu_has_two_options" : "chinese_language_submenu_has_two_options",
            submenu && GetMenuItemCount(submenu) == 2);
        const UINT selected = isEnglish ? EnglishCommand : ChineseCommand;
        const UINT other = isEnglish ? ChineseCommand : EnglishCommand;
        check(isEnglish ? "english_radio_selected_without_chinese" : "chinese_radio_selected_without_english",
            submenu && (GetMenuState(submenu, selected, MF_BYCOMMAND) & MF_CHECKED) &&
            !(GetMenuState(submenu, other, MF_BYCOMMAND) & MF_CHECKED));
        wchar_t caption[96]{};
        if (menu) GetMenuStringW(menu, 1, caption, _countof(caption), MF_BYPOSITION);
        check(isEnglish ? "english_menu_heading_is_lowercase_language" : "chinese_menu_heading_is_lowercase_language",
            wcscmp(caption, L"language") == 0);
        if (menu) GetMenuStringW(menu, PopupSettingsCommand, caption, _countof(caption), MF_BYCOMMAND);
        check(isEnglish ? "english_popup_settings_menu_entry" : "chinese_popup_settings_menu_entry",
            menu && wcscmp(caption, isEnglish ? L"Popup Settings…" : L"提示设置…") == 0);
        if (menu) GetMenuStringW(menu, 2, caption, _countof(caption), MF_BYPOSITION);
        check(isEnglish ? "english_color_scheme_heading" : "chinese_color_scheme_heading",
            menu && wcscmp(caption, isEnglish ? L"Color Scheme" : L"配色方案") == 0);
        if (menu) DestroyMenu(menu);
        bool valid = SchemeCount == 5;
        for (UINT chosen = 0; chosen < SchemeCount; ++chosen) {
            menu = BuildTrayMenu(language, false, {}, ConfirmationMode::Strict, chosen);
            HMENU schemes = menu ? GetSubMenu(menu, 2) : nullptr;
            valid = valid && schemes && GetMenuItemCount(schemes) == 5;
            for (UINT i = 0; valid && i < SchemeCount; ++i) {
                const UINT command = FirstSchemeCommand + i;
                valid = GetMenuItemID(schemes, i) == command &&
                    GetMenuStringW(schemes, command, caption, _countof(caption), MF_BYCOMMAND) &&
                    wcscmp(caption, ColorSchemes[i].Name(language)) == 0 &&
                    ((GetMenuState(schemes, command, MF_BYCOMMAND) & MF_CHECKED) != 0) == (i == chosen);
            }
            if (menu) DestroyMenu(menu);
        }
        check(isEnglish ? "five_english_schemes_with_one_selection" : "five_chinese_schemes_with_one_selection", valid);
    }
    {
        HMENU menu = BuildTrayMenu(Language::English, true);
        wchar_t caption[96]{};
        if (menu) GetMenuStringW(menu, PauseCommand, caption, _countof(caption), MF_BYCOMMAND);
        check("paused_english_menu_offers_resume", menu && wcscmp(caption, Text(Language::English).resume) == 0);
        if (menu) DestroyMenu(menu);
    }
    for (const UINT dpi : {96U, 120U, 144U, 168U, 192U, 240U}) {
        ToastSurface chinese, english;
        const bool chineseRendered = chinese.Render(dpi, Language::Chinese);
        const bool englishRendered = english.Render(dpi, Language::English);
        const std::string suffix = std::to_string(dpi) + "dpi";
        const std::string chineseCase = "chinese_misans_medium_caption_fits_at_" + suffix;
        const std::string englishCase = "english_inter_medium_caption_fits_at_" + suffix;
        const std::string sizeCase = "languages_keep_same_panel_size_at_" + suffix;
        const std::string compactCase = "compact_canvas_including_shadow_at_" + suffix;
        check(compactCase.c_str(), chineseRendered && chinese.width == MulDiv(102, dpi, 96) &&
            chinese.height == MulDiv(42, dpi, 96));
        check(chineseCase.c_str(), chineseRendered && chinese.TextFits());
        check(englishCase.c_str(), englishRendered && english.TextFits());
        const int zhWidth = chineseRendered ? CaptionInkWidth(chinese, dpi) : 0;
        const int enWidth = englishRendered ? CaptionInkWidth(english, dpi) : 0;
        check(("misans_caption_with_tracking_at_" + suffix).c_str(), zhWidth >= 40 && zhWidth <= 44, zhWidth);
        check(("inter_medium_caption_at_" + suffix).c_str(), enWidth >= 48 && enWidth <= 52, enWidth);
        check(sizeCase.c_str(), chineseRendered && englishRendered &&
            chinese.width == english.width && chinese.height == english.height);
    }

    // Test real menu commands and persistence using a temporary INI beside
    // the test report. Never read or overwrite the user's actual settings.
    const std::wstring configPath = std::wstring(reportPath) + L".settings.ini";
    const bool newFixture = GetFileAttributesW(configPath.c_str()) == INVALID_FILE_ATTRIBUTES;
    check("temporary_language_settings_will_not_overwrite_existing_file", newFixture);
    if (newFixture) {
        App app(configPath);
        WNDCLASSW windowClass{};
        windowClass.hInstance = appInstance;
        windowClass.lpfnWndProc = MainWindowProc;
        windowClass.lpszClassName = L"CopyConfirm.LanguageTest";
        RegisterClassW(&windowClass);
        HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            windowClass.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 0, 0,
            nullptr, nullptr, appInstance, &app);
        check("new_user_defaults_to_english", app.CurrentLanguage() == Language::English);
        check("first_run_startup_notice_is_english",
            wcscmp(Text(app.CurrentLanguage()).startupNotice, L"CopyConfirm is now running") == 0);
        check("running_english_tooltip_matches_default_text",
            wcscmp(app.TrayTooltip().szTip, L"CopyConfirm · Running") == 0);
        const auto tooltip = app.TrayTooltip();
        check("standard_hover_tooltip_enabled_for_version_four",
            window && tooltip.hWnd == window && tooltip.uID == 1 &&
            (tooltip.uFlags & (NIF_TIP | NIF_SHOWTIP)) == (NIF_TIP | NIF_SHOWTIP));
        if (window) SendMessageW(window, WM_COMMAND, EnglishCommand, 0);
        check("english_menu_command_switches_active_language", window && app.CurrentLanguage() == Language::English);
        check("language_switch_updates_running_tooltip",
            wcscmp(app.TrayTooltip().szTip, L"CopyConfirm · Running") == 0);
        App restarted(configPath);
        check("english_selection_survives_application_restart", restarted.CurrentLanguage() == Language::English);
        if (window) SendMessageW(window, WM_COMMAND, PauseCommand, 0);
        check("pause_command_updates_english_tooltip",
            paused.load() && wcscmp(app.TrayTooltip().szTip, L"CopyConfirm · Not running") == 0);
        if (window) SendMessageW(window, WM_COMMAND, ChineseCommand, 0);
        check("language_switch_preserves_paused_tooltip_state",
            paused.load() && wcscmp(app.TrayTooltip().szTip, L"复制确认 · 未运行") == 0);
        if (window) SendMessageW(window, WM_COMMAND, PauseCommand, 0);
        check("resume_command_updates_chinese_tooltip",
            !paused.load() && wcscmp(app.TrayTooltip().szTip, L"复制确认 · 正在运行") == 0);
        App switchedBack(configPath);
        check("switching_back_to_chinese_is_persisted", window && app.CurrentLanguage() == Language::Chinese &&
            switchedBack.CurrentLanguage() == Language::Chinese);
        check("old_language_only_config_uses_default_popup_settings",
            LoadPopupSettings(configPath) == PopupSettings{});
        check("older_config_uses_original_white_scheme", switchedBack.CurrentScheme() == 0);
        for (UINT i = 1; i <= SchemeCount; ++i) {
            const UINT chosen = i % SchemeCount;
            if (window) SendMessageW(window, WM_COMMAND, FirstSchemeCommand + chosen, 0);
            const auto name = "scheme_command_applied_and_reloaded_" + std::to_string(chosen);
            check(name.c_str(), window && app.CurrentScheme() == chosen && App(configPath).CurrentScheme() == chosen);
        }
        check("unrecognized_scheme_falls_back_to_classic",
            WritePrivateProfileStringW(L"General", L"ColorScheme", L"unknown", configPath.c_str()) &&
            LoadColorScheme(configPath) == 0);
        const PopupSettings customized{0, 37};
        check("popup_settings_preserve_language_and_scheme",
            SaveColorScheme(configPath, 1) && SavePopupSettings(configPath, customized) &&
            LoadPopupSettings(configPath) == customized && LoadLanguage(configPath) == Language::Chinese &&
            LoadColorScheme(configPath) == 1);
        check("writing_language_preserves_saved_popup_settings",
            SaveLanguage(configPath, Language::English) && LoadPopupSettings(configPath) == customized);
        check("invalid_saved_gap_falls_back_without_losing_valid_duration",
            WritePrivateProfileStringW(L"Popup", L"BottomGap", L"999999", configPath.c_str()) &&
            LoadPopupSettings(configPath) == PopupSettings{32, 37});
        if (window) DestroyWindow(window);
        UnregisterClassW(windowClass.lpszClassName, appInstance);
        MSG quit{};
        PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
        if (GetFileAttributesW(configPath.c_str()) != INVALID_FILE_ATTRIBUTES) DeleteFileW(configPath.c_str());
    }
    return FinishTests(reportPath, tests, false);
}

int RunStartupTests(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    const DWORD clipboardSequence = GetClipboardSequenceNumber();
    auto check = [&](const char* name, bool passed, DWORD detail = 0) {
        tests.push_back(TestCase{name, passed, detail});
    };
    // A unique volatile key never participates in Windows startup. All commands
    // below use this injected path, leaving the real Run key untouched.
    const std::wstring keyPath = L"Software\\CopyConfirm.Test." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(GetTickCount64());
    HKEY fixture{};
    DWORD disposition{};
    const LSTATUS created = RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr,
        REG_OPTION_VOLATILE, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &fixture, &disposition);
    const bool newFixture = created == ERROR_SUCCESS && disposition == REG_CREATED_NEW_KEY;
    tests.push_back({"unique_non_startup_test_registry_key_created", newFixture,
        static_cast<DWORD>(created), created == ERROR_ACCESS_DENIED});
    if (newFixture) {
        const std::wstring executable = L"C:\\复制确认 Test\\CopyConfirm.exe";
        const std::wstring command = L"\"" + executable + L"\"";
        const auto empty = ReadStartup(executable, keyPath);
        check("missing_registration_is_unchecked", !empty.enabled && empty.error == ERROR_SUCCESS);
        const wchar_t unrelated[] = L"leave this value unchanged";
        const bool otherValue = RegSetValueExW(fixture, L"UnrelatedProgram", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(unrelated), sizeof(unrelated)) == ERROR_SUCCESS;
        check("enable_accepts_unicode_and_spaces", SetStartup(true, executable, keyPath) == ERROR_SUCCESS);
        wchar_t stored[261]{};
        DWORD bytes = sizeof(stored), type{};
        const LSTATUS storedResult = RegGetValueW(fixture, nullptr, StartupValueName,
            RRF_RT_REG_SZ, &type, stored, &bytes);
        check("startup_command_is_quoted_reg_sz", storedResult == ERROR_SUCCESS && type == REG_SZ &&
            command == stored && bytes == (command.size() + 1) * sizeof(wchar_t));
        const auto registered = ReadStartup(executable, keyPath);
        check("registration_is_read_back_from_windows", registered.enabled && registered.error == ERROR_SUCCESS);
        check("different_executable_is_not_shown_as_enabled",
            !ReadStartup(L"C:\\Other\\CopyConfirm.exe", keyPath).enabled);
        for (const Language language : {Language::Chinese, Language::English}) {
            const bool english = language == Language::English;
            HMENU menu = BuildTrayMenu(language, false, registered);
            const UINT state = menu ? GetMenuState(menu, AutoStartCommand, MF_BYCOMMAND) : 0;
            check(english ? "english_startup_menu_is_checked" : "chinese_startup_menu_is_checked",
                menu && state != static_cast<UINT>(-1) && (state & MF_CHECKED));
            wchar_t caption[96]{};
            if (menu) GetMenuStringW(menu, AutoStartCommand, caption, _countof(caption), MF_BYCOMMAND);
            check(english ? "english_startup_label_is_correct" : "chinese_startup_label_is_correct",
                wcscmp(caption, english ? L"Start with Windows" : L"开机自启动") == 0);
            if (menu) DestroyMenu(menu);
        }
        check("overlong_path_is_rejected_without_changing_setting",
            SetStartup(true, std::wstring(259, L'x'), keyPath) == ERROR_FILENAME_EXCED_RANGE &&
            ReadStartup(executable, keyPath).enabled);
        check("embedded_quote_is_rejected_without_changing_setting",
            SetStartup(true, L"C:\\bad\"path.exe", keyPath) == ERROR_INVALID_PARAMETER &&
            ReadStartup(executable, keyPath).enabled);
        check("disable_removes_startup_registration", SetStartup(false, executable, keyPath) == ERROR_SUCCESS &&
            !ReadStartup(executable, keyPath).enabled);
        wchar_t other[64]{};
        bytes = sizeof(other);
        check("disable_preserves_unrelated_registry_values", otherValue &&
            RegGetValueW(fixture, nullptr, L"UnrelatedProgram", RRF_RT_REG_SZ, nullptr, other, &bytes) ==
                ERROR_SUCCESS && wcscmp(other, unrelated) == 0);
        check("disabling_an_absent_registration_is_safe", SetStartup(false, executable, keyPath) == ERROR_SUCCESS);
        HMENU unchecked = BuildTrayMenu(Language::English, false, ReadStartup(executable, keyPath));
        const UINT uncheckedState = unchecked ? GetMenuState(unchecked, AutoStartCommand, MF_BYCOMMAND) : 0;
        check("disabled_registration_has_no_checkmark", unchecked && uncheckedState != static_cast<UINT>(-1) &&
            !(uncheckedState & MF_CHECKED));
        if (unchecked) DestroyMenu(unchecked);
        const DWORD invalidValue = 1;
        const bool invalidWritten = RegSetValueExW(fixture, StartupValueName, 0, REG_DWORD,
            reinterpret_cast<const BYTE*>(&invalidValue), sizeof(invalidValue)) == ERROR_SUCCESS;
        const auto invalid = ReadStartup(executable, keyPath);
        check("unexpected_registry_type_is_reported", invalidWritten && invalid.error != ERROR_SUCCESS);
        HMENU unavailable = BuildTrayMenu(Language::English, false, invalid);
        const UINT unavailableState = unavailable ? GetMenuState(unavailable, AutoStartCommand, MF_BYCOMMAND) : 0;
        check("unreadable_setting_is_disabled_in_menu", unavailable &&
            unavailableState != static_cast<UINT>(-1) && (unavailableState & (MF_GRAYED | MF_DISABLED)));
        if (unavailable) DestroyMenu(unavailable);
        RegDeleteValueW(fixture, StartupValueName);

        // Exercise the same native menu command used by the resident app.
        App app(L"", keyPath);
        WNDCLASSW windowClass{};
        windowClass.hInstance = appInstance;
        windowClass.lpfnWndProc = MainWindowProc;
        windowClass.lpszClassName = L"CopyConfirm.StartupTest";
        RegisterClassW(&windowClass);
        HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
            windowClass.lpszClassName, L"", WS_OVERLAPPED, 0, 0, 0, 0,
            nullptr, nullptr, appInstance, &app);
        check("startup_menu_command_test_window_created", window != nullptr);
        if (window) SendMessageW(window, WM_COMMAND, AutoStartCommand, 0);
        check("startup_menu_command_enables_current_executable", window && app.CurrentStartup().enabled);
        App restarted(L"", keyPath);
        check("startup_checkmark_survives_application_restart", restarted.CurrentStartup().enabled);
        if (window) SendMessageW(window, WM_COMMAND, AutoStartCommand, 0);
        check("startup_menu_command_unchecks_and_unregisters", window && !app.CurrentStartup().enabled &&
            !restarted.CurrentStartup().enabled);
        if (window) DestroyWindow(window);
        UnregisterClassW(windowClass.lpszClassName, appInstance);
        MSG quit{};
        PeekMessageW(&quit, nullptr, WM_QUIT, WM_QUIT, PM_REMOVE);
    }
    if (fixture) RegCloseKey(fixture);
    if (newFixture) check("temporary_registry_fixture_removed",
        RegDeleteKeyW(HKEY_CURRENT_USER, keyPath.c_str()) == ERROR_SUCCESS);
    return FinishTests(reportPath, tests, false, 0, clipboardSequence == GetClipboardSequenceNumber());
}

int RunSmokeTest(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    const DWORD initialSequence = GetClipboardSequenceNumber();
    paused.store(true);
    WNDCLASSW windowClass{};
    windowClass.hInstance = appInstance;
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.lpszClassName = L"CopyConfirm.SmokeTest";
    RegisterClassW(&windowClass);
    mainWindow = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, windowClass.lpszClassName,
        L"", WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, appInstance, nullptr);
    tests.push_back({"native_hidden_window_created", mainWindow != nullptr, GetLastError()});
    const bool listener = mainWindow && AddClipboardFormatListener(mainWindow);
    tests.push_back({"clipboard_notifications_registered", listener, listener ? 0UL : GetLastError()});
    {
        KeyboardThread keyboard;
        const bool started = keyboard.Start();
        tests.push_back({"global_keyboard_hook_installed_on_dedicated_thread", started, started ? 0UL : GetLastError()});
    }
    ToastSurface surface;
    tests.push_back({"native_chinese_toast_rendered_at_150_percent_dpi", surface.Render(144), 0});
    HWND toast = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT | WS_EX_LAYERED |
        WS_EX_TOPMOST, windowClass.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0,
        nullptr, nullptr, appInstance, nullptr);
    const LONG_PTR style = toast ? GetWindowLongPtrW(toast, GWL_EXSTYLE) : 0;
    tests.push_back({"overlay_has_click_through_and_no_activate_styles", toast &&
        (style & WS_EX_NOACTIVATE) && (style & WS_EX_TRANSPARENT) && (style & WS_EX_TOOLWINDOW), 0});
    if (toast) DestroyWindow(toast);
    if (listener) RemoveClipboardFormatListener(mainWindow);
    if (mainWindow) DestroyWindow(mainWindow);
    mainWindow = nullptr;
    UnregisterClassW(windowClass.lpszClassName, appInstance);
    paused.store(false);
    return FinishTests(reportPath, tests, false, 0, initialSequence == GetClipboardSequenceNumber());
}
}

namespace {
// Wrap the real Win32 APIs to remove only this test process's own hooks and
// simulate transient installation failures. No input is injected or consumed.
struct HookRecoveryFixture {
    std::mutex mutex;
    HHOOK current{};
    std::vector<HHOOK> active;
    unsigned installations{}, failures{}, failNext{};
};
HookRecoveryFixture* hookRecoveryFixture{};

HHOOK WINAPI RecoveryTestInstall(int type, HOOKPROC callback, HINSTANCE instance, DWORD thread) {
    auto& fixture = *hookRecoveryFixture;
    std::lock_guard lock(fixture.mutex);
    if (fixture.failNext) {
        --fixture.failNext;
        ++fixture.failures;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return nullptr;
    }
    const HHOOK hook = SetWindowsHookExW(type, callback, instance, thread);
    if (hook) {
        fixture.current = hook;
        fixture.active.push_back(hook);
        ++fixture.installations;
    }
    return hook;
}

BOOL WINAPI RecoveryTestRemove(HHOOK hook) {
    auto& fixture = *hookRecoveryFixture;
    std::lock_guard lock(fixture.mutex);
    const BOOL removed = UnhookWindowsHookEx(hook);
    if (removed) fixture.active.erase(std::remove(fixture.active.begin(), fixture.active.end(), hook), fixture.active.end());
    if (fixture.current == hook) fixture.current = nullptr;
    return removed;
}

int RunKeyboardRecoveryTests(const wchar_t* reportPath) {
    std::vector<TestCase> tests;
    auto check = [&](const char* name, bool passed) { tests.push_back({name, passed, 0}); };
    const DWORD initialSequence = GetClipboardSequenceNumber();
    const bool wasPaused = paused.exchange(true);
    HookRecoveryFixture fixture;
    hookRecoveryFixture = &fixture;
    auto waitUntil = [](auto predicate, DWORD timeout) {
        const ULONGLONG started = GetTickCount64();
        do {
            if (predicate()) return true;
            Sleep(5);
        } while (GetTickCount64() - started < timeout);
        return predicate();
    };
    auto recovered = [&](unsigned previous, DWORD timeout) {
        return waitUntil([&] {
            std::lock_guard lock(fixture.mutex);
            return fixture.installations > previous && fixture.current != nullptr;
        }, timeout);
    };
    auto dropHook = [&](unsigned& previous, unsigned failNext = 0) {
        std::lock_guard lock(fixture.mutex);
        previous = fixture.installations;
        fixture.failNext = failNext;
        const HHOOK hook = fixture.current;
        if (!hook || !UnhookWindowsHookEx(hook)) return false;
        fixture.active.erase(std::remove(fixture.active.begin(), fixture.active.end(), hook), fixture.active.end());
        fixture.current = nullptr;
        // KeyboardThread deliberately retains its stale handle and installed
        // flag, exactly as after Windows silently removes a low-level hook.
        return true;
    };
    auto noHooks = [&] {
        std::lock_guard lock(fixture.mutex);
        return fixture.active.empty() && !fixture.current;
    };
    {
        const auto started = GetTickCount64();
        KeyboardThread keyboard(KeyboardRefreshIntervalMs, RecoveryTestInstall, RecoveryTestRemove, 25, 2500);
        check("startup_timeout_stops_before_message_queue_exists",
            !keyboard.Start() && noHooks() && GetTickCount64() - started < 1000);
    }
    {
        KeyboardThread keyboard(KeyboardRefreshIntervalMs, RecoveryTestInstall, RecoveryTestRemove);
        const bool started = keyboard.Start();
        check("native_keyboard_listener_starts", started);
        if (started) {
            {
                std::lock_guard lock(fixture.mutex);
                fixture.failNext = 1;
            }
            const bool requested = keyboard.RequestRefresh();
            const bool failedOnce = waitUntil([&] {
                std::lock_guard lock(fixture.mutex);
                return fixture.failures >= 1;
            }, 1000);
            unsigned before{};
            const bool removed = dropHook(before);
            check("failed_refresh_preserves_healthy_native_hook", requested && failedOnce && removed && before == 1);
            check("native_hook_loss_simulated_successfully", removed);
            check("lost_hook_recovers_using_production_two_second_timer", removed && recovered(before, 4000));
            unsigned second{};
            const bool removedAgain = dropHook(second);
            check("explicit_refresh_reinstalls_actual_native_hook", removedAgain && keyboard.RequestRefresh() && recovered(second, 1000));
        }
        keyboard.Stop();
        check("stopping_listener_removes_native_hooks", noHooks());
        const bool restarted = keyboard.Start();
        check("stopped_listener_can_be_restarted", restarted);
        keyboard.Stop();
    }
    {
        KeyboardThread keyboard(40, RecoveryTestInstall, RecoveryTestRemove);
        const bool started = keyboard.Start();
        check("accelerated_native_recovery_fixture_starts", started);
        if (started) {
            unsigned failuresBefore{};
            {
                std::lock_guard lock(fixture.mutex);
                failuresBefore = fixture.failures;
            }
            unsigned before{};
            const bool removed = dropHook(before, 2);
            const bool retried = removed && recovered(before, 2000);
            {
                std::lock_guard lock(fixture.mutex);
                check("transient_install_failures_are_retried_without_restart", retried && fixture.failures >= failuresBefore + 2);
            }
            bool repeated = true;
            for (unsigned i = 0; i < 8; ++i) {
                unsigned previous{};
                repeated = dropHook(previous) && recovered(previous, 1000) && repeated;
            }
            check("eight_consecutive_native_hook_losses_recover", repeated);
            check("recovery_preserves_paused_notification_setting", paused.load());
            unsigned previous{};
            const bool droppedForResume = dropHook(previous);
            const auto attemptBefore = latestAttempt.load();
            App app(L"");
            app.AttachKeyboard(&keyboard);
            app.Message(WM_POWERBROADCAST, PBT_APMRESUMEAUTOMATIC, 0);
            check("resume_message_refreshes_listener_and_invalidates_old_copy", droppedForResume &&
                recovered(previous, 1000) && latestAttempt.load() > attemptBefore);
        }
        keyboard.Stop();
    }
    check("all_native_test_hooks_are_removed", noHooks());
    hookRecoveryFixture = nullptr;
    paused.store(wasPaused);
    return FinishTests(reportPath, tests, false, 0, initialSequence == GetClipboardSequenceNumber(),
        "native_hook_recovery_no_clipboard_writes_or_injected_keys");
}
}
