@echo off
:: SPDX-License-Identifier: BSD-2-Clause-Patent
:: Double-click or run to install WSL2 onto E:\WSL\Ubuntu-24.04 and build dagu UEFI + self-tests.
setlocal
net session >nul 2>&1
if %errorLevel% NEQ 0 (
    echo Requesting Administrator privileges via standard Windows UAC prompt...
    set "DAGU_SELF=%~f0"
    if "%~1"=="" (
        powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath $env:COMSPEC -ArgumentList @('/c', ('\"' + $env:DAGU_SELF + '\"')) -Verb RunAs"
    ) else (
        set "DAGU_ARGS=%*"
        powershell -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath $env:COMSPEC -ArgumentList @('/c', ('\"' + $env:DAGU_SELF + '\" ' + $env:DAGU_ARGS)) -Verb RunAs"
    )
    exit /b %errorlevel%
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0install-wsl2-e-drive.ps1" %*
set "DAGU_RC=%errorlevel%"
echo.
pause
exit /b %DAGU_RC%
