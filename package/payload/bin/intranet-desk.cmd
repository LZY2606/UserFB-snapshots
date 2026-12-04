@echo off
REM 内网桌面工作台 1.4.0 演示启动器（Windows 占位等价物，供跨平台对照）
setlocal
set "APP_HOME=%~dp0.."
echo ==========================================
echo  Intranet Desk 1.4.0 (offline demo)
echo  APP_HOME=%APP_HOME%
if exist "%APP_HOME%\conf\intranet.conf" type "%APP_HOME%\conf\intranet.conf"
echo ==========================================
echo  Demo launcher finished (no network access).
endlocal
