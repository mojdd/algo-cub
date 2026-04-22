@echo off
REM Build cub with Arabic shaping: uses MSYS2 UCRT64 gcc + libraqm (HarfBuzz/FreeType/FriBidi).
REM Run this bat file to get connected Arabic text (CUB_SHAPER=1).
setlocal EnableExtensions
cd /d "%~dp0"

set "MSYS2_ROOT=C:\msys64"
set "UCRT=%MSYS2_ROOT%\ucrt64"
set "BASH=%MSYS2_ROOT%\usr\bin\bash.exe"

if not exist "%UCRT%\bin\gcc.exe" (
    echo [error] Expected MSYS2 UCRT64 at %UCRT%
    echo Install from https://www.msys2.org then run:
    echo   pacman -S mingw-w64-ucrt-x86_64-gcc mingw-w64-ucrt-x86_64-make mingw-w64-ucrt-x86_64-pkgconf
    echo   pacman -S mingw-w64-ucrt-x86_64-libraqm mingw-w64-ucrt-x86_64-harfbuzz mingw-w64-ucrt-x86_64-freetype
    echo   pacman -S mingw-w64-ucrt-x86_64-glfw
    exit /b 1
)

if not exist "%BASH%" (
    echo [error] MSYS2 bash not found at %BASH%
    exit /b 1
)

echo [build-ucrt] Using MSYS2 UCRT64 + bash for Arabic shaping support...

REM Build via bash so pkg-config and mingw32-make are on PATH
"%BASH%" -lc "export PATH=/ucrt64/bin:/usr/bin:$PATH; export PKG_CONFIG_PATH=/ucrt64/lib/pkgconfig; cd '%~dp0' && mingw32-make clean; mingw32-make"
if errorlevel 1 (
    echo [error] Build failed.
    exit /b 1
)

call "%~dp0copy-msys2-dlls.bat" "%UCRT%"

echo.
echo Build OK. Run:  build\cub.exe  (DLLs copied to build\)
echo If a DLL is still missing, add to PATH: %UCRT%\bin
echo.

endlocal
