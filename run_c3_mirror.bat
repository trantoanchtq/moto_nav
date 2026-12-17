@echo off
chcp 65001 >nul
setlocal EnableExtensions
set "ROOT=%~dp0"
set "PORT=%~1"
if "%PORT%"=="" set "PORT=COM6"

if not exist "%ROOT%build\sim_pc.exe" (
    echo [MotoNav] Dang bien dich sim_pc.exe...
    setlocal
    set "PATH=C:\msys64\ucrt64\bin;%PATH%"
    cmake -S "%ROOT%." -B "%ROOT%build" -G Ninja -DCMAKE_BUILD_TYPE=Release || goto :err
    cmake --build "%ROOT%build" || goto :err
    endlocal
)

echo ============================================================
echo   MotoNav v2.1 - Xem man hinh ESP32-C3 qua USB CDC (%PORT%)
echo ============================================================
echo   Luu y: Dong Serial Monitor (PlatformIO) truoc khi chay!
echo ============================================================
"%ROOT%build\sim_pc.exe" --usb-mirror %PORT% --screenshot-dir "%ROOT%tests\out\frames_c3"
exit /b %errorlevel%

:err
echo [LOI] Khong khoi chay duoc trinh xem USB Mirror!
pause >nul
exit /b 1
