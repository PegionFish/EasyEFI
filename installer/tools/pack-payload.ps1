<#
  EasyEFI 安装器 payload 打包脚本（PAYLOAD 单元）

  作用：把构建机产出的 raw 固件镜像压成安装器内嵌用的 payload，并生成 manifest。
    <image>.img  ->  installer/payload/easyefi-integrated.img.gz  (gzip, .NET 自带 GZipStream)
                     installer/payload/payload-manifest.json      (imageBytes/sha256/compressed/builtAt/git)

  为什么用 gzip：CORE-API.md「payload 约定」裁定——System.IO.Compression.GZipStream 是
  in-box 能力，零 NuGet 依赖；本机与构建机都没有 zstd CLI，为压缩率引入第三方解码器不值。
  raw 镜像里大量连续零块（未分配区、FAT32/NTFS 空闲簇），gzip 压得动。

  用法（管理员与否都无关，本脚本不碰物理盘）：
    powershell -NoProfile -ExecutionPolicy Bypass -File installer\tools\pack-payload.ps1 -ImagePath G:\EasyEFI\dist\easyefi-integrated.img
  可选：
    -OutDir <dir>      产物目录，默认 installer\payload
    -SkipVerify        跳过「回读 .gz 解压再算一次 SHA」的自检（省下约一遍 384MiB 的读+哈希）
    -AllowNonGpt       允许无 GPT 的镜像（只用于自测，真交付镜像必须带 GPT）

  判据与 scripts/flash-usb-win.ps1:136-137 对齐：至少 64 MiB、必须是 512 字节整数倍。
  这两条不是洁癖：内嵌 payload 在运行时直接进写盘循环，尺寸不整或过小会在写盘写到一半时
  才炸，那时目标盘的 GPT 已经被覆盖，属于最难向用户解释的半刷状态。
#>
[CmdletBinding()]
param(
  [Parameter(Mandatory = $true)][string]$ImagePath,
  [string]$OutDir = '',
  [switch]$SkipVerify,
  [switch]$AllowNonGpt
)

$ErrorActionPreference = 'Stop'

function Say([string]$msg) { Write-Host $msg }
function Fail([string]$msg) {
  Write-Host ("PACK_FAILED: " + $msg)
  exit 1
}

$MB = 1024L * 1024L

# ---------- 0. 路径 ----------
if (-not (Test-Path -LiteralPath $ImagePath)) { Fail ("镜像不存在: " + $ImagePath) }
$imgItem = Get-Item -LiteralPath $ImagePath
if ($imgItem.PSIsContainer) { Fail ("参数是目录不是镜像文件: " + $ImagePath) }
$imgPath = $imgItem.FullName

$toolsDir = $PSScriptRoot
if ([string]::IsNullOrEmpty($OutDir)) {
  # 被 dot-source 进交互会话时 $PSScriptRoot 为空，此时猜目录会把产物拉去奇怪的地方
  if ([string]::IsNullOrEmpty($toolsDir)) {
    Fail '无法定位 installer/payload：请用 powershell -File installer\tools\pack-payload.ps1 执行，或显式给 -OutDir'
  }
  $OutDir = Join-Path (Split-Path -Parent $toolsDir) 'payload'
}
$OutDir = (New-Item -ItemType Directory -Force -Path $OutDir).FullName
$gzPath = Join-Path $OutDir 'easyefi-integrated.img.gz'
$manifestPath = Join-Path $OutDir 'payload-manifest.json'

Say ("image : {0}" -f $imgPath)
Say ("outdir: {0}" -f $OutDir)

# ---------- 1. 镜像基本判据（对齐 flash-usb-win.ps1） ----------
$imgBytes = $imgItem.Length
if ($imgBytes -lt 64L * $MB) {
  Fail ("镜像大小异常: {0:N0} bytes（至少需 64 MiB 才容得下 3 个分区）" -f $imgBytes)
}
if (($imgBytes % 512L) -ne 0) {
  Fail ("镜像不是 512 字节整数倍: {0:N0}" -f $imgBytes)
}
Say ("OK: image {0:N0} bytes ({1:F1} MiB), mtime {2}" -f $imgBytes, ($imgBytes / $MB), $imgItem.LastWriteTime)

