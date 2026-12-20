# ModernIEFrame

ModernIEFrame is an ATL Browser Helper Object and windowed ActiveX control for desktop Internet Explorer. It embeds a custom Chromium Content Shell window and routes navigation, errors, popups, and downloads through a direct named pipe. The companion executable keeps shared navigation tickets alive during LCIE process changes and watches browser jobs on older Windows.

## Build and install

Use a Visual Studio developer command prompt with Desktop development with C++, ATL, and a Windows SDK.

```bat
msbuild ModernIEFrame.vcxproj /p:Configuration=Modern /p:Platform=Win32
msbuild ModernIEFrame.vcxproj /p:Configuration=Modern /p:Platform=x64
msbuild ModernIEFrame.vcxproj /p:Configuration=Legacy-x64 /p:Platform=x64
msbuild ModernIEFrame.vcxproj /p:Configuration=Legacy /p:Platform=Win32
```

The build produces `ModernIEFrame.dll` and `ModernIEFrameBridge.exe` under `out\Modern-Win32`, `out\Modern-x64`, `out\Legacy-x64-x64`, or `out\Legacy-Win32`. Both link the static CRT. Win32 uses `/arch:SSE2`. Modern sets `_WIN32_WINNT=0x0501` and Legacy-x64 sets `BUILD_LEGACY_X64` and `_WIN32_WINNT=0x0502`. Legacy Win32 sets `BUILD_LEGACY_IE6` and `_WIN32_WINNT=0x0500`.

