# Shared helpers for the G25 S3 test suites.
# Dot-source this file:  . "$PSScriptRoot/lib.ps1"

$script:Passed = 0
$script:Failed = 0
$script:Failures = New-Object System.Collections.Generic.List[string]

function Write-Suite {
    param([string]$Name)
    Write-Host ""
    Write-Host ("=== " + $Name + " ===") -ForegroundColor Cyan
}

function Assert-True {
    param([string]$Name, [bool]$Condition, [string]$Detail = '')
    if ($Condition) {
        $script:Passed++
        Write-Host ("  PASS  " + $Name) -ForegroundColor Green
    } else {
        $script:Failed++
        $script:Failures.Add($Name + $(if ($Detail) { "  ($Detail)" } else { '' }))
        Write-Host ("  FAIL  " + $Name + $(if ($Detail) { "  -> $Detail" } else { '' })) -ForegroundColor Red
    }
}

function Assert-Equal {
    param([string]$Name, $Expected, $Actual)
    $ok = ("$Expected" -eq "$Actual")
    Assert-True -Name $Name -Condition $ok -Detail $(if ($ok) { '' } else { "expected '$Expected', got '$Actual'" })
}

function Assert-Guard {
    param([string]$Name, [scriptblock]$Body)
    try {
        & $Body
        Assert-True -Name $Name -Condition $true
    } catch {
        Assert-True -Name $Name -Condition $false -Detail $_.Exception.Message
    }
}

# Returns @{ Status = <int>; Body = <string> } and never throws on 4xx/5xx.
function Invoke-Api {
    param(
        [string]$Url,
        [string]$Method = 'GET',
        [string]$Body = '',
        [hashtable]$Headers = @{},
        [int]$TimeoutSec = 15
    )
    try {
        $params = @{
            Uri             = $Url
            Method          = $Method
            TimeoutSec      = $TimeoutSec
            UseBasicParsing = $true
        }
        if ($Body -ne '') {
            $params.Body = $Body
            $params.ContentType = 'text/plain'
        }
        if ($Headers.Count -gt 0) { $params.Headers = $Headers }
        $r = Invoke-WebRequest @params
        return @{ Status = [int]$r.StatusCode; Body = [string]$r.Content }
    } catch {
        $resp = $_.Exception.Response
        if ($resp -and $resp.StatusCode) {
            return @{ Status = [int]$resp.StatusCode; Body = '' }
        }
        return @{ Status = -1; Body = $_.Exception.Message }
    }
}

function Get-BasicAuth {
    param([string]$User = 'admin', [string]$Pass = 'g25ota')
    $token = [Convert]::ToBase64String([Text.Encoding]::ASCII.GetBytes($User + ':' + $Pass))
    return @{ Authorization = 'Basic ' + $token }
}

function Get-SuiteSummary {
    $total = $script:Passed + $script:Failed
    Write-Host ""
    if ($script:Failed -eq 0) {
        Write-Host ("$($script:Passed)/$total passed") -ForegroundColor Green
    } else {
        Write-Host ("$($script:Passed)/$total passed, $($script:Failed) FAILED") -ForegroundColor Red
        foreach ($f in $script:Failures) { Write-Host ("  - " + $f) -ForegroundColor Red }
    }
    return $script:Failed
}
