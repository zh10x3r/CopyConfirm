param(
    [string]$Exe = (Join-Path (Split-Path -Parent $PSScriptRoot) 'CopyConfirm.exe'),
    [string]$ReportDirectory = (Join-Path (Split-Path -Parent $PSScriptRoot) (
        '.build\validation-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + $PID))
)
$ErrorActionPreference = 'Stop'
$binary = (Get-Item -LiteralPath $Exe).FullName
if (Test-Path -LiteralPath $ReportDirectory) {
    throw 'Use a new report directory so the results come from this run.'
}
$destination = (New-Item -ItemType Directory -Path $ReportDirectory).FullName

function Invoke-Validation([string]$flag, [string]$report) {
    $process = Start-Process -FilePath $binary -ArgumentList @($flag, ('"' + $report + '"')) -WindowStyle Hidden -PassThru
    try {
        if (!$process.WaitForExit(30000)) {
            $process.Kill()
            $process.WaitForExit()
            return -1
        }
        return $process.ExitCode
    } finally {
        $process.Dispose()
    }
}

$results = @(
    foreach ($group in @('self-test','keyboard-recovery-test','smoke-test','language-test',
                         'startup-test','popup-ui-test','lifecycle-test')) {
        $name = $group + '.json'
        $report = Join-Path $destination $name
        $code = Invoke-Validation ('--' + $group) $report
        $test = if (Test-Path -LiteralPath $report -PathType Leaf) {
            Get-Content -LiteralPath $report -Raw -Encoding UTF8 | ConvertFrom-Json
        }
        [pscustomobject]@{
            name = $group
            status = if (!$test -or $code -ne 0 -or $test.failed) { 'failed' }
                elseif ($test.skipped) { 'skipped_checks' } else { 'passed' }
            exit_code = $code
            passed = $test.passed
            failed = $test.failed
            skipped = $test.skipped
            report = if ($test) { $name }
        }
    }
    $code = Invoke-Validation '--smoke-test' $destination
    [pscustomobject]@{
        name = 'report_write_failure'
        status = if ($code -eq 2) { 'passed' } else { 'failed' }
        exit_code = $code
    }
    & (Join-Path $PSScriptRoot 'test-msvc-environment.ps1') -FixtureDirectory (Join-Path $destination 'msvc-fixture')
)
$summary = [pscustomobject]@{
    executable = $binary
    product_version = (Get-Item -LiteralPath $binary).VersionInfo.ProductVersion
    sha256 = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
    results = $results
}
$summary | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $destination 'summary.json') -Encoding UTF8
$results | Format-Table name,status,exit_code,passed,failed,skipped -AutoSize
Write-Output $destination
if ($results.status -contains 'failed') { exit 1 }
exit 0