# ---------- 2. GPT 布局现读（只报告，不硬编码 LBA） ----------
function Get-GptLayout([string]$path) {
  $f = [IO.File]::OpenRead($path)
  try {
    $f.Position = 512L
    $h = New-Object byte[] 512
    $n = $f.Read($h, 0, 512)
    if ($n -lt 512) { return $null }
    if ([Text.Encoding]::ASCII.GetString($h, 0, 8) -ne 'EFI PART') { return $null }
    $eLba = [BitConverter]::ToUInt64($h, 72)
    $num = [BitConverter]::ToUInt32($h, 80)
    $esz = [BitConverter]::ToUInt32($h, 84)
    if ($num -eq 0 -or $esz -eq 0 -or $num -gt 512 -or $esz -gt 1024) { return $null }
    $f.Position = [long]$eLba * 512L
    $eb = [int]($num * $esz)
    $ents = New-Object byte[] $eb
    $f.Read($ents, 0, $eb) | Out-Null
    $list = @()
    for ($i = 0; $i -lt $num; $i++) {
      $o = $i * $esz
      $used = $false
      for ($k = 0; $k -lt 16; $k++) { if ($ents[$o + $k] -ne 0) { $used = $true; break } }
      if (-not $used) { continue }
      $first = [BitConverter]::ToUInt64($ents, $o + 32)
      $last = [BitConverter]::ToUInt64($ents, $o + 40)
      $nm = [Text.Encoding]::Unicode.GetString($ents, $o + 56, 72).TrimEnd([char]0)
      $list += [pscustomobject]@{
        Index = $i + 1; Name = $nm; First = $first; Last = $last
        MB = (($last - $first + 1) * 512L) / $MB
      }
    }
    return $list
  } finally { $f.Dispose() }
}

$layout = Get-GptLayout $imgPath
if ($null -eq $layout) {
  if ($AllowNonGpt) {
    Say 'WARN: 镜像 LBA1 没有 EFI PART 签名（-AllowNonGpt 已放行，交付镜像不要这样）'
  } else {
    Fail '镜像 LBA1 没有 EFI PART 签名：raw 固件镜像必须自带 GPT，安装器靠它现读分区布局'
  }
} else {
  foreach ($p in $layout) {
    Say ("  P{0} {1,-8} LBA {2}-{3}  {4,7:N1} MiB" -f $p.Index, $p.Name, $p.First, $p.Last, $p.MB)
  }
}

# ---------- 3. 未压缩镜像 SHA-256 ----------
$t0 = Get-Date
$imgSha = (Get-FileHash -LiteralPath $imgPath -Algorithm SHA256).Hash.ToLower()
Say ("OK: image sha256 {0} ({1:F1}s)" -f $imgSha, ((Get-Date) - $t0).TotalSeconds)

# ---------- 4. gzip 压缩（先写 .tmp 再改名，避免半成品被嵌进 exe） ----------
Add-Type -AssemblyName System.IO.Compression
# GZipStream 的重载面在两个运行时上不一样：.NET Framework（Windows PowerShell 5.1）只有
# (Stream, Mode, Level) 与 (Stream, Mode, leaveOpen)，四参数那版是 .NET Core/5+ 才加的。
# 这里先试 4 参数（能显式要 Optimal），失败就退到 3 参数——3 参数的默认级别本来就是 Optimal，
# 产物字节面在两个运行时下都是标准 gzip 流，APP 用 .NET 10 的 GZipStream 解得开。
$gzMode = [System.IO.Compression.CompressionMode]::Compress
$gzLevel = [System.IO.Compression.CompressionLevel]::Optimal
function New-GzipWriter([IO.Stream]$s) {
  try {
    return [System.IO.Compression.GZipStream]::new($s, $gzMode, $gzLevel, $true)
  } catch {
    return [System.IO.Compression.GZipStream]::new($s, $gzMode, $true)
  }
}
$tmpGz = $gzPath + '.tmp'
try {
  $inFs = $null; $outFs = $null; $gz = $null
  $t0 = Get-Date
  try {
    $inFs = [IO.File]::OpenRead($imgPath)
    $outFs = New-Object IO.FileStream($tmpGz, [IO.FileMode]::Create, [IO.FileAccess]::Write,
      [IO.FileShare]::None, 1MB, [IO.FileOptions]::None)
    $gz = New-GzipWriter $outFs
    $buf = New-Object byte[] 8MB
    $done = 0L
    $nextLog = 64L * $MB
    while ($true) {
      $n = $inFs.Read($buf, 0, $buf.Length)
      if ($n -le 0) { break }
      $gz.Write($buf, 0, $n)
      $done += $n
      if ($done -ge $nextLog) {
        $sec = ((Get-Date) - $t0).TotalSeconds
        Say ("  compressed {0:N0} / {1:N0} bytes ({2:F1} MiB/s 输入)" -f $done, $imgBytes, ($done / $MB / [Math]::Max($sec, 0.001)))
        $nextLog += 64L * $MB
      }
    }
    $gz.Dispose(); $gz = $null
    $outFs.Flush($true)
  } finally {
    if ($gz) { $gz.Dispose() }
    if ($outFs) { $outFs.Dispose() }
    if ($inFs) { $inFs.Dispose() }
  }
  $gzSec = ((Get-Date) - $t0).TotalSeconds
  Move-Item -LiteralPath $tmpGz -Destination $gzPath -Force
  Say ("OK: wrote {0} in {1:F1}s" -f $gzPath, $gzSec)
} catch {
  if (Test-Path -LiteralPath $tmpGz) { Remove-Item -LiteralPath $tmpGz -Force }
  Fail ("压缩失败: " + $_.Exception.Message)
}

