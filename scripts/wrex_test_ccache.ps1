param(
    [Parameter(Mandatory)]
    [ValidateSet('seed', 'restore')]
    [string]$Phase
)
$ErrorActionPreference = 'Stop'
$env:CCACHE_DIR = Join-Path $env:GITHUB_WORKSPACE '.ccache-smoke'
$env:CCACHE_MAXSIZE = '3G'
$env:CCACHE_COMPILERCHECK = 'content'
$env:CCACHE_SLOPPINESS = ''
$ccache = (Get-Item -LiteralPath $env:WREX_CCACHE_EXE -ErrorAction Stop).FullName
$onPath = @(where.exe ccache.exe)[0]
if ($LASTEXITCODE -ne 0 -or $onPath -ne $ccache) {
    throw "Pinned ccache not first on PATH. Expected $ccache, found $onPath"
}
$ccache = $ccache.Replace('\', '/')
$vswhere = Join-Path "${env:ProgramFiles(x86)}" 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -nologo -products '*' -latest -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $vs) { throw 'Visual Studio installation not found.' }
& (Join-Path $vs 'Common7\Tools\Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
$clang = (Join-Path $vs 'VC\Tools\Llvm\x64\bin\clang-cl.exe')
if (-not (Test-Path -LiteralPath $clang)) { throw "Visual Studio clang-cl not found: $clang" }
$clang = $clang.Replace('\', '/')
$project = Join-Path $env:GITHUB_WORKSPACE '.ccache-smoke-project'
$build = Join-Path $project 'build'
New-Item -ItemType Directory -Path $project -Force | Out-Null
@'
cmake_minimum_required(VERSION 3.20)
project(WrexCacheSmoke LANGUAGES C CXX)
add_executable(cache-smoke main.cpp value.c)
'@ | Set-Content (Join-Path $project 'CMakeLists.txt') -Encoding ascii
'#define VALUE 9' | Set-Content (Join-Path $project 'value.h') -Encoding ascii
@'
#include "value.h"
int value(void) { return VALUE; }
'@ | Set-Content (Join-Path $project 'value.c') -Encoding ascii
@'
#include <cstdio>
extern "C" int value(void);
int main() { std::printf("%d\n", value()); return 0; }
'@ | Set-Content (Join-Path $project 'main.cpp') -Encoding ascii

function Invoke-Checked([scriptblock]$Command) {
    & $Command
    if ($LASTEXITCODE -ne 0) { throw "Command failed ($LASTEXITCODE): $Command" }
}
function Get-CacheStats {
    $lines = & ccache --print-stats
    if ($LASTEXITCODE -ne 0) { throw 'Failed to read cache statistics.' }
    $stats = @{}
    foreach ($line in $lines) {
        $fields = $line -split '\s+', 2
        if ($fields.Count -eq 2 -and $fields[1] -match '^\d+$') {
            $stats[$fields[0]] = [long]$fields[1]
        }
    }
    foreach ($name in @('direct_cache_hit','preprocessed_cache_hit','cache_miss')) {
        if (-not $stats.ContainsKey($name)) { throw "Missing ccache statistic: $name" }
    }
    return @{
        hits = $stats['direct_cache_hit'] + $stats['preprocessed_cache_hit']
        misses = $stats['cache_miss']
    }
}
function Assert-Output([string]$Expected) {
    $actual = & (Join-Path $build 'Release\cache-smoke.exe')
    if ($LASTEXITCODE -ne 0 -or $actual -ne $Expected) {
        throw "Unexpected compiled executable output: $actual (expected $Expected)"
    }
}
Invoke-Checked { cmake -S $project -B $build -G 'Ninja Multi-Config' "-DCMAKE_C_COMPILER=$clang" "-DCMAKE_CXX_COMPILER=$clang" "-DCMAKE_C_COMPILER_LAUNCHER=$ccache" "-DCMAKE_CXX_COMPILER_LAUNCHER=$ccache" }
Invoke-Checked { ccache --zero-stats }
Invoke-Checked { cmake --build $build --config Release }
Assert-Output '9'
$first = Get-CacheStats
Write-Host "$Phase first compile: hits=$($first.hits), misses=$($first.misses)"
if ($Phase -eq 'seed') {
    if ($first.misses -lt 2) { throw 'Cold compile did not cache both source files.' }
    Invoke-Checked { cmake --build $build --config Release --target clean }
    Invoke-Checked { cmake --build $build --config Release }
    Assert-Output '9'
    $second = Get-CacheStats
    Write-Host "Clean unchanged rebuild: hits=$($second.hits), misses=$($second.misses)"
    if (($second.hits - $first.hits) -lt 2 -or $second.misses -ne $first.misses) {
        throw 'Unchanged rebuild did not reuse both compiler objects.'
    }
} else {
    if ($first.hits -lt 2 -or $first.misses -ne 0) {
        throw 'Restored cache did not reuse both compiler objects on the new runner.'
    }
    # Production restores compiler objects, never the Ninja build directory.
    # Force both compilation requests so this checks ccache's content invalidation,
    # independently of Ninja's separate incremental dependency tracking.
    '#define VALUE 11' | Set-Content (Join-Path $project 'value.h') -Encoding ascii
    Invoke-Checked { cmake --build $build --config Release --target clean }
    Invoke-Checked { cmake --build $build --config Release }
    Assert-Output '11'
    $changed = Get-CacheStats
    Write-Host "Header edit: hits=$($changed.hits), misses=$($changed.misses)"
    if (($changed.misses - $first.misses) -ne 1 -or ($changed.hits - $first.hits) -ne 1) {
        throw 'Changed header did not produce one miss and one unaffected hit.'
    }
}
Invoke-Checked { ccache --show-stats }
