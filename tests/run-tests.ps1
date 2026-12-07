<#
.SYNOPSIS
    Runs every G25 S3 test suite and reports a single result.

.DESCRIPTION
    Each suite runs in its own process so one failure cannot stop the other.
    Exit code is the total number of failed checks (0 = all good), which makes
    it usable from CI or a pre-push step.

.EXAMPLE
    pwsh ./tests/run-tests.ps1
    pwsh ./tests/run-tests.ps1 -SkipUi          # no Chrome needed
    pwsh ./tests/run-tests.ps1 -HostName 10.1.1.128 -Pass 'mysecret'
#>
[CmdletBinding()]
param(
    [string]$HostName = 'g25-s3-pedals.local',
    [string]$Pass = 'g25ota',
    [switch]$SkipApi,
    [switch]$SkipUi
)

$ErrorActionPreference = 'Stop'

$pwshCmd = Get-Command pwsh -ErrorAction SilentlyContinue
if ($pwshCmd) {
    $exe = $pwshCmd.Source
    $exeArgs = @('-NoProfile', '-File')
} else {
    $exe = 'powershell'
    $exeArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File')
}

$total = 0
$results = @()

$suites = @()
if (-not $SkipApi) { $suites += @{ Name = 'API'; File = (Join-Path $PSScriptRoot 'api.tests.ps1') } }
if (-not $SkipUi) { $suites += @{ Name = 'UI'; File = (Join-Path $PSScriptRoot 'ui.tests.ps1') } }

foreach ($suite in $suites) {
    Write-Host ""
    & $exe @exeArgs $suite.File -HostName $HostName -Pass $Pass
    $code = $LASTEXITCODE
    if ($null -eq $code) { $code = 0 }
    $total += $code
    $results += [pscustomobject]@{
        Suite   = $suite.Name
        Failed  = $code
        Result  = $(if ($code -eq 0) { 'PASS' } else { 'FAIL' })
    }
}

Write-Host ""
Write-Host "=== summary ===" -ForegroundColor Cyan
$results | Format-Table -AutoSize | Out-String | Write-Host
if ($total -eq 0) {
    Write-Host "All suites passed." -ForegroundColor Green
} else {
    Write-Host ("$total check(s) failed.") -ForegroundColor Red
}

exit $total
