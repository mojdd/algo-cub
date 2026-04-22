@echo off
REM Copy MinGW DLLs next to build\cub.exe so it runs without setting PATH (Arabic / GLFW deps).
setlocal EnableExtensions
set "UCRT=%~1"
if "%UCRT%"=="" set "UCRT=C:\msys64\ucrt64"
set "BIN=%UCRT%\bin"
set "OUT=%~dp0build"
if not exist "%BIN%" (
    echo [copy-msys2-dlls] Skip: not found: %BIN%
    exit /b 0
)
if not exist "%OUT%" mkdir "%OUT%"
echo [copy-msys2-dlls] %BIN% -^> %OUT%
for %%P in (libraqm libharfbuzz libfreetype libfribidi zlib1 libbz2 libpng libintl libiconv libbrotli libgraphite libglib-2 libglfw) do (
  for %%F in ("%BIN%\%%P*.dll") do (
    if exist "%%F" copy /Y "%%F" "%OUT%\" >nul 2>&1
  )
)
REM HarfBuzz / FreeType sometimes pull these:
for %%P in (libstdc++ libgcc_s_seh libwinpthread libbrotlicommon libbrotlidec) do (
  for %%F in ("%BIN%\%%P*.dll") do (
    if exist "%%F" copy /Y "%%F" "%OUT%\" >nul 2>&1
  )
)
endlocal
