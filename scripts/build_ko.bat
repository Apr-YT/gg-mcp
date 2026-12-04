@echo off
rem build_ko.bat - one-click KO build entry for Windows + WSL
rem Usage: build_ko.bat [all|rw|brk|release]
rem   all     build both KO files (default)
rem   rw      build rw-driver only
rem   brk     build brk-driver only
rem   release build both KO files and GG-release.sh
setlocal
set "ROOT=%~dp0.."
set "TARGET=%~1"
if "%TARGET%"=="" set "TARGET=all"
if /i "%TARGET%"=="-Target" set "TARGET=%~2"
if "%TARGET%"=="" set "TARGET=all"

if /i "%TARGET%"=="rw" set "TARGET=rwproc"
if /i "%TARGET%"=="brk" set "TARGET=hwbp"

if /i not "%TARGET%"=="all" if /i not "%TARGET%"=="release" if /i not "%TARGET%"=="rwproc" if /i not "%TARGET%"=="hwbp" if /i not "%TARGET%"=="rw-driver" if /i not "%TARGET%"=="brk-driver" (
  echo [FAIL] unknown target: %TARGET%
  echo Usage: build_ko.bat [all^|rw^|brk^|release]
  exit /b 2
)

echo ========================================
echo   GG-MCP KO Build  [target=%TARGET%]
echo ========================================
wsl.exe -d Ubuntu -- true >nul 2>&1
if errorlevel 1 (
  echo [FAIL] WSL Ubuntu is not available.
  exit /b 1
)

wsl.exe -d Ubuntu -- bash -lc "cd $(wslpath -u '%ROOT%') && exec bash scripts/build_ko.sh %TARGET%"
if errorlevel 1 (
  echo [FAIL] KO build failed.
  exit /b 1
)

echo [OK] KO build complete.
endlocal
exit /b 0
