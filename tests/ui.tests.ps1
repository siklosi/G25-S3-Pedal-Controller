<#
.SYNOPSIS
    Browser tests for the G25 S3 Web UI logic.

.DESCRIPTION
    Loads the real UI from the device in headless Chrome and exercises the
    parts that only exist in JavaScript: the freshness guard on Set 0%/Set 100%,
    the deadzone clamp, the password-carrying fetch, and the export payload
    (which used to drop the custom curve slots).

    Read-only against the device: the only write it performs sends the current
    configuration back unchanged.

.EXAMPLE
    pwsh ./tests/ui.tests.ps1
#>
[CmdletBinding()]
param(
    [string]$HostName = 'g25-s3-pedals.local',
    [string]$Pass = 'g25ota',
    [string]$ChromePath = 'C:\Program Files\Google\Chrome\Application\chrome.exe',
    [int]$Port = 9231
)

. "$PSScriptRoot/lib.ps1"

if (-not (Test-Path $ChromePath)) {
    Write-Host ("Chrome not found at " + $ChromePath) -ForegroundColor Red
    Write-Host "Pass -ChromePath <path to chrome.exe>" -ForegroundColor Red
    exit 1
}

$url = "http://$HostName"
Write-Suite "Web UI logic ($url)"

$profileDir = Join-Path $env:TEMP ('g25test-' + [guid]::NewGuid().ToString('N'))
$proc = Start-Process -FilePath $ChromePath -PassThru -ArgumentList @(
    '--headless=new', '--disable-gpu', '--no-first-run', '--no-default-browser-check',
    '--disable-extensions', '--mute-audio', '--hide-scrollbars',
    "--remote-debugging-port=$Port", '--remote-allow-origins=*',
    "--user-data-dir=$profileDir", '--window-size=1400,1000', 'about:blank')

