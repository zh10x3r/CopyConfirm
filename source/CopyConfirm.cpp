#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include "detector.hpp"
#include "localization.hpp"
#include "color_schemes.hpp"
#include "popup_dialog.hpp"
#include "windows_notification.hpp"

using namespace copyconfirm;

namespace {
constexpr wchar_t AppName[] = L"复制确认";
constexpr UINT CopyMessage = WM_APP + 1;
constexpr UINT ProbeMessage = WM_APP + 2;
constexpr UINT TrayMessage = WM_APP + 3;
constexpr UINT RefreshKeyboardMessage = WM_APP + 4;
constexpr UINT CutMessage = WM_APP + 5;
constexpr UINT ForegroundMessage = WM_APP + 6;
constexpr DWORD KeyboardRefreshIntervalMs = 2000;
constexpr UINT CopyTimer = 1;
constexpr UINT ToastTimer = 2;
constexpr UINT TrayRetryTimer = 3;
constexpr UINT PauseCommand = 101;
constexpr UINT ExitCommand = 102;
constexpr UINT AutoStartCommand = 103;
constexpr UINT PopupSettingsCommand = 104;
constexpr UINT StrictModeCommand = 105;
constexpr UINT ChineseCommand = 201;
constexpr UINT EnglishCommand = 202;
constexpr UINT FirstSchemeCommand = 401;
constexpr UINT LastSchemeCommand = FirstSchemeCommand + SchemeCount - 1;
constexpr ULONGLONG ProbeMagic = 0x43504F5344505232ULL;
constexpr wchar_t StartupRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t StartupValueName[] = L"CopyConfirm";
std::atomic<std::uint64_t> latestAttempt{0};
std::atomic<bool> paused{false};
HWND mainWindow{};
HINSTANCE appInstance{};

class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE value) : value_(value) {}
    ~Handle() { if (value_ && value_ != INVALID_HANDLE_VALUE) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Handle& operator=(Handle&& other) noexcept {
        std::swap(value_, other.value_);
        return *this;
    }
    HANDLE Get() const { return value_; }
    explicit operator bool() const { return value_ && value_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE value_{};
};

DWORD WindowPid(HWND window) {
    DWORD pid{};
    if (window) GetWindowThreadProcessId(window, &pid);
    return pid;
}

std::wstring ExecutablePath() {
    std::vector<wchar_t> buffer(32768);
    const DWORD count = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    return count && count < buffer.size() ? std::wstring(buffer.data(), count) : L"";
}

std::wstring SettingsConfigPath() {
    const std::wstring path = ExecutablePath();
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : path.substr(0, slash + 1) + L"CopyConfirm.ini";
}

Language LoadLanguage(const std::wstring& path) {
    wchar_t value[16] = L"en";
    if (!path.empty()) GetPrivateProfileStringW(L"General", L"Language", L"en",
        value, _countof(value), path.c_str());
    return _wcsicmp(value, L"zh-CN") == 0 ? Language::Chinese : Language::English;
}

bool SaveLanguage(const std::wstring& path, Language language) {
    return !path.empty() && WritePrivateProfileStringW(L"General", L"Language",
        language == Language::English ? L"en" : L"zh-CN", path.c_str());
}

ConfirmationMode LoadConfirmationMode(const std::wstring& path) {
    wchar_t value[16]{};
    if (!path.empty())
        GetPrivateProfileStringW(L"General", L"ClipboardMode", L"", value, _countof(value), path.c_str());
    return _wcsicmp(value, L"strict") == 0 ? ConfirmationMode::Strict : ConfirmationMode::Metadata;
}

bool SaveConfirmationMode(const std::wstring& path, ConfirmationMode mode) {
    return !path.empty() && WritePrivateProfileStringW(L"General", L"ClipboardMode",
        mode == ConfirmationMode::Strict ? L"strict" : L"metadata", path.c_str());
}

struct StartupState {
    bool enabled{};
    LSTATUS error{ERROR_SUCCESS};
};

StartupState ReadStartup(const std::wstring& executable, const std::wstring& keyPath = StartupRunKey) {
    wchar_t command[261]{};
    DWORD bytes = sizeof(command);
    const LSTATUS status = RegGetValueW(HKEY_CURRENT_USER, keyPath.c_str(), StartupValueName,
        RRF_RT_REG_SZ, nullptr, command, &bytes);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return {};
    if (status != ERROR_SUCCESS) return {false, status};
    const std::wstring expected = L"\"" + executable + L"\"";
    return {!executable.empty() && _wcsicmp(command, expected.c_str()) == 0, ERROR_SUCCESS};
}

LSTATUS SetStartup(bool enabled, const std::wstring& executable, const std::wstring& keyPath = StartupRunKey) {
    const std::wstring command = L"\"" + executable + L"\"";
    if (enabled && (executable.empty() || executable.find(L'"') != std::wstring::npos ||
        executable.find(L'\0') != std::wstring::npos)) return ERROR_INVALID_PARAMETER;
    // Windows Run entries are limited to 260 characters, including path quotes.
    if (enabled && command.size() > 260) return ERROR_FILENAME_EXCED_RANGE;
    HKEY key{};
    LSTATUS status = enabled ?
        RegCreateKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, nullptr, REG_OPTION_NON_VOLATILE,
            KEY_SET_VALUE, nullptr, &key, nullptr) :
        RegOpenKeyExW(HKEY_CURRENT_USER, keyPath.c_str(), 0, KEY_SET_VALUE, &key);
    if (!enabled && (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND)) return ERROR_SUCCESS;
    if (status != ERROR_SUCCESS) return status;
    if (enabled) {
        status = RegSetValueExW(key, StartupValueName, 0, REG_SZ,
            reinterpret_cast<const BYTE*>(command.c_str()),
            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        status = RegDeleteValueW(key, StartupValueName);
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    return status;
}

HMENU BuildTrayMenu(Language language, bool isPaused, StartupState startup = {},
                    ConfirmationMode mode = ConfirmationMode::Metadata, UINT scheme = 0) {
    const auto& text = Text(language);
    HMENU menu = CreatePopupMenu();
    if (!menu) return nullptr;
    HMENU languages = CreatePopupMenu();
    if (!languages) { DestroyMenu(menu); return nullptr; }
    bool success = AppendMenuW(languages, MF_STRING, ChineseCommand, L"中文") &&
        AppendMenuW(languages, MF_STRING, EnglishCommand, L"English") &&
        CheckMenuRadioItem(languages, ChineseCommand, EnglishCommand,
            language == Language::English ? EnglishCommand : ChineseCommand, MF_BYCOMMAND) &&
        AppendMenuW(menu, MF_STRING, PauseCommand, isPaused ? text.resume : text.pause);
    if (!success) { DestroyMenu(languages); DestroyMenu(menu); return nullptr; }
    if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(languages), L"language")) {
        DestroyMenu(languages); DestroyMenu(menu); return nullptr;
    }
    HMENU schemes = CreatePopupMenu();
    if (!schemes) { DestroyMenu(menu); return nullptr; }
    for (UINT i = 0; i < SchemeCount; ++i) {
        if (!AppendMenuW(schemes, MF_STRING, FirstSchemeCommand + i, ColorSchemes[i].Name(language))) {
            DestroyMenu(schemes); DestroyMenu(menu); return nullptr;
        }
    }
    if (!CheckMenuRadioItem(schemes, FirstSchemeCommand, LastSchemeCommand, FirstSchemeCommand + scheme, MF_BYCOMMAND) ||
        !AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(schemes), text.colorScheme)) {
        DestroyMenu(schemes); DestroyMenu(menu); return nullptr;
    }
    const UINT startupFlags = MF_STRING | (startup.enabled ? MF_CHECKED : MF_UNCHECKED) |
        (startup.error == ERROR_SUCCESS ? MF_ENABLED : MF_GRAYED);
    const UINT strictFlags = MF_STRING | (mode == ConfirmationMode::Strict ? MF_CHECKED : MF_UNCHECKED);
    if (!AppendMenuW(menu, MF_STRING, PopupSettingsCommand, PopupText(language).menu) ||
        !AppendMenuW(menu, strictFlags, StrictModeCommand, text.strictMode) ||
        !AppendMenuW(menu, startupFlags, AutoStartCommand, text.autoStart) ||
        !AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) ||
        !AppendMenuW(menu, MF_STRING, ExitCommand, text.exit)) {
        DestroyMenu(menu); return nullptr;
    }
    return menu;
}

