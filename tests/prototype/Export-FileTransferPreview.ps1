# SPDX-License-Identifier: AGPL-3.0-only
# Assemble the browser demos only. Do not traverse build output or include user files.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression
$root = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$preview = Join-Path $root 'docs/design/previews'
$folder = [IO.Directory]::CreateDirectory((Join-Path $root '.build')).FullName
$output = Join-Path $folder 'OHDesk-file-transfer-review.zip'
if (Test-Path -LiteralPath $output) {
    $output = Join-Path $folder ('OHDesk-file-transfer-review-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '.zip')
}
$utf8 = [Text.Encoding]::UTF8
$help = @'
开鸿无界 · 文件互传评审原型

先解压全部文件，保留文件之间的相对位置，再用浏览器打开 HTML。
仅使用内置样本，不连接设备、不访问系统剪贴板和个人文件。请勿输入真实连接码。
示例数据保存在本页内存中，重置或刷新后清空。

从 file-pair.html 开始，两端在一个页面内联动。

文件窗口
1. 主控点击「请求文件连接」，机主点击「允许连接」。
2. 主控点击「采样数据.bin」，按 Ctrl+C，再按 Ctrl+V。也可点击复制和粘贴按钮。
3. 等待时显示 0 B。机主允许接收后，核对 524,289 字节，再另存。
4. 机主将该副本加入清单。主控刷新并从远端清单复制回来，另存时保留同名原件。

远控桌面
1. 在顶部切换到「远控桌面」，主控和机主分别同意本次文件复制粘贴。
2. 在任意一端选中文件，按 Ctrl+C。显示「准备完成」后在另一端按 Ctrl+V。
3. 勾选「模拟下次接收内容不一致」可检查差异处理。失败后源文件仍可重试。

打开 file-transfer.html 可单独体验机主审批，以及空间不足、回执丢失、断线等十个演练场景。
浏览器原型只演示交互和内存中的样本复制，不代表真机已通过文件传输验收。
'@

function Add-PreviewEntry([IO.Compression.ZipArchive]$Archive, [string]$Name, [byte[]]$Data) {
    $entry = $Archive.CreateEntry($Name)
    $stream = $entry.Open()
    try { $stream.Write($Data, 0, $Data.Length) } finally { $stream.Dispose() }
}

$buffer = [IO.MemoryStream]::new()
try {
    $zip = [IO.Compression.ZipArchive]::new($buffer, [IO.Compression.ZipArchiveMode]::Create, $true)
    try {
        Add-PreviewEntry $zip 'README.txt' ($utf8.GetBytes([char]0xfeff + $help))
        Add-PreviewEntry $zip 'LICENSE.txt' ([IO.File]::ReadAllBytes((Join-Path $root 'LICENSE')))
        $icon = 'ohos/AppScope/resources/base/media/app_icon.png'
        Add-PreviewEntry $zip 'app_icon.png' ([IO.File]::ReadAllBytes((Join-Path $root $icon)))
        foreach ($name in 'file-pair.html', 'file-transfer.html', 'file-pair.css', 'file-pair-model.js', 'file-pair.js') {
            $source = [IO.File]::ReadAllText((Join-Path $preview $name))
            $source = $source.Replace('../../../' + $icon, 'app_icon.png')
            Add-PreviewEntry $zip $name ($utf8.GetBytes($source))
        }
    } finally { $zip.Dispose() }
    $target = [IO.File]::Open($output, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write)
    try { $buffer.WriteTo($target) } finally { $target.Dispose() }
} finally { $buffer.Dispose() }

Write-Output $output
