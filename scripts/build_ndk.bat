@echo off
rem build_ndk.bat - build device artifacts with Android NDK (agentd only)
rem usage: build_ndk.bat [NDK dir] [Capstone dir]
rem   NDK default:      D:\Kiln\android-ndk-r30
rem   Capstone default: D:\Kiln\capstone\capstone-5.0.1
setlocal
set ROOT=%~dp0..
set NDK=%1
if "%NDK%"=="" set NDK=D:\Kiln\android-ndk-r30
set CAPSTONE=%2
if "%CAPSTONE%"=="" set CAPSTONE=D:\Kiln\capstone\capstone-5.0.1
set BIN=%NDK%\toolchains\llvm\prebuilt\windows-x86_64\bin
set CC=%BIN%\aarch64-linux-android28-clang.cmd
set OUT=%ROOT%\build\native
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%ROOT%\build\agentd" mkdir "%ROOT%\build\agentd"

if not exist "%CC%" (
  echo [FAIL] NDK clang not found at %CC%
  exit /b 1
)
if not exist "%CAPSTONE%\libcapstone.a" (
  echo [FAIL] %CAPSTONE%\libcapstone.a not found.
  exit /b 1
)

echo [1/1] memko-agentd (with optimizations) ...
call "%CC%" -O3 -g0 -flto -ffile-prefix-map=%ROOT%=/src -Wall -I"%ROOT%" -I"%CAPSTONE%\include" -o "%ROOT%\build\agentd\memko-agentd" ^
  "%ROOT%\agentd\main.c" ^
  "%ROOT%\agentd\wire_io.c" ^
  "%ROOT%\agentd\wire_auth.c" ^
  "%ROOT%\agentd\cmd_proc.c" ^
  "%ROOT%\agentd\cmd_analyze.c" ^
  "%ROOT%\agentd\cmd_touch.c" ^
  "%ROOT%\agentd\screen.c" ^
  "%ROOT%\agentd\cmd_status.c" ^
  "%ROOT%\agentd\cmd_shell.c" ^
  "%ROOT%\agentd\cmd_view.c" ^
  "%ROOT%\agentd\cmd_search.c" ^
  "%ROOT%\agentd\cmd_mem.c" ^
  "%ROOT%\agentd\dump.c" ^
  "%ROOT%\agentd\process.c" ^
  "%ROOT%\agentd\driver.c" ^
  "%ROOT%\agentd\search.c" ^
  "%ROOT%\agentd\freeze.c" ^
  "%ROOT%\agentd\watch.c" ^
  "%ROOT%\agentd\disasm.c" ^
  "%ROOT%\agentd\elfsym.c" ^
  "%ROOT%\agentd\ko_version.c" ^
  "%ROOT%\third_party\cJSON.c" ^
  "%CAPSTONE%\libcapstone.a" -pie
if errorlevel 1 ( echo [FAIL] agentd & exit /b 1 )

rem 去掉 DWARF（-g0 已不生成，这里对遗留/内联产物兜底）；保留 .symtab 供崩溃回溯
if exist "%BIN%\llvm-strip.exe" (
  "%BIN%\llvm-strip.exe" --strip-debug "%ROOT%\build\agentd\memko-agentd"
) else (
  echo [WARN] llvm-strip.exe not found, skip strip
)

echo [OK] build\agentd\memko-agentd
endlocal
