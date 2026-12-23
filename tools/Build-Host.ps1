$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
[IO.Directory]::CreateDirectory((Join-Path $root 'logs')) | Out-Null
& python "$PSScriptRoot\Build-JadeLocales.py"
if ($LASTEXITCODE) { throw "Chromium locale extraction failed." }
$identity = Select-String -Path "$root\chromium\src\content\shell\browser\shell_content_browser_client.cc" -Pattern 'kVegaDesktopVersion = "(\d+\.\d+\.\d+\.\d+)";'
if (@($identity).Count -ne 1) { throw 'Expected one declared Vega desktop version.' }
$version = $identity.Matches[0].Groups[1].Value.Split('.')
$versionText = '#define JADE_ENGINE_NUM ' + ($version -join ',') + "`r`n" +
    '#define JADE_ENGINE_TEXT "' + ($version -join '.') + '"' + "`r`n"
$resource = Join-Path $root 'host\JadeChromiumVersion.rcinc'
if (!(Test-Path $resource) -or [IO.File]::ReadAllText($resource) -cne $versionText) {
    [IO.File]::WriteAllText($resource,$versionText)
}
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$installs = & $vswhere -products '*' -property installationPath
$toolchains = foreach ($install in $installs) {
    $vc = Join-Path $install 'MSBuild\Microsoft\VC'
    if (Test-Path -LiteralPath $vc) {
        Get-ChildItem -LiteralPath $vc -Directory | Where-Object {
            (Test-Path -LiteralPath "$($_.FullName)\Platforms\Win32\PlatformToolsets\v141_xp\Toolset.props") -and
            (Test-Path -LiteralPath "$($_.FullName)\Platforms\x64\PlatformToolsets\v141_xp\Toolset.props")
        } | ForEach-Object {
            [pscustomobject]@{Targets=$_.FullName;Executable="$install\MSBuild\Current\Bin\MSBuild.exe"}
        }
    }
}
$build = $toolchains | Select-Object -First 1
if (!$build) { throw 'No v141_xp installation for both architectures.' }
Set-Location "$root\host"
foreach ($entry in @(
    @{Config='Modern';Platform='Win32';Folder=''},
    @{Config='Modern';Platform='x64';Folder='x64'},
    @{Config='Legacy-x64';Platform='x64';Folder='legacy-x64'}
)) {
    $config = $entry.Config
    $platform = $entry.Platform
    $dir = "$root\dist_modern"
    if ($entry.Folder) { $dir = Join-Path $dir $entry.Folder }
    & $build.Executable ModernIEFrame.vcxproj /nologo /m:2 /v:minimal "/p:Configuration=$config" "/p:Platform=$platform" /p:PlatformToolset=v141_xp "/p:VCTargetsPath=$($build.Targets)" "/flp:logfile=$root\logs\host-$config-$platform-final.log;verbosity=normal"
    if ($LASTEXITCODE) { throw "$config $platform build failed." }
    [IO.Directory]::CreateDirectory($dir) | Out-Null
    Copy-Item -LiteralPath "out\$config-$platform\ModernIEFrame.dll","out\$config-$platform\ModernIEFrameBridge.exe" -Destination $dir -Force
}
