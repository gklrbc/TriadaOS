@echo off
setlocal EnableExtensions

cd /d "%~dp0"

rem TriadaOS build: ESP-IDF v5.4.1 -> build_triada\triadaos_merged.bin
rem (bootloader @0x0, partition table @0x8000, app @0x20000; DIO header).
rem Install on device: copy the merged .bin to SD /ext/firmware/ (or /firmware/)
rem and use Momentum's Dual Boot app -> Install.

if not defined ESP_IDF_DIR (
    if exist "D:\esp\esp-idf\export.bat" (
        set "ESP_IDF_DIR=D:\esp\esp-idf"
    ) else if exist "C:\Espressif\frameworks\esp-idf-v5.4.1\export.bat" (
        set "ESP_IDF_DIR=C:\Espressif\frameworks\esp-idf-v5.4.1"
    )
)
if not defined ESP_IDF_DIR (
    echo ERROR: ESP-IDF v5.4.1 not found; set ESP_IDF_DIR.
    exit /b 1
)

if not defined IDF_TOOLS_PATH (
    if exist "D:\esp\espressif\python_env" (
        set "IDF_TOOLS_PATH=D:\esp\espressif"
    ) else (
        for %%I in ("%ESP_IDF_DIR%\..\..") do set "IDF_TOOLS_PATH=%%~fI"
    )
)

set "BUILD_DIR=build_triada"
set "MERGED_BIN=%BUILD_DIR%\triadaos_merged.bin"

set "IDF_PYTHON_DIR="
for /d %%P in ("%IDF_TOOLS_PATH%\python_env\idf5.4_py*") do if exist "%%~fP\Scripts\python.exe" set "IDF_PYTHON_DIR=%%~fP\Scripts"
if defined IDF_PYTHON_DIR set "PATH=%IDF_PYTHON_DIR%;%PATH%"

echo [1/4] Activating ESP-IDF...
call "%ESP_IDF_DIR%\export.bat"
if errorlevel 1 exit /b %errorlevel%

set "IDF_CCACHE_ENABLE="

echo [2/4] Configuring TriadaOS (esp32s3)...
if not exist "%BUILD_DIR%\build.ninja" (
    idf.py -B "%BUILD_DIR%" -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" set-target esp32s3
    if errorlevel 1 exit /b %errorlevel%
)

echo [3/4] Building...
idf.py -B "%BUILD_DIR%" -DSDKCONFIG_DEFAULTS="sdkconfig.defaults" reconfigure build
if errorlevel 1 exit /b %errorlevel%

if not exist "%BUILD_DIR%\triadaos.bin" (
    echo ERROR: app image not generated.
    exit /b 1
)

echo [4/4] Merging flash image...
python -m esptool --chip esp32s3 merge_bin -o "%MERGED_BIN%" --flash_mode dio --flash_freq 80m --flash_size 16MB ^
    0x0 "%BUILD_DIR%\bootloader\bootloader.bin" ^
    0x8000 "%BUILD_DIR%\partition_table\partition-table.bin" ^
    0x20000 "%BUILD_DIR%\triadaos.bin"
if errorlevel 1 exit /b %errorlevel%

echo.
echo TriadaOS merged image: %CD%\%MERGED_BIN%
exit /b 0
