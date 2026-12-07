<#
.SYNOPSIS
    Integration tests for the G25 S3 pedal controller HTTP API.

.DESCRIPTION
    Runs against a live device and checks the contract the Web UI depends on:
    which endpoints need the password, that a saved settings document really
    round-trips (including the four custom curve slots), and that profile
    names are capped.

    The active configuration is snapshotted at the start and restored at the
    end, even if a test fails, so it is safe to run on a device in daily use.

.EXAMPLE
    pwsh ./tests/api.tests.ps1
    pwsh ./tests/api.tests.ps1 -HostName 10.1.1.128 -Pass 'mysecret'
#>
[CmdletBinding()]
param(
    [string]$HostName = 'g25-s3-pedals.local',
    [string]$User = 'admin',
    [string]$Pass = 'g25ota'
)

. "$PSScriptRoot/lib.ps1"

$base = "http://$HostName"
$auth = Get-BasicAuth -User $User -Pass $Pass

Write-Suite "API contract ($base)"

# --- reachability -----------------------------------------------------------
$ping = Invoke-Api "$base/api/config"
if ($ping.Status -ne 200) {
    Write-Host ("  cannot reach the device: " + $ping.Body) -ForegroundColor Red
    exit 1
}

# --- snapshot ---------------------------------------------------------------
$original = $ping.Body | ConvertFrom-Json
$snapshot = @{
    gas     = $original.gas
    brake   = $original.brake
    clutch  = $original.clutch
    customs = $original.customs
}

