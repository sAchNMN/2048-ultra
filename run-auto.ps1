[CmdletBinding()]
param(
    [string]$Speed = '',
    [switch]$Manual,
    [switch]$NoPrompt,
    [switch]$Wait
)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$exe = Join-Path $root 'bin\2048.exe'
$settingsPath = Join-Path $env:LOCALAPPDATA 'Native2048\settings.ini'
$maxSpeed = 999999999L

function Get-SavedSpeed {
    try {
        if (Test-Path -LiteralPath $settingsPath) {
            foreach ($line in Get-Content -LiteralPath $settingsPath -ErrorAction Stop) {
                if ($line -match '^\s*speed\s*=\s*(\d+)\s*$') {
                    $value = [long]$Matches[1]
                    if ($value -ge 0 -and $value -le $maxSpeed) { return $value }
                    break
                }
            }
        }
    } catch { }
    return 8L
}

function ConvertTo-Speed([string]$text) {
    $trimmed = $text.Trim().ToLowerInvariant()
    if ($trimmed -in @('max', 'inf', 'infinite', '∞', '极速', '无限', 'unlimited')) { return 0L }
    if ($trimmed -match '^\d+$') {
        $parsed = 0L
        if ([long]::TryParse($trimmed, [ref]$parsed) -and $parsed -le $maxSpeed) { return $parsed }
    }
    throw '请输入 0–999999999 之间的整数；0（或 max）= ∞ 不限速。'
}

function Format-Speed([long]$value) {
    if ($value -eq 0) { return '∞ 极速（不设步频上限）' }
    return "$value 步/秒"
}

$resolved = $null
if ($Speed -ne '') { $resolved = ConvertTo-Speed $Speed }

if ($null -eq $resolved) {
    $saved = Get-SavedSpeed
    $redirected = $false
    try { $redirected = [Console]::IsInputRedirected } catch { }
    if ($NoPrompt -or $redirected -or -not [Environment]::UserInteractive) {
        $resolved = $saved
    } else {
        Write-Host ''
        Write-Host '  2048 · 原生极速版 — 自动演示' -ForegroundColor Yellow
        Write-Host '  ─────────────────────────────────────────────' -ForegroundColor DarkGray
        $savedLabel = if ($saved -eq 0) { '∞ 极速' } else { "$saved 步/秒" }
        while ($null -eq $resolved) {
            $answer = Read-Host "  自动速度（1–999999999 步/秒；0 或 max = ∞；直接回车 = $savedLabel）"
            if ([string]::IsNullOrWhiteSpace($answer)) {
                $resolved = $saved
                break
            }
            try { $resolved = ConvertTo-Speed $answer }
            catch { Write-Host "  $($_.Exception.Message)" -ForegroundColor Red }
        }
    }
}

if (-not (Test-Path -LiteralPath $exe)) {
    Write-Host '  未找到 bin\2048.exe，正在自动构建...' -ForegroundColor Yellow
    & (Join-Path $root 'build.ps1')
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $exe)) {
        throw '自动构建失败，请查看上面的错误。'
    }
}

$arguments = @('--speed', "$resolved")
if ($Manual) { $arguments += '--manual' } else { $arguments += '--auto' }
$process = Start-Process -FilePath $exe -ArgumentList $arguments -WorkingDirectory $root -PassThru

Write-Host "  已启动：$(Format-Speed $resolved)" -ForegroundColor Green
Write-Host '  游戏会按设定速度自动推进；本局结束后会暂停并显示得分。' -ForegroundColor DarkGray
Write-Host '  按 R / 空格或点击「开始新局」即可继续自动游玩。' -ForegroundColor DarkGray
Write-Host '  窗口内：空格 暂停/继续 · R 重开 · M 切换自动/手动' -ForegroundColor DarkGray
Write-Host '  拖动滑杆、点击速度数值可随时改速；输入 0 即 ∞ 极速。' -ForegroundColor DarkGray

if ($Wait) {
    $process.WaitForExit()
    exit $process.ExitCode
}
exit 0
