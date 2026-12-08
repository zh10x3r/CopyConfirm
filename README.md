# CopyConfirm

A lightweight copy confirmation utility for Windows 10 / 11 (64-bit). Run the EXE directly; it creates a per-user Start menu shortcut so Windows can associate its notifications. It runs without Python, .NET, or third-party DLLs.

[Download the latest CopyConfirm.exe](https://github.com/zh10x3r/CopyConfirm/releases/latest/download/CopyConfirm.exe) · [View all releases](https://github.com/zh10x3r/CopyConfirm/releases)

Chinese:

![Chinese copy confirmation](preview.png)

English:

![English copy confirmation](preview-en.png)

## Usage

1. Double-click `CopyConfirm.exe`. A fresh installation starts in English and remembers your language choice. On startup, the app requests a Windows notification that reads **CopyConfirm is now running** or **软件已经开始运行**. You can find the app's icon in the notification area, including under hidden icons.
2. Select some content and press **Ctrl+C** as usual.
3. When the clipboard update meets the confirmation rules below, the app briefly displays **Clipboard updated** or **剪贴板已更新** near the bottom of the screen containing the source window. The popup lasts 1.3 seconds by default, including its fade.
4. Right-click the system tray icon to pause or resume notifications, or exit the program.
5. Right-click → **language → 中文** to switch to Chinese, or choose **English** to switch back. The notification, context menu, and tray tooltip follow the saved language choice. The submenu heading always reads **language**, in either interface language.
6. Check **Start with Windows** (**开机自启动** in Chinese) to run the program automatically when you sign in to Windows. Click it again to disable this. The option is off by default and applies to the current user.
7. Open **Popup Settings…** (**提示设置…** in Chinese) from the tray menu to adjust **Bottom Gap** (0–300 pixels at 100% scaling, default 32) and **Popup Duration** (0.5–5.0 seconds, default 1.3). The gap is measured from the white panel to the bottom of the display's work area. With a bottom taskbar, 0 aligns the panel with the top of the taskbar. Use **Preview** to try the draft and **OK** to save it. **Restore Defaults** fills in the original values.
8. To test content readability, explicitly enable **Strict Clipboard Check…** (**严格验证剪贴板…**) in the tray menu. A successful check displays **Clipboard readable** or **剪贴板内容可读**. Select the same option again to return to the default confirmation mode.

Hover over the tray icon to see the current notification state in the selected language. English tooltips read **CopyConfirm · Running** or **CopyConfirm · Not running**; "Not running" means notifications are paused. The tooltip updates after changing the language or pausing/resuming notifications.

The keyboard listener renews its registration every two seconds and immediately after sleep resumes. This allows notifications to recover if Windows silently removes the low-level keyboard hook. A failed renewal is retried automatically.

Keep the executable in a permanent folder when using automatic startup. If you move it, select **Start with Windows** again from the new location.

The program confirms copies initiated by a physical **Ctrl+C** without Shift, Alt, or Win. It passes the shortcut through to the active window.

## Confirmation Rules

The app records the attempt time, exact foreground window, its process, and the clipboard sequence as the shortcut goes through. It checks immediately and again when Windows sends a clipboard update, within a total 1.8-second window. The default check requires all of the following.

- The clipboard sequence differs from the sequence recorded at Ctrl+C.
- The clipboard owner's process matches the recorded foreground process, and Windows reports at least one supported format.
- The exact foreground window, the clipboard sequence, and the current attempt still match just before the popup is shown.

A new Ctrl+C replaces the previous pending attempt. Ctrl+X, changing foreground windows, pausing notifications, suspending Windows, and quitting cancel the attempt. Two windows of the same application are tracked separately.

Supported formats include common text and file lists, bitmaps, metafiles, HTML, RTF, PNG and JFIF. Copying the same text again can qualify if the application writes a fresh clipboard version. Windows can defer the sequence change for delayed-rendered data until something requests that data. The default mode reads format availability without opening the clipboard or requesting the data.

Strict mode additionally checks that it can read a supported format. A helper process may briefly hold the clipboard while Windows supplies the requested data. Its queue wait is capped at 200 ms and each probe at 750 ms within the 1.8-second observation window, with up to 100 ms for termination to settle. A busy clipboard is retried with backoff. If a delayed read advances the sequence, the app confirms only when the version actually read is still current. Readability applies to the inspected format. The receiving application determines whether it can paste that format.

## When Notifications May Not Appear

- The application reuses existing clipboard data for identical content instead of performing a new write.
- The clipboard write is performed by another process, a clipboard manager, or a Remote Desktop agent.
- The data is available only in application-specific private formats, or data generation exceeds the observation or reading timeout.
- The user switches windows, clears the clipboard, or starts another copy or cut.
- Permission restrictions or a secure desktop prevent the program from monitoring the application's operations.

A copy can succeed silently when the clipboard change cannot be attributed to the shortcut inside the observation window.

## Data Handling

Both confirmation modes leave clipboard data in place. The default mode checks metadata. Strict mode reads only to verify format readability and sends status and version metadata back through shared memory. The app stores no copied content or clipboard history and makes no network requests.

Startup notification failures and strict probe results are logged in `CopyConfirm.ini.diagnostics.log` with a status, error code, and elapsed time. The log is limited to 64 KiB. The app continues confirming copies when Windows rejects the startup notice.

`CopyConfirm.ini` sits next to the executable and stores the language, popup preferences, and confirmation mode. Older files retain their saved language and popup preferences and use the default mode until strict mode is selected. Automatic startup uses the current user's Run entry when enabled. The app also maintains a per-user Start menu shortcut for Windows notification attribution.

## Source Code and Building

- `source/CopyConfirm.cpp` implements the Windows interface, keyboard monitoring, clipboard verification, and notification rendering.
- `source/popup_dialog.hpp` and `source/popup_settings.hpp` implement the native settings dialog and its saved preferences.
- `source/windows_notification.hpp` sends the localized Windows startup notification and maintains its per-user Start menu registration.
- `source/detector.hpp` implements the confirmation state machine. `source/clipboard_probe.inc` contains the Win32 metadata and strict helper paths.
- `source/localization.hpp` defines the Chinese and English interface strings and fonts.
- `source/selftest.inc` and the other `*_selftest.inc` files contain the executable's built-in tests.
- `source/build-msvc.ps1` builds with an existing Visual Studio C++ desktop toolchain and a static C++ runtime.
- `source/CopyConfirm.png` is the approved icon artwork; `source/CopyConfirm.ico` contains the Windows icon at sizes from 16 to 256 pixels.

With either MSYS2 UCRT64 or Visual Studio's C++ desktop tools installed, run the following command in PowerShell:

```powershell
.\source\build.ps1
```

The script first looks for MSYS2 UCRT64 at `C:\msys64\ucrt64\bin\` (or the location passed to `-Toolchain`). If it is unavailable, it finds an installed Visual Studio C++ toolchain. Neither build path installs software. Both produce a standalone x64 executable using a static C++ runtime.

The generated executable is placed in the project root directory, while temporary build files are stored in the system's temporary directory. Git ignores the executable and build caches.

## Validation

Run the Windows x64 build and its checks from PowerShell.

```powershell
.\source\build.ps1 -BuildDirectory .\.build\msvc
.\validation\run-tests.ps1
```

The validation script writes one JSON report per test group plus `summary.json` in a fresh `.build\validation-*` directory. It exercises the copy state machine, native Edit copy and paste, the strict helper, pause and resume, settings, the tray menu, and the native popup dialog. It also tests report write failures and the MSVC environment on successful builds, directory creation failures, and compiler failures.

Clipboard writes are permitted only after the fixture connects to a separate, noninteractive window station and verifies that its clipboard is empty. Windows may deny that setup, in which case the integration cases are marked skipped. The registry test uses a temporary key unrelated to automatic startup. The suite drives hidden controls, uses synthetic shell and power events, and tests the real keyboard hook's installation and recovery without injecting keyboard input. A real Explorer restart, sleep cycle, and interactive multi-monitor session require separate desktop testing.

The older release reports and the v1.2.5 keyboard listener investigation remain in `validation/`.

## Implementation References

- [Using the Windows Clipboard](https://learn.microsoft.com/en-us/windows/win32/dataxchg/using-the-clipboard)
- [GetClipboardSequenceNumber](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getclipboardsequencenumber)
- [GetClipboardData](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getclipboarddata)
- [LowLevelKeyboardProc](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc)
- [Run and RunOnce registry keys](https://learn.microsoft.com/en-us/windows/win32/setupapi/run-and-runonce-registry-keys)