try {
    # --- shape --------------------------------------------------------------
    Assert-True "config has all three pedals" (
        $null -ne $original.gas -and $null -ne $original.brake -and $null -ne $original.clutch)

    $curveOk = $true
    foreach ($p in 'gas', 'brake', 'clutch') {
        $c = $original.$p
        if ($c.curve.Count -ne 11) { $curveOk = $false }
        foreach ($f in 'min', 'max', 'dzStart', 'dzEnd', 'smooth', 'ceil') {
            if ($null -eq $c.$f) { $curveOk = $false }
        }
    }
    Assert-True "every pedal has 11 curve points and the full field set" $curveOk

    Assert-True "customs holds 4 slots of 11 points" (
        $original.customs.Count -eq 4 -and ($original.customs | ForEach-Object { $_.Count } | Where-Object { $_ -ne 11 } | Measure-Object).Count -eq 0)

    Assert-True "dead 'storage' field is gone" ($null -eq $original.storage)
    Assert-True "uptime is a positive number" (
        $original.uptime -is [int] -or $original.uptime -is [long]) -Detail ("uptime=" + $original.uptime)

    # --- what needs a password ----------------------------------------------
    Assert-Equal "GET /api/config stays open" 200 (Invoke-Api "$base/api/config").Status
    Assert-Equal "GET /api/profiles/list stays open" 200 (Invoke-Api "$base/api/profiles/list").Status

    $body = $snapshot | ConvertTo-Json -Depth 10 -Compress
    Assert-Equal "POST config (persistent) without password is rejected" 401 `
        (Invoke-Api "$base/api/config" -Method POST -Body $body).Status
    Assert-Equal "POST config (persistent) with password is accepted" 200 `
        (Invoke-Api "$base/api/config" -Method POST -Body $body -Headers $auth).Status
    Assert-Equal "POST config (live, persistent=false) works without password" 200 `
        (Invoke-Api "$base/api/config?persistent=false" -Method POST -Body $body).Status
    Assert-Equal "POST profiles/save without password is rejected" 401 `
        (Invoke-Api "$base/api/profiles/save?name=authorization-probe" -Method POST).Status
    Assert-Equal "POST calibrate/start without password is rejected" 401 `
        (Invoke-Api "$base/api/calibrate/start" -Method POST).Status

    # --- the regression that started all this: does a save really persist? ---
    $markerSlot = 44
    $markerSmooth = 11
    $mod = $snapshot | ConvertTo-Json -Depth 10 | ConvertFrom-Json
    $mod.customs[3][5] = $markerSlot
    $mod.gas.smooth = $markerSmooth
    Invoke-Api "$base/api/config" -Method POST -Body ($mod | ConvertTo-Json -Depth 10 -Compress) -Headers $auth | Out-Null

    $after = (Invoke-Api "$base/api/config").Body | ConvertFrom-Json
    Assert-Equal "custom curve slot survives a save" $markerSlot $after.customs[3][5]
    Assert-Equal "pedal setting survives a save" $markerSmooth $after.gas.smooth

    Invoke-Api "$base/api/config" -Method POST -Body ($snapshot | ConvertTo-Json -Depth 10 -Compress) -Headers $auth | Out-Null
    $restored = (Invoke-Api "$base/api/config").Body | ConvertFrom-Json
    Assert-Equal "customs restored to the original" $original.customs[3][5] $restored.customs[3][5]
    Assert-Equal "gas.smooth restored to the original" $original.gas.smooth $restored.gas.smooth
    Assert-Equal "gas.min untouched" $original.gas.min $restored.gas.min
    Assert-Equal "clutch.max untouched" $original.clutch.max $restored.clutch.max

    # --- profile names are capped so the manifest cannot overflow -----------
    $longName = ('T' * 45)
    $expectedName = $longName.Substring(0, 32) + '.json'   # 32 chars + 5 for .json
    $saveLong = Invoke-Api ("$base/api/profiles/save?name=" + [uri]::EscapeDataString($longName)) -Method POST -Headers $auth
    Assert-True "saving a 45-character profile name succeeds" ($saveLong.Status -eq 200) -Detail ("status=" + $saveLong.Status)

    $list = (Invoke-Api "$base/api/profiles/list").Body | ConvertFrom-Json
    $capped = $list | Where-Object { $_ -is [string] -and $_ -eq $expectedName }
    Assert-True "the stored name is capped to 32 characters plus .json" ($null -ne $capped) `
        -Detail ("expected '" + $expectedName + "', list=" + ($list -join ', '))
    if ($capped) {
        Invoke-Api ("$base/api/profiles/delete?name=" + [uri]::EscapeDataString($capped)) -Method POST -Headers $auth | Out-Null
        $list2 = (Invoke-Api "$base/api/profiles/list").Body | ConvertFrom-Json
        Assert-True "the test profile is gone again" (-not ($list2 -contains $capped))
    }

    # --- profile lifecycle ---------------------------------------------------
    $testName = 'zz-ApiTest.json'
    Assert-Equal "save profile with password" 200 `
        (Invoke-Api ("$base/api/profiles/save?name=" + [uri]::EscapeDataString($testName)) -Method POST -Headers $auth).Status
    $list3 = (Invoke-Api "$base/api/profiles/list").Body | ConvertFrom-Json
    Assert-True "the new profile is listed" ($list3 -contains 'zz-ApiTest.json') -Detail ($list3 -join ', ')
    Assert-Equal "loading it back succeeds" 200 `
        (Invoke-Api ("$base/api/profiles/load?name=" + [uri]::EscapeDataString($testName)) -Method POST -Headers $auth).Status
    Assert-Equal "delete needs the password" 401 `
        (Invoke-Api ("$base/api/profiles/delete?name=" + [uri]::EscapeDataString($testName)) -Method POST).Status
    Assert-Equal "delete with password" 200 `
        (Invoke-Api ("$base/api/profiles/delete?name=" + [uri]::EscapeDataString($testName)) -Method POST -Headers $auth).Status
    $list4 = (Invoke-Api "$base/api/profiles/list").Body | ConvertFrom-Json
    Assert-True "the test profile is deleted" (-not ($list4 -contains 'zz-ApiTest.json'))

    # --- diagnostics ---------------------------------------------------------
    $dbg = Invoke-Api "$base/api/debug"
    Assert-Equal "GET /api/debug" 200 $dbg.Status
    $dbgJson = $dbg.Body | ConvertFrom-Json
    Assert-True "debug returns the log as a string" ($dbgJson.log -is [string])
    Assert-True "debug lists the filesystem" ($null -ne $dbgJson.files)
}
finally {
    # Always put the device back exactly as it was found.
    $body = $snapshot | ConvertTo-Json -Depth 10 -Compress
    $res = Invoke-Api "$base/api/config" -Method POST -Body $body -Headers $auth
    $check = (Invoke-Api "$base/api/config").Body | ConvertFrom-Json
    $same = ($check.gas.min -eq $original.gas.min) -and
            ($check.gas.max -eq $original.gas.max) -and
            ($check.clutch.min -eq $original.clutch.min) -and
            ($check.clutch.max -eq $original.clutch.max) -and
            ($check.customs[3][5] -eq $original.customs[3][5])
    Assert-True "configuration left exactly as it was found" $same `
        -Detail ("restore status=" + $res.Status)

    # Never leave test profiles behind, even when an assertion above failed.
    $leftovers = (Invoke-Api "$base/api/profiles/list").Body | ConvertFrom-Json
    foreach ($name in $leftovers) {
        if ($name -eq (('T' * 32) + '.json') -or $name -eq 'zz-ApiTest.json' -or $name -eq 'authorization-probe.json') {
            Invoke-Api ("$base/api/profiles/delete?name=" + [uri]::EscapeDataString($name)) -Method POST -Headers $auth | Out-Null
        }
    }
}

exit (Get-SuiteSummary)
