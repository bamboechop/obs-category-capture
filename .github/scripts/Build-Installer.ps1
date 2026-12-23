# Run only on a fresh GitHub-hosted Windows runner.
[CmdletBinding()]
param([Parameter(Mandatory)][ValidateSet('RelWithDebInfo', 'Release')][string] $Configuration)

$ErrorActionPreference = 'Stop'
if ($env:BUILD_RUNNER -ne 'github-hosted' -or $env:GITHUB_ACTIONS -ne 'true') {
    throw 'The installer verification requires a GitHub-hosted Windows runner.'
}
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$spec = Get-Content "$root\buildspec.json" -Raw | ConvertFrom-Json
$package = "$root\release\$Configuration\$($spec.name)"
$base = "$root\release\$($spec.name)-$($spec.version)-windows-x64"
$compilerDir = "$env:RUNNER_TEMP\inno"
$compilerSetup = "$env:RUNNER_TEMP\innosetup-7.1.1-x64.exe"
$sha256 = '8a5a6711c3766a6e5fb74f280ba0e3551e719ce94538d901fdbd1f8f9920b3f0'
$url = 'https://github.com/jrsoftware/issrc/releases/download/is-7_1_1/innosetup-7.1.1-x64.exe'
Invoke-WebRequest -Uri $url -OutFile $compilerSetup -MaximumRetryCount 3
if ((Get-FileHash $compilerSetup).Hash -ne $sha256) { throw 'Inno Setup SHA-256 mismatch.' }

function Invoke-Setup([string] $File, [string[]] $Options, [string] $Phase) {
    $arguments = @('/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/LOG=""$env:RUNNER_TEMP\$Phase.log""") + $Options
    $p = Start-Process -FilePath $File -ArgumentList $arguments -WindowStyle Hidden -PassThru -Wait
    if ($p.ExitCode) {
        Get-Content "$env:RUNNER_TEMP\$Phase.log" -Tail 20 -ErrorAction SilentlyContinue
        throw "$Phase failed with code $($p.ExitCode)"
    }
}

Invoke-Setup $compilerSetup @('/PORTABLE=1','/CURRENTUSER','/NOICONS',"/DIR=""$compilerDir""") 'compiler'
& "$root\cmake\windows\build-installer.ps1" -Compiler "$compilerDir\ISCC.exe" -PackageRoot $package -OutputDir "$root\release"

# Test the production EXE on this disposable runner. Compare the installed
# plugin with the ZIP distributed in the same artifact before uploading either.
$target = "$env:ProgramData\obs-studio\plugins\obs-category-capture"
if (Test-Path -LiteralPath $target) { throw 'Expected a clean OBS plugin directory.' }
$zipRoot = "$env:RUNNER_TEMP\verify-zip"
Expand-Archive -LiteralPath "$base.zip" -DestinationPath $zipRoot
foreach ($phase in 'install','reinstall') {
    Invoke-Setup "$base-installer.exe" @() $phase
    foreach ($relative in 'obs-category-capture.dll','data\locale\en-US.ini','data\Getting started.txt') {
        $expected = (Get-FileHash -LiteralPath "$zipRoot\obs-category-capture\$relative").Hash
        if ((Get-FileHash -LiteralPath "$target\$relative").Hash -ne $expected) {
            throw "$phase payload mismatch for $relative"
        }
    }
    Write-Output "$phase passed"
}
Set-Content -LiteralPath "$target\user-file.txt" -Value 'preserve'
Invoke-Setup "$target\data\uninstall\unins000.exe" @() 'uninstall'
if (Test-Path -LiteralPath "$target\obs-category-capture.dll") { throw 'Uninstall left the plugin installed.' }
if ((Get-Content -LiteralPath "$target\user-file.txt") -ne 'preserve') { throw 'Uninstall removed an unrelated file.' }
Write-Output 'Uninstall and preservation passed'
