# Jade

> **Warning / Disclaimer:** This is a **public beta**. Please treat it accordingly and **avoid entering sensitive, financial, or confidential data** at this stage.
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

*Note: Windows 10/11 and their Server equivalents are **not** officially developed or tested, and some features may not work as expected.*
*Coming soon: Support for **Windows 2000**, **Windows XP SP0–SP2**, and **Internet Explorer 6** is planned for future releases.*

## Hardware Requirements

* **CPU (32-bit / x86):** Any **SSE2**-capable processor or newer — e.g., Intel Pentium 4 / Pentium M, AMD Athlon 64 (and their Celeron / Sempron equivalents), VIA C7, as well as early ultra-mobile CPUs such as **Intel Atom** and **VIA C7-M**.
* **CPU (64-bit / x64):** Any 64-bit (`x86-64`) processor (SSE2 is built in on all x64 CPUs).
* **RAM:**
  * **Windows XP:** **512 MB** minimum to launch, **1 GB** recommended for reasonably comfortable single-tab browsing.
  * **Windows Vista and newer:** **1 GB** minimum to launch, **2 GB** recommended for reasonably comfortable single-tab browsing.
* **Graphics (GPU):** Jade will run on **any** graphics card (with software rendering fallback via SwiftShader when needed). For **hardware-accelerated rendering**, the practical minimum is **Intel GMA X3100**, **NVIDIA GeForce 8000 series (Tesla)**, or **AMD/ATI Radeon HD 2000 series (TeraScale)** or newer.

## Main Features

* **Modern Chromium Engine (`Vega`) Inside Native IE:** Embeds Chromium `160.x` (`160.0.8195.44` UA / Client Hints identity) inside IE7–IE11 with native browser chrome (address bar, Back/Forward, Refresh, window frame) and zero extra toolbars.
* **Built-in Adblocker (`Cat`):** Includes **Cat**, an integrated content blocker designed to work similarly to uBlock Origin, with a quick toggle right in the context menu.
* **Native Adobe Flash Player ActiveX Support:** Supports running Adobe Flash Player ActiveX content natively. *Recommendation:* install **Flash Player 10.x**, as the final Flash releases include a built-in timebomb.
* **Smart Trident Passthrough:** Automatically leaves legacy endpoints such as `*.legacyupdate.net` and `sidebar.exe` on native Trident.
* **Native IE-Style Information Bar & Permissions:** Handles site permission prompts (camera, microphone, screen sharing, geolocation, notifications, clipboard, MIDI) via an IE-style Information Bar with support for the user's configured Windows Information Bar system sound. Permissions can be reviewed and changed per site in **Jade Options → Privacy & Security**.
* **Hardware-First GPU with SwiftShader Fallback:** Prefers native hardware acceleration (D3D11 on Windows 7 and newer, Direct3D 9 or OpenGL on XP and Vista). Remembers the method that works, skips one that failed, and automatically falls back to SwiftShader (`--enable-unsafe-swiftshader`) when no suitable 3D acceleration is available.
* **Password Saving & Autofill:** Offers to save logins via an IE-style bar and fills them from a native drop-down list. Only on `https://` pages, never in InPrivate, and not on sensitive sites.
* **InPrivate Support (IE8+):** Uses a temporary profile that is deleted when the last InPrivate tab closes.
* **Pop-up Blocker & IE-Owned Pop-up Windows:** Blocks unwanted pop-ups with a per-site choice and opens allowed ones in their own IE window without toolbars.
* **Native Notifications & Dialogs:** Shows website notifications as classic Windows balloon tips, and page dialogs as native Windows message boxes.
* **Padlock, Certificates & Loading Status:** Shows IE's own padlock and certificate details for secure pages, plus loading progress and link addresses in the status bar.
* **External Links:** Opens links such as `mailto:` in their own program after confirmation, while dangerous link types stay blocked.
* **Diagnostics & Performance Tabs:** Shows system, graphics and audio information, saves an anonymized log report, and includes a small task manager for Vega's processes.
* **Safe Mode:** Offers software rendering after a failed start
* **Essential Browser Workflows:**
  * **Print** (`File -> Print...`, `Ctrl+P`, context menu `Print`) routed through the native Windows print dialog and PDFium rendering.
  * **Save Page As** (`File -> Save As...`, `Ctrl+S`) supporting Complete HTML (with `*_files` folder) and HTML Only.
  * **Find on Page** (`Edit -> Find on this page...`, `Ctrl+F`) with a lightweight native Win32 find bar and match count.
  * **DevTools** (`F12` / context menu `Inspect`), persistent user profile (`%LOCALAPPDATA%\Jade\User Data` / `Local Settings\Application Data\Jade\User Data` on XP/2003), and built-in **Userscripts** support.
  * **Legacy Audio & Widevine Support:** WaveOut fallback / WaveIn support for legacy Windows, plus optional manifest-validated Widevine CDM discovery.
