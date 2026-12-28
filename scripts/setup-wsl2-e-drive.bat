@echo off
:: SPDX-License-Identifier: BSD-2-Clause-Patent
:: Double-click or run to install WSL2 onto E:\WSL\Ubuntu-24.04 and build dagu UEFI + self-tests.
setlocal
net session >nul 2>&1
if %errorLevel% NEQ 0 (
    echo Requesting Administrator privileges via standard Windows UAC prompt...
    powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath \"%~f0\" -ArgumentList '%*' -Verb RunAs"
    exit /b
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install-wsl2-e-drive.ps1" %*
echo.
pause
