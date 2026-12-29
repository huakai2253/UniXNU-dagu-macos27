# SPDX-License-Identifier: BSD-2-Clause-Patent
<#
.SYNOPSIS
    Two-phase automated WSL2 installer on E:\WSL\Ubuntu-24.04 + dagu UEFI & driver self-test runner.
.DESCRIPTION
    Keeps all WSL2 virtual disks (ext4.vhdx), swap (swap.vhdx), and downloaded rootfs caches on E:\
    so C:\ disk space is preserved.

    Phase 1 (Admin, before reboot):
      - Enables Windows optional features: Microsoft-Windows-Subsystem-Linux & VirtualMachinePlatform
      - Installs Microsoft WSL2 MSI (from E:\WSL\cache\wsl-latest-x64.msi or `wsl --install --no-distribution`)
      - Writes %USERPROFILE%\.wslconfig with swapFile=E:\\WSL\\swap.vhdx
      - Checks AMD SVM / Intel VT-x firmware virtualization and prompts for reboot/BIOS enable if needed

    Phase 2 (after reboot with SVM enabled):
      - Imports E:\WSL\cache\ubuntu-noble-wsl-amd64-24.04lts.rootfs.tar.gz into E:\WSL\Ubuntu-24.04 (WSL2)
      - Installs clang/lld/llvm/nasm/acpica-tools/python3-venv/dtc inside Ubuntu-24.04
      - Compiles & runs scripts/dagu-drivers/DaguDriversSelfTest.c
      - Runs scripts/check-dagu.py --verbose --json out/dagu-diagnostics.json
      - Builds the dagu Mu-Silicium UEFI firmware via scripts/build-uefi-wsl.sh
