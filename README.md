# Jade

> **Warning / Disclaimer:** This is an **early experimental release**. Please treat it accordingly and **avoid entering sensitive, financial, or confidential data** at this stage.
>
> If you encounter any bugs during testing that you would like to see fixed, please report them with detailed descriptions on **GitHub Issues**. All issues will be carefully reviewed and used to build the fix roadmap for future releases.

---

<p align="center">
  <img src="screenshots/IE8_XP64.png" width="49%" alt="Windows XP IE8" />
  <img src="screenshots/IE9_Vista.png" width="49%" alt="Windows Vista IE9" />
  <img src="screenshots/IE11_Win7.png" width="49%" alt="Windows 7 IE11" />
  <img src="screenshots/IE11_Win8.png" width="49%" alt="Windows 8.1 IE11" />
  <img src="screenshots/IE7_Vista_SP1.png" width="49%" alt="Windows Vista SP1 IE7" />
  <img src="screenshots/Jade_Options.png" width="49%" alt="Jade Options" />
</p>


**Jade** is a native Internet Explorer ActiveX Document (`DocObject`) and MIME Filter host layer that embeds the modern **Vega** (based on Chromium `160`) lightweight rendering engine directly inside Internet Explorer, keeping IE's native UI chrome intact.

## Supported Systems & Browsers

Jade supports the following Windows and Internet Explorer combinations (the MSI installer enforces OS/SP and IE minimums):

| Operating System | Architectures | Supported IE Versions |
| --- | --- | --- |
| **Windows XP SP3** (NT 5.1, build `5.1.2600.5512`+) | x86 | IE7, IE8 |
| **Windows XP Professional x64 / Server 2003 SP2** (NT 5.2, build `5.2.3790.3959`+) | x86, x64 (`legacy-x64`) | IE7, IE8 |
| **Windows Vista** (NT 6.0, SP0–SP2) | x86, x64 | IE7, IE8, IE9 |
| **Windows 7 RTM / SP1** (NT 6.1, builds `7600` / `7601`) | x86, x64 | IE8, IE9 *(RTM)*, IE8–IE11 *(SP1)* |
| **Windows 8.0** (NT 6.2, build `9200`) | x86, x64 | IE10 *(Desktop IE only)* |
| **Windows 8.1** (NT 6.3, build `9600`) | x86, x64 | IE11 *(Desktop IE only)* |

*Note: Windows 10 and Windows 11 are not supported and are blocked by the installer.*
*Coming soon: Support for **Windows 2000**, **Windows XP SP0–SP2**, and **Internet Explorer 6** is planned for future releases.*

## Main Features

* **Modern Chromium Engine (`Vega`) Inside Native IE:** Embeds Chromium `160.x` (`160.0.8195.44` UA / Client Hints identity) inside IE7–IE11 with native browser chrome (address bar, Back/Forward, Refresh, window frame) and zero extra toolbars.
* **Built-in Adblocker (`Cat`):** Includes **Cat**, an integrated content blocker designed to work similarly to uBlock Origin, with a quick toggle right in the context menu.
* **Native Adobe Flash Player ActiveX Support:** Supports running Adobe Flash Player ActiveX content natively. *Recommendation:* install **Flash Player 10.x**, as the final Flash releases include a built-in timebomb.
* **Smart Trident Passthrough:** Automatically leaves legacy endpoints such as `*.legacyupdate.net` and `sidebar.exe` on native Trident.
* **Native IE-Style Information Bar & Permissions:** Handles site permission prompts (camera, microphone, screen sharing, geolocation, notifications, clipboard, MIDI) via an IE-style Information Bar with per-origin Allow/Block persistence and support for the user's configured Windows Information Bar system sound.
* **Hardware-First GPU with SwiftShader Fallback:** Prefers native hardware acceleration (D3D11 on Vista+, hardware OpenGL ICD on XP/2003) and automatically falls back to SwiftShader (`--enable-unsafe-swiftshader`) when no 3D acceleration is available.
* **Essential Browser Workflows:**
  * **Print** (`File -> Print...`, `Ctrl+P`, context menu `Print`) routed through the native Windows print dialog and PDFium rendering.
  * **Save Page As** (`File -> Save As...`, `Ctrl+S`) supporting Complete HTML (with `*_files` folder) and HTML Only.
  * **Find on Page** (`Edit -> Find on this page...`, `Ctrl+F`) with a lightweight native Win32 find bar and match count.
  * **DevTools** (`F12` / context menu `Inspect`), persistent user profile (`%LOCALAPPDATA%\Jade\User Data` / `Local Settings\Application Data\Jade\User Data` on XP/2003), and built-in **Userscripts** support.
  * **Legacy Audio & Widevine Support:** WaveOut fallback / WaveIn support for legacy Windows, plus optional manifest-validated Widevine CDM discovery.
