@echo off
rem TriadaOS - host tests for the triada_wifi pure core (MSVC cl.exe).
setlocal
cd /d "%~dp0"

call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
    echo Failed to load the MSVC x64 environment
    exit /b 1
)

cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_wifi\include /Fe:test_wifi.exe test_wifi_core.c ..\..\components\triada_wifi\src\triada_wifi_core.c
if errorlevel 1 (
    echo Build failed
    exit /b 1
)

test_wifi.exe
exit /b %errorlevel%
