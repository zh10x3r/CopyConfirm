// Included by CopyConfirm.cpp after the Win32 handle and desktop helpers.
const auto& SupportedClipboardFormats() {
    static const UINT formats[] = {CF_UNICODETEXT, CF_TEXT, CF_OEMTEXT, CF_HDROP,
        CF_DIBV5, CF_DIB, CF_BITMAP, CF_ENHMETAFILE, CF_METAFILEPICT,
        RegisterClipboardFormatW(L"HTML Format"), RegisterClipboardFormatW(L"Rich Text Format"),
        RegisterClipboardFormatW(L"PNG"), RegisterClipboardFormatW(L"image/png"),
        RegisterClipboardFormatW(L"JFIF")};
    return formats;
}

WindowIdentity IdentifyWindow(HWND window) {
    return {reinterpret_cast<std::uintptr_t>(window), WindowPid(window)};
}

struct WinClipboardMetadata {
    WindowIdentity Foreground() const { return IdentifyWindow(GetForegroundWindow()); }
    WindowIdentity Owner() const { return IdentifyWindow(GetClipboardOwner()); }
    DWORD Sequence() const { return GetClipboardSequenceNumber(); }
    bool HasSupportedFormat() const {
        for (const auto format : SupportedClipboardFormats()) {
            if (format && IsClipboardFormatAvailable(format)) return true;
        }
        return false;
    }
};

Snapshot CurrentSnapshot() {
    WinClipboardMetadata source;
    return ReadMetadataSnapshot(source);
}

struct SharedProbe {
    ULONGLONG magic{ProbeMagic};
    ProbeTask request{};
    ProbeResult result{};
    DWORD testDelayMs{};
};

bool ReadableFormat(UINT format, HANDLE data) {
    if (!data) return false;
    if (format == CF_BITMAP) {
        BITMAP bitmap{};
        return GetObjectW(data, sizeof(bitmap), &bitmap) && bitmap.bmWidth > 0 && bitmap.bmHeight > 0;
    }
    if (format == CF_ENHMETAFILE) {
        ENHMETAHEADER header{};
        return GetEnhMetaFileHeader(static_cast<HENHMETAFILE>(data), sizeof(header), &header) != 0;
    }
    if (format == CF_HDROP)
        return DragQueryFileW(static_cast<HDROP>(data), 0xFFFFFFFF, nullptr, 0) > 0 &&
            DragQueryFileW(static_cast<HDROP>(data), 0, nullptr, 0) > 0;
    const SIZE_T bytes = GlobalSize(data);
    if (!bytes) return false;
    const void* memory = GlobalLock(data);
    if (!memory) return false;
    bool valid = true;
    if (format == CF_UNICODETEXT)
        valid = bytes >= sizeof(wchar_t) && *static_cast<const wchar_t*>(memory) != L'\0';
    else if (format == CF_TEXT || format == CF_OEMTEXT)
        valid = *static_cast<const char*>(memory) != '\0';
    else if (format == CF_DIB || format == CF_DIBV5) {
        valid = bytes >= sizeof(BITMAPCOREHEADER);
        if (valid) {
            DWORD headerBytes{};
            std::memcpy(&headerBytes, memory, sizeof(headerBytes));
            valid = headerBytes >= sizeof(BITMAPCOREHEADER) && headerBytes <= bytes;
        }
    }
    GlobalUnlock(data);
    return valid;
}

// Only the strict helper calls this. It opens one clipboard at a time and
// returns the verified sequence, never the handle or the clipboard content.
ProbeResult InspectClipboard(const ProbeTask& task) {
    ProbeResult result{task.Key()};
    if (GetClipboardSequenceNumber() != task.candidateSequence) {
        result.status = ProbeStatus::Stale;
        return result;
    }
    if (!OpenClipboard(nullptr)) {
        result.status = ProbeStatus::Busy;
        result.error = GetLastError();
        return result;
    }
    const auto owner = IdentifyWindow(GetClipboardOwner());
    result.ownerPid = owner.pid;
    if (GetClipboardSequenceNumber() != task.candidateSequence) {
        result.status = ProbeStatus::Stale;
    } else if (owner.pid != task.copy.sourcePid) {
        result.status = ProbeStatus::WrongOwner;
    } else if (CountClipboardFormats() <= 0) {
        result.status = ProbeStatus::NoData;
    } else {
        result.status = ProbeStatus::Unsupported;
        for (const UINT format : SupportedClipboardFormats()) {
            if (!format || !IsClipboardFormatAvailable(format)) continue;
            SetLastError(ERROR_SUCCESS);
            const HANDLE data = GetClipboardData(format);
            const DWORD error = GetLastError();
            if (ReadableFormat(format, data)) {
                result.status = ProbeStatus::Ok;
                result.error = ERROR_SUCCESS;
                break;
            }
            result.status = ProbeStatus::Unreadable;
            result.error = error;
        }
    }
    result.readSequence = GetClipboardSequenceNumber();
    if (IdentifyWindow(GetClipboardOwner()) != owner) result.status = ProbeStatus::WrongOwner;
    if (!result.readSequence || result.readSequence == task.copy.baseline)
        result.status = ProbeStatus::Stale;
    CloseClipboard();
    return result;
}

