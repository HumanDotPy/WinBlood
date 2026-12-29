@echo off
setlocal EnableExtensions EnableDelayedExpansion
rem Independent WinBlood emergency Explorer recovery and one-login Undo.
rem Zero dependency on PowerShell 7, Blood, wb-login.exe, or wb-bar.exe.
rem Safe to run from Ctrl+Shift+Esc -> Task Manager -> File -> Run new task.

set "REGKEY=%WINBLOOD_RECOVER_REGKEY%"
if "!REGKEY!"=="" set "REGKEY=HKCU\Software\Microsoft\Windows NT\CurrentVersion\Winlogon"

set "SHELL_VAL="
for /f "tokens=1,2,*" %%A in ('reg query "!REGKEY!" /v Shell 2^>nul ^| findstr /I /R /C:"^ *Shell  *REG_SZ"') do (
    set "SHELL_VAL=%%C"
)

if defined SHELL_VAL (
    set "NOQMARK=!SHELL_VAL:?=!"
    if not "!NOQMARK!"=="!SHELL_VAL!" goto :refuse_shell
    set "SAFE=!SHELL_VAL:"=?!"
    echo(!SAFE!|findstr /I /R /C:"^?[A-Za-z]:\\[^?]*\\wb-login\.exe? --sign-in-once$" >nul 2>&1
    if not errorlevel 1 goto :remove_shell
    echo(!SAFE!|findstr /I /R /C:"^?[A-Za-z]:\\[^?]*\\wb-bar\.exe? --sign-in-once$" >nul 2>&1
    if not errorlevel 1 goto :remove_shell
    goto :refuse_shell
) else (
    echo [WinBlood Recover] No per-user Winlogon Shell override present.
    goto :check_explorer
)

:refuse_shell
echo [WinBlood Recover] Refusing to remove non-WinBlood Shell value: !SHELL_VAL!
exit /b 2

:remove_shell
reg delete "!REGKEY!" /v Shell /f >nul 2>&1
if errorlevel 1 (
    echo [WinBlood Recover] Failed to delete Shell value under !REGKEY!
    exit /b 3
)
echo [WinBlood Recover] Removed WinBlood one-login Shell override.

:check_explorer
if "!WINBLOOD_RECOVER_NO_EXPLORER!"=="1" exit /b 0
tasklist /FI "IMAGENAME eq explorer.exe" 2>nul | find /I "explorer.exe" >nul 2>&1
if errorlevel 1 (
    echo [WinBlood Recover] Starting Windows Explorer...
    start "" "%WINDIR%\explorer.exe"
) else (
    echo [WinBlood Recover] Windows Explorer is already running.
)
exit /b 0
