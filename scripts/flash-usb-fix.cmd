@echo off
rem EasyEFI Windows 刷盘收尾/修复（自提权）：重新扫描 + 扩 NTFS + 内容校验
rem 用途：刷盘后 Windows 未枚举分区、或需要单独补做 P3 扩容时运行
setlocal
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -ArgumentList '%*' -Verb RunAs"
  exit /b
)
set DISK=%~1
if "%DISK%"=="" set DISK=2
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash-usb-fix.ps1" -DiskNumber %DISK% -ImagePath "D:\EasyEFI\easyefi-integrated.img"
echo.
echo EXITCODE=%ERRORLEVEL%
echo log: D:\EasyEFI\.flash-fix.log
pause
