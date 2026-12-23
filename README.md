# CopyConfirm

A lightweight copy confirmation utility for Windows 10 / 11 (64-bit). Run the EXE directly; it creates a per-user Start menu shortcut so Windows can associate its notifications. It runs without Python, .NET, or third-party DLLs.

[Build this version](#source-code-and-building) · [Upstream releases](https://github.com/zh10x3r/CopyConfirm/releases)

## Color schemes

Right-click the tray icon and open **Color Scheme** (**配色方案**). A dot marks the selected scheme. The choice is saved immediately. To see it without copying anything, open **Popup Settings… → Preview** (**提示设置… → 预览**).

All five schemes use a 94 × 34 px panel with a 10 px corner radius at 100% display scaling. Classic White keeps the original near-white background and charcoal text. The four other schemes use an 80% opaque background with a fine border. The checkmark and text stay fully opaque while the popup is on screen between fades.

The Chinese caption uses [MiSans Medium](https://hyperos.mi.com/font/download) at 14 px with 0.75 px of extra spacing between characters. The English caption uses [Inter Medium](https://rsms.me/inter/) at 15 px. The executable includes both complete captions as scalable artwork. No font installation is needed.

| Scheme | 中文 | English |
| --- | --- | --- |
| Classic White · 经典白 (default) | ![经典白 已复制](preview.png) | ![Classic White Copied](preview-en.png) |
| Graphite × Mint · 石墨黑 × 薄荷绿 | ![石墨黑 已复制](previews/graphite.png) | ![Graphite Copied](previews/graphite-en.png) |
| Forest × Leaf · 森林绿 × 嫩叶绿 | ![森林绿 已复制](previews/forest.png) | ![Forest Copied](previews/forest-en.png) |
| Cobalt × Snow · 钴蓝 × 雪白 | ![钴蓝 已复制](previews/cobalt.png) | ![Cobalt Copied](previews/cobalt-en.png) |
| Glacier × Deep Sea · 冰川青 × 深海蓝 | ![冰川青 已复制](previews/glacier.png) | ![Glacier Copied](previews/glacier-en.png) |

## Usage

1. Double-click `CopyConfirm.exe`. A fresh installation starts in English and remembers your language choice. On startup, the app requests a Windows notification that reads **CopyConfirm is now running** or **软件已经开始运行**. You can find the app's icon in the notification area, including under hidden icons.
2. Select some content and press **Ctrl+C** as usual.
3. When the clipboard update meets the confirmation rules below, the app briefly displays **✓ Copied** or **✓ 已复制** near the bottom of the screen containing the source window. The popup lasts 1.3 seconds by default, including its fade.
4. Right-click the system tray icon to pause or resume notifications, or exit the program.
5. Right-click → **language → 中文** to switch to Chinese, or choose **English** to switch back. The notification, context menu, and tray tooltip follow the saved language choice. The submenu heading always reads **language**, in either interface language.
6. Check **Start with Windows** (**开机自启动** in Chinese) to run the program automatically when you sign in to Windows. Click it again to disable this. The option is off by default and applies to the current user.
7. Open **Popup Settings…** (**提示设置…** in Chinese) from the tray menu to adjust **Bottom Gap** (0–300 pixels at 100% scaling, default 32) and **Popup Duration** (0.5–5.0 seconds, default 1.3). The gap is measured from the panel to the bottom of the display's work area. With a bottom taskbar, 0 aligns the panel with the top of the taskbar. Use **Preview** to try the draft and **OK** to save it. **Restore Defaults** resets the gap and duration fields while keeping your color scheme.
8. To test content readability, explicitly enable **Strict Clipboard Check…** (**严格验证剪贴板…**) in the tray menu. Both modes use the same checkmark and caption. Select the same option again to return to the default confirmation mode.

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

`CopyConfirm.ini` sits next to the executable and stores the language, color scheme, popup preferences, and confirmation mode. A missing or unknown `ColorScheme` in `[General]` defaults to Classic White. Automatic startup uses the current user's Run entry when enabled. The app also maintains a per-user Start menu shortcut for Windows notification attribution.

## Source Code and Building

- `source/CopyConfirm.cpp` implements the Windows interface, keyboard monitoring, clipboard verification, and notification rendering.
- `source/color_schemes.hpp` defines the five palettes, localized scheme names, and saved selection.
- `source/popup_dialog.hpp` and `source/popup_settings.hpp` implement the native settings dialog and its saved preferences.
- `source/windows_notification.hpp` sends the localized Windows startup notification and maintains its per-user Start menu registration.
- `source/detector.hpp` implements the confirmation state machine. `source/clipboard_probe.inc` contains the Win32 metadata and strict helper paths.
- `source/localization.hpp` defines the Chinese and English interface strings.
- `source/caption_art.inc` contains the two ready-to-draw captions. The normal build uses this file directly.
- `source/selftest.inc` and the other `*_selftest.inc` files contain the executable's built-in tests.
- `source/build-msvc.ps1` builds with an existing Visual Studio C++ desktop toolchain and a static C++ runtime.
- `source/CopyConfirm.png` is the approved icon artwork; `source/CopyConfirm.ico` contains the Windows icon at sizes from 16 to 256 pixels.

With either MSYS2 UCRT64 or Visual Studio's C++ desktop tools installed, run the following command in PowerShell:

```powershell
.\source\build.ps1
```

The script first looks for MSYS2 UCRT64 at `C:\msys64\ucrt64\bin\` (or the location passed to `-Toolchain`). If it is unavailable, it finds an installed Visual Studio C++ toolchain. Neither build path installs software. Both produce a standalone x64 executable using a static C++ runtime.

The generated executable is placed in the project root directory, while temporary build files are stored in the system's temporary directory. Git ignores the executable and build caches.

To change the caption artwork, use Python 3.10+ with fontTools and run `python tools/generate_captions.py <font-directory>`. The generator expects `MiSans-Medium.ttf` (MiSans 4.003) and `Inter.ttf` (variable Inter 4.001, weight 500, optical size 14). If the wording changes, update both the generator and `source/localization.hpp`. The build checks that the artwork matches the localized strings.

To export a transparent PNG using the same renderer as the popup, run `CopyConfirm.exe --render-preview preview.png` for Chinese or `CopyConfirm.exe --render-preview-en preview-en.png` for English. An optional final argument selects `classic` (the default), `graphite`, `forest`, `cobalt`, or `glacier`. For example, `CopyConfirm.exe --render-preview previews/cobalt.png cobalt` exports the Chinese blue popup.

Run the automated Windows checks from PowerShell after building.

```powershell
.\validation\run-tests.ps1
```

The runner writes JSON reports under `.build/validation-*`. Clipboard tests run in a separate noninteractive window station and are marked skipped when Windows denies isolation.

## Implementation References

- [Using the Windows Clipboard](https://learn.microsoft.com/en-us/windows/win32/dataxchg/using-the-clipboard)
- [GetClipboardSequenceNumber](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getclipboardsequencenumber)
- [GetClipboardData](https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-getclipboarddata)
- [LowLevelKeyboardProc](https://learn.microsoft.com/en-us/windows/win32/winmsg/lowlevelkeyboardproc)
- [Run and RunOnce registry keys](https://learn.microsoft.com/en-us/windows/win32/setupapi/run-and-runonce-registry-keys)
