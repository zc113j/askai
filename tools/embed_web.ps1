# embed_web.ps1 - 构建期工具：把 web/ 下的前端文件转成 C 字节数组
# Copyright (C) 2026  zc113j  (GPL-3.0, see LICENSE)
#
# 用法:
#   .\embed_web.ps1 -Out <输出.h> -Prefix askai_web -Files index.html,app.js,style.css
#
# 与 embed_web.py 功能等价，供没有 Python 的环境使用。
# 只在编译时跑一次，产物是纯 C 数组，运行时不需要 PowerShell。

[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [Parameter(Mandatory = $true)][string]$Prefix,
    [Parameter(Mandatory = $true)][string[]]$Files
)

$ErrorActionPreference = 'Stop'

function ConvertTo-Ident([string]$name) {
    $sb = New-Object System.Text.StringBuilder
    foreach ($ch in $name.ToUpper().ToCharArray()) {
        if ([char]::IsLetterOrDigit($ch)) { [void]$sb.Append($ch) }
        else { [void]$sb.Append('_') }
    }
    $s = $sb.ToString()
    if ($s.Length -gt 0 -and [char]::IsDigit($s[0])) { $s = '_' + $s }
    return $s
}

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine('/* 自动生成，请勿手工编辑。由 embed_web.ps1 在构建时产生。 */')
[void]$sb.AppendLine('#include <stddef.h>')
[void]$sb.AppendLine('#ifndef ASKAI_EMBED_WEB_H')
[void]$sb.AppendLine('#define ASKAI_EMBED_WEB_H')
[void]$sb.AppendLine('')

$entries = @()

foreach ($f in $Files) {
    $full = [System.IO.Path]::GetFullPath((Join-Path (Get-Location) $f))
    if (-not (Test-Path $full)) { throw "找不到: $full" }
    $name = [System.IO.Path]::GetFileName($full)
    $ident = ConvertTo-Ident $name
    $bytes = [System.IO.File]::ReadAllBytes($full)

    [void]$sb.AppendLine("/* $name  ($($bytes.Length) bytes) */")
    [void]$sb.AppendLine("static const unsigned char ${Prefix}_${ident}[] = {")

    $line = '    '
    for ($i = 0; $i -lt $bytes.Length; $i++) {
        $line += "$($bytes[$i]),"
        if ((($i + 1) % 20) -eq 0) {
            [void]$sb.AppendLine($line)
            $line = '    '
        }
    }
    if ($line.Trim().Length -gt 0) { [void]$sb.AppendLine($line) }
    if ($bytes.Length -eq 0) { [void]$sb.AppendLine('    0') }

    [void]$sb.AppendLine('};')
    [void]$sb.AppendLine("static const unsigned int ${Prefix}_${ident}_len = $($bytes.Length)u;")
    [void]$sb.AppendLine('')

    $entries += , @($name, $ident)
}

[void]$sb.AppendLine('typedef struct {')
[void]$sb.AppendLine('    const char *name;')
[void]$sb.AppendLine('    const unsigned char *data;')
[void]$sb.AppendLine('    unsigned int len;')
[void]$sb.AppendLine("} ${Prefix}_entry;")
[void]$sb.AppendLine('')
[void]$sb.AppendLine("static const ${Prefix}_entry ${Prefix}_table[] = {")
foreach ($e in $entries) {
    [void]$sb.AppendLine("    { `"$($e[0])`", ${Prefix}_$($e[1]), ${Prefix}_$($e[1])_len },")
}
[void]$sb.AppendLine('};')
[void]$sb.AppendLine("static const unsigned int ${Prefix}_count = $($entries.Count)u;")
[void]$sb.AppendLine('')
[void]$sb.AppendLine('#endif /* ASKAI_EMBED_WEB_H */')

$text = $sb.ToString()
$outFull = [System.IO.Path]::GetFullPath((Join-Path (Get-Location) $Out))
$dir = [System.IO.Path]::GetDirectoryName($outFull)
if (-not (Test-Path $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }

# 内容没变就不重写
$old = $null
if (Test-Path $outFull) { $old = [System.IO.File]::ReadAllText($outFull) }
if ($old -ne $text) {
    [System.IO.File]::WriteAllText($outFull, $text, (New-Object System.Text.UTF8Encoding($false)))
}