$ws = $null
try {
    $ready = $false
    for ($i = 0; $i -lt 20; $i++) {
        Start-Sleep -Milliseconds 500
        try {
            $targets = Invoke-RestMethod "http://127.0.0.1:$Port/json/list"
            if (@($targets).Count -gt 0) { $ready = $true; break }
        } catch { }
    }
    if (-not $ready) { throw "Chrome did not expose a debugging port on $Port" }

    $page = @($targets) | Where-Object { $_.type -eq 'page' } | Select-Object -First 1
    $ws = [System.Net.WebSockets.ClientWebSocket]::new()
    $ct = [Threading.CancellationToken]::None
    $ws.ConnectAsync([Uri]([string]$page.webSocketDebuggerUrl), $ct).Wait()

    $script:nextId = 0
    function Send-Cdp {
        param([string]$Method, $Params)
        $script:nextId++
        $payload = @{ id = $script:nextId; method = $Method; params = $Params } | ConvertTo-Json -Depth 30 -Compress
        $bytes = [Text.Encoding]::UTF8.GetBytes($payload)
        $ws.SendAsync([ArraySegment[byte]]::new($bytes),
            [System.Net.WebSockets.WebSocketMessageType]::Text, $true, $ct).Wait()
        while ($true) {
            $ms = [System.IO.MemoryStream]::new()
            do {
                $buf = New-Object byte[] 262144
                $res = $ws.ReceiveAsync([ArraySegment[byte]]::new($buf), $ct).Result
                $ms.Write($buf, 0, $res.Count)
            } while (-not $res.EndOfMessage)
            $obj = [Text.Encoding]::UTF8.GetString($ms.ToArray()) | ConvertFrom-Json
            if ($obj.id -eq $script:nextId) { return $obj }
        }
    }
    function Eval-Js {
        param([string]$Expression, [bool]$Await = $false)
        $r = Send-Cdp 'Runtime.evaluate' @{ expression = $Expression; returnByValue = $true; awaitPromise = $Await }
        if ($r.result.exceptionDetails) {
            return ('JS-ERROR: ' + $r.result.exceptionDetails.text)
        }
        return $r.result.result.value
    }

    Send-Cdp 'Page.enable' @{} | Out-Null
    Send-Cdp 'Page.navigate' @{ url = "$url/" } | Out-Null
    Start-Sleep -Seconds 6

    # --- page actually came up ----------------------------------------------
    Assert-Equal "the pedal panel rendered" 3 (Eval-Js "document.querySelectorAll('.pedal-row').length")
    Assert-Equal "the UI helpers are all defined" 'function,function,function,function,function,function' `
        (Eval-Js "[typeof apiFetch, typeof devicePassword, typeof btnSample, typeof pctToDzEnd, typeof toggleAutoCal, typeof downloadProfile].join(',')")
    Assert-Equal "the live socket is connected" 'Live 20 Hz' `
        (Eval-Js "document.getElementById('wsStatus').querySelector('span').textContent")

    # --- jargon must not come back ------------------------------------------
    $html = (Invoke-Api "$url/").Body
    Assert-True "the save button says Flash, not NVS" ($html -match 'Save to Flash' -and $html -notmatch 'Save to NVS')
    Assert-True "the unsaved indicator is plain English" ($html -match 'Unsaved changes')

    # --- Set 0% / Set 100% guards -------------------------------------------
    $stale = Eval-Js "lastMsgAt = Date.now() - 5000; (() => { const b = document.createElement('button'); b.textContent = 'Set 0%'; btnSample(b, 'gas', 'min'); return b.textContent; })()"
    Assert-Equal "a stale reading is refused" 'No live data' $stale

    $tooClose = Eval-Js "lastMsgAt = Date.now(); wsLive = true; rawValues.gas = state.gas.min; (() => { const b = document.createElement('button'); b.textContent = 'Set 100%'; btnSample(b, 'gas', 'max'); return b.textContent; })()"
    Assert-Equal "both ends on one reading is refused" 'Too close' $tooClose

    # --- deadzone clamp ------------------------------------------------------
    $clamped = Eval-Js "(() => { const s = { min: 0, max: 4000, dzStart: 3000, dzEnd: 0 }; return pctToDzEnd(s, 50); })()"
    Assert-True "an offset cannot eat the whole travel" ([int]$clamped -le 990 -and [int]$clamped -gt 0) -Detail ("got " + $clamped)

    # --- the password-carrying fetch ----------------------------------------
    $status = Eval-Js @"
(async () => {
  localStorage.setItem('g25OtaPass', '$Pass');
  const field = document.getElementById('otaPass');
  if (field) field.value = '$Pass';
  const cfg = await (await fetch('/api/config')).json();
  const body = JSON.stringify({ gas: cfg.gas, brake: cfg.brake, clutch: cfg.clutch, customs: cfg.customs });
  const res = await apiFetch('/api/config', { method: 'POST', body: body, headers: { 'Content-Type': 'text/plain' } });
  return res.status;
})()
"@ $true
    Assert-Equal "apiFetch sends the password (save accepted)" 200 $status

    # --- a save must keep the icon while its label changes -----------------
    # setBtnText swaps the label span; if it ever went back to textContent the
    # SVG would be wiped on the first save.
    $flow = Eval-Js @"
(async () => {
  const btn = document.getElementById('btnSaveFlash');
  const before = btn.querySelectorAll('svg').length;
  saveConfig(false);
  await new Promise(r => setTimeout(r, 1600));
  const label = btn.querySelector('.btn-label');
  return JSON.stringify({ before: before, after: btn.querySelectorAll('svg').length, label: label ? label.textContent : 'NO-LABEL' });
})()
"@ $true
    $flowOk = $false; $flowDetail = $flow
    try {
        $f = $flow | ConvertFrom-Json
        $flowOk = ($f.before -eq 1) -and ($f.after -eq 1) -and ($f.label -eq 'Save to Flash')
        $flowDetail = "before=$($f.before) after=$($f.after) label='$($f.label)'"
    } catch { }
    Assert-True "a save keeps the button icon and restores its label" $flowOk -Detail $flowDetail

    # --- export carries the custom slots ------------------------------------
    $exported = Eval-Js @"
(() => {
  let captured = null;
  const orig = document.createElement.bind(document);
  document.createElement = (tag) => {
    const el = orig(tag);
    if (tag === 'a') { el.click = () => { captured = el.href; }; }
    return el;
  };
  downloadProfile();
  document.createElement = orig;
  if (!captured) return 'NO-EXPORT';
  try { return decodeURIComponent(captured.split(',')[1]); } catch (e) { return 'BAD-URL'; }
})()
"@
    $exportOk = $false
    $exportDetail = "payload unreadable"
    if ($exported -and $exported -notin @('NO-EXPORT', 'BAD-URL')) {
        try {
            $parsed = $exported | ConvertFrom-Json
            $slots = @($parsed.customs)
            $exportOk = ($null -ne $parsed.gas) -and ($slots.Count -eq 4) -and
                        (($slots | Where-Object { @($_).Count -ne 11 } | Measure-Object).Count -eq 0)
            $exportDetail = "slots=" + $slots.Count
        } catch {
            $exportDetail = "not JSON: " + $_.Exception.Message
        }
    }
    Assert-True "the exported file carries all 4 custom slots" $exportOk -Detail $exportDetail

    # --- the live badge must stop lying when frames stop --------------------
    # Ignore incoming frames as if the device had rebooted: the socket can stay
    # half-open, so onclose never fires and only a silence watchdog catches it.
    $null = Eval-Js "ws.onmessage = null; wsLive = true; lastMsgAt = Date.now(); 'blocked'"
    Start-Sleep -Seconds 3
    Assert-Equal "silence marks the socket disconnected" 'Disconnected' `
        (Eval-Js "document.getElementById('wsStatus').querySelector('span').textContent")
    Start-Sleep -Seconds 6
    Assert-Equal "it reconnects on its own" 'Live 20 Hz' `
        (Eval-Js "document.getElementById('wsStatus').querySelector('span').textContent")
}
finally {
    if ($ws) { try { $ws.Dispose() } catch { } }
    if ($proc) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    Get-CimInstance Win32_Process -Filter "Name='chrome.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -match 'g25test-' } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Remove-Item -Recurse -Force $profileDir -ErrorAction SilentlyContinue
}

exit (Get-SuiteSummary)
