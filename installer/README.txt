Jade installer release guide
============================

Build on the configured Windows 11 release workstation from an elevated, native
64-bit console under the provisioning account. Do not start simultaneous builds.

    cd /d D:\ChromiumFrame_Modern\installer
    python -B Build.py --temporary-trust

Use cmd.exe for these two commands. Python 3.12 x64 with pefile and msilib,
Windows PowerShell 5.1, the Windows SDK SignTool 10.0.26100.0 x64, WiX 3.14
with WixUIExtension, Visual Studio 2019 Build Tools with v141 14.16, SDK 7.1A
and the 10.0.10240.0 static UCRT libraries are build dependencies only.
Override WIX314, JADE_VCVARS or JADE_SIGNTOOL with the bin directory, vcvarsall
file or SignTool file when needed. JADE_MSI_VERSION defaults to 1.0.4. Increase
the three-field MSI version for new releases. Each link gets a fresh ProductCode.
The UpgradeCode is F4EF1D92-34F7-4FBC-9B22-74CB2736BC31.

The build consumes the three existing dist_modern layouts and the icon from
vega_rebuild_stuff. It signs work copies and reuses valid Jade signatures.
It checks each cabinet against the expected runtime files, including all locale
packs and third-party shims. It verifies both embedded public certificates, the
native exports and architecture, the UI and action tables, and the complete
GPLv3 license text. GPL-3.0.txt is from https://www.gnu.org/licenses/gpl-3.0.txt.
No private key, loose signing script or build tool belongs in the distribution.
Only the nine first-party PE paths in dist_modern are replaced. Originals of
changed files are retained in work\backups. Publication errors trigger restoration.
The build runs the distribution's /check preflights without registration.
Keep work and certs\private local. Never publish the working directory.

Signing and trust
-----------------

The existing identity must be reused. Only for provisioning a NEW signing
identity in a fresh installer tree without existing certificates, run

    powershell.exe -NoProfile -ExecutionPolicy Bypass -File certs\New-Identity.ps1

The issuer has a code-signing EKU and path length zero. Its nonexportable
private key is deleted after issuance. The publisher PFX is password-protected
with AES256_SHA256, stored under a restricted ACL in certs\private and unlocked
using password.dpapi by the original Windows account. That folder also contains
the root pin. Back up the signing identity securely with the corresponding
Windows DPAPI recovery material. A PFX or password file alone is insufficient.
Do not rotate this identity on a routine rebuild. Plan a new issuer before
the signer expires. The public certificates are in certs. Verify their hashes
independently before granting machine-wide trust.

SignTool uses SHA-1 followed by an appended SHA-256 signature for PE files.
The MSI SIP rejects SignTool /as. Each linked database is signed separately
in two copies. Use Jade-Setup-x86.msi or Jade-Setup-x64.msi for SHA-1 and the
corresponding -SHA256.msi for SHA-256. Install only one copy. These are private
legacy signatures. The certificate chain itself uses SHA-1 for compatibility.
There is no timestamp. A SHA-256 package digest does not change the chain.
Signature policy, expiration and an untrusted root can cause warnings or
rejection. A package cannot establish trust before Windows opens it.

Build.py requires explicit --temporary-trust. Sign.ps1 temporarily imports
the publisher key and trusts the pinned root for signtool verify /pa /all /v.
It removes the added trust and signing key in finally blocks. If a build is
forcibly interrupted, inspect LocalMachine\Root and CurrentUser\My for the
specific public certificate thumbprints. Never remove unrelated certificates.
Verification logs record the work paths. The published file hashes are checked
against those copies. No permanent build-PC trust is required.

Installation
------------

Use the x86 package on 32-bit Windows and the x64 package on 64-bit Windows.
The latter always installs the x86 host as well. VersionNT64 502 selects the
legacy native payload. VersionNT64 600 or greater selects the modern payload.
The native and WOW64 destinations are the Windows Common Files folders under
Jade. There is no folder picker. Install actions require machine privileges.
The wizard uses English WiX graphics and the GPLv3 EULA.
REINSTALLMODE defaults to amus for normal installs and repairs. This forces
all selected payload files to be recopied even for equal or newer versions.
Registry entries and shortcuts are refreshed during repair. Setup does not
set REINSTALL on an initial installation. Registration loads the pinned host
by absolute path with LOAD_WITH_ALTERED_SEARCH_PATH. The MSI log includes
the failing operation, bitness, host path and Win32 error or HRESULT.

For a new install or incoming major upgrade from a mapped drive or UNC path,
JadeStageSource runs once in the client context. It offers Windows Installer
an extra complete copy in a fresh local %TEMP%\Jade-{GUID} folder using
SOURCELIST. This requires free space for one MSI and read access to the
original file at launch. Windows Installer tries its default source first.
On Installer 4.5 and earlier, the cached product database lacks embedded
cabinets. Keep the local copy for repairs if the share may be disconnected.
If staging fails, normal MSI source resolution remains available. Uninstall
and rollback never invoke staging. Deferred actions use embedded certificate
resources and the hash-checked host under each architecture's Common Files.
For setup diagnostics use msiexec /i "Z:\Jade-Setup-x64.msi" /L*V "%TEMP%\Jade-install.log"
and check the first failing action and preceding Jade messages.

