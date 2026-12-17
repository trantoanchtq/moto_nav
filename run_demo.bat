@echo off
chcp 65001 >nul
setlocal EnableExtensions
set "ROOT=%~dp0"

if not exist "%ROOT%build\sim_pc.exe" (
    echo [MotoNav] Dang bien dich sim_pc.exe...
    setlocal
    set "PATH=C:\msys64\ucrt64\bin;%PATH%"
    cmake -S "%ROOT%." -B "%ROOT%build" -G Ninja -DCMAKE_BUILD_TYPE=Release || goto :err
    cmake --build "%ROOT%build" || goto :err
    endlocal
)

if not exist "%ROOT%tests\out\hcmc_demo.mnav" (
    echo [MotoNav] Dang tao ban do mau hcmc_demo.mnav...
    python "%ROOT%tools\build_tiles.py" --demo --out "%ROOT%tests\out\hcmc_demo.mnav" || goto :err
)

echo.
echo ============================================================
echo   MotoNav v2.1 - Gia lap Windows (240x320 @ 2x)
echo ============================================================
echo   Nut cung ngay duoi man hinh: Bam chuot / Cuon Zoom / Keo Pan ban do
echo   Phim tat: [+/-] Zoom In/Out   [0/Z] Auto Zoom   [N] Bac/Huong xe
echo             [Mui ten] Dich map  [C] Ve tam xe     [L] Thu lan duong
echo             [K] Thu bien bao    [T] Dem/Nang      [M] Che do man  [S] Chup PNG  [Space] Tam dung
echo ============================================================
echo.

start "MotoNav Simulator" "%ROOT%build\sim_pc.exe" --port 9021 --screenshot-dir "%ROOT%tests\out\frames"
timeout /t 1 /nobreak >nul

echo [MotoNav] Dang chay kich ban day du (vietnam_full)...
python "%ROOT%tools\phone_sim.py" --host 127.0.0.1 --port 9021 --mnav "%ROOT%tests\out\hcmc_demo.mnav" --scenario vietnam_full --pace 0.45

:menu
echo.
echo ---------------- MENU CHAY THU MOTONAV v2.1 ----------------
echo   1. Chay lai toan bo kich ban VN (vietnam_full)
echo   2. Dung den do giu goc huong (red_light)
echo   3. Cua hem hep 8 km/h (narrow_alley)
echo   4. Vong xoay Hang Xanh (roundabout)
echo   5. Re nham hem song song 10m - lech tuyen (wrong_parallel_alley)
echo   6. Mat GPS 5 giay trong ham/hem sau (gps_loss_5s)
echo   7. Bien toc do 50 km/h + qua toc do 58 km/h + Cam den do (speed_camera)
echo   8. Mo bao cao so sanh Goong vs Google (bench_report.html)
echo   9. Chay toan bo Unit Test C++ va Python
echo   0. Thoat
echo ------------------------------------------------------------
set "CHOICE="
set /p "CHOICE=Chon muc (0-9): "

if "%CHOICE%"=="1" set "SC=vietnam_full" & goto :run_sc
if "%CHOICE%"=="2" set "SC=red_light" & goto :run_sc
if "%CHOICE%"=="3" set "SC=narrow_alley" & goto :run_sc
if "%CHOICE%"=="4" set "SC=roundabout" & goto :run_sc
if "%CHOICE%"=="5" set "SC=wrong_parallel_alley" & goto :run_sc
if "%CHOICE%"=="6" set "SC=gps_loss_5s" & goto :run_sc
if "%CHOICE%"=="7" set "SC=speed_camera" & goto :run_sc
if "%CHOICE%"=="8" goto :open_bench
if "%CHOICE%"=="9" goto :run_tests
if "%CHOICE%"=="0" goto :eof
goto :menu

:run_sc
tasklist /fi "imagename eq sim_pc.exe" 2>nul | find /i "sim_pc.exe" >nul
if errorlevel 1 (
    start "MotoNav Simulator" "%ROOT%build\sim_pc.exe" --port 9021 --screenshot-dir "%ROOT%tests\out\frames"
    timeout /t 1 /nobreak >nul
)
echo [MotoNav] Running scenario: %SC%...
python "%ROOT%tools\phone_sim.py" --host 127.0.0.1 --port 9021 --mnav "%ROOT%tests\out\hcmc_demo.mnav" --scenario %SC% --pace 0.45
goto :menu

:open_bench
if not exist "%ROOT%tests\out\bench_report.html" (
    python "%ROOT%tools\bench_routing.py" --sample --out "%ROOT%tests\out\bench_report.html"
)
start "" "%ROOT%tests\out\bench_report.html"
goto :menu

:run_tests
"%ROOT%build\test_moto_nav.exe" "%ROOT%tests\golden_packets.json" "%ROOT%tests\out"
python "%ROOT%tests\test_python_suite.py"
goto :menu

:err
echo.
echo [LOI] Khoi chay that bai! Nhan phim bat ky de thoat.
pause >nul
exit /b 1
