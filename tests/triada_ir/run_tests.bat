@echo off
rem Host tests for triada_ir_core.c (MSVC x64, C11)
cd /d %~dp0
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /W4 /D_CRT_SECURE_NO_WARNINGS /I..\..\components\triada_ir\include /Fe:test_ir.exe test_ir_core.c ..\..\components\triada_ir\src\triada_ir_core.c
if errorlevel 1 exit /b 1
test_ir.exe
exit /b %errorlevel%
