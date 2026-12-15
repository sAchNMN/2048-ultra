[CmdletBinding()]
param(
    [switch]$Tests
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$src = Join-Path $root 'src'
$resources = Join-Path $root 'resources'
$build = Join-Path $root 'build'
$bin = Join-Path $root 'bin'

function Find-Tool([string]$Name) {
    $fromPath = Get-Command $Name -ErrorAction SilentlyContinue
    if ($fromPath) { return $fromPath.Source }
    $candidates = @(
        "C:\mingw64\bin\$Name.exe",
        (Join-Path $env:MINGW_HOME "bin\$Name.exe" 2>$null)
    )
    foreach ($candidate in $candidates) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) { return $candidate }
    }
    throw "找不到 $Name。请安装 MinGW-w64（g++ 13+）并把它加入 PATH，或设置 MINGW_HOME。"
}

$gxx = Find-Tool 'g++.exe'
$windres = Find-Tool 'windres.exe'
New-Item -ItemType Directory -Force -Path $build, $bin | Out-Null

$common = @(
    '-std=c++20', '-finput-charset=UTF-8', '-fexec-charset=UTF-8',
    '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-DWINVER=0x0A00', '-DNOMINMAX',
    '-Wall', '-Wextra', '-Wno-unused-parameter',
    '-I', $src, '-I', $resources
)

Write-Host '[1/3] 编译资源（图标、版本信息）...' -ForegroundColor Cyan
& $windres -I $resources -O coff -o (Join-Path $build 'app_res.o') (Join-Path $resources 'app.rc')
if ($LASTEXITCODE -ne 0) { throw 'windres 失败' }

Write-Host '[2/3] 编译原生 C++ 程序（-O3 -march=native -flto）...' -ForegroundColor Cyan
$sources = @(
    (Join-Path $src 'main.cpp'),
    (Join-Path $src 'game_worker.cpp'),
    (Join-Path $src 'engine.cpp'),
    (Join-Path $src 'ai.cpp')
)
$exe = Join-Path $bin '2048.exe'
& $gxx @common -O3 -march=native -flto=auto @sources (Join-Path $build 'app_res.o') -o $exe `
    -mwindows -municode -static -s -flto=auto `
    -lgdiplus -lgdi32 -luser32 -lole32 -lshell32 -ldwmapi -lwinmm
if ($LASTEXITCODE -ne 0) { throw '编译 2048.exe 失败' }
$size = [math]::Round((Get-Item -LiteralPath $exe).Length / 1MB, 2)
Write-Host "      已生成 $exe ($size MB)" -ForegroundColor Green

if ($Tests) {
    Write-Host '[3/3] 编译并运行引擎与后台工作线程测试...' -ForegroundColor Cyan
    $engineTest = Join-Path $build 'test_engine.exe'
    $workerTest = Join-Path $build 'test_worker.exe'
    $engineSources = @((Join-Path $src 'engine.cpp'), (Join-Path $src 'ai.cpp'))
    $workerSources = @((Join-Path $src 'game_worker.cpp')) + $engineSources
    & $gxx @common -O2 (Join-Path $root 'tests\test_engine.cpp') @engineSources -o $engineTest
    if ($LASTEXITCODE -ne 0) { throw '编译引擎测试失败' }
    & $engineTest
    if ($LASTEXITCODE -ne 0) { throw '引擎测试失败' }
    & $gxx @common -O2 (Join-Path $root 'tests\test_worker.cpp') @workerSources -o $workerTest
    if ($LASTEXITCODE -ne 0) { throw '编译工作线程测试失败' }
    & $workerTest
    if ($LASTEXITCODE -ne 0) { throw '工作线程测试失败' }
    Write-Host '      全部测试通过。' -ForegroundColor Green
}
else {
    Write-Host '[3/3] 完成。要一并编译并运行测试，请执行 .\build.ps1 -Tests' -ForegroundColor Cyan
}