* **Self-Contained WiX MSI Installer:** Available in `x86` and `x64` packages with zero PowerShell/.NET/VBS dependencies, silent self-signed Root CA & TrustedPublisher installation, automatic IE/Vega process closing on upgrades, and an optional **Search Providers** selection screen (Google, DuckDuckGo, Yahoo!, Yandex, Baidu, Brave Search, Qwant, Wikipedia).

## Multilanguage Support

* **Fully Localized Languages:** English, German, Italian, Polish and Russian.
* **Partially Localized Languages:** Other languages shipped with Chromium are supported as well, with an **English fallback** on Jade-specific or non-translated sections.

> **Help Translate Jade:** If you are a native speaker of a partially localized language and would like to provide a full translation, contributions are very welcome and will gladly be included in future releases!

## Known Bugs & Limitations

* **Windows XP x64 BSOD under VirtualBox with WHP / NEM (external hypervisor limitation, not a Jade bug):**
  Jade and Vega are confirmed working on Windows XP Professional x64 (`NT 5.2`) **without WHP**: VirtualBox with native VT-x/AMD-V, VMware, or bare metal. When Windows 11 **VBS / Core Isolation / Hyper-V** is enabled on the host, VirtualBox falls back to WHP (green turtle icon). Its interrupt emulation can then deliver a completion too late, and the guest's `afd.sys` stops Windows (`BugCheck 0x3B`, `afd!AfdBind`). Any program that opens a network socket can trigger this, so it cannot be fixed in Jade.
  *Workaround:* Disable VBS / Core Isolation on the host so that VirtualBox uses native VT-x/AMD-V (this lowers the host's own protection), or use VMware or bare metal.
* **IE10 / IE11 Metro (Immersive Mode) on Windows 8.x *(Won't Fix due to Architectural Limitation)*:**
  Immersive/Metro Internet Explorer on Windows 8.0 and 8.1 is strictly isolated from the rest of the operating system and does not support conventional browser extensions (`BHO` / `DocObject` / MIME filters). Because of this OS-level restriction, **this limitation cannot be fixed at this time** — Jade supports **Desktop IE only** on Windows 8.x.
* **IE Protected Mode Alert:**
  Internet Explorer may occasionally display a Protected Mode warning alert, although much less often than in earlier releases. Checking **"Don't ask me again"** will prevent it from appearing again.
* **InPrivate opens pages in plain IE:**
  Internet Explorer can turn off add-ons in InPrivate mode, including Jade. To allow them, clear **"Disable toolbars and extensions when InPrivate Browsing starts"** in **Internet Options → Privacy**.
* **Software Rendering on Older Graphics Chips:**
  Direct3D 9 acceleration requires Shader Model 3 and hardware vertex processing. Chips without them, such as Intel GMA 900/950, are expected to use the slower SwiftShader renderer.
* **Installer Signatures Without Timestamp:**
  Windows may warn about or reject the installers after the signing certificate expires. Compare the SHA-256 checksums on the release page before installing.

## Building from Source
  
Use a Windows build machine with Git, Chromium depot_tools, the Chromium toolchain and Windows SDK required by the pinned checkout, and Visual Studio with ATL and the v141_xp toolset for Win32 and x64. Installer packaging uses WiX 3.14, Windows SDK SignTool and Python 3.12 x64 with pefile and msilib.

Create a Chromium gclient checkout at chromium/src, sync the revision in [the patch manifest](patches/MANIFEST.md), and apply each patch at the root of its listed repository. [Build notes](patches/BUILD_NOTES.md) provide the commands, exact GN arguments and external runtime prerequisites.

Generate and build ModernShell_x86, ModernShell_x64 and ModernShell_legacy_x64 with GN and Siso. Chromium emits content_shell.exe. The release staging script validates it and stages it as vega.exe. Build Modern|Win32, Modern|x64 and Legacy-x64|x64 from host/ModernIEFrame.vcxproj with v141_xp. The host's project reference also builds ModernIEFrameBridge.exe.

Vega is based on Chromium's content_shell. Jade's hardening patches target the baseline Chromium security level relative to stock content_shell. This is a hardening goal, not a verified security equivalence claim. Jade is a public beta, and unsupported Windows versions lack current OS security fixes.

Prebuilt signed installers are published separately under GitHub Releases. Repository commits contain source and build inputs without signing certificates, private keys or release binaries.