std::wstring ObjectName(HANDLE object) {
    DWORD bytes{};
    GetUserObjectInformationW(object, UOI_NAME, nullptr, 0, &bytes);
    if (!bytes) return L"";
    std::vector<wchar_t> buffer(bytes / sizeof(wchar_t) + 1);
    if (!GetUserObjectInformationW(object, UOI_NAME, buffer.data(), bytes, &bytes)) return L"";
    return buffer.data();
}

std::wstring CurrentDesktopPath() {
    return ObjectName(GetProcessWindowStation()) + L"\\" +
        ObjectName(GetThreadDesktop(GetCurrentThreadId()));
}

#include "clipboard_probe.inc"

thread_local KeyChord chord;
LRESULT CALLBACK KeyboardCallback(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION) {
        const auto* key = reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
        const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        if (key->vkCode == 'C' || key->vkCode == 'X') {
            const auto shortcut = chord.Feed(key->vkCode, down, (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0,
                (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0,
                (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (key->flags & LLKHF_ALTDOWN),
                ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) != 0,
                (key->flags & LLKHF_INJECTED) != 0, !paused.load());
            if (shortcut == Shortcut::Cut) {
                const auto id = latestAttempt.fetch_add(1) + 1;
                PostMessageW(mainWindow, CutMessage, static_cast<WPARAM>(id), 0);
            } else if (shortcut == Shortcut::Copy) {
                const auto id = latestAttempt.fetch_add(1) + 1;
                const auto now = GetTickCount64();
                const auto source = IdentifyWindow(GetForegroundWindow());
                auto* event = new (std::nothrow) CopyEvent{id, now, GetClipboardSequenceNumber(), source.pid, source.handle};
                if (event && !PostMessageW(mainWindow, CopyMessage, 0, reinterpret_cast<LPARAM>(event))) delete event;
            }
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}

void CALLBACK ForegroundCallback(HWINEVENTHOOK, DWORD, HWND window, LONG, LONG, DWORD, DWORD time) {
    if (mainWindow) SendMessageW(mainWindow, ForegroundMessage, reinterpret_cast<WPARAM>(window), time);
}

class KeyboardThread {
public:
    using InstallHook = decltype(&SetWindowsHookExW);
    using RemoveHook = decltype(&UnhookWindowsHookEx);
    explicit KeyboardThread(DWORD refreshInterval = KeyboardRefreshIntervalMs,
                            InstallHook install = SetWindowsHookExW,
                            RemoveHook remove = UnhookWindowsHookEx,
                            DWORD startupTimeout = 3000, DWORD preQueueDelay = 0)
        : refreshInterval_(refreshInterval), install_(install), remove_(remove),
          startupTimeout_(startupTimeout), preQueueDelay_(preQueueDelay) {}
    bool Start() {
        if (thread_) return installed_.load();
        ready_ = Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        stop_ = Handle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!ready_ || !stop_) { Stop(); return false; }
        thread_ = Handle(CreateThread(nullptr, 0, Entry, this, 0, &threadId_));
        if (!thread_) { Stop(); return false; }
        const bool started = WaitForSingleObject(ready_.Get(), startupTimeout_) == WAIT_OBJECT_0 && installed_.load();
        if (!started) Stop();
        return started;
    }
    ~KeyboardThread() { Stop(); }
    void Stop() {
        // Unlike PostThreadMessage, this also works before PeekMessage has
        // created the thread queue, and before the thread has been scheduled.
        if (stop_) SetEvent(stop_.Get());
        if (thread_) WaitForSingleObject(thread_.Get(), INFINITE);
        thread_ = Handle{};
        ready_ = Handle{};
        stop_ = Handle{};
        threadId_ = 0;
        installed_.store(false);
    }
    bool RequestRefresh() const {
        return thread_ && PostThreadMessageW(threadId_, RefreshKeyboardMessage, 0, 0);
    }
private:
    bool Refresh(HHOOK& hook) {
        // Windows can silently remove a low-level hook after a timeout; the
        // saved HHOOK and installed_ flag cannot detect it. Renew periodically
        // on the owning thread, and retry next tick if installation fails.
        const HHOOK replacement = install_(WH_KEYBOARD_LL, KeyboardCallback, appInstance, 0);
        if (!replacement) return false;
        const HHOOK previous = hook;
        hook = replacement;
        // Install first so a healthy listener has no registration gap. An
        // already removed handle may be recycled for the replacement.
        if (previous && previous != replacement) remove_(previous);
        chord.Synchronize((GetAsyncKeyState('C') & 0x8000) != 0);
        return true;
    }
    static DWORD WINAPI Entry(void* context) {
        auto& self = *static_cast<KeyboardThread*>(context);
        const HANDLE stop = self.stop_.Get();
        if (WaitForSingleObject(stop, self.preQueueDelay_) != WAIT_TIMEOUT) return 0;
        MSG message{};
        PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
        HHOOK hook{};
        const bool hooked = self.Refresh(hook);
        const UINT_PTR timer = hooked ? SetTimer(nullptr, 0, self.refreshInterval_, nullptr) : 0;
        self.installed_.store(hooked && timer != 0);
        SetEvent(self.ready_.Get());
        bool quit = !self.installed_.load();
        while (!quit && MsgWaitForMultipleObjectsEx(1, &stop, INFINITE, QS_ALLINPUT,
                                                   MWMO_INPUTAVAILABLE) == WAIT_OBJECT_0 + 1) {
            while (WaitForSingleObject(stop, 0) == WAIT_TIMEOUT && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) { quit = true; break; }
                if (message.message == RefreshKeyboardMessage ||
                    (message.message == WM_TIMER && !message.hwnd && message.wParam == timer)) {
                    self.Refresh(hook);
                } else {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        if (timer) KillTimer(nullptr, timer);
        if (hook) self.remove_(hook);
        self.installed_.store(false);
        return 0;
    }
    Handle thread_, ready_, stop_;
    DWORD threadId_{};
    std::atomic<bool> installed_{false};
    DWORD refreshInterval_;
    InstallHook install_;
    RemoveHook remove_;
    DWORD startupTimeout_, preQueueDelay_;
};

// Fixed phrases typeset as a single path each, so every PC renders the same weight and spacing.
struct CaptionArt {
    const Gdiplus::PointF* points;
    const BYTE* types;
    int count;
};
#include "caption_art.inc"

class ToastSurface {
public:
    static constexpr int PanelLeft = 4;
    static constexpr int PanelTop = 3;
    static constexpr int PanelHeight = 34;
    static constexpr int PanelWidth = 94;
    static constexpr float PanelRadius = 10.0f;
    static constexpr int IconInset = 10;
    static constexpr int IconDiameter = 20;
    static constexpr int CanvasWidth = PanelWidth + 2 * PanelLeft;
    static constexpr int CanvasHeight = PanelHeight + 8;

    ~ToastSurface() { Reset(); }
    void Reset() {
        if (dc_) {
            SelectObject(dc_, previous_);
            DeleteDC(dc_);
            DeleteObject(bitmap_);
        }
        dc_ = nullptr; bitmap_ = nullptr; pixels_ = nullptr;
    }
    bool Render(UINT dpi, Language language = Language::Chinese,
                const ColorScheme& scheme = ColorSchemes[0]) {
        Reset();
        textFits_ = false;
        const int renderDpi = static_cast<int>(dpi ? dpi : USER_DEFAULT_SCREEN_DPI);
        const float scale = static_cast<float>(renderDpi) / USER_DEFAULT_SCREEN_DPI;
        // Use the same pixel rounding as the panel's work-area placement at fractional scales.
        width = MulDiv(CanvasWidth, renderDpi, USER_DEFAULT_SCREEN_DPI);
        height = MulDiv(CanvasHeight, renderDpi, USER_DEFAULT_SCREEN_DPI);
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        dc_ = CreateCompatibleDC(nullptr);
        bitmap_ = CreateDIBSection(dc_, &info, DIB_RGB_COLORS, &pixels_, nullptr, 0);
        if (!dc_ || !bitmap_) {
            if (dc_) DeleteDC(dc_);
            if (bitmap_) DeleteObject(bitmap_);
            dc_ = nullptr; bitmap_ = nullptr; pixels_ = nullptr;
            return false;
        }
        previous_ = SelectObject(dc_, bitmap_);
        std::memset(pixels_, 0, static_cast<size_t>(width) * height * 4);
        Gdiplus::Bitmap canvas(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels_));
        Gdiplus::Graphics graphics(&canvas);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.ScaleTransform(scale, scale);
        auto rounded = [](Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float radius) {
            const float d = radius * 2;
            path.AddArc(x, y, d, d, 180.0f, 90.0f);
            path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
            path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
            path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
            path.CloseFigure();
        };
        for (int layer = 3; layer >= 1; --layer) {
            Gdiplus::GraphicsPath shadow;
            rounded(shadow, PanelLeft - static_cast<float>(layer), PanelTop + 2.0f - layer,
                PanelWidth + layer * 2.0f, PanelHeight + layer * 2.0f, PanelRadius + layer);
            Gdiplus::SolidBrush shade(Gdiplus::Color(6, 0, 0, 0));
            graphics.FillPath(&shade, &shadow);
        }
        Gdiplus::GraphicsPath panel;
        rounded(panel, PanelLeft, PanelTop, PanelWidth, PanelHeight, PanelRadius);
        Gdiplus::SolidBrush paper{Gdiplus::Color(scheme.background)};
        Gdiplus::Pen border(Gdiplus::Color(scheme.border), 1.0f);
        // Replace the shadow under the panel so the background keeps its exact alpha.
        graphics.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
        graphics.FillPath(&paper, &panel);
        graphics.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
        graphics.DrawPath(&border, &panel);

        // Draw the check at device scale without depending on a font's symbol coverage.
        constexpr float iconX = PanelLeft + IconInset + IconDiameter / 2.0f;
        constexpr float centerY = PanelTop + PanelHeight / 2.0f;
        Gdiplus::SolidBrush badge{Gdiplus::Color(scheme.icon)};
        graphics.FillEllipse(&badge, PanelLeft + IconInset, PanelTop + (PanelHeight - IconDiameter) / 2,
            IconDiameter, IconDiameter);
        Gdiplus::Pen check(Gdiplus::Color(scheme.checkmark), 2.0f);
        check.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
        check.SetLineJoin(Gdiplus::LineJoinRound);
        const Gdiplus::PointF points[]{{iconX - 5, centerY}, {iconX - 1.5f, centerY + 3.5f}, {iconX + 5, centerY - 3.5f}};
        graphics.DrawLines(&check, points, _countof(points));

        const auto& art = language == Language::English ? EnglishCaption : ChineseCaption;
        Gdiplus::GraphicsPath caption(art.points, art.types, art.count, Gdiplus::FillModeWinding);
        constexpr int textLeft = IconInset + IconDiameter + 1;
        constexpr int textRight = PanelWidth - 3;
        const Gdiplus::RectF textBounds(PanelLeft + textLeft, PanelTop, textRight - textLeft, PanelHeight);
        Gdiplus::Matrix position;
        position.Translate(textBounds.X + textBounds.Width / 2, centerY);
        Gdiplus::RectF measured;
        if (caption.GetLastStatus() != Gdiplus::Ok || caption.Transform(&position) != Gdiplus::Ok ||
            caption.GetBounds(&measured) != Gdiplus::Ok) return false;
        textFits_ = measured.Width > 0 && measured.Height > 0 && textBounds.Contains(measured);
        Gdiplus::SolidBrush ink{Gdiplus::Color(scheme.caption)};
        return graphics.FillPath(&ink, &caption) == Gdiplus::Ok && canvas.GetLastStatus() == Gdiplus::Ok;
    }
    bool SavePng(const wchar_t* path) {
        Gdiplus::Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, static_cast<BYTE*>(pixels_));
        const CLSID png{0x557cf406, 0x1a04, 0x11d3, {0x9a, 0x73, 0x00, 0x00, 0xf8, 0x1e, 0xf3, 0x2e}};
        return image.Save(path, &png, nullptr) == Gdiplus::Ok;
    }
    HDC Dc() const { return dc_; }
    bool TextFits() const { return textFits_; }
    int width{}, height{};
private:
    HDC dc_{};
    HBITMAP bitmap_{};
    HGDIOBJ previous_{};
    void* pixels_{};
    bool textFits_{};
};

struct ToastPlacement {
    POINT position;
    SIZE size;
};

std::optional<ToastPlacement> PlaceToast(const RECT& workArea, SIZE canvas, LONG panelBottom, LONG bottomGap) {
    const LONG workWidth = workArea.right - workArea.left;
    if (workWidth <= 0 || workArea.bottom <= workArea.top) return {};
    const LONG x = workArea.left + std::max(0L, (workWidth - canvas.cx) / 2);
    const LONG y = std::max(workArea.top, workArea.bottom - panelBottom - bottomGap);
    // Crop the canvas at the work-area boundary, including the shadow when the gap is zero.
    return ToastPlacement{{x, y}, {std::min(canvas.cx, workArea.right - x),
        std::min(canvas.cy, workArea.bottom - y)}};
}

std::optional<BYTE> ToastOpacity(ULONGLONG age, DWORD durationMs) {
    constexpr ULONGLONG fadeInMs = 120;
    constexpr ULONGLONG fadeOutMs = 180;
    if (age >= durationMs) return {};
    if (age < fadeInMs) return static_cast<BYTE>(age * 255 / fadeInMs);
    const auto remaining = durationMs - age;
    if (remaining < fadeOutMs) return static_cast<BYTE>(remaining * 255 / fadeOutMs);
    return BYTE{255};
}

void RecordDiagnostic(const std::wstring& settingsPath, const char* status, DWORD error, Tick elapsed) {
    char line[160]{};
    const int size = std::snprintf(line, sizeof(line), "%s error=0x%08lX elapsed_ms=%llu\n",
        status, static_cast<unsigned long>(error), static_cast<unsigned long long>(elapsed));
    if (size <= 0 || static_cast<size_t>(size) >= sizeof(line)) return;
    OutputDebugStringA(line);
    if (settingsPath.empty()) return;
    const auto path = settingsPath + L".diagnostics.log";
    Handle file(CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    LARGE_INTEGER current{};
    const LARGE_INTEGER zero{};
    if (!file || !GetFileSizeEx(file.Get(), &current)) return;
    if (current.QuadPart + size > 64 * 1024) {
        if (!SetFilePointerEx(file.Get(), zero, nullptr, FILE_BEGIN) || !SetEndOfFile(file.Get())) return;
    } else if (!SetFilePointerEx(file.Get(), zero, nullptr, FILE_END)) {
        return;
    }
    DWORD written{};
    WriteFile(file.Get(), line, static_cast<DWORD>(size), &written, nullptr);
}

const char* ProbeStatusName(ProbeStatus status) {
    switch (status) {
    case ProbeStatus::Ok: return "probe_ok";
    case ProbeStatus::Busy: return "probe_busy";
    case ProbeStatus::Stale: return "probe_stale";
    case ProbeStatus::WrongOwner: return "probe_wrong_owner";
    case ProbeStatus::NoData: return "probe_no_data";
    case ProbeStatus::Unsupported: return "probe_unsupported";
    case ProbeStatus::Unreadable: return "probe_unreadable";
    case ProbeStatus::Timeout: return "probe_timeout";
    case ProbeStatus::Canceled: return "probe_canceled";
    case ProbeStatus::QueueExpired: return "probe_queue_expired";
    case ProbeStatus::Pending: return "probe_pending";
    case ProbeStatus::StartFailed: return "probe_start_failed";
    }
    return "probe_unknown";
}

struct AppServices {
    decltype(&Shell_NotifyIconW) notifyIcon = Shell_NotifyIconW;
    decltype(&Shell_NotifyIconGetRect) iconRect = Shell_NotifyIconGetRect;
    decltype(&TrackPopupMenuEx) trackMenu = TrackPopupMenuEx;
    decltype(&SetForegroundWindow) activate = SetForegroundWindow;
    decltype(&ShowWindow) showWindow = ShowWindow;
    decltype(&MessageBoxW) messageBox = MessageBoxW;
    decltype(&windows_notification::ShowStartupNotification) startupNotification =
        windows_notification::ShowStartupNotification;
    Snapshot (*snapshot)() = CurrentSnapshot;
    PopupDialogApi popupDialog{};
};

class App {
public:
    explicit App(std::wstring settingsPath = SettingsConfigPath(), std::wstring startupKey = StartupRunKey,
                 AppServices services = {})
        : settingsPath_(std::move(settingsPath)), language_(LoadLanguage(settingsPath_)),
          scheme_(LoadColorScheme(settingsPath_)), popupSettings_(LoadPopupSettings(settingsPath_)),
          mode_(LoadConfirmationMode(settingsPath_)),
          startupKey_(std::move(startupKey)), services_(services) {}
    Language CurrentLanguage() const { return language_; }
    UINT CurrentScheme() const { return scheme_; }
    void ShowStartupNotification() const {
        const Tick started = GetTickCount64();
        const HRESULT result = services_.startupNotification(Text(language_).startupNotice);
        if (FAILED(result))
            RecordDiagnostic(settingsPath_, "startup_notification_failed", static_cast<DWORD>(result),
                GetTickCount64() - started);
    }
    StartupState CurrentStartup() const { return ReadStartup(ExecutablePath(), startupKey_); }
    NOTIFYICONDATAW TrayTooltip() const {
        NOTIFYICONDATAW icon{sizeof(icon)};
        icon.hWnd = window_; icon.uID = 1;
        // Version 4 suppresses the standard hover tooltip unless SHOWTIP is set.
        icon.uFlags = NIF_TIP | NIF_SHOWTIP;
        const auto& text = Text(language_);
        wcscpy_s(icon.szTip, _countof(icon.szTip), paused.load() ? text.pausedTooltip : text.runningTooltip);
        return icon;
    }
    void Attach(HWND window) { window_ = window; }
    void AttachKeyboard(KeyboardThread* keyboard) { keyboard_ = keyboard; }
    bool Initialize(HWND window) {
        window_ = window;
        taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
        WNDCLASSEXW toastClass{sizeof(toastClass)};
        toastClass.lpfnWndProc = DefWindowProcW;
        toastClass.hInstance = appInstance;
        toastClass.lpszClassName = L"CopyConfirm.Toast.1";
        if (!RegisterClassExW(&toastClass)) return false;
        toast_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_NOACTIVATE |
            WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT, toastClass.lpszClassName, L"",
            WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, appInstance, nullptr);
        if (!toast_ || !AddClipboardFormatListener(window_)) return false;
        listening_ = true;
        foregroundHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr,
            ForegroundCallback, 0, 0, WINEVENT_OUTOFCONTEXT);
        if (!foregroundHook_) return false;
        RestoreTray();
        return true;
    }
    void Shutdown() {
        if (keyboard_) keyboard_->Stop();
        InvalidatePending();
        if (foregroundHook_) {
            UnhookWinEvent(foregroundHook_);
            foregroundHook_ = nullptr;
        }
        worker_.reset();
        if (listening_) RemoveClipboardFormatListener(window_);
        listening_ = false;
        KillTimer(window_, ToastTimer);
        KillTimer(window_, TrayRetryTimer);
        trayRetryArmed_ = false;
        if (toast_) {
            DestroyWindow(toast_);
            toast_ = nullptr;
            UnregisterClassW(L"CopyConfirm.Toast.1", appInstance);
        }
        if (trayRegistered_) {
            auto icon = TrayTooltip();
            services_.notifyIcon(NIM_DELETE, &icon);
            trayRegistered_ = false;
        }
    }
    LRESULT Message(UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == taskbarCreated_ && taskbarCreated_) { RestoreTray(); return 0; }
        switch (message) {
        case CopyMessage: {
            std::unique_ptr<CopyEvent> copy(reinterpret_cast<CopyEvent*>(lParam));
            if (!copy || paused.load() || suspended_ || copy->id != latestAttempt.load()) return 0;
            CancelPending();
            HideToast();
            if (!foreground_.LeftSince(*copy)) gate_.Begin(*copy, mode_);
            ObserveCopy();
            return 0;
        }
        case CutMessage:
            if (gate_.Attempt() && gate_.Attempt()->id < wParam) CancelPending();
            if (wParam == latestAttempt.load() && confirmedSequence_) HideToast();
            return 0;
        case ForegroundMessage:
            foreground_.Record(static_cast<std::uintptr_t>(wParam), static_cast<DWORD>(lParam));
            if (gate_.Attempt() && foreground_.LeftSince(*gate_.Attempt())) CancelPending();
            return 0;
        case WM_CLIPBOARDUPDATE:
            if (visible_ && ToastClipboardChanged()) HideToast();
            ObserveCopy();
            return 0;
        case ProbeMessage: {
            std::unique_ptr<ProbeResult> result(reinterpret_cast<ProbeResult*>(lParam));
            if (!result) return 0;
            if (ActiveCopy() && result->key.attempt == gate_.Attempt()->id)
                ApplyCopyStep(gate_.Complete(GetTickCount64(), *result, services_.snapshot()));
            if (mode_ == ConfirmationMode::Strict)
                RecordDiagnostic(settingsPath_, ProbeStatusName(result->status), result->error, result->elapsedMs);
            return 0;
        }
        case WM_TIMER:
            if (wParam == CopyTimer && ActiveCopy()) {
                const auto now = GetTickCount64();
                if (gate_.Expired(now)) CancelPending();
                else if (const auto wake = gate_.WakeAt(); wake && now >= *wake) ObserveCopy();
            }
            if (wParam == ToastTimer) AnimateToast();
            if (wParam == TrayRetryTimer && trayRetryArmed_) RetryTray();
            return 0;
        case TrayMessage: {
            const UINT event = LOWORD(lParam);
            if (!editingPopupSettings_ && !showingTrayMenu_ &&
                (event == WM_CONTEXTMENU || event == WM_RBUTTONUP || event == NIN_KEYSELECT))
                TrayMenu(event, wParam);
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wParam) >= FirstSchemeCommand && LOWORD(wParam) <= LastSchemeCommand) {
                const UINT chosen = LOWORD(wParam) - FirstSchemeCommand;
                if (chosen == scheme_) return 0;
                if (SaveColorScheme(settingsPath_, chosen)) {
                    scheme_ = chosen;
                    HideToast();
                } else {
                    services_.messageBox(window_, Text(language_).schemeSaveError, AppName, MB_OK | MB_ICONERROR);
                }
                return 0;
            }
            if (LOWORD(wParam) == PopupSettingsCommand) {
                OpenPopupSettings();
                return 0;
            }
            if (LOWORD(wParam) == StrictModeCommand) {
                ToggleMode();
                return 0;
            }
            if (LOWORD(wParam) == ExitCommand) DestroyWindow(window_);
            if (LOWORD(wParam) == AutoStartCommand) {
                const auto state = CurrentStartup();
                LSTATUS error = state.error;
                if (error == ERROR_SUCCESS) error = SetStartup(!state.enabled, ExecutablePath(), startupKey_);
                if (error == ERROR_SUCCESS) {
                    const auto updated = CurrentStartup();
                    error = updated.error;
                    if (error == ERROR_SUCCESS && updated.enabled == state.enabled) error = ERROR_WRITE_FAULT;
                }
                if (error != ERROR_SUCCESS) {
                    wchar_t detail[512]{};
                    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                        nullptr, static_cast<DWORD>(error), 0, detail, _countof(detail), nullptr);
                    const auto& text = Text(language_);
                    const std::wstring errorMessage = std::wstring(text.autoStartError) + L"\n\n" + detail;
                    services_.messageBox(window_, errorMessage.c_str(), AppName, MB_OK | MB_ICONERROR);
                }
            }
            if (LOWORD(wParam) == PauseCommand) {
                paused.store(!paused.load());
                InvalidatePending();
                HideToast();
                UpdateTooltip();
            }
            if (LOWORD(wParam) == ChineseCommand || LOWORD(wParam) == EnglishCommand) {
                const auto chosen = LOWORD(wParam) == EnglishCommand ? Language::English : Language::Chinese;
                if (chosen != language_) {
                    if (SaveLanguage(settingsPath_, chosen)) {
                        language_ = chosen;
                        HideToast();
                        UpdateTooltip();
                    } else {
                        services_.messageBox(window_, Text(language_).languageSaveError, AppName, MB_OK | MB_ICONERROR);
                    }
                }
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wParam == PBT_APMSUSPEND || wParam == PBT_APMRESUMEAUTOMATIC ||
                wParam == PBT_APMRESUMESUSPEND) {
                suspended_ = wParam == PBT_APMSUSPEND;
                InvalidatePending();
                HideToast();
                if (wParam != PBT_APMSUSPEND && keyboard_) keyboard_->RequestRefresh();
            }
            return TRUE;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wParam) DestroyWindow(window_);
            return 0;
        case WM_DESTROY:
            Shutdown();
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(window_, message, wParam, lParam);
        }
    }
