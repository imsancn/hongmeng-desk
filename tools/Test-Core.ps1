# Explicit, opt-in Windows Rust library tests (host + controller + loopback E2E).
# Compatible with Windows PowerShell 5.1 and PowerShell 7+. No HAP build, device access or upload.
[CmdletBinding()]
param([string]$ToolHome = $env:HMDESK_TOOL_HOME)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (!$ToolHome) { $ToolHome = Join-Path $root '.local' }
$work = (Resolve-Path -LiteralPath $ToolHome).Path
$rust = Join-Path $work 'rust'
$cargo = Join-Path $rust 'bin\cargo.exe'
$before = @{}
foreach ($v in @('PATH','CARGO_HOME','CARGO_TARGET_DIR')) {
    $before[$v] = [Environment]::GetEnvironmentVariable($v)
}
Push-Location -LiteralPath (Join-Path $root 'core')
try {
    $env:PATH = "$work\msys\ucrt64\bin;$work\qemu;$rust\bin;$rust\lib\rustlib\x86_64-pc-windows-gnu\bin;$env:PATH"
    $env:CARGO_HOME = Join-Path $work 'cargo'
    $env:CARGO_TARGET_DIR = Join-Path $root '.build\core-tests'
    & $cargo test --lib --all-features --locked --offline --target x86_64-pc-windows-gnu
    if ($LASTEXITCODE -ne 0) { throw "Rust core tests failed with exit code $LASTEXITCODE" }
} finally {
    foreach ($v in $before.Keys) { [Environment]::SetEnvironmentVariable($v,$before[$v]) }
    Pop-Location
}
