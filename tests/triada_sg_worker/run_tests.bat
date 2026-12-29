@echo off
rem Host tests for subghz_worker filter, threshold_rssi and streaming static decoders.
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

cl /nologo /std:c11 /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_subghz\include /Fe:test_sg_worker.exe test_sg_worker.c ..\..\components\triada_subghz\src\triada_sg_worker.c ..\..\components\triada_subghz\src\triada_proto_static.c
if errorlevel 1 exit /b 1

test_sg_worker.exe
exit /b %errorlevel%
