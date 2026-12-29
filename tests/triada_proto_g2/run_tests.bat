@echo off
rem Host tests for Sub-GHz extra protocol group 2 (MSVC, pure C11 - no ESP-IDF).
rem Ports under test: CAME Atomo, CAME TWEE, Faac SLH, Alutech AT-4N.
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

cl /nologo /std:c11 /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_subghz\include /Fe:test_g2.exe test_g2.c ..\..\components\triada_subghz\src\triada_proto_g2.c
if errorlevel 1 exit /b 1

test_g2.exe
exit /b %errorlevel%
