@echo off
rem EasyEFI Windows 一键刷盘（自提权）
rem 用法: 双击本文件；或命令行 flash-usb-win.cmd [DiskNumber]
setlocal
net session >nul 2>&1
if errorlevel 1 (
  powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -ArgumentList '%*' -Verb RunAs"
  exit /b
)
set DISK=%~1
if "%DISK%"=="" set DISK=2
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0flash-usb-win.ps1" ^
  -DiskNumber %DISK% ^
  -ImagePath "D:\EasyEFI\easyefi-integrated.img" ^
  -ExpectedImageSha "3ed247c3db439b97401125c792f67780234077eadae12989474256e3de9dc538" ^
  -ExpectedDiskSize 31457280000 ^
  -ExpectedSerial "FC001F4C4881F" ^
  -ExpectedModel "ERAZER F503"
echo.
echo EXITCODE=%ERRORLEVEL%
echo log: D:\EasyEFI\.flash-usb-win.log
pause
