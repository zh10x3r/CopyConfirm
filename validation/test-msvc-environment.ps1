param(
    [Parameter(Mandatory)]
    [string]$FixtureDirectory
)
$ErrorActionPreference = 'Stop'

function Get-ProcessEnvironment {
    $snapshot = @{}
    foreach ($entry in [Environment]::GetEnvironmentVariables('Process').GetEnumerator()) {
        $snapshot[$entry.Key] = $entry.Value
    }
    return $snapshot
}

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$toolchain = if (Test-Path -LiteralPath $vswhere) {
    & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (!$toolchain) {
    [pscustomobject]@{ name = 'msvc_environment'; status = 'skipped'; reason = 'No installed MSVC x64 toolchain' }
    return
}

$fixture = (New-Item -ItemType Directory -Path $FixtureDirectory).FullName
$source = (New-Item -ItemType Directory -Path (Join-Path $fixture 'source')).FullName
Copy-Item -LiteralPath (Join-Path (Split-Path -Parent $PSScriptRoot) 'source\build-msvc.ps1') -Destination $source
$build = Join-Path $source 'build-msvc.ps1'
$cpp = Join-Path $source 'CopyConfirm.cpp'
Set-Content -LiteralPath (Join-Path $source 'CopyConfirm.rc') -Encoding Ascii -Value @'
1 RCDATA BEGIN
    0
END
'@
Set-Content -LiteralPath $cpp -Encoding Ascii -Value @'
#include <windows.h>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) { return 0; }
'@
$blockedDirectory = Join-Path $fixture 'blocked'
Set-Content -LiteralPath $blockedDirectory -Value 'This file blocks directory creation.'

foreach ($path in @('success','directory_failure','compiler_failure')) {
    if ($path -eq 'compiler_failure') {
        Set-Content -LiteralPath $cpp -Encoding Ascii -Value '#error intentional validation failure'
    }
    $directory = if ($path -eq 'directory_failure') { Join-Path $blockedDirectory 'out' } else { Join-Path $fixture $path }
    $before = Get-ProcessEnvironment
    $originalLocation = (Get-Location).Path
    $failure = $null
    try {
        & $build -BuildDirectory $directory 2>&1 | Out-Null
    } catch {
        $failure = $_
    }
    $after = Get-ProcessEnvironment
    $changed = @(@($before.Keys) + @($after.Keys) | Sort-Object -Unique | Where-Object {
        !$before.ContainsKey($_) -or !$after.ContainsKey($_) -or $before[$_] -cne $after[$_]
    })
    $locationRestored = (Get-Location).Path -ceq $originalLocation
    foreach ($name in $changed) {
        if ($before.ContainsKey($name)) {
            [Environment]::SetEnvironmentVariable($name, $before[$name], 'Process')
        } else {
            Remove-Item -LiteralPath ('Env:' + $name) -ErrorAction SilentlyContinue
        }
    }
    if (!$locationRestored) { Set-Location -LiteralPath $originalLocation }

    $expected = switch ($path) {
        'success' { !$failure -and (Test-Path -LiteralPath (Join-Path $fixture 'CopyConfirm.exe') -PathType Leaf) }
        'directory_failure' { $null -ne $failure -and $failure.Exception.Message -like 'Cannot create the MSVC build directory *' }
        'compiler_failure' { $null -ne $failure -and $failure.Exception.Message -eq 'C++ compilation failed.' }
    }
    [pscustomobject]@{
        name = 'msvc_' + $path
        status = if ($expected -and !$changed.Count -and $locationRestored) { 'passed' } else { 'failed' }
        expected_build_outcome = $expected
        environment_restored = $changed.Count -eq 0
        changed_variable_names = $changed
        location_restored = $locationRestored
        build_error = if ($failure) { $failure.Exception.Message } else { $null }
    }
}