int ProbeEntry(HANDLE mapping) {
    Handle inherited(mapping);
    using View = std::unique_ptr<SharedProbe, decltype(&UnmapViewOfFile)>;
    View shared(static_cast<SharedProbe*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedProbe))),
        UnmapViewOfFile);
    if (!shared) return 2;
    if (shared->magic != ProbeMagic) return 3;
    if (shared->testDelayMs) {
        Sleep(std::min<DWORD>(shared->testDelayMs, 5000));
        shared->result = {shared->request.Key(), ProbeStatus::Timeout, 0, 0, ERROR_TIMEOUT};
    } else {
        shared->result = InspectClipboard(shared->request);
    }
    return 0;
}

ProbeResult RunProbe(const ProbeTask& task, const std::wstring& desktop, HANDLE cancelEvent,
                     DWORD timeout = static_cast<DWORD>(CopyGate::ProbeBudgetMs), DWORD testDelay = 0) {
    const Tick started = GetTickCount64();
    const Tick end = std::min(task.deadline, started + timeout);
    const auto outcome = [&](ProbeStatus status, DWORD error = ERROR_SUCCESS) {
        return ProbeResult{task.Key(), status, 0, 0, error, GetTickCount64() - started};
    };
    const auto canceled = [&] {
        return latestAttempt.load() != task.copy.id || WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0;
    };
    if (canceled()) return outcome(ProbeStatus::Canceled);
    if (started >= task.deadline || started - task.queuedAt >= CopyGate::QueueBudgetMs)
        return outcome(ProbeStatus::QueueExpired, ERROR_TIMEOUT);

    SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
    Handle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE,
                                     0, sizeof(SharedProbe), nullptr));
    if (!mapping) return outcome(ProbeStatus::StartFailed, GetLastError());
    using View = std::unique_ptr<SharedProbe, decltype(&UnmapViewOfFile)>;
    View shared(static_cast<SharedProbe*>(MapViewOfFile(mapping.Get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedProbe))),
        UnmapViewOfFile);
    if (!shared) return outcome(ProbeStatus::StartFailed, GetLastError());
    new (shared.get()) SharedProbe{};
    shared->request = task;
    shared->testDelayMs = testDelay;

    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!job || !SetInformationJobObject(job.Get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        return outcome(ProbeStatus::StartFailed, GetLastError());
    SIZE_T attributeBytes{};
    InitializeProcThreadAttributeList(nullptr, 1, 0, &attributeBytes);
    std::vector<BYTE> attributes(attributeBytes);
    auto* attributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributes.data());
    if (!InitializeProcThreadAttributeList(attributeList, 1, 0, &attributeBytes))
        return outcome(ProbeStatus::StartFailed, GetLastError());
    std::unique_ptr<_PROC_THREAD_ATTRIBUTE_LIST, decltype(&DeleteProcThreadAttributeList)> attributeScope(
        attributeList, DeleteProcThreadAttributeList);
    HANDLE inherited[] = {mapping.Get()};
    if (!UpdateProcThreadAttribute(attributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                  inherited, sizeof(inherited), nullptr, nullptr))
        return outcome(ProbeStatus::StartFailed, GetLastError());
    if (canceled()) return outcome(ProbeStatus::Canceled);
    if (GetTickCount64() >= end) return outcome(ProbeStatus::Timeout, ERROR_TIMEOUT);

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESHOWWINDOW;
    startup.StartupInfo.wShowWindow = SW_HIDE;
    startup.StartupInfo.lpDesktop = const_cast<wchar_t*>(desktop.c_str());
    startup.lpAttributeList = attributeList;
    const auto executable = ExecutablePath();
    std::wstring command = L"\"" + executable + L"\" --probe " +
        std::to_wstring(reinterpret_cast<std::uintptr_t>(mapping.Get()));
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
                        EXTENDED_STARTUPINFO_PRESENT | CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, nullptr, &startup.StartupInfo, &process))
        return outcome(ProbeStatus::StartFailed, GetLastError());

    Handle processHandle(process.hProcess);
    Handle threadHandle(process.hThread);
    const auto terminate = [&](ProbeStatus status, DWORD error = ERROR_SUCCESS) {
        TerminateProcess(processHandle.Get(), ERROR_CANCELLED);
        WaitForSingleObject(processHandle.Get(), static_cast<DWORD>(CopyGate::CancelBudgetMs));
        return outcome(status, error);
    };
    if (!AssignProcessToJobObject(job.Get(), processHandle.Get()))
        return terminate(ProbeStatus::StartFailed, GetLastError());
    if (canceled()) return terminate(ProbeStatus::Canceled);
    if (GetTickCount64() >= end) return terminate(ProbeStatus::Timeout, ERROR_TIMEOUT);
    if (ResumeThread(threadHandle.Get()) == static_cast<DWORD>(-1))
        return terminate(ProbeStatus::StartFailed, GetLastError());

    HANDLE signals[]{cancelEvent, processHandle.Get()};
    while (true) {
        if (canceled()) return terminate(ProbeStatus::Canceled);
        const auto now = GetTickCount64();
        if (now >= end) return terminate(ProbeStatus::Timeout, ERROR_TIMEOUT);
        // Also check the keyboard generation when the window thread has not
        // yet handled its posted cancellation message.
        const DWORD wait = WaitForMultipleObjects(2, signals, FALSE, static_cast<DWORD>(std::min(end - now, Tick{20})));
        if (wait == WAIT_OBJECT_0) return terminate(ProbeStatus::Canceled);
        if (wait == WAIT_FAILED) return terminate(ProbeStatus::StartFailed, GetLastError());
        if (wait != WAIT_OBJECT_0 + 1) continue;
        if (canceled()) return outcome(ProbeStatus::Canceled);
        if (GetTickCount64() >= end) return outcome(ProbeStatus::Timeout, ERROR_TIMEOUT);
        DWORD exitCode{};
        if (!GetExitCodeProcess(processHandle.Get(), &exitCode))
            return outcome(ProbeStatus::StartFailed, GetLastError());
        if (exitCode || shared->magic != ProbeMagic || shared->result.key != task.Key())
            return outcome(ProbeStatus::StartFailed, exitCode ? exitCode : ERROR_INVALID_DATA);
        auto result = shared->result;
        result.elapsedMs = GetTickCount64() - started;
        return result;
    }
}