The installer requires XP SP3 or NT 5.2 SP2 with IE7 or later on NT 5.x.
Desktop IE targets without the compatibility warning are Windows 7 RTM 7600
(IE8 and IE9), Windows 7 SP1 7601 (IE8 through IE11), Windows 8 9200 (IE10)
and Windows 8.1 9600 (IE11). Other newer combinations require acknowledgement.
Setup silently installs the embedded code-signing root and publisher for all
users. Uninstall removes only matching certificates that Jade recorded adding.
Setup also asks before closing recognized IE and Jade processes. Save work in
all sessions. WM_CLOSE has a ten-second grace period, then remaining matching
processes may be terminated. COM registration calls the pinned host DLL of
each installed bitness directly. No script runtime is used by the installer.

For unattended deployment use JADE_ACCEPT_UNTESTED=1 to acknowledge the
compatibility warning where applicable, and JADE_CLOSE_APPS=1 only when
authorized to force-close applications. Close IE before repair or removal.

Desktop broker registration
---------------------------

Protected Mode, EPM and AppContainer tabs cannot create the profile under
%LOCALAPPDATA%\Jade or write desktop IE history. ModernIEFrameBridge.exe does
this through COM class {17F89288-2976-49F2-AD27-0366E3CD3573}. IE looks up
elevation policies by CLSID for COM servers and by AppName and AppPath for
executables. Setup therefore registers a CLSID policy of 3 for this class on
Vista and later, in both registry views of the x64 package. The executable
policy stays at 1. Helpers that a tab starts itself remain at low integrity.

LaunchPermission and AccessPermission admit the interactive user, SYSTEM and
S-1-15-2-1. From Vista they also carry a low mandatory label. The broker still
compares the caller's user and session for every call. RunAs stays Interactive
User, which printing from Vega also relies on. Setup never changes the ACL of a user's profile. The broker creates and labels
%LOCALAPPDATA%\Jade\User Data for the calling user and package.

IE7 on Vista redirects all Protected Mode writes under LocalAppData, whatever
the ACL. Jade keeps that profile in LocalLow. An existing LocalLow profile on
other systems also stays in use, which preserves cookies and logins.

If a tab still reports 0x80080005, see jade_print.log in %TEMP% for the bridge's
integrity level and the failing step.

Windows 7 and 8.x isolation
--------------------------

From VersionNT 602 (Windows 8 / Server 2012) each installer action grants
inherited read and execute rights for S-1-15-2-1 at its own Common Files\Jade
root. Windows XP, Server 2003, Vista and Windows 7 skip the grant, removal
and both rollback actions. Each native DLL independently checks the OS
before opening the directory. The grant does not confer write access.
The active package SID is used for private storage and IPC on Windows 8.x.
Windows 7's EPM preference is logged separately from actual token membership.

Only after native verification on the corresponding build, set DWORD
EpmValidatedBuild under HKLM\Software\Make It Shine Solutions\Jade to that
decimal Windows build (7601, 9200 or 9600) in the verified registry view.
Repair or register that host to publish CATID_AppContainerCompatible for the
BHO and DocObject. The installer does not set this validation flag. For a
pilot use an isolated VM snapshot and test the registration there first.
Validate both native and WOW64 tabs, EPM and ordinary Protected Mode, profile
persistence and clearing, zone changes, launch under inherited jobs, zoom,
Back/Forward, redirects and native IE exceptions before enabling a release.
Confirm system DirectWrite and the selected ANGLE backend in the child process.
The build matrix is a support target and does not attest to native test results.

Validation and limits
---------------------

out\SHA256SUMS.txt lists the four MSI variants, two native actions, nine signed
payloads and two public certificates. out\unchanged-shims.txt records nine shim
files. See out\verify-*.log, out\packages.txt and out\imports.txt. WiX logs are
in work\x86 and work\x64. ICE30 reports shared x64 destinations that have
mutually exclusive OS conditions. Verify.py tests actual file selections and
rejects destination collisions. ICE61 reflects intentional same-version major
upgrades. Default inputs use the local logs\audit-pe-imports.py, the XP and
Vista x86 export trees, and work\audit\xp and work\audit copies of msi.dll.
The XP VM has Installer 4.5 and Vista RTM has 4.0. For a strict reference run
set JADE_XP_SYSTEM32, JADE_VISTA_SYSTEM32, JADE_NT52_SYSTEM32 and
JADE_VISTA64_SYSTEM32 to the respective native System32 reference directories,
including msi.dll and forwarded dependencies, then run python -B Verify.py.
Without native x64 trees the audit reports a partial cross-check. Three x64
unwind imports are compared with the existing native Jade hosts. This cannot
certify exact x64 OS or Windows Installer 3.1 compatibility.

Before release, test on snapshots of XP SP3, XP x64 or Server 2003 SP2 and
Vista RTM through SP2. Check both IE bitnesses, refusal of unsupported versions,
certificate installation and rollback, file locks, registration, first page rendering,
repair, upgrade, failure rollback, uninstall and preservation of pre-existing
certificates. CheckActions.py only calls read-only gate, consent and planning
actions against a local MSI handle. It never installs Jade.

