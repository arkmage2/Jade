# Build notes

## Chromium checkout and patches

Use Chromium branch 8166 at commit 2618d6374589d9c37d46949b0d3d19eca029e81a (160.0.8166.0). The declared browser version in Jade can differ from the actual source revision. Use the manifest for dependency patch base commits. Run these commands from a new copy of this repository with depot_tools on PATH.

~~~powershell
$jade = (Get-Location).Path
$base = '2618d6374589d9c37d46949b0d3d19eca029e81a'
New-Item -ItemType Directory -Path "$jade/chromium" -Force | Out-Null
Set-Location "$jade/chromium"
gclient config --unmanaged https://github.com/chromium/chromium.git
if ($LASTEXITCODE) { throw 'gclient config failed' }
gclient sync --revision "src@$base" --nohooks
if ($LASTEXITCODE) { throw 'gclient sync failed' }
foreach ($row in Get-Content "$jade/patches/patches.tsv") {
    $subdir, $revision, $patch = $row -split "`t"
    $checkout = Join-Path "$jade/chromium/src" $subdir
    if ((git -C $checkout rev-parse HEAD) -ne $revision) {
        throw "Unexpected revision in $checkout"
    }
    git -C $checkout apply --check "$jade/patches/$patch"
    if ($LASTEXITCODE) { throw "Patch check failed for $patch" }
    git -C $checkout apply "$jade/patches/$patch"
    if ($LASTEXITCODE) { throw "Patch failed for $patch" }
}
gclient runhooks
if ($LASTEXITCODE) { throw 'gclient hooks failed' }
~~~

## Vega

The files under [gn](gn) are exact snapshots of the three active args.gn files. The legacy x64 configuration uses jade_legacy_x64 = true. Patched compiler and linker configuration supplies the legacy Windows subsystem baseline and runtime compatibility code. GN args alone do not backport Chromium. The hosted GPU probe prefers native D3D11, hardware OpenGL or hardware Direct3D 9 when supported. Its software fallback uses --use-gl=angle --use-angle=swiftshader --enable-unsafe-swiftshader. The fallback runs in software and carries SwiftShader's security and performance tradeoffs.

The x86 GN build consumes an AMD64 WOW64 sandbox helper at sandbox/win/wow_helper/wow_helper.exe. Build this from the included patch's wow_helper sources and legacy project, or supply your previously verified helper locally before building. The PE file is excluded. The patched ANGLE build also takes a locally provisioned D3DCompiler_43.dll at third_party/angle/modernie_d3d/x86/D3DCompiler_43.dll and third_party/angle/modernie_d3d/x64/D3DCompiler_43.dll for the corresponding targets. Use the correct architecture for each input. External runtime shims and licensed CDMs belong in the local staging tree, outside Git. See the [manifest](MANIFEST.md) for omitted checkout files.

~~~powershell
Set-Location "$jade/chromium/src"
foreach ($target in 'ModernShell_x86','ModernShell_x64','ModernShell_legacy_x64') {
    $out = "out/$target"
    New-Item -ItemType Directory -Path $out -Force | Out-Null
    Copy-Item -LiteralPath "$jade/patches/gn/$target/args.gn" -Destination "$out/args.gn"
    gn gen $out
    if ($LASTEXITCODE) { throw "GN failed for $target" }
    siso.bat ninja -offline -C $out content_shell
    if ($LASTEXITCODE) { throw "Vega build failed for $target" }
}
~~~

If your GN configuration uses standard Ninja, the corresponding command is ninja -C out/<target> content_shell. Use the backend selected by that checkout's generated build files.

## Host

From a Visual Studio Developer PowerShell configured with the XP toolset, run from the Jade repository root. Both project files enforce /Zc:threadSafeInit-. ModernIEFrame.vcxproj references ModernIEFrameBridge.vcxproj.

~~~powershell
Set-Location "$jade"
msbuild host/ModernIEFrame.vcxproj /m /p:Configuration=Modern /p:Platform=Win32 /p:PlatformToolset=v141_xp
if ($LASTEXITCODE) { throw 'Modern Win32 failed' }
msbuild host/ModernIEFrame.vcxproj /m /p:Configuration=Modern /p:Platform=x64 /p:PlatformToolset=v141_xp
if ($LASTEXITCODE) { throw 'Modern x64 failed' }
msbuild host/ModernIEFrame.vcxproj /m /p:Configuration=Legacy-x64 /p:Platform=x64 /p:PlatformToolset=v141_xp
if ($LASTEXITCODE) { throw 'Legacy x64 failed' }
~~~

The alternative tools/Build-Host.ps1 finds v141_xp, refreshes the locale and version resources, builds these targets and stages the host binaries. Stage the engines after the host binaries using python -B tools/stage-jade-engines.py with the required local runtime inputs installed. The release installer driver expects maintainer-provisioned signing material and signing tooling under installer/certs, plus the staged payloads and legacy shims. Obtain or provision those locally. The source export cannot produce the signed release on its own.

## Security scope

Vega derives from Chromium content_shell. Jade's patches harden stock content_shell toward a baseline Chromium security level. This export does not certify conformance with current Chromium security guarantees, and Jade remains experimental.