Use `/p:PlatformToolset=v141_xp` with the Microsoft XP-targeting toolset and ATL for XP builds. XP SP3 is x86. XP Professional x64 ends at SP2. `BuildLegacy.cmd` provides the Windows 2000 candidate build path from a Visual Studio 2008 SP1 x86 prompt with ATL. The development builds use v141 with Windows SDK 10.0.26100.0. Test Windows 2000 and XP deployments with the intended compiler, SDK, and Content Shell binary. [Microsoft XP targeting documentation](https://learn.microsoft.com/en-us/cpp/build/configuring-programs-for-windows-xp).

1. Keep the 32-bit DLL and bridge in the package root. Place the 64-bit DLL and bridge in x64 or legacy-x64. Each host looks for the Chromium runtime in its own chromium directory first. The 64-bit hosts also accept the shared chromium directory in the package root.
2. Close IE and run install.bat from an elevated prompt under the intended user account. On 64-bit Windows the script registers both COM views. Use install.bat legacy-x64 to select the NT 5.2 host, or add /check to verify package paths without registering.
3. Registration sets IE PreApproved for the BHO and control in each corresponding view. It clears the current user's add-on Flags for these two classes and registers the control's safe categories. The two executable-specific Protected Mode entries request a low-integrity launch. To unregister, use the matching regsvr32.exe with /u for each installed DLL.

The DLL launches Content Shell with a positional target URL, --user-data-dir, --modernie-pipe, and the active Windows UI culture in --lang. The usual endpoint is \\.\pipe\ModernIEFrame_<IE process PID>. Additional instances in the same IE process receive a unique suffix. Always use the exact switch value supplied to the shell.

ModernIEFrame.log records the URL and outcome of each top-level BHO navigation, the blank host DOM write, ActiveX activation, and the Content Shell launch command in %TEMP% or AppData\LocalLow\Temp for Protected Mode. Chromium writes a separate ModernIEFrame-chromium-*.log file in the same directory for each launch.

## Content Shell integration

The [Chromium 160 integration guide](content_shell/CHROMIUM-160.md) covers the drop-in sources, exact patch, build commands and runtime checks. The workspace patch targets `160.0.8166.0` and uses the supplied pipe client. The bridge executable has no role in routine IPC.

Build and deploy the patched shell to enable pipe commands, navigation events, the download proxy, native Flash overlays, a native context menu, and domain blocking. Content Shell's support for individual `chrome://` pages depends on the fork.

## Pipe protocol

The pipe carries UTF-8 bytes and uses one LF-terminated message per line. A line holds up to 16,383 bytes before its LF. Send field values as UTF-8 without an extra escaping or length-prefix layer. URLs should already use URL escaping where the URL itself requires it. Replace literal CR, LF and NUL in titles before sending. A title can contain `|`. On systems with `GetNamedPipeClientProcessId`, the DLL accepts connections from the Content Shell process it launched and rejects remote pipe clients.

| Shell to DLL | Behavior |
| --- | --- |
| `URL\|<url>` | Updates the embedded address field and IE status text |
| `TITLE\|<title>` | Updates the IE document title, limited to 1,024 UTF-16 code units |
| `POPUP\|<url>` | Requests a new IE tab or window |
| `ERROR\|NET\|<code>\|<url>` | Opens the native IE network error resource |
| `ERROR\|TLS\|<code>\|<url>` | Opens the native IE SSL resource and offers an explicit Trident retry |
| `DOWNLOAD\|http://127.0.0.1:<port>/<path>` | Bypasses interception once for that URL and navigates the host IE instance to it |

Error codes can be Chromium names such as `net::ERR_CONNECTION_REFUSED` or signed numeric codes. DLL-to-shell lines are `BACK`, `FORWARD`, `REFRESH`, `STOP`, and `NAV|<url>`.

IE handles attachment prompting, storage, and policy for download handoffs. The DLL requires HTTP, the literal IPv4 loopback address, an explicit port from 1 to 65535, and a slash-prefixed path. Use a fresh URL for each handoff and return an attachment without redirects. The one-time bypass applies to the host BHO, so verify download behavior with the target IE zone, proxy, and tab-process policies.

## Scrollbars and UI language

The ActiveX window uses the system's native horizontal and vertical scrollbars. Content Shell hides its Blink scrollbars and reports the main document's extent, viewport, and offset as `SCROLL_METRICS|<scrollW>|<scrollH>|<viewW>|<viewH>|<scrollX>|<scrollY>`. The host sends `SCROLL_TO|<x>|<y>`. Wheel, keyboard, and script scrolling update the native positions.

The host uses the Windows UI language for its context menu and launch culture. It reads the requested IE language resources, checks the XP MUI paths and Serbian aliases, and falls back through the neutral modules and built-in labels. The same browser culture drives Accept-Language and selects the closest packaged Chromium locale. Install the complete `chromium\locales` directory alongside `content_shell.pak`.

## Navigation tickets and profiles

Top-level HTTP, HTTPS, and supported chrome:// GET navigations use a ticketed about:blank host. The BHO verifies the tab and claims the single-use ticket before starting Content Shell. An existing view receives eligible navigations from the IE address bar. POST navigations stay in IE.

The issuer and receiver share tickets through Local\ModernIEFrame_Tickets and its mutex. The same Windows account and LocalSystem have access. On Vista and later, a Low integrity label lets Protected Mode tabs share the objects. When the issuer cannot publish to the mapping, the fallback publishes a single-use ticket under AppData\LocalLow\Temp. Tickets expire after 30 seconds.

The primary profile is `%APPDATA%\ModernIEFrame\UserData` for IE6 and `%LOCALAPPDATA%\ModernIEFrame\UserData` for IE7–11. Low-integrity processes use the corresponding LocalLow directory. Concurrent tabs use persistent sibling profiles through `UserData-16`. Use the trident: prefix for explicit Trident rendering. Content Shell fills the ActiveX client area and reports its URL to the IE status bar and its title to the tab. Browser commands delivered via IOleCommandTarget, browser app commands, and supported accelerators reach the pipe. The host updates the foreground IE address edit from committed Blink URLs when IE accepts the window message and the user is outside the address band. IE owns the actual location, security indicators, frame commands, and travel history.

## Runtime acceptance checks

Run the intended IE and custom Content Shell builds together. Check initial embedding, back and forward, title updates, a popup, a controlled DNS failure, and a controlled TLS failure. Check a proxy-served attachment and verify that IE prompts for it once while the embedded page stays open. Repeat across an IE8–11 LCIE process switch and in Protected Mode. Windows 11 uses Edge IE mode and has no standalone IE browser. [Microsoft's Windows 11 IE mode guidance](https://support.microsoft.com/en-us/servicing/os/windows/docs/2025/10/smartscreen-deprecation-in-internet-explorer-and-ie-mode-in-windows-11).

Development checks cover all three project builds, UTF-8 pipe round trips, download URL validation, and one-time ticket consumption across x86 and low-integrity x64 processes after the issuer exits. The in-browser download dialog and LCIE transition still require the intended IE and custom Content Shell binaries.
