@echo off
setlocal EnableExtensions

set "ROOT=%~dp0"
set "APP_TARGET=tl-dps-overlay"
set "EXE=%ROOT%%APP_TARGET%.exe"

cd /d "%ROOT%"

echo ============================================================
echo   Release build
echo ============================================================

echo.
echo [1/3] Configure (if needed)...
set "APP_CONFIGURED="
if exist "build\CMakeCache.txt" if exist "build\%APP_TARGET%.vcxproj" set "APP_CONFIGURED=1"
if not defined APP_CONFIGURED (
    cmake -S . -B build -G "Visual Studio 17 2022" -A x64
    if errorlevel 1 goto :fail
) else (
    echo        already configured, skipping.
)

echo.
echo [2/3] Build Release...
cmake --build build --config Release --target %APP_TARGET%
if errorlevel 1 goto :fail

echo.
echo [3/3] Strip debug artifacts...
del /q "%ROOT%*.pdb" "%ROOT%*.ilk" 2>nul
del /q "build\Release\*.pdb" "build\Release\*.ilk" 2>nul
del /q /s "build\*.iobj" "build\*.ipdb" 2>nul
echo        done.

echo.
echo ============================================================
echo   DONE
echo ============================================================
for %%F in ("%EXE%") do echo   Output: %%F  (%%~zF bytes)
echo.
pause
exit /b 0

:fail
echo.
echo ********************************************
echo   BUILD FAILED - see error above.
echo ********************************************
echo.
pause
exit /b 1
