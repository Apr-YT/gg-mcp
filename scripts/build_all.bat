@echo off
rem build_all.bat - unified build entry
rem Usage: build_all.bat [-Target pc|android|ko|release|all]   (default: all)
setlocal
set "ROOT=%~dp0.."
set "TARGET=%~1"
if /i "%TARGET%"=="-Target" set "TARGET=%~2"
if "%TARGET%"=="" set "TARGET=all"

set "BUILD_PC="
set "BUILD_ANDROID="
set "BUILD_KO="
set "PACK_RELEASE="
if /i "%TARGET%"=="all" (
  set "BUILD_PC=1"
  set "BUILD_ANDROID=1"
  set "BUILD_KO=1"
)
if /i "%TARGET%"=="pc" set "BUILD_PC=1"
if /i "%TARGET%"=="android" set "BUILD_ANDROID=1"
if /i "%TARGET%"=="ko" set "BUILD_KO=1"
if /i "%TARGET%"=="release" (
  set "BUILD_KO=1"
  set "PACK_RELEASE=1"
)
if not defined BUILD_PC if not defined BUILD_ANDROID if not defined BUILD_KO (
  echo [FAIL] unknown target: %TARGET%
  echo Usage: build_all.bat [-Target pc^|android^|ko^|release^|all]
  exit /b 2
)

echo ========================================
echo   GG-MCP Unified Build  [target=%TARGET%]
echo ========================================
echo.

if defined BUILD_PC (
  echo [1/3] Building PC server...
  call "%ROOT%\scripts\build_pc.bat"
  if errorlevel 1 ( echo [FAIL] PC build failed & exit /b 1 )
  echo [OK] PC server built
  echo.
)

if defined BUILD_ANDROID (
  echo [2/3] Building Android agentd...
  call "%ROOT%\scripts\build_ndk.bat"
  if errorlevel 1 ( echo [FAIL] Android build failed & exit /b 1 )
  echo [OK] Android agentd built
  echo.
)

if defined BUILD_KO (
  echo [3/3] Building KO drivers...
  if defined PACK_RELEASE (
    call "%ROOT%\scripts\build_ko.bat" release
  ) else (
    call "%ROOT%\scripts\build_ko.bat" all
  )
  if errorlevel 1 ( echo [FAIL] KO build failed & exit /b 1 )
  echo [OK] KO drivers built
  echo.
)

echo [summary]
set "MISSING=0"
if defined BUILD_PC if exist "%ROOT%\build\pc\gg-ghost-mcp.exe" (echo   PC:      build\pc\gg-ghost-mcp.exe  OK) else (echo   PC:      build\pc\gg-ghost-mcp.exe  MISSING & set "MISSING=1")
if defined BUILD_ANDROID if exist "%ROOT%\build\agentd\gg-agentd" (echo   Android: build\agentd\gg-agentd  OK) else (echo   Android: build\agentd\gg-agentd  MISSING & set "MISSING=1")
if defined BUILD_KO if exist "%ROOT%\build\ko\rw-driver.ko" (echo   RW KO:   build\ko\rw-driver.ko  OK) else (echo   RW KO:   build\ko\rw-driver.ko  MISSING & set "MISSING=1")
if defined BUILD_KO if exist "%ROOT%\build\ko\brk-driver.ko" (echo   BP KO:   build\ko\brk-driver.ko  OK) else (echo   BP KO:   build\ko\brk-driver.ko  MISSING & set "MISSING=1")
if defined PACK_RELEASE if exist "%ROOT%\build\GG-release.sh" (echo   Release: build\GG-release.sh  OK) else (echo   Release: build\GG-release.sh  MISSING & set "MISSING=1")

echo.
if "%MISSING%"=="1" (
  echo [FAIL] a requested target produced no artifact
  endlocal
  exit /b 1
)

echo ========================================
echo   Build Complete
echo ========================================
endlocal
exit /b 0
