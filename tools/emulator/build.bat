@echo off
setlocal
rem Build the Win32 TriadaOS UI emulator with MSVC (no external dependencies).
rem Override VCVARS if Visual Studio lives elsewhere.
if not defined VCVARS set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo ERROR: vcvars64.bat not found: %VCVARS%
    exit /b 1
)
call "%VCVARS%" >nul
if not exist "%~dp0build" mkdir "%~dp0build"
cl /nologo /std:c11 /utf-8 /W3 /O2 /D_CRT_SECURE_NO_WARNINGS ^
    /I"%~dp0..\..\components\triada_gfx\include" ^
    /I"%~dp0..\..\components\triada_ui\include" ^
    /Fo"%~dp0build\\" /Fe"%~dp0build\triadaos_emu.exe" ^
    "%~dp0emu_main.c" ^
    "%~dp0..\..\components\triada_gfx\src\triada_gfx.c" ^
    "%~dp0..\..\components\triada_gfx\src\triada_gfx_fonts.c" ^
    "%~dp0..\..\components\triada_ui\src\triada_ui_core.c" ^
    "%~dp0..\..\components\triada_ui\src\triada_ui_list.c" ^
    "%~dp0..\..\components\triada_ui\src\triada_ui_theme.c" ^
    "%~dp0..\..\components\triada_ui\src\triada_ui_art.c" ^
    "%~dp0..\..\components\triada_ui\src\triada_ui_apps.c" ^
    "%~dp0..\..\components\triada_ui\src\scr_keyboard.c" ^
    "%~dp0..\..\components\triada_ui\src\scr_desktop.c" ^
    "%~dp0..\..\components\triada_ui\src\scr_menu.c" ^
    "%~dp0..\..\components\triada_ui\src\scr_system.c" ^
    "%~dp0..\..\components\triada_ui\src\scr_selftest.c" ^
    user32.lib gdi32.lib
if errorlevel 1 exit /b %errorlevel%
echo Built: %~dp0build\triadaos_emu.exe