$gzItem = Get-Item -LiteralPath $gzPath
$ratio = $gzItem.Length / [double]$imgBytes
Say ("ratio: {0:N0} -> {1:N0} bytes = {2:F2}% (1 : {3:F1})" -f $imgBytes, $gzItem.Length, ($ratio * 100), (1 / [Math]::Max($ratio, 1e-9)))

# ---------- 5. 回读自检：解压 .gz 再算一次 SHA，必须与镜像一致 ----------
if (-not $SkipVerify) {
  $t0 = Get-Date
  $inFs = $null; $gz = $null; $sha = $null
  try {
    $inFs = [IO.File]::OpenRead($gzPath)
    $gz = New-Object System.IO.Compression.GzipStream($inFs,
      [System.IO.Compression.CompressionMode]::Decompress)
    $sha = [Security.Cryptography.SHA256]::Create()
    $buf = New-Object byte[] 4MB
    while ($true) {
      $n = $gz.Read($buf, 0, $buf.Length)
      if ($n -le 0) { break }
      $sha.TransformBlock($buf, 0, $n, $null, 0) | Out-Null
    }
    $sha.TransformFinalBlock((New-Object byte[] 0), 0, 0) | Out-Null
    $back = (($sha.Hash | ForEach-Object { $_.ToString('x2') }) -join '')
  } finally {
    if ($gz) { $gz.Dispose() }
    if ($inFs) { $inFs.Dispose() }
    if ($sha) { $sha.Dispose() }
  }
  if ($back -ne $imgSha) { Fail ("payload 回读校验失败: {0} != {1}" -f $back, $imgSha) }
  Say ("OK: payload roundtrip SHA 一致 ({0:F1}s)" -f ((Get-Date) - $t0).TotalSeconds)
} else {
  Say 'SKIP: -SkipVerify，未做 gzip 回读校验'
}

# ---------- 6. manifest ----------
$git = 'unknown'
try {
  $repoRoot = (& git -C $toolsDir rev-parse --show-toplevel 2>$null) | Select-Object -First 1
  if ($LASTEXITCODE -eq 0 -and $repoRoot) {
    $shaShort = (& git -C "$repoRoot" rev-parse --short HEAD 2>$null) | Select-Object -First 1
    if ($LASTEXITCODE -eq 0 -and $shaShort) { $git = ("{0}" -f $shaShort).Trim() }
  }
} catch { Say 'WARN: git rev-parse 失败，manifest 的 git 字段记 unknown' }

$manifest = [ordered]@{
  imageBytes = [long]$imgBytes
  sha256     = $imgSha
  compressed = 'gzip'
  builtAt    = (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
  git        = $git
}
# 无 BOM 的 UTF-8 + LF：System.Text.Json 读到 BOM 会直接抛，CRLF 则是 ConvertTo-Json
# 在 Windows PowerShell 上的默认行为，统一换回 LF 与仓库 .gitattributes 的 *.json eol=lf 对齐
$json = (($manifest | ConvertTo-Json) -replace "`r`n", "`n") + "`n"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[IO.File]::WriteAllText($manifestPath, $json, $utf8NoBom)
Say ("OK: wrote {0}" -f $manifestPath)
Get-Content -LiteralPath $manifestPath | ForEach-Object { Say ("  " + $_) }

# ---------- 7. 结论 ----------
Say ''
Say ("payload 就绪：{0:N1} MiB 镜像 -> {1:N2} MiB gzip（{2:F2}%）" -f ($imgBytes / $MB), ($gzItem.Length / $MB), ($ratio * 100))
Say 'APP 单元可直接嵌入：在 EasyEFI.App.csproj 加 <EmbeddedResource Include="..\payload\easyefi-integrated.img.gz" />'
exit 0
