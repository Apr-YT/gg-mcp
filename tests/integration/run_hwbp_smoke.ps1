# run_hwbp_smoke.ps1 — hwBreakpointProc_module 裸请求冒烟（需已加载 KO 的 root 设备 + adb）
#
# 与 run_itest.ps1 的区别：itest 走 agentd 的驱动封装；本脚本直发 /proc 节点的
# 原始命令，覆盖 agentd 打不到的断言（伪造 cookie / buf_size 回绕 / 双 fd 归属 /
# CLEAR_HIT_BUF(16) / SET_HOOK_PC 的 per-handle 作用域 / 并发 readdir）。
#
# 用法：powershell -ExecutionPolicy Bypass -File tests\integration\run_hwbp_smoke.ps1
# 退出码：0 = 无 FAIL（SKIP 不计），1 = 有 FAIL 或运行失败。
$ErrorActionPreference = "Continue"
$Root = Split-Path (Split-Path $PSScriptRoot -Parent) -Parent
$Adb = "adb"
if (-not (Get-Command $Adb -ErrorAction SilentlyContinue)) {
    $AdbFallback = "D:\Kiln\platform-tools\adb.exe"
    if (Test-Path $AdbFallback) { $Adb = $AdbFallback }
    else { throw "adb 未找到（PATH 与 $AdbFallback 均不可用）" }
}
$DevDir = "/data/local/tmp/ggmcp"
$BuildNative = Join-Path $Root "build\native"
if (-not (Test-Path $BuildNative)) { New-Item -ItemType Directory -Force -Path $BuildNative | Out-Null }

# 1) NDK 编译（不依赖内核树：只用 libc 与 syscall）
$cc = "D:\Kiln\android-ndk-r30\toolchains\llvm\prebuilt\windows-x86_64\bin\aarch64-linux-android28-clang.cmd"
if (-not (Test-Path $cc)) { throw "NDK clang 未找到: $cc" }
& $cc -O2 -Wall -pthread -pie -o "$Root\build\native\hwbp_smoke" `
    "$Root\tests\integration\hwbp_smoke.c"
if ($LASTEXITCODE -ne 0) { throw "hwbp_smoke 编译失败" }

# 2) push
& $Adb shell "mkdir -p $DevDir" 2>$null | Out-Null
& $Adb push "$Root\build\native\hwbp_smoke" "$DevDir/hwbp_smoke" 2>$null | Out-Null
& $Adb shell "chmod 755 $DevDir/hwbp_smoke" 2>$null | Out-Null

# 3) 取断点节点 key（模块 hide_by_default，节点路径为 /proc/<key>/<key>）
$bpKey = ""
$sas = Join-Path $Root "scripts\start_agentd.sh"
if (Test-Path $sas) {
    foreach ($line in (Get-Content $sas -Encoding UTF8)) {
        if ($line -match '^\s*RWPROC_BP_KEY=(\S*)') { $bpKey = $Matches[1] }
    }
}
if (-not $bpKey) { throw "未从 start_agentd.sh 读到 RWPROC_BP_KEY" }

Write-Host "== hwbp 裸请求冒烟 ==" -ForegroundColor Cyan
$remote = "GG_BP_KEY=$bpKey $DevDir/hwbp_smoke"
$remoteProbe = "su -c '$remote'; echo __SMOKE_RC=`$?"
$out = & $Adb shell $remoteProbe
$rc = -1
foreach ($line in $out) {
    if ($line -match '__SMOKE_RC=(\d+)') { $rc = [int]$Matches[1] }
    else { Write-Host $line }
}
if ($rc -eq -1 -and $LASTEXITCODE -ne 0) { $rc = $LASTEXITCODE }
if ($rc -ne 0) {
    Write-Host "== 失败: hwbp_smoke 退出码 $rc ==" -ForegroundColor Red
    exit 1
}
Write-Host "== 完成 ==" -ForegroundColor Green
exit 0
