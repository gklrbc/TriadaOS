@echo off
rem Host tests for components/triada_subghz (MSVC, pure C11 - no ESP-IDF).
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

cl /nologo /std:c11 /W4 /utf-8 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_subghz\include /Fe:test_subghz.exe test_subghz_core.c ..\..\components\triada_subghz\src\triada_subghz_core.c ..\..\components\triada_subghz\src\triada_subghz_protocols.c ..\..\components\triada_subghz\src\triada_proto_g1.c ..\..\components\triada_subghz\src\triada_proto_g2.c ..\..\components\triada_subghz\src\triada_proto_g3.c ..\..\components\triada_subghz\src\triada_proto_g4.c ..\..\components\triada_subghz\src\triada_proto_g5.c ..\..\components\triada_subghz\src\triada_proto_g6.c ..\..\components\triada_subghz\src\triada_proto_extra.c
if errorlevel 1 exit /b 1

test_subghz.exe
exit /b %errorlevel%