private:
    void CancelPending() {
        gate_.Cancel();
        if (worker_) worker_->Cancel();
        if (window_) KillTimer(window_, CopyTimer);
    }
    void InvalidatePending() {
        latestAttempt.fetch_add(1);
        CancelPending();
    }
    bool ActiveCopy() {
        if (!gate_.Attempt()) return false;
        if (!paused.load() && !suspended_ && gate_.Attempt()->id == latestAttempt.load()) return true;
        CancelPending();
        return false;
    }
    void ObserveCopy() {
        if (ActiveCopy()) ApplyCopyStep(gate_.Observe(GetTickCount64(), services_.snapshot()));
    }
    void ApplyCopyStep(const CopyStep& step) {
        if (step.confirmation)
            ShowToast(reinterpret_cast<HWND>(step.confirmation->sourceWindow), popupSettings_, step.confirmation);
        if (step.probe && ActiveCopy()) {
            const Tick started = GetTickCount64();
            DWORD error = ERROR_SUCCESS;
            try {
                if (!worker_) worker_ = std::make_unique<ProbeWorker>(window_);
                error = worker_->Submit(*step.probe);
            } catch (const std::system_error& failure) {
                error = static_cast<DWORD>(failure.code().value());
            } catch (const std::bad_alloc&) {
                error = ERROR_NOT_ENOUGH_MEMORY;
            }
            if (error != ERROR_SUCCESS) {
                CancelPending();
                RecordDiagnostic(settingsPath_, "probe_queue_failed", error, GetTickCount64() - started);
            }
        }
        const auto now = GetTickCount64();
        if (const auto wake = gate_.WakeAt(); wake && !gate_.Expired(now)) {
            if (!SetTimer(window_, CopyTimer, static_cast<UINT>(*wake > now ? *wake - now : 1), nullptr))
                CancelPending();
        } else {
            CancelPending();
        }
    }
    void ToggleMode() {
        const auto& text = Text(language_);
        const auto next = mode_ == ConfirmationMode::Strict ? ConfirmationMode::Metadata : ConfirmationMode::Strict;
        if (next == ConfirmationMode::Strict &&
            services_.messageBox(window_, text.strictExplanation, text.strictMode,
                MB_YESNO | MB_DEFBUTTON2 | MB_ICONINFORMATION)
                != IDYES) return;
        if (!SaveConfirmationMode(settingsPath_, next)) {
            services_.messageBox(window_, text.modeSaveError, text.strictMode, MB_OK | MB_ICONERROR);
            return;
        }
        mode_ = next;
        InvalidatePending();
        HideToast();
        if (mode_ == ConfirmationMode::Metadata) worker_.reset();
    }
    bool AddTray() {
        auto icon = TrayTooltip();
        icon.uFlags |= NIF_ICON | NIF_MESSAGE;
        icon.uCallbackMessage = TrayMessage;
        icon.hIcon = LoadIconW(appInstance, MAKEINTRESOURCEW(101));
        if (!services_.notifyIcon(NIM_ADD, &icon)) return false;
        icon.uVersion = NOTIFYICON_VERSION_4;
        trayVersion4_ = services_.notifyIcon(NIM_SETVERSION, &icon) != FALSE;
        return true;
    }
    void RestoreTray() {
        trayRegistered_ = false;
        trayVersion4_ = false;
        trayRetry_ = 0;
        RetryTray();
    }
    void RetryTray() {
        constexpr UINT delays[]{250, 500, 1000, 2000, 4000};
        KillTimer(window_, TrayRetryTimer);
        trayRetryArmed_ = false;
        if (trayRegistered_) return;
        trayRegistered_ = AddTray();
        if (!trayRegistered_ && trayRetry_ < _countof(delays))
            trayRetryArmed_ = SetTimer(window_, TrayRetryTimer, delays[trayRetry_++], nullptr) != 0;
    }
    void UpdateTooltip() {
        if (!trayRegistered_) return;
        auto icon = TrayTooltip();
        services_.notifyIcon(NIM_MODIFY, &icon);
    }
    void TrayMenu(UINT event, WPARAM anchor) {
        HMENU menu = BuildTrayMenu(language_, paused.load(), CurrentStartup(), mode_, scheme_);
        if (!menu) return;
        NOTIFYICONIDENTIFIER icon{sizeof(icon)};
        icon.hWnd = window_; icon.uID = 1;
        TPMPARAMS placement{sizeof(placement)};
        POINT point{};
        const bool anchored = SUCCEEDED(services_.iconRect(&icon, &placement.rcExclude));
        if (anchored) {
            const auto& rect = placement.rcExclude;
            point = {rect.left + (rect.right - rect.left) / 2, rect.top + (rect.bottom - rect.top) / 2};
        } else if (trayVersion4_ && (event == NIN_KEYSELECT || event == WM_RBUTTONUP)) {
            point = {GET_X_LPARAM(anchor), GET_Y_LPARAM(anchor)};
        } else {
            GetCursorPos(&point);
        }
        showingTrayMenu_ = true;
        services_.activate(window_);
        const UINT command = static_cast<UINT>(services_.trackMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
            point.x, point.y, window_, anchored ? &placement : nullptr));
        showingTrayMenu_ = false;
        DestroyMenu(menu);
        if (command) PostMessageW(window_, WM_COMMAND, command, 0);
        else {
            auto identity = TrayTooltip();
            services_.notifyIcon(NIM_SETFOCUS, &identity);
        }
        PostMessageW(window_, WM_NULL, 0, 0);
    }
    void OpenPopupSettings() {
        if (editingPopupSettings_) return;
        editingPopupSettings_ = true;
        PopupSettingsDialog dialog(language_, popupSettings_, settingsPath_,
            [this](HWND previewWindow, PopupSettings draft) { return ShowToast(previewWindow, draft); }, services_.popupDialog);
        const INT_PTR result = dialog.Show(appInstance, window_);
        editingPopupSettings_ = false;
        if (visible_ && !confirmedSequence_) HideToast();
        if (result == IDOK) {
            popupSettings_ = dialog.Settings();
        } else if (result == -1) {
            const auto& text = PopupText(language_);
            services_.messageBox(window_, text.openError, text.title, MB_OK | MB_ICONERROR);
        }
    }
    bool ShowToast(HWND source, PopupSettings settings, std::optional<Confirmation> confirmation = std::nullopt) {
        HideToast();
        if (!toast_) return false;
        MONITORINFO monitor{sizeof(monitor)};
        if (!GetMonitorInfoW(MonitorFromWindow(source, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
        const RECT& work = monitor.rcWork;
        // Get the monitor's actual DPI even if the application that copied is DPI-unaware.
        const LONG centerX = work.left + (work.right - work.left) / 2;
        const LONG centerY = work.top + (work.bottom - work.top) / 2;
        if (!SetWindowPos(toast_, nullptr, centerX, centerY, 1, 1, SWP_NOZORDER | SWP_NOACTIVATE)) return false;
        const UINT monitorDpi = GetDpiForWindow(toast_);
        const int dpi = static_cast<int>(monitorDpi ? monitorDpi : USER_DEFAULT_SCREEN_DPI);
        if (!surface_.Render(static_cast<UINT>(dpi), language_, ColorSchemes[scheme_])) return false;
        const auto placement = PlaceToast(work, {surface_.width, surface_.height},
            MulDiv(ToastSurface::PanelTop + ToastSurface::PanelHeight, dpi, USER_DEFAULT_SCREEN_DPI),
            MulDiv(settings.bottomGap, dpi, USER_DEFAULT_SCREEN_DPI));
        if (!placement) return false;
        placement_ = *placement;
        if (!PaintToast(0) || !SetTimer(window_, ToastTimer, 16, nullptr)) return false;
        if (confirmation) {
            const auto snapshot = services_.snapshot();
            if (!ActiveCopy() || !gate_.Confirm(GetTickCount64(), *confirmation, latestAttempt.load(), snapshot) ||
                confirmation->attempt != latestAttempt.load()) {
                KillTimer(window_, ToastTimer);
                return false;
            }
        }

        // An empty sequence marks a preview, which is independent of clipboard changes.
        confirmedSequence_ = confirmation ? std::optional<DWORD>{confirmation->sequence} : std::nullopt;
        toastDurationMs_ = settings.DurationMs();
        toastStarted_ = GetTickCount64();
        visible_ = true;
        services_.showWindow(toast_, SW_SHOWNOACTIVATE);
        return true;
    }
    bool PaintToast(BYTE opacity) {
        POINT origin{};
        BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
        return UpdateLayeredWindow(toast_, nullptr, &placement_.position, &placement_.size,
            surface_.Dc(), &origin, 0, &blend, ULW_ALPHA) != FALSE;
    }
    bool ToastClipboardChanged() const {
        return confirmedSequence_ && GetClipboardSequenceNumber() != *confirmedSequence_;
    }
    void AnimateToast() {
        if (!visible_) return;
        const auto opacity = ToastOpacity(GetTickCount64() - toastStarted_, toastDurationMs_);
        if (!opacity || ToastClipboardChanged() || !PaintToast(*opacity)) HideToast();
    }
    void HideToast() {
        if (toast_) services_.showWindow(toast_, SW_HIDE);
        visible_ = false;
        confirmedSequence_.reset();
        if (window_) KillTimer(window_, ToastTimer);
    }
    HWND window_{}, toast_{};
    UINT taskbarCreated_{};
    size_t trayRetry_{};
    CopyGate gate_;
    ForegroundHistory foreground_;
    HWINEVENTHOOK foregroundHook_{};
    std::unique_ptr<ProbeWorker> worker_;
    KeyboardThread* keyboard_{};
    ToastSurface surface_;
    ToastPlacement placement_{};
    ULONGLONG toastStarted_{};
    DWORD toastDurationMs_{};
    std::optional<DWORD> confirmedSequence_;
    bool visible_{}, listening_{};
    bool suspended_{};
    bool trayRegistered_{}, trayVersion4_{}, trayRetryArmed_{}, showingTrayMenu_{};
    bool editingPopupSettings_{};
    std::wstring settingsPath_;
    Language language_;
    UINT scheme_;
    PopupSettings popupSettings_;
    ConfirmationMode mode_;
    std::wstring startupKey_;
    AppServices services_;
};

LRESULT CALLBACK MainWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        static_cast<App*>(create->lpCreateParams)->Attach(window);
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    // WM_NCCREATE arrives before App::Initialize has its window handle.
    if (!app || message == WM_NCCREATE || message == WM_CREATE || message == WM_GETMINMAXINFO)
        return DefWindowProcW(window, message, wParam, lParam);
    return app->Message(message, wParam, lParam);
}

int RunSelfTests(const wchar_t* reportPath);
int RunSmokeTest(const wchar_t* reportPath);
int RunReadOnlyProbeTest(const wchar_t* reportPath);
int RunLanguageTests(const wchar_t* reportPath);
int RunStartupTests(const wchar_t* reportPath);
int RunKeyboardRecoveryTests(const wchar_t* reportPath);
int RunPopupUiTests(const wchar_t* reportPath);
int RunLifecycleTests(const wchar_t* reportPath);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    appInstance = instance;
    int argumentCount{};
    wchar_t** arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    std::vector<std::wstring> args;
    for (int i = 0; arguments && i < argumentCount; ++i) args.emplace_back(arguments[i]);
    if (arguments) LocalFree(arguments);
    if (args.size() == 3 && args[1] == L"--probe")
        return ProbeEntry(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::wcstoull(args[2].c_str(), nullptr, 10))));
    if (args.size() == 2 && args[1] == L"--notification-test")
        return SUCCEEDED(windows_notification::ShowStartupNotification(
            Text(LoadLanguage(SettingsConfigPath())).startupNotice)) ? 0 : 4;
    if (args.size() == 3 && args[1] == L"--self-test") return RunSelfTests(args[2].c_str());
    if (args.size() == 3 && args[1] == L"--read-only-probe-test") return RunReadOnlyProbeTest(args[2].c_str());
    if (args.size() == 3 && args[1] == L"--keyboard-recovery-test") return RunKeyboardRecoveryTests(args[2].c_str());
    Gdiplus::GdiplusStartupInput startup;
    ULONG_PTR graphicsToken{};
    if (Gdiplus::GdiplusStartup(&graphicsToken, &startup, nullptr) != Gdiplus::Ok) return 2;
    if (args.size() >= 2 && (args[1] == L"--render-preview" || args[1] == L"--render-preview-en")) {
        int result = 3;
        const auto language = args[1] == L"--render-preview-en" ? Language::English : Language::Chinese;
        const auto scheme = FindColorScheme(args.size() == 4 ? args[3].c_str() : ColorSchemes[0].key);
        if ((args.size() == 3 || args.size() == 4) && scheme) {
            ToastSurface surface;
            if (surface.Render(144, language, ColorSchemes[*scheme]) && surface.TextFits() &&
                surface.SavePng(args[2].c_str())) result = 0;
        }
        Gdiplus::GdiplusShutdown(graphicsToken);
        return result;
    }
    if (args.size() == 3) {
        int (*test)(const wchar_t*) = nullptr;
        if (args[1] == L"--language-test") test = RunLanguageTests;
        if (args[1] == L"--startup-test") test = RunStartupTests;
        if (args[1] == L"--smoke-test") test = RunSmokeTest;
        if (args[1] == L"--popup-ui-test") test = RunPopupUiTests;
        if (args[1] == L"--lifecycle-test") test = RunLifecycleTests;
        if (test) {
            const int result = test(args[2].c_str());
            Gdiplus::GdiplusShutdown(graphicsToken);
            return result;
        }
    }
    Handle singleInstance(CreateMutexW(nullptr, FALSE, L"Local\\CopyConfirm.Resident.1"));
    if (!singleInstance || GetLastError() == ERROR_ALREADY_EXISTS) {
        Gdiplus::GdiplusShutdown(graphicsToken);
        return 0;
    }
    int exitCode{};
    {
        App app;
        WNDCLASSEXW windowClass{sizeof(windowClass)};
        windowClass.lpfnWndProc = MainWindowProc;
        windowClass.hInstance = instance;
        windowClass.lpszClassName = L"CopyConfirm.Main.1";
        RegisterClassExW(&windowClass);
        mainWindow = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            windowClass.lpszClassName, AppName, WS_OVERLAPPED, 0, 0, 0, 0,
            nullptr, nullptr, instance, &app);
        KeyboardThread keyboard;
        app.AttachKeyboard(&keyboard);
        if (!mainWindow || !app.Initialize(mainWindow) || !keyboard.Start()) {
            const auto& text = Text(LoadLanguage(SettingsConfigPath()));
            MessageBoxW(nullptr, text.startupError, AppName, MB_OK | MB_ICONERROR);
            if (mainWindow && IsWindow(mainWindow)) DestroyWindow(mainWindow);
            exitCode = 1;
        } else {
            app.ShowStartupNotification();
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }
    mainWindow = nullptr;
    MSG leftover{};
    while (PeekMessageW(&leftover, nullptr, CopyMessage, ProbeMessage, PM_REMOVE)) {
        if (leftover.message == CopyMessage) delete reinterpret_cast<CopyEvent*>(leftover.lParam);
        if (leftover.message == ProbeMessage) delete reinterpret_cast<ProbeResult*>(leftover.lParam);
    }
    Gdiplus::GdiplusShutdown(graphicsToken);
    return exitCode;
}

#include "selftest.inc"
#include "popup_ui_selftest.inc"
#include "lifecycle_selftest.inc"