* **Self-Contained WiX MSI Installer:** Available in `x86` and `x64` packages with zero PowerShell/.NET/VBS dependencies, silent self-signed Root CA & TrustedPublisher installation, automatic IE/Vega process closing on upgrades, and an optional **Search Providers** selection screen (Google, DuckDuckGo, Yahoo!, Yandex, Baidu, Brave Search, Qwant, Wikipedia).

## Multilanguage Support

* **Fully Localized Languages:** English, German, Polish and Russian.
* **Partially Localized Languages:** Other languages shipped with Chromium are supported as well, with an **English fallback** on Jade-specific or non-translated sections.

> **Help Translate Jade:** If you are a native speaker of a partially localized language and would like to provide a full translation, contributions are very welcome and will gladly be included in future releases!

## Known Bugs & Limitations

* **Windows XP x64 BSOD under VirtualBox with WHP (Native Execution Manager):**
  When running a Windows XP Professional x64 (`NT 5.2`) guest in VirtualBox with Windows 11 **VBS / Core Isolation / Hyper-V** enabled (the green turtle WHP/NEM icon), VirtualBox's hypervisor translation can trigger a kernel BSOD (`BugCheck 0x3B` in `afd.sys` / `afd!AfdBind`, faulting process `svchost.exe` DNS Client) during network requests initiated by IE.
  *Workaround:* Disable VBS / Core Isolation on the Windows 11 host so VirtualBox uses hardware VT-x/AMD-V, or use VMware.
* **IE10 / IE11 Metro (Immersive Mode) on Windows 8.x *(Won't Fix due to Architectural Limitation)*:**
  Immersive/Metro Internet Explorer on Windows 8.0 and 8.1 is strictly isolated from the rest of the operating system and does not support conventional browser extensions (`BHO` / `DocObject` / MIME filters). Because of this OS-level restriction, **this limitation cannot be fixed at this time** — Jade supports **Desktop IE only** on Windows 8.x.
* **Focus Handoff Between IE and Jade Frame:**
  Occasionally, keyboard focus handoff between Internet Explorer's frame (e.g., address bar) and the embedded Jade/Vega view may behave inconsistently or require clicking into the page again or sometimes refreshing it.
* **IE7 Hanging on `runonce.msn.com`:**
  On first launch, IE7 may try to load `runonce.msn.com` (which has been retired for years) and appear to hang on that tab.
  *Workaround:* Open a new tab and continue browsing there. Once IE7's load attempt on the `runonce` tab times out and gives up, IE will release the lock and allow you to close that tab.
* **IE Protected Mode Alert on First Run:**
  On first launch, Internet Explorer may display a Protected Mode warning alert. Checking **"Don't ask me again"** will prevent this alert from appearing on subsequent runs.

## Building from Source
  
Use a Windows build machine with Git, Chromium depot_tools, the Chromium toolchain and Windows SDK required by the pinned checkout, and Visual Studio with ATL and the v141_xp toolset for Win32 and x64. Installer packaging uses WiX 3.14, Windows SDK SignTool and Python 3.12 x64 with pefile and msilib.

Create a Chromium gclient checkout at chromium/src, sync the revision in [the patch manifest](patches/MANIFEST.md), and apply each patch at the root of its listed repository. [Build notes](patches/BUILD_NOTES.md) provide the commands, exact GN arguments and external runtime prerequisites.

Generate and build ModernShell_x86, ModernShell_x64 and ModernShell_legacy_x64 with GN and Siso. Chromium emits content_shell.exe. The release staging script validates it and stages it as vega.exe. Build Modern|Win32, Modern|x64 and Legacy-x64|x64 from host/ModernIEFrame.vcxproj with v141_xp. The host's project reference also builds ModernIEFrameBridge.exe.

Vega is based on Chromium's content_shell. Jade's hardening patches target the baseline Chromium security level relative to stock content_shell. This is a hardening goal, not a verified security equivalence claim. Jade is an early experimental release, and unsupported Windows versions lack current OS security fixes.

Prebuilt signed installers are published separately under GitHub Releases. Repository commits contain source and build inputs without signing certificates, private keys or release binaries.

