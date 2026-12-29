@echo off
setlocal
rem Host interaction smoke/fuzz test: real triada_ui + triada_apps screens,
rem stubbed ESP backends. Builds with MSVC (+ASan when available) and runs.
cd /d "%~dp0"
if not defined VCVARS set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo ERROR: vcvars64.bat not found
    exit /b 1
)
call "%VCVARS%" >nul
if not exist build mkdir build

set "R=..\.."
set "INCS=/I"%R%\components\triada_gfx\include" /I"%R%\components\triada_ui\include" /I"%R%\components\triada_apps\include" /I"%R%\components\triada_board\include" /I"%R%\components\triada_wifi\include" /I"%R%\components\triada_ble\include" /I"%R%\components\triada_nrf24\include" /I"%R%\components\triada_subghz\include" /I"%R%\components\triada_ir\include" /I"%~dp0shims""
set "FI=/FI"%~dp0shims\pre.h""

cl /nologo /std:c11 /utf-8 /W3 /O1 /D_CRT_SECURE_NO_WARNINGS /fsanitize=address %INCS% %FI% ^
    /Fo"build\\" /Fe"build\smoke_asan.exe" ^
    test_smoke.c stubs.c shims\win_dirent.c ^
    "%R%\components\triada_gfx\src\triada_gfx.c" ^
    "%R%\components\triada_gfx\src\triada_gfx_fonts.c" ^
    "%R%\components\triada_ui\src\triada_ui_core.c" ^
    "%R%\components\triada_ui\src\triada_ui_list.c" ^
    "%R%\components\triada_ui\src\triada_ui_theme.c" ^
    "%R%\components\triada_ui\src\triada_ui_art.c" ^
    "%R%\components\triada_ui\src\triada_ui_apps.c" ^
    "%R%\components\triada_ui\src\scr_desktop.c" ^
    "%R%\components\triada_ui\src\scr_menu.c" ^
    "%R%\components\triada_ui\src\scr_system.c" ^
    "%R%\components\triada_ui\src\scr_selftest.c" ^
    "%R%\components\triada_ui\src\scr_keyboard.c" ^
    "%R%\components\triada_apps\src\triada_apps.c" ^
    "%R%\components\triada_apps\src\app_wifi.c" ^
    "%R%\components\triada_apps\src\app_nrf24.c" ^
    "%R%\components\triada_apps\src\app_ble.c" ^
    "%R%\components\triada_apps\src\app_ir.c" ^
    "%R%\components\triada_apps\src\app_subghz.c" ^
    "%R%\components\triada_apps\src\app_files.c" ^
    "%R%\components\triada_subghz\src\triada_rawrec.c" ^
    "%R%\components\triada_subghz\src\triada_binraw.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g1.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g2.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g3.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g4.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g5.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g6.c" ^
    "%R%\components\triada_subghz\src\triada_sg_worker.c" "%R%\components\triada_subghz\src\triada_proto_static.c" "%R%\components\triada_subghz\src\triada_proto_extra.c" > build.log 2>&1
if errorlevel 1 (
    echo ASan build failed, retrying without ASan...
    type build.log | findstr /i "error"
    cl /nologo /std:c11 /utf-8 /W3 /O1 /D_CRT_SECURE_NO_WARNINGS %INCS% %FI% ^
        /Fo"build\\" /Fe"build\smoke.exe" ^
        test_smoke.c stubs.c shims\win_dirent.c ^
        "%R%\components\triada_gfx\src\triada_gfx.c" ^
        "%R%\components\triada_gfx\src\triada_gfx_fonts.c" ^
        "%R%\components\triada_ui\src\triada_ui_core.c" ^
        "%R%\components\triada_ui\src\triada_ui_list.c" ^
        "%R%\components\triada_ui\src\triada_ui_theme.c" ^
        "%R%\components\triada_ui\src\triada_ui_art.c" ^
        "%R%\components\triada_ui\src\triada_ui_apps.c" ^
        "%R%\components\triada_ui\src\scr_desktop.c" ^
        "%R%\components\triada_ui\src\scr_menu.c" ^
        "%R%\components\triada_ui\src\scr_system.c" ^
        "%R%\components\triada_ui\src\scr_selftest.c" ^
        "%R%\components\triada_ui\src\scr_keyboard.c" ^
        "%R%\components\triada_apps\src\triada_apps.c" ^
        "%R%\components\triada_apps\src\app_wifi.c" ^
        "%R%\components\triada_apps\src\app_nrf24.c" ^
        "%R%\components\triada_apps\src\app_ble.c" ^
        "%R%\components\triada_apps\src\app_ir.c" ^
        "%R%\components\triada_apps\src\app_subghz.c" ^
        "%R%\components\triada_apps\src\app_files.c" ^
        "%R%\components\triada_subghz\src\triada_rawrec.c" ^
        "%R%\components\triada_subghz\src\triada_binraw.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g1.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g2.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g3.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g4.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g5.c" ^
    "%R%\components\triada_subghz\src\triada_proto_g6.c" ^
    "%R%\components\triada_subghz\src\triada_sg_worker.c" "%R%\components\triada_subghz\src\triada_proto_static.c" "%R%\components\triada_subghz\src\triada_proto_extra.c" > build.log 2>&1
    if errorlevel 1 (
        echo ERROR: build failed
        type build.log
        exit /b 1
    )
    build\smoke.exe
    exit /b %errorlevel%
)
type build.log | findstr /i "warning error"
build\smoke_asan.exe
exit /b %errorlevel%


