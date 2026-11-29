# 交叉编译矩阵：9 个组件 × {x86_64,aarch64} × {musl,glibc}
# 用法：pwsh -File compile-matrix.ps1 [-Zig C:\path\to\zig.exe]
#
# 说明：properos-app 依赖 Wayland 客户端，本脚本用一个最小 wl stub 代替
# wl.c，只验证 jspk/native/term 与图形层的编译正确性；真正的 Wayland 构建
# 仍由 Makefile 使用目标 rootfs 里的 libwayland-client 完成。
param([string]$Zig = $env:ZIG)

$ErrorActionPreference = 'Stop'
if (-not $Zig) {
    $cmd = Get-Command zig -ErrorAction SilentlyContinue
    if ($cmd) { $Zig = $cmd.Source }
}
if (-not $Zig) { throw "找不到 zig：设置 ZIG 环境变量或安装 zig" }

$root = Split-Path $PSScriptRoot -Parent
$out = Join-Path $PSScriptRoot 'build/compile'
New-Item -ItemType Directory -Force $out | Out-Null

$stub = @'
#include "gfx.h"
#include "input.h"
int wl_active(void){return 0;}
int wl_open(gfx_t *g, const char *t){(void)g;(void)t;return -1;}
void wl_flush(gfx_t *g){(void)g;}
void wl_close(gfx_t *g){(void)g;}
int wl_poll_events(input_t *i, in_event_t *e, int m, int t){(void)i;(void)e;(void)m;(void)t;return 0;}
'@
$stubPath = Join-Path $out 'wl-stub.c'
Set-Content -Path $stubPath -Value $stub -Encoding utf8

$common = @('common/util.c', 'common/sha256.c')
$gfx = @('gfx/gfx.c', 'gfx/ui.c', 'gfx/input.c')
$jobs = [ordered]@{
    proloader = @('proloader/proloader.c') + $common
    stboot    = @('stboot/stboot.c') + $common
    properd   = @('properd/properd.c') + $common
    papp      = @('papp/papp.c') + $common
    ppkg      = @('ppkg/ppkg.c') + $common
    bootctl   = @('bootctl/bootctl.c') + $common
    shell     = @('shell/shell.c') + $gfx + @('jspk/zip.c', 'jspk/inflate.c', 'jspk/json.c') + $common
    setup     = @('ui/installer.c') + $gfx + $common
    app       = @('jspk/jspk.c', 'jspk/native.c', 'jspk/term.c', 'jspk/zip.c', 'jspk/inflate.c', 'jspk/json.c') + $gfx + $common + $stubPath
}

$failed = 0
foreach ($target in @('x86_64-linux-musl', 'aarch64-linux-musl', 'x86_64-linux-gnu', 'aarch64-linux-gnu')) {
    foreach ($k in $jobs.Keys) {
        $src = @($jobs[$k] | ForEach-Object {
            if ([System.IO.Path]::IsPathRooted($_)) { $_ } else { Join-Path $root $_ }
        })
        $exe = Join-Path $out "$target-$k"
        & $Zig cc -target $target -O2 -std=gnu11 -Wall -Wextra `
            -Wno-unused-parameter -Wno-misleading-indentation -Wno-format-truncation `
            "-I$root/common" "-I$root/gfx" "-I$root/jspk" -o $exe @src -lm 2>&1 |
            ForEach-Object { Write-Host $_ }
        if ($LASTEXITCODE -ne 0) {
            Write-Host "[FAIL] $target/$k"
            $failed++
        }
    }
    Write-Host "[done] $target"
}

if ($failed -gt 0) {
    Write-Host "$failed target(s) failed"
    exit 1
}
Write-Host 'Compile matrix passed (9 components x 4 targets).'
