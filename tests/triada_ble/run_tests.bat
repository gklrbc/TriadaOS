@echo off
rem Host tests for the triada_ble pure core (MSVC, C11).
cd /d "%~dp0"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul

cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_ble\include /Fe:test_ble.exe test_ble_core.c ..\..\components\triada_ble\src\triada_ble_core.c
test_ble.exe
echo Exit code: %errorlevel%
