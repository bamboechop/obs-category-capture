[CmdletBinding()]
param(
    [string] $PackageRoot,
    [string] $OutputDir,
    [string] $Compiler,
    [switch] $TestInstall
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$spec = Get-Content -Raw -LiteralPath "$root\buildspec.json" | ConvertFrom-Json
if (!$PackageRoot) { $PackageRoot = "$root\dist\$($spec.name)" }
if (!$OutputDir) { $OutputDir = "$root\dist" }
if (!$Compiler) {
    $Compiler = (Get-Command ISCC.exe -ErrorAction SilentlyContinue).Source
    if (!$Compiler) {
        $Compiler = @("$root\.tools\inno\ISCC.exe", "$env:ProgramFiles\Inno Setup 7\ISCC.exe",
          "$env:LOCALAPPDATA\Programs\Inno Setup 7\ISCC.exe",
          "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
            Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    }
}
if (!$Compiler) { throw 'Specify the path to ISCC.exe using -Compiler.' }
$PackageRoot = (Resolve-Path -LiteralPath $PackageRoot).Path
$dll = Get-Item -LiteralPath "$PackageRoot\$($spec.name).dll"
if ($dll.VersionInfo.ProductVersion -ne $spec.version) { throw 'Plugin version differs from buildspec.json.' }
$definitions = @("-DPluginVersion=$($spec.version)", "-DProjectRoot=$root", "-DPluginRoot=$PackageRoot")
if ($TestInstall) {
    $OutputDir = "$root\build\installer-test-$([guid]::NewGuid().ToString('N'))"
    $target = "$OutputDir\isolated plugin"
    $definitions += "-DTestRoot=$target"
}
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
& $Compiler "-O$OutputDir" @definitions "$PSScriptRoot\resources\installer.iss"
if ($LASTEXITCODE) { throw 'Inno Setup compilation failed.' }
if (!$TestInstall) {
    Get-FileHash -LiteralPath "$OutputDir\$($spec.name)-$($spec.version)-windows-x64-installer.exe"
    return
}

# The test build has its own AppId, requires no elevation and has no registry entry.
function Invoke-TestSetup([string] $File, [string] $Log) {
    $process = Start-Process -FilePath $File -ArgumentList '/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',"/LOG=""$OutputDir\$Log.log""" -WindowStyle Hidden -PassThru -Wait
    if ($process.ExitCode) { throw "$Log failed with exit code $($process.ExitCode). See $OutputDir\$Log.log" }
}
foreach ($phase in 'install','reinstall') {
    Invoke-TestSetup "$OutputDir\test-installer.exe" $phase
    foreach ($relative in "$($spec.name).dll",'data\locale\en-US.ini') {
        if ((Get-FileHash -LiteralPath "$target\$relative").Hash -ne (Get-FileHash -LiteralPath "$PackageRoot\$relative").Hash) {
            throw "$phase payload mismatch for $relative"
        }
    }
    Write-Output "$phase passed"
}
Set-Content -LiteralPath "$target\user-file.txt" -Value 'preserve'
Invoke-TestSetup "$target\data\uninstall\unins000.exe" 'uninstall'
if (Test-Path -LiteralPath "$target\$($spec.name).dll") { throw 'DLL remains after uninstall.' }
if ((Get-Content -LiteralPath "$target\user-file.txt") -ne 'preserve') { throw 'Unowned file missing.' }
Write-Output "Uninstall and preservation passed. Test logs in $OutputDir"