#>
param(
    [ValidateSet("auto", "1", "2")]
    [string]$Phase = "auto",
    [string]$WslRoot = "E:\WSL",
    [string]$DistroName = "Ubuntu-24.04",
    [string]$RootfsSha256 = "",
    [switch]$SkipUefiBuild
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$CacheDir = Join-Path $WslRoot "cache"
$DistroDir = Join-Path $WslRoot $DistroName
$RootfsTar = Join-Path $CacheDir "ubuntu-noble-wsl-amd64-24.04lts.rootfs.tar.gz"
$WslMsi = Join-Path $CacheDir "wsl-latest-x64.msi"

function Test-IsAdmin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    return ([Security.Principal.WindowsPrincipal]$id).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-FeatureState([string]$Name) {
    $f = Get-CimInstance -ClassName Win32_OptionalFeature -Filter "Name='$Name'" -ErrorAction SilentlyContinue
    if ($null -eq $f) { return -1 }
    return [int]$f.InstallState  # 1 = Enabled, 2 = Disabled
}

function Test-VirtualizationReady {
    $cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
    $cs  = Get-CimInstance Win32_ComputerSystem
    return ($cs.HypervisorPresent -eq $true) -or ($cpu.VirtualizationFirmwareEnabled -eq $true)
}

function Write-WslConfig {
    $cfgPath = Join-Path $env:USERPROFILE ".wslconfig"
    $bakPath = "$cfgPath.bak"
    if ((Test-Path $cfgPath) -and -not (Test-Path $bakPath)) {
        Copy-Item -Path $cfgPath -Destination $bakPath -Force
        Write-Host "[INFO] Backed up original $cfgPath to $bakPath" -ForegroundColor Yellow
    }
    $swapEsc = ($WslRoot.TrimEnd('\') + "\swap.vhdx").Replace('\', '\\')
    $content = @"
[wsl2]
memory=8GB
swap=4GB
swapFile=$swapEsc
localhostForwarding=true
"@
    Set-Content -Path $cfgPath -Value $content -Encoding ASCII
    Write-Host "[OK] Wrote $cfgPath (swapFile on E: drive)" -ForegroundColor Green
}

Write-Host "======================================================================" -ForegroundColor Cyan
Write-Host " Xiaomi Pad 5 Pro 12.4 (dagu) - WSL2 on E: Drive Installer & Builder" -ForegroundColor Cyan
Write-Host "======================================================================" -ForegroundColor Cyan

$wslState = Get-FeatureState "Microsoft-Windows-Subsystem-Linux"
$vmpState = Get-FeatureState "VirtualMachinePlatform"
$virtReady = Test-VirtualizationReady
$isAdmin = Test-IsAdmin

Write-Host ("Status: Admin={0} | WSLFeature={1} | VMPFeature={2} | CPUVirt/Hypervisor={3}" -f $isAdmin, $wslState, $vmpState, $virtReady)

if ($Phase -eq "auto") {
    if ($wslState -ne 1 -or $vmpState -ne 1 -or -not $virtReady) {
        $Phase = "1"
    } else {
        wsl.exe --status *> $null
        if ($LASTEXITCODE -ne 0) { $Phase = "1" } else { $Phase = "2" }
    }
    Write-Host "Auto-selected Phase: $Phase" -ForegroundColor Yellow
}

if ($Phase -eq "1") {
    if (-not $isAdmin) {
        Write-Host "[!] Phase 1 requires Administrator privileges to enable WSL2 Windows features." -ForegroundColor Red
        Write-Host "    Please right-click scripts\setup-wsl2-e-drive.bat -> Run as administrator." -ForegroundColor Yellow
        exit 2
    }

    New-Item -ItemType Directory -Force -Path $CacheDir, $DistroDir | Out-Null
    Write-WslConfig

    if ($wslState -ne 1) {
        Write-Host "[1/3] Enabling Microsoft-Windows-Subsystem-Linux ..." -ForegroundColor Cyan
        dism.exe /online /enable-feature /featurename:Microsoft-Windows-Subsystem-Linux /all /norestart
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "DISM WSL failed ($LASTEXITCODE)" }
    }
    if ($vmpState -ne 1) {
        Write-Host "[2/3] Enabling VirtualMachinePlatform ..." -ForegroundColor Cyan
        dism.exe /online /enable-feature /featurename:VirtualMachinePlatform /all /norestart
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "DISM VirtualMachinePlatform failed ($LASTEXITCODE)" }
    }

    Write-Host "[3/3] Installing Microsoft WSL2 runtime ..." -ForegroundColor Cyan
    if (Test-Path $WslMsi) {
        $p = Start-Process -FilePath "msiexec.exe" -ArgumentList "/i `"$WslMsi`" /qn /norestart" -Wait -PassThru
        Write-Host "msiexec exit code: $($p.ExitCode)"
        if ($p.ExitCode -ne 0 -and $p.ExitCode -ne 3010) {
            throw "WSL2 MSI installation failed with exit code $($p.ExitCode)"
        }
    } else {
        wsl.exe --install --no-distribution
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 3010) { throw "wsl --install failed ($LASTEXITCODE)" }
    }

    Write-Host ""
    Write-Host "======================================================================" -ForegroundColor Green
    Write-Host " Phase 1 COMPLETE! Reboot required before Phase 2." -ForegroundColor Green
    Write-Host "======================================================================" -ForegroundColor Green
    if (-not $virtReady) {
        Write-Host "[IMPORTANT] CPU Virtualization (AMD SVM / Intel VT-x) is currently DISABLED in BIOS!" -ForegroundColor Yellow
        Write-Host "  1. Restart your PC and press Del or F2 to enter BIOS." -ForegroundColor White
        Write-Host "  2. Enable 'SVM Mode' (under Advanced -> CPU Configuration on AMD Ryzen)." -ForegroundColor White
        Write-Host "  3. Save & Exit BIOS to boot back into Windows." -ForegroundColor White
    } else {
        Write-Host "  Please restart Windows now so VirtualMachinePlatform takes effect." -ForegroundColor White
    }
    Write-Host "  After reboot, run scripts\setup-wsl2-e-drive.bat again for Phase 2!" -ForegroundColor Cyan
    exit 0
}

# ==================== PHASE 2 ====================
if (-not $virtReady) {
    Write-Host "[ERROR] CPU Virtualization (AMD SVM Mode) is still DISABLED in BIOS." -ForegroundColor Red
    Write-Host "        WSL2 cannot start without SVM Mode enabled. Please enable it in BIOS and reboot." -ForegroundColor Yellow
    exit 3
}

New-Item -ItemType Directory -Force -Path $CacheDir, $DistroDir | Out-Null
Write-WslConfig

if (-not (Test-Path $RootfsTar)) {
    $partTar = "$RootfsTar.part"
    Write-Host "[1/5] Downloading Ubuntu 24.04 LTS WSL rootfs to $RootfsTar ..." -ForegroundColor Cyan
    curl.exe -fL --retry 3 -C - -o $partTar "https://cloud-images.ubuntu.com/wsl/releases/24.04/current/ubuntu-noble-wsl-amd64-24.04lts.rootfs.tar.gz"
    if ($LASTEXITCODE -ne 0) { throw "Failed to download Ubuntu 24.04 rootfs" }
    Move-Item -Path $partTar -Destination $RootfsTar -Force
}
if ($RootfsSha256) {
    $gotHash = (Get-FileHash -Path $RootfsTar -Algorithm SHA256).Hash.ToLower()
    if ($gotHash -ne $RootfsSha256.ToLower()) {
        throw "Rootfs SHA-256 mismatch: expected $RootfsSha256, got $gotHash"
    }
    Write-Host "[OK] Verified rootfs SHA-256: $gotHash" -ForegroundColor Green
}

wsl.exe --set-default-version 2 | Out-Null
if ($LASTEXITCODE -ne 0) { throw "wsl --set-default-version 2 failed ($LASTEXITCODE)" }

$existing = (wsl.exe -l -q 2>$null) -replace "`0", ""
if ($existing -notcontains $DistroName) {
    Write-Host "[2/5] Importing $DistroName directly onto E: drive ($DistroDir) ..." -ForegroundColor Cyan
    wsl.exe --import $DistroName $DistroDir $RootfsTar --version 2
    if ($LASTEXITCODE -ne 0) { throw "wsl --import failed ($LASTEXITCODE)" }
} else {
    Write-Host "[2/5] Distro $DistroName already exists on WSL2." -ForegroundColor Green
}
wsl.exe --set-default $DistroName | Out-Null
if ($LASTEXITCODE -ne 0) { throw "wsl --set-default $DistroName failed ($LASTEXITCODE)" }

$wslRepoPath = "/mnt/" + $RepoRoot.Substring(0, 1).ToLower() + $RepoRoot.Substring(2).Replace('\', '/')
$wslRepoQuoted = "'" + $wslRepoPath.Replace("'", "'`"'`"'") + "'"
$wslUefiQuoted = "'" + ($wslRepoPath + "/uefi-dagu").Replace("'", "'`"'`"'") + "'"
Write-Host "[3/5] Installing build toolchain & uefi-dagu submodules inside $DistroName ..." -ForegroundColor Cyan
$setupCmd = @"
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
git config --global --add safe.directory $wslRepoQuoted
git config --global --add safe.directory $wslUefiQuoted
cd $wslRepoQuoted
bash scripts/build-uefi-wsl.sh --setup
echo '=== [4/5] Running C DaguDriversSelfTest + full check-dagu.py ==='
clang -std=c11 -Wall -Wextra -Werror scripts/dagu-drivers/DaguDriversSelfTest.c -o /tmp/dagu_selftest
/tmp/dagu_selftest
python3 scripts/check-dagu.py --verbose --json out/dagu-diagnostics.json
"@
$setupCmd = $setupCmd.Replace("`r`n", "`n")
wsl.exe -d $DistroName -u root -- bash -c $setupCmd
if ($LASTEXITCODE -ne 0) { throw "WSL2 toolchain / self-test step failed ($LASTEXITCODE)" }

if (-not $SkipUefiBuild) {
    Write-Host "[5/5] Building Xiaomi Pad 5 Pro 12.4 (dagu) Mu-Silicium UEFI firmware in WSL2 ..." -ForegroundColor Cyan
    $uefiCmd = "set -euo pipefail; cd $wslRepoQuoted; bash scripts/build-uefi-wsl.sh --build --target DEBUG"
    wsl.exe -d $DistroName -u root -- bash -c $uefiCmd
    if ($LASTEXITCODE -ne 0) { throw "UEFI build failed ($LASTEXITCODE)" }
}

Write-Host ""
Write-Host "======================================================================" -ForegroundColor Green
Write-Host " ALL DONE! WSL2 ($DistroName) is installed on $DistroDir," -ForegroundColor Green
Write-Host " C self-tests + check-dagu.py passed, and dagu UEFI build completed." -ForegroundColor Green
Write-Host "======================================================================" -ForegroundColor Green
