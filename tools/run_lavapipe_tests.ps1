# Roadmap 2.1 - 2.3: VulkanBackendTests and the testbed golden images on lavapipe (Mesa's CPU Vulkan driver) with validation and
# synchronization validation. Needs the Vulkan SDK (validation layer) and, from mesa-dist-win
# 26.3.2 (an unofficial Mesa build), mesa3d-26.3.2-release-msvc.7z extracted with 7-Zip.
#
#   powershell -ExecutionPolicy Bypass -File tools\run_lavapipe_tests.ps1 -Archive C:\dl\mesa3d-26.3.2-release-msvc.7z -Mesa C:\mesa
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Mesa,   # folder the archive was extracted into
    [string]$Archive,                              # the downloaded .7z: its SHA-256 is checked
    [string]$BuildDir = "build"
)
$ErrorActionPreference = "Stop"
$PinnedSha256 = "c84f03ab5732298821e9d72c9d459f5301a1f1a98ce9a195f0e5fabfc8056d08"

if ($Archive) {
    $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $Archive).Hash
    if ($actual -ne $PinnedSha256) { throw "Wrong archive: SHA-256 is $actual, expected $PinnedSha256" }
    Write-Host "Archive hash OK (this checks the .7z, not the already extracted folder)."
}

# The Vulkan loader ignores VK_DRIVER_FILES in an elevated process.
$me = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if ($me.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    throw "Run this from a normal (not Administrator) PowerShell window."
}

$icd = Join-Path $Mesa "x64\lvp_icd.x86_64.json"
if (-not (Test-Path -LiteralPath $icd)) { throw "No lavapipe driver manifest at $icd" }
# Newest first: an older copy left by a previous output layout must not be the one that runs.
function Find-Exe([string]$Name, [string]$Hint) {
    $found = Get-ChildItem -Path $BuildDir -Recurse -Filter $Name | Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if (-not $found) { throw "$Name not found under '$BuildDir'. $Hint" }
    Write-Host "Running $($found.FullName) (built $($found.LastWriteTime))"
    return $found.FullName
}
$tests = Find-Exe "VulkanBackendTests.exe" "Build the project first."
$testbed = Find-Exe "testbed.exe" "Configure with -DRHIFORGE_BUILD_TESTBED=ON and build."

$problems = @()
# Runs one program, keeps its log, and returns the exit code and the lines.
function Invoke-Logged([string]$Exe, [string[]]$Arguments, [string]$LogName) {
    $log = Join-Path $BuildDir $LogName
    $ErrorActionPreference = "Continue"   # stderr lines from the programs are not script errors
    & $Exe @Arguments 2>&1 | ForEach-Object { "$_" } | Tee-Object -FilePath $log | Out-Host
    $code = $LASTEXITCODE
    return @{ Code = $code; Text = @(Get-Content -LiteralPath $log); Log = $log }
}
# A zero exit code is not enough: skipped tests and missing layers also exit 0.
function Test-Run($Run, [string]$What) {
    $found = @()
    $devices = @($Run.Text | Where-Object { $_ -match "\bGPU: " })
    if ($devices.Count -eq 0) { $found += "$What created no Vulkan device" }
    if (@($devices | Where-Object { $_ -notmatch "llvmpipe" }).Count -gt 0) { $found += "$What used a device other than llvmpipe" }
    if (-not ($Run.Text -match "synchronization validation enabled")) { $found += "$What ran without synchronization validation" }
    if ($Run.Text -match "Validation layer .* not available") { $found += "$What ran without the validation layer" }
    return $found
}

$oldDrivers = $env:VK_DRIVER_FILES
$oldSync = $env:TITAN_VK_SYNC_VALIDATION
$oldExpected = $env:TITAN_EXPECT_DEVICE
try {
    $env:VK_DRIVER_FILES = (Resolve-Path -LiteralPath $icd).Path
    $env:TITAN_VK_SYNC_VALIDATION = "1"
    $env:TITAN_EXPECT_DEVICE = "llvmpipe"   # the programs fail on any other device

    $unit = Invoke-Logged $tests @() "lavapipe-vulkan-tests.log"
    if ($unit.Code -ne 0) { $problems += "VulkanBackendTests failed (exit code $($unit.Code))" }
    $problems += @(Test-Run $unit "VulkanBackendTests")

    $golden = Invoke-Logged $testbed @("--test", "all", "--backend", "vulkan", "--out", (Join-Path $BuildDir "lavapipe-golden")) "lavapipe-golden.log"
    if ($golden.Code -ne 0) { $problems += "golden images failed: see $(Join-Path $BuildDir 'lavapipe-golden')" }
    $problems += @(Test-Run $golden "the golden run")

    # The comparison itself must catch one damaged pixel.
    Write-Host "`nSelf-check with one damaged pixel: the FAIL lines below are expected."
    $damaged = Invoke-Logged $testbed @("--test", "clear_triangle", "--backend", "vulkan", "--corrupt-pixel", "--out", (Join-Path $BuildDir "lavapipe-damaged")) "lavapipe-damaged.log"
    if ($damaged.Code -eq 0 -or -not ($damaged.Text -match "FAIL clear_triangle: \d+ pixels differ")) {
        $problems += "a damaged pixel was not reported"
    }
}
finally {
    $env:VK_DRIVER_FILES = $oldDrivers
    $env:TITAN_VK_SYNC_VALIDATION = $oldSync
    $env:TITAN_EXPECT_DEVICE = $oldExpected
}

if ($problems.Count -gt 0) {
    Write-Host "`nLAVAPIPE RUN FAILED:" -ForegroundColor Red
    $problems | ForEach-Object { Write-Host "  - $_" }
    Write-Host "Logs: $BuildDir\lavapipe-*.log"
    exit 1
}
Write-Host "`nLAVAPIPE RUN PASSED. Logs: $BuildDir\lavapipe-*.log" -ForegroundColor Green
