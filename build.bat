@echo off
rem Builds proton-port-sync.exe into build\Release\ using CMake + MSVC.
setlocal
cd /d "%~dp0"

where cmake >nul 2>nul
if errorlevel 1 (
    echo error: cmake was not found on PATH
    exit /b 1
)

cmake -S . -B build -G "Visual Studio 17 2022" -A x64 || exit /b 1
cmake --build build --config Release || exit /b 1

echo.
echo Built: %~dp0build\Release\proton-port-sync.exe
endlocal
