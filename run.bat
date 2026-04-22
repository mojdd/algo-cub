@echo off
REM Build with gcc + make, then run cub.exe. Prefer MSYS2 UCRT64 so Arabic shaping (libraqm) links.
REM In PowerShell use: .\run.bat
setlocal EnableExtensions
cd /d "%~dp0"

REM Optional: set MSYS2_ROOT=D:\msys64 before run if MSYS2 is not in C:\msys64
if not defined MSYS2_ROOT set "MSYS2_ROOT=C:\msys64"
set "UCRT=%MSYS2_ROOT%\ucrt64"
set "USE_UCRT=0"
if exist "%UCRT%\bin\gcc.exe" (
  set "USE_UCRT=1"
  set "PATH=%UCRT%\bin;%PATH%"
  set "PKG_CONFIG_PATH=%UCRT%\lib\pkgconfig"
  echo [run] gcc from: %UCRT%\bin  ^(PKG_CONFIG_PATH set for libraqm^)
) else (
  echo [run] No UCRT64 at %UCRT% — using gcc from PATH. For Arabic shaping install MSYS2 and pacman -S ... libraqm
)

where gcc >nul 2>&1
if errorlevel 1 (
  echo [error] gcc not found. Install MSYS2 UCRT64 or add MinGW gcc to PATH.
  exit /b 1
)

set "MAKECMD=make"
where make >nul 2>&1
if errorlevel 1 (
  set "MAKECMD=mingw32-make"
  where mingw32-make >nul 2>&1
  if errorlevel 1 (
    echo [error] make or mingw32-make not found. MSYS2: pacman -S mingw-w64-ucrt-x86_64-make
    exit /b 1
  )
)

echo.
gcc --version | findstr /i "gcc"
echo Building with: %MAKECMD%
%MAKECMD%
if errorlevel 1 exit /b 1

if "%USE_UCRT%"=="1" (
  call "%~dp0copy-msys2-dlls.bat" "%UCRT%"
  set "PATH=%UCRT%\bin;%PATH%"
)

if exist "build\cub.exe" (
  echo.
  echo Running build\cub.exe ...
  "build\cub.exe" "..\..\binary\b.exe"
) else (
  echo [error] build\cub.exe missing after build.
  exit /b 1
)

endlocal