class ProbeWorker {
public:
    explicit ProbeWorker(HWND target) : target_(target), desktop_(CurrentDesktopPath()),
        thread_([this] { Loop(); }) {}
    ~ProbeWorker() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
            queued_.reset();
            if (running_) SetEvent(running_);
        }
        ready_.notify_one();
        thread_.join();
    }
    DWORD Submit(ProbeTask task) {
        Handle cancel(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!cancel) return GetLastError();
        {
            std::lock_guard lock(mutex_);
            queued_ = Work{task, std::move(cancel)};
        }
        ready_.notify_one();
        return ERROR_SUCCESS;
    }
    void Cancel() {
        std::lock_guard lock(mutex_);
        queued_.reset();
        if (running_) SetEvent(running_);
    }

private:
    struct Work { ProbeTask task; Handle cancel; };

    void Loop() {
        while (true) {
            Work work;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock, [this] { return stopping_ || queued_.has_value(); });
                if (stopping_) return;
                work = std::move(*queued_);
                queued_.reset();
                running_ = work.cancel.Get();
            }
            const Tick started = GetTickCount64();
            ProbeResult outcome{work.task.Key()};
            try {
                outcome = RunProbe(work.task, desktop_, work.cancel.Get());
            } catch (const std::bad_alloc&) {
                outcome.error = ERROR_NOT_ENOUGH_MEMORY;
                outcome.elapsedMs = GetTickCount64() - started;
            }
            auto* result = new (std::nothrow) ProbeResult(outcome);
            {
                std::lock_guard lock(mutex_);
                running_ = nullptr;
                if (stopping_) { delete result; return; }
            }
            if (result && !PostMessageW(target_, ProbeMessage, 0, reinterpret_cast<LPARAM>(result))) delete result;
        }
    }
    HWND target_{};
    std::wstring desktop_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::optional<Work> queued_;
    HANDLE running_{};
    bool stopping_{};
    std::thread thread_;
};
