# Tests

Two suites, both run against a **live device** over the network. They cover the
contract the Web UI depends on and the bugs this project has actually shipped:

- settings that were silently not saved (the four custom curve slots)
- a calibration captured from a stale reading
- an offset that could eat the whole pedal travel
- a live-data badge that stayed "Live" after the socket died

## Why not unit tests

There is no host C++ compiler assumed here (no `g++`, `clang` or `cl` on the
build machine, and PlatformIO's `native` platform needs one). The firmware logic
is also bound to the Arduino API (`Preferences`, `WebServer`, `Update`), so a
native build of `main.cpp` would need stubs.

The suites therefore test the same rules through the interfaces the UI uses:
HTTP and the browser. That catches the failures above without a compiler.

If a compiler is available later, the natural first unit tests are the two pure
functions that were hardest to get right: the auto-calibration arithmetic
(rest band → `min`/`max`) and `Pedal::update()` (raw → output, including the
`4090` instead of `4095` rounding bug).

## Requirements

- PowerShell 5.1 or 7+
- The controller reachable by name (`g25-s3-pedals.local`) or IP
- Its device password (default `admin` / `g25ota`)
- Chrome, for the UI suite only

## Running

```powershell
# everything
pwsh ./tests/run-tests.ps1

# only the HTTP contract (no browser needed)
pwsh ./tests/run-tests.ps1 -SkipUi

# a device on another address or with a changed password
pwsh ./tests/run-tests.ps1 -HostName 10.1.1.128 -Pass 'mysecret'
```

Exit code is the number of failed checks, so `0` means green.

## What the suites cover

### `api.tests.ps1` — HTTP contract

| Area | Checks |
|------|--------|
| Config shape | three pedals, 11 curve points, 4 custom slots of 11, no leftover debug fields |
| Password rules | live tuning open; persistent save, profiles and calibration need it; reads stay open |
| Persistence | a saved document really round-trips, **including the custom curve slots** |
| Profile names | a 45-character name is stored as 32 characters + `.json` (`manifest` cannot overflow) |
| Profile lifecycle | save, list, load, delete, and delete rejected without the password |
| Diagnostics | `/api/debug` returns the log and the file list |

### `ui.tests.ps1` — Web UI logic

| Area | Checks |
|------|--------|
| Boot | the page renders, helpers exist, the live socket connects |
| Wording | the button says *Save to Flash*, not NVS jargon |
| `Set 0%` / `Set 100%` | a stale reading is refused ("No live data"), both ends on one reading is refused ("Too close") |
| Offset | the deadzone clamp cannot consume the whole travel |
| Password | `apiFetch` carries the password so a save is accepted |
| Export | the downloaded JSON contains all four custom slots |
| Live badge | silence flips it to "Disconnected", and it reconnects by itself |

## Safety

Both suites are safe on a device in daily use:

- the active configuration is snapshotted first and restored in a `finally`
  block, even when a check fails
- test profiles are deleted afterwards, and leftovers are swept at the end
- the UI suite only writes the configuration back unchanged

## Not covered

- Physical pedal travel, so the calibration maths that needs real movement
- Flashing firmware or filesystem over OTA
- The recovery page shown when `littlefs.bin` is missing (needs a wiped flash)
- Long-run behaviour: heap fragmentation, uptime past 49 days
- Wi-Fi setup / the captive portal
