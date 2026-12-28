@echo off
rem Host tests for components/triada_nrf24 (MSVC, pure C11 - no ESP-IDF).
setlocal
cd /d "%~dp0"

set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist %VCVARS% set VCVARS="C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"

if not exist %VCVARS% (
    echo ERROR: vcvars64.bat not found - install VS 2022 or adjust VCVARS
    exit /b 1
)

call %VCVARS% >nul
if errorlevel 1 (
    echo ERROR: vcvars64.bat failed
    exit /b 1
)

cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_nrf24\include /Fe:test_nrf24.exe test_nrf24_core.c ..\..\components\triada_nrf24\src\triada_nrf24_core.c
if errorlevel 1 exit /b 1

test_nrf24.exe
if errorlevel 1 exit /b 1

cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_nrf24\include /Fe:test_mj.exe test_mj_core.c ..\..\components\triada_nrf24\src\triada_nrf24_core.c ..\..\components\triada_nrf24\src\triada_nrf24_mj.c
if errorlevel 1 exit /b 1

test_mj.exe
exit /b %errorlevel%
