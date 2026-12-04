@echo off
rem benchmark.bat - end-to-end latency benchmark (PC server -> adb -> agentd -> KO)
rem NOTE: ASCII-only on purpose (cmd parses .bat in the ANSI codepage).
rem
rem 2026-10-15: this script used to build tests\benchmark\memory_read.c, which never
rem existed anywhere in the repo, so it always died at the compile step.
rem 2026-12-05: replaced by tests\bench\bench_mcp.py, which measures the real path
rem an AI client takes: MCP tool call -> server -> adb -> agentd -> KO -> back.
rem Requires: device attached, agentd running, adb forward established (deploy.ps1).
setlocal
set "ROOT=%~dp0.."
set "SCRIPT=%ROOT%\tests\bench\bench_mcp.py"

echo === GG-MCP benchmark (end-to-end latency) ===
echo.

if not exist "%SCRIPT%" (
  echo [FAIL] benchmark script not found: tests\bench\bench_mcp.py
  endlocal & exit /b 1
)

where python >nul 2>nul
if errorlevel 1 (
  echo [FAIL] python not found in PATH
  endlocal & exit /b 1
)

python "%SCRIPT%" --out "%ROOT%\build\bench_last.md"
if errorlevel 1 (
  echo [FAIL] benchmark failed - is the device attached and agentd running?
  endlocal & exit /b 1
)

echo.
echo [hint] copy the table into docs\engineering\BENCH.md with device/kernel/ko context
echo === benchmark done ===
endlocal
exit /b 0
