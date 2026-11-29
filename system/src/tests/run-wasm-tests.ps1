# 在 Windows（或无 gcc 的机器）上跑单元测试：
# 用 zig 交叉编译成 wasm32-wasi，再用 Node 的 WASI 执行。
# 用法：pwsh -File run-wasm-tests.ps1 [-Zig C:\path\to\zig.exe]
param([string]$Zig = $env:ZIG)

$ErrorActionPreference = 'Stop'

if (-not $Zig) {
    $cmd = Get-Command zig -ErrorAction SilentlyContinue
    if ($cmd) { $Zig = $cmd.Source }
}
if (-not $Zig) {
    throw "找不到 zig：请安装 zig 并加入 PATH，或设置 ZIG 环境变量"
}

$root = Split-Path $PSScriptRoot -Parent
$node = (Get-Command node -ErrorAction Stop).Source
$out = Join-Path $PSScriptRoot 'build'
New-Item -ItemType Directory -Force $out | Out-Null

$cases = @(
    @{ n = 'sha256';  s = @('tests/test_sha256.c', 'common/sha256.c') },
    @{ n = 'json';    s = @('tests/test_json.c', 'jspk/json.c') },
    @{ n = 'inflate'; s = @('tests/test_inflate.c', 'jspk/inflate.c') },
    @{ n = 'zip';     s = @('tests/test_zip.c', 'jspk/zip.c', 'jspk/inflate.c') }
)

$failed = 0
foreach ($c in $cases) {
    $wasm = Join-Path $out ($c.n + '.wasm')
    $src = @($c.s | ForEach-Object { Join-Path $root $_ })
    Write-Host "== $($c.n)"
    & $Zig cc -target wasm32-wasi -O1 -std=gnu11 -Wall -Wextra `
        "-I$root/common" "-I$root/jspk" -o $wasm @src
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[BUILD FAIL] $($c.n)"
        $failed++
        continue
    }
    & $node --no-warnings (Join-Path $PSScriptRoot 'wasm-run.mjs') $wasm
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[FAIL] $($c.n)"
        $failed++
    }
}

if ($failed -gt 0) {
    Write-Host "$failed test(s) failed"
    exit 1
}
Write-Host 'All tests passed.'
