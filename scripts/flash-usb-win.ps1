<#
  EasyEFI Windows USB 刷盘脚本（管理员运行）
  - 硬校验目标物理盘身份（USB / 尺寸 / 序列号 / 型号 / 非系统盘）
  - Clear-Disk 后整盘写入 4 GiB raw 镜像模板
  - 布局只固定两个 EFI 分区（P1 BOOTX64 / P2 BOOTAA64 各 512 MiB）；
    资料区 P3 TOOLKIT 不锁死镜像容量：刷盘时扩展到盘尾并按 U 盘实容量在线扩容 NTFS
  - 把备份 GPT 迁移到盘尾（镜像只有 4 GiB，备份头原本在 4 GiB 处）
  - 分区级 SHA-256 对比（挂载前）校验 P1/P2/P3
  - 输出 FLASH_RESULT=OK/FAILED，日志默认仓库根目录的 .flash-usb-win.log（-LogPath 可覆盖）
#>
param(
  [Parameter(Mandatory=$true)][int]$DiskNumber,
  [Parameter(Mandatory=$true)][string]$ImagePath,
  [long]$ExpectedDiskSize = 31457280000,
  [string]$ExpectedSerial = 'FC001F4C4881F',
  [string]$ExpectedModel  = 'ERAZER F503',
  [string]$ExpectedImageSha = '',
  [string]$LogPath = $(if ($PSScriptRoot) { Join-Path (Split-Path -Parent $PSScriptRoot) '.flash-usb-win.log' } else { Join-Path $env:TEMP '.flash-usb-win.log' }),
  [switch]$SkipContentVerify
)

trap {
  $msg = ("UNCAUGHT: " + $_.Exception.Message + " @line " + $_.InvocationInfo.ScriptLineNumber)
  try { Add-Content -Path $script:LogPath -Value ("[{0}] {1}" -f (Get-Date).ToString('HH:mm:ss'), $msg) -Encoding UTF8 } catch { }
  Write-Host $msg
  Write-Host "FLASH_RESULT=FAILED"
  exit 1
}

$ErrorActionPreference = 'Stop'

function Log([string]$msg) {
  $line = ('[{0}] {1}' -f (Get-Date).ToString('HH:mm:ss'), $msg)
  Write-Host $line
  Add-Content -Path $LogPath -Value $line -Encoding UTF8
}
function Fail([string]$msg) {
  Log ("FAILED: " + $msg)
  Log "FLASH_RESULT=FAILED"
  exit 1
}

Add-Type -TypeDefinition @"
using System;
public static class GptCrc32 {
    static readonly uint[] Table = BuildTable();
    static uint[] BuildTable() {
        uint[] t = new uint[256];
        for (uint i = 0; i < 256; i++) {
            uint c = i;
            for (int k = 0; k < 8; k++) c = ((c & 1) != 0) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }
    public static uint Compute(byte[] data, int len) {
        uint crc = 0xFFFFFFFFu;
        for (int i = 0; i < len; i++) crc = Table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return crc ^ 0xFFFFFFFFu;
    }
}
"@

function Get-U64([byte[]]$b, [int]$off) { return [BitConverter]::ToUInt64($b, $off) }
function Set-U64([byte[]]$b, [int]$off, [uint64]$v) { [Array]::Copy([BitConverter]::GetBytes($v), 0, $b, $off, 8) }
function Get-U32([byte[]]$b, [int]$off) { return [BitConverter]::ToUInt32($b, $off) }
function Set-U32([byte[]]$b, [int]$off, [uint32]$v) { [Array]::Copy([BitConverter]::GetBytes($v), 0, $b, $off, 4) }

function Read-Raw([System.IO.FileStream]$fs, [long]$offset, [int]$len) {
  $buf = New-Object byte[] $len
  $null = $fs.Seek($offset, 'Begin')
  $read = 0
  while ($read -lt $len) {
    $n = $fs.Read($buf, $read, $len - $read)
    if ($n -le 0) { throw ("short read at 0x{0:X}" -f ($offset + $read)) }
    $read += $n
  }
  return ,$buf
}
function Write-Raw([System.IO.FileStream]$fs, [long]$offset, [byte[]]$buf, [int]$len) {
  $null = $fs.Seek($offset, 'Begin')
  $fs.Write($buf, 0, $len)
}
function Get-RegionSha256([System.IO.FileStream]$fs, [long]$offset, [long]$length) {
  $sha = [Security.Cryptography.SHA256]::Create()
  $bufSize = 4MB
  $buf = New-Object byte[] $bufSize
  $null = $fs.Seek($offset, 'Begin')
  $remaining = $length
  while ($remaining -gt 0) {
    $toRead = [int][Math]::Min([long]$bufSize, $remaining)
    $n = $fs.Read($buf, 0, $toRead)
    if ($n -le 0) { throw ("short read during hash at 0x{0:X}" -f ($offset)) }
    $sha.TransformBlock($buf, 0, $n, $null, 0) | Out-Null
    $remaining -= $n
  }
  $sha.TransformFinalBlock((New-Object byte[] 0), 0, 0) | Out-Null
  $r = $sha.Hash
  $sha.Dispose()
  return (($r | ForEach-Object { $_.ToString('x2') }) -join '')
}

function Get-ImageLayout([string]$path) {
  $f = [IO.File]::OpenRead($path)
  try {
    $h = Read-Raw $f 512 512
    if ([Text.Encoding]::ASCII.GetString($h, 0, 8) -ne "EFI PART") { throw "image has no GPT" }
    $eLba = [BitConverter]::ToUInt64($h, 72)
    $num = [BitConverter]::ToUInt32($h, 80)
    $esz = [BitConverter]::ToUInt32($h, 84)
    $eb = [int]($num * $esz)
    $ents = Read-Raw $f ([long]$eLba * 512) $eb
    $res = @{}
    for ($i = 0; $i -lt $num; $i++) {
      $o = $i * $esz
      $used = $false
      for ($k = 0; $k -lt 16; $k++) { if ($ents[$o + $k] -ne 0) { $used = $true; break } }
      if (-not $used) { continue }
      $first = [BitConverter]::ToUInt64($ents, $o + 32)
      $last = [BitConverter]::ToUInt64($ents, $o + 40)
      $nm = [Text.Encoding]::Unicode.GetString($ents, $o + 56, 72).TrimEnd([char]0)
      $res[$nm] = @{ First = $first; Last = $last; Len = ($last - $first + 1) }
    }
    return $res
  } finally { $f.Dispose() }
}

# ---------- 0. 环境 ----------
Log "=== EasyEFI USB flash (Windows): disk=$DiskNumber image=$ImagePath ==="
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($identity)
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { Fail "需要管理员权限" }

if (-not (Test-Path -LiteralPath $ImagePath)) { Fail "镜像不存在: $ImagePath" }
$img = Get-Item -LiteralPath $ImagePath
if ($img.Length -lt 64MB) { Fail ("镜像大小异常: {0} bytes（至少需容纳 3 个分区）" -f $img.Length) }
if (($img.Length % 512) -ne 0) { Fail ("镜像不是 512 字节整数倍: {0}" -f $img.Length) }
Log ("OK: image {0:N0} bytes, mtime {1}" -f $img.Length, $img.LastWriteTime)

# ---------- 1. 目标盘身份硬校验 ----------
$disk = Get-Disk -Number $DiskNumber
Log ("target: #{0} '{1}' SN={2} {3:N0} bytes bus={4} style={5}" -f $disk.Number, $disk.FriendlyName, $disk.SerialNumber, $disk.Size, $disk.BusType, $disk.PartitionStyle)
if ($disk.BusType -ne 'USB') { Fail ("目标盘不是 USB: {0}" -f $disk.BusType) }
if ($disk.IsBoot -or $disk.IsSystem) { Fail "目标盘是系统/引导盘，拒绝写入" }
if ($disk.Size -ne $ExpectedDiskSize) { Fail ("目标盘尺寸不符: {0} != {1}" -f $disk.Size, $ExpectedDiskSize) }
if ($disk.SerialNumber.Trim() -ne $ExpectedSerial) { Fail ("目标盘序列号不符: '{0}' != '{1}'" -f $disk.SerialNumber.Trim(), $ExpectedSerial) }
if ($disk.FriendlyName -notmatch [regex]::Escape($ExpectedModel)) { Fail ("目标盘型号不符: '{0}'" -f $disk.FriendlyName) }
Log "OK: target identity verified (USB / size / serial / model)"

if ($disk.IsReadOnly -or $disk.IsOffline) {
  Log "disk was readonly/offline -> clearing flags"
  Set-Disk -Number $DiskNumber -IsReadOnly $false -IsOffline $false
}

# ---------- 2. 镜像 SHA-256 ----------
$imgSha = ''
if (-not $SkipContentVerify) {
  Log "hashing image ..."
  $t0 = Get-Date
  $imgSha = (Get-FileHash -LiteralPath $ImagePath -Algorithm SHA256).Hash.ToLower()
  Log ("OK: image sha256: {0} ({1:F1}s)" -f $imgSha, ((Get-Date) - $t0).TotalSeconds)
  if ($ExpectedImageSha -and $imgSha -ne $ExpectedImageSha.ToLower()) {
    Fail ("镜像 SHA 不符: {0} != {1}" -f $imgSha, $ExpectedImageSha)
  }
}

# ---------- 3. Clear-Disk（解除卷占用） ----------
Log "clearing disk $DiskNumber ..."
try {
  Clear-Disk -Number $DiskNumber -RemoveData -RemoveOEM -Confirm:$false -ErrorAction Stop
  Log "OK: Clear-Disk done"
} catch {
  Log ("Clear-Disk warning: {0}; falling back to diskpart clean" -f $_.Exception.Message)
  $dp = @("select disk $DiskNumber", "clean") | Set-Content -Path "$env:TEMP\easyefi-dp.txt" -Encoding ASCII -PassThru
  $out = diskpart /s "$env:TEMP\easyefi-dp.txt" 2>&1
  $out | ForEach-Object { Log ("  diskpart| " + $_) }
  if ($LASTEXITCODE -ne 0) { Fail "diskpart clean 失败" }
}

$devPath = "\\.\PhysicalDrive$DiskNumber"

# ---------- 4. 写镜像 ----------
Log ("writing {0:N0} bytes -> {1} ..." -f $img.Length, $devPath)
$t0 = Get-Date
$inFs = $null; $outFs = $null
try {
  $inFs = [IO.File]::OpenRead($ImagePath)
  $outFs = New-Object System.IO.FileStream($devPath, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 4MB, [IO.FileOptions]::None)
  $bufSize = 8MB
  $buf = New-Object byte[] $bufSize
  $written = [long]0
  $nextLog = [long]512MB
  while ($true) {
    $n = $inFs.Read($buf, 0, $bufSize)
    if ($n -le 0) { break }
    $outFs.Write($buf, 0, $n)
    $written += $n
    if ($written -ge $nextLog) {
      $sec = ((Get-Date) - $t0).TotalSeconds
      Log ("  {0:N0} / {1:N0} bytes ({2:F1} MB/s)" -f $written, $img.Length, ($written / 1MB / [Math]::Max($sec, 0.001)))
      $nextLog += 512MB
    }
  }
  $outFs.Flush($true)
  Log ("OK: image written ({0:N0} bytes, {1:F1}s, {2:F1} MB/s)" -f $written, ((Get-Date) - $t0).TotalSeconds, ($written / 1MB / [Math]::Max(((Get-Date) - $t0).TotalSeconds, 0.001)))
} finally {
  if ($outFs) { $outFs.Dispose() }
  if ($inFs) { $inFs.Dispose() }
}

# ---------- 5. 备份 GPT 迁移到盘尾 ----------
$totalSectors = [long]($disk.Size / 512)
$backupEntriesLba = $totalSectors - 33
$backupHeaderLba = $totalSectors - 1
$lastUsableLba = $totalSectors - 34
Log ("relocating backup GPT: totalSectors={0} lastUsable={1} backupEntriesLba={2} backupHeaderLba={3}" -f $totalSectors, $lastUsableLba, $backupEntriesLba, $backupHeaderLba)

$fs = $null
try {
  $fs = New-Object System.IO.FileStream($devPath, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None, 64KB, [IO.FileOptions]::None)

  $hdr = Read-Raw $fs 512 512
  $sig = [Text.Encoding]::ASCII.GetString($hdr, 0, 8)
  if ($sig -ne "EFI PART") { Fail ("主 GPT 签名不符: '{0}'" -f $sig) }
  $hdrSize = [int](Get-U32 $hdr 12)
  $myLba = Get-U64 $hdr 24
  $altLba = Get-U64 $hdr 32
  $lastUsable = Get-U64 $hdr 48
  $entryLba = Get-U64 $hdr 72
  $numEntries = Get-U32 $hdr 80
  $entrySize = Get-U32 $hdr 84
  $entriesCrc = Get-U32 $hdr 88
  $entriesBytes = [int]($numEntries * $entrySize)
  Log ("master GPT: myLba={0} altLba={1} lastUsable={2} entryLba={3} entries={4}x{5} bytes entriesCrc=0x{6:X8}" -f $myLba, $altLba, $lastUsable, $entryLba, $numEntries, $entrySize, $entriesCrc)

  # 校验主 GPT 头 CRC
  $chk = New-Object byte[] 512
  [Array]::Copy($hdr, 0, $chk, 0, $hdrSize)
  Set-U32 $chk 16 0
  $calc = [GptCrc32]::Compute($chk, $hdrSize)
  if ($calc -ne (Get-U32 $hdr 16)) { Fail ("主 GPT 头 CRC 不符: calc=0x{0:X8} stored=0x{1:X8}" -f $calc, (Get-U32 $hdr 16)) }
  Log "OK: master GPT header CRC valid"

  # 读分区数组（只信任前 3 个分区：BOOTX64 / BOOTAA64 / TOOLKIT）
  $entriesBuf = Read-Raw $fs ([long]$entryLba * 512) $entriesBytes
  $eCrc = [GptCrc32]::Compute($entriesBuf, $entriesBytes)
  if ($eCrc -ne $entriesCrc) { Fail ("分区数组 CRC 不符: calc=0x{0:X8} stored=0x{1:X8}" -f $eCrc, $entriesCrc) }

  # 资料区不锁死镜像容量：把 TOOLKIT 结束 LBA 扩展到盘尾 last usable LBA
  $p3Index = -1
  for ($i = 0; $i -lt $numEntries; $i++) {
    $off = $i * $entrySize
    $nm = [Text.Encoding]::Unicode.GetString($entriesBuf, $off + 56, 72).TrimEnd([char]0)
    if ($nm -eq 'TOOLKIT') { $p3Index = $i; break }
  }
  if ($p3Index -lt 0) { Fail "分区表里找不到 TOOLKIT 分区" }
  $off3 = $p3Index * $entrySize
  $p3OldEnd = [BitConverter]::ToUInt64($entriesBuf, $off3 + 40)
  $p3NewEnd = [uint64]$lastUsableLba
  if ($p3NewEnd -le $p3OldEnd) {
    Log ("TOOLKIT already spans the disk (ending LBA {0} >= {1}); skip grow" -f $p3OldEnd, $p3NewEnd)
    $p3NewEnd = $p3OldEnd
  } else {
    [Array]::Copy([BitConverter]::GetBytes($p3NewEnd), 0, $entriesBuf, $off3 + 40, 8)
    $entriesCrc = [GptCrc32]::Compute($entriesBuf, $entriesBytes)
    Log ("TOOLKIT grow: ending LBA {0} -> {1} (+{2:N0} bytes); new entriesCrc=0x{3:X8}" -f $p3OldEnd, $p3NewEnd, (($p3NewEnd - $p3OldEnd) * 512), $entriesCrc)
  }

  # 写主分区数组（LBA2）与盘尾备份分区数组
  Write-Raw $fs ([long]$entryLba * 512) $entriesBuf $entriesBytes
  Write-Raw $fs ([long]$backupEntriesLba * 512) $entriesBuf $entriesBytes
  Log ("OK: partition entries written at LBA {0} and backup LBA {1}" -f $entryLba, $backupEntriesLba)

  # 构造并写备份头
  $bakHdr = New-Object byte[] 512
  [Array]::Copy($hdr, 0, $bakHdr, 0, 512)
  Set-U64 $bakHdr 24 $backupHeaderLba   # MyLBA
  Set-U64 $bakHdr 32 1                  # AlternateLBA -> 主头
  Set-U64 $bakHdr 48 $lastUsableLba     # LastUsableLBA
  Set-U64 $bakHdr 72 $backupEntriesLba  # PartitionEntryLBA
  Set-U32 $bakHdr 88 $entriesCrc        # PartitionEntryArrayCRC32
  Set-U32 $bakHdr 16 0
  $bakCrc = [GptCrc32]::Compute($bakHdr, $hdrSize)
  Set-U32 $bakHdr 16 $bakCrc
  Write-Raw $fs ([long]$backupHeaderLba * 512) $bakHdr 512
  Log ("OK: backup header written at LBA {0} (crc=0x{1:X8})" -f $backupHeaderLba, $bakCrc)

  # 更新主头（AlternateLBA / LastUsableLBA / 分区数组 CRC）
  $newHdr = New-Object byte[] 512
  [Array]::Copy($hdr, 0, $newHdr, 0, 512)
  Set-U64 $newHdr 32 $backupHeaderLba
  Set-U64 $newHdr 48 $lastUsableLba
  Set-U32 $newHdr 88 $entriesCrc
  Set-U32 $newHdr 16 0
  $newCrc = [GptCrc32]::Compute($newHdr, $hdrSize)
  Set-U32 $newHdr 16 $newCrc
  Write-Raw $fs 512 $newHdr 512
  Log ("OK: master header updated (altLba={0} lastUsable={1} crc=0x{2:X8})" -f $backupHeaderLba, $lastUsableLba, $newCrc)

  $fs.Flush($true)

  # ---------- 6. 读回校验 GPT ----------
  $h1 = Read-Raw $fs 512 512
  if ([Text.Encoding]::ASCII.GetString($h1, 0, 8) -ne "EFI PART") { Fail "读回主 GPT 签名不符" }
  $c1 = New-Object byte[] 512; [Array]::Copy($h1, 0, $c1, 0, $hdrSize); Set-U32 $c1 16 0
  if ([GptCrc32]::Compute($c1, $hdrSize) -ne (Get-U32 $h1 16)) { Fail "读回主 GPT 头 CRC 不符" }
  if ((Get-U64 $h1 32) -ne $backupHeaderLba) { Fail "读回主 GPT AlternateLBA 不符" }
  if ((Get-U64 $h1 48) -ne $lastUsableLba) { Fail "读回主 GPT LastUsableLBA 不符" }

  $h2 = Read-Raw $fs ([long]$backupHeaderLba * 512) 512
  if ([Text.Encoding]::ASCII.GetString($h2, 0, 8) -ne "EFI PART") { Fail "读回备份 GPT 签名不符" }
  $c2 = New-Object byte[] 512; [Array]::Copy($h2, 0, $c2, 0, $hdrSize); Set-U32 $c2 16 0
  if ([GptCrc32]::Compute($c2, $hdrSize) -ne (Get-U32 $h2 16)) { Fail "读回备份 GPT 头 CRC 不符" }
  if ((Get-U64 $h2 24) -ne $backupHeaderLba) { Fail "读回备份 GPT MyLBA 不符" }
  if ((Get-U64 $h2 72) -ne $backupEntriesLba) { Fail "读回备份 GPT 分区数组位置不符" }

  if ((Get-U32 $h1 88) -ne $entriesCrc) { Fail "读回主 GPT 的分区数组 CRC 字段不符" }
  if ((Get-U32 $h2 88) -ne $entriesCrc) { Fail "读回备份 GPT 的分区数组 CRC 字段不符" }

  $mEntries = Read-Raw $fs ([long]$entryLba * 512) $entriesBytes
  if ([GptCrc32]::Compute($mEntries, $entriesBytes) -ne $entriesCrc) { Fail "读回主分区数组 CRC 不符" }
  $bEntries = Read-Raw $fs ([long]$backupEntriesLba * 512) $entriesBytes
  if ([GptCrc32]::Compute($bEntries, $entriesBytes) -ne $entriesCrc) { Fail "读回备份分区数组 CRC 不符" }
  if ([BitConverter]::ToUInt64($mEntries, $off3 + 40) -ne $p3NewEnd) { Fail "读回 TOOLKIT 结束 LBA 不符" }
  if ([BitConverter]::ToUInt64($bEntries, $off3 + 40) -ne $p3NewEnd) { Fail "读回备份 TOOLKIT 结束 LBA 不符" }
  Log "OK: GPT verified (last usable {0}; backup entries/header at disk end)" -f $lastUsableLba

  # 列出分区（名称与位置）
  for ($i = 0; $i -lt $numEntries; $i++) {
    $off = $i * $entrySize
    $isUsed = $false
    for ($k = 0; $k -lt 16; $k++) { if ($entriesBuf[$off + $k] -ne 0) { $isUsed = $true; break } }
    if (-not $isUsed) { continue }
    $first = [BitConverter]::ToUInt64($entriesBuf, $off + 32)
    $last = [BitConverter]::ToUInt64($entriesBuf, $off + 40)
    $name = [Text.Encoding]::Unicode.GetString($entriesBuf, $off + 56, 72).TrimEnd([char]0)
    Log ("  partition {0}: {1} LBA {2}..{3} ({4:N0} bytes)" -f ($i + 1), $name, $first, $last, (($last - $first + 1) * 512))
  }

  # ---------- 7. 分区内容 SHA-256 对比 ----------
  if (-not $SkipContentVerify) {
    $imgFs = $null
    try {
      $imgFs = [IO.File]::OpenRead($ImagePath)
      # P1: LBA 2048 +512MiB, P2: LBA 1050624 +512MiB, P3: LBA 2099200 至镜像 last usable
      $layout = Get-ImageLayout $ImagePath
      foreach ($nm in @('BOOTX64', 'BOOTAA64', 'TOOLKIT')) {
        if (-not $layout.ContainsKey($nm)) { Fail ("镜像缺少分区 " + $nm) }
        Log ("image {0}: LBA {1}..{2} ({3:N0} bytes)" -f $nm, $layout[$nm].First, $layout[$nm].Last, ($layout[$nm].Len * 512))
      }
      $regions = @()
      foreach ($nm in @('BOOTX64', 'BOOTAA64', 'TOOLKIT')) {
        $pp = $layout[$nm]
        $regions += @{ Name = $nm; Offset = [long]$pp.First * 512; Length = [long]$pp.Len * 512 }
      }
      foreach ($r in $regions) {
        $tA = Get-Date
        $hImg = Get-RegionSha256 $imgFs $r.Offset $r.Length
        $hDisk = Get-RegionSha256 $fs $r.Offset $r.Length
        if ($hImg -ne $hDisk) {
          Fail ("{0} 内容校验不符: image={1} disk={2}" -f $r.Name, $hImg, $hDisk)
        }
        Log ("OK: {0} match {1} ({2:F0}s, {3:N0} bytes)" -f $r.Name, $hImg.Substring(0, 16), ((Get-Date) - $tA).TotalSeconds, $r.Length)
      }
    } finally {
      if ($imgFs) { $imgFs.Dispose() }
    }
  } else {
    Log "SKIP: content verify disabled"
  }
} finally {
  if ($fs) { $fs.Dispose() }
}

# ---------- 8. 刷新存储缓存，让 Windows 识别新布局 ----------
Log "refreshing storage cache ..."
try { Update-HostStorageCache -ErrorAction SilentlyContinue } catch { }

$part = $null
for ($i = 0; $i -lt 30; $i++) {
  $part = Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3 -ErrorAction SilentlyContinue
  if ($part) { break }
  Start-Sleep -Seconds 1
}
if (-not $part) { Fail "扩容阶段失败：Windows 未识别到分区 3（请手动在磁盘管理里扩展 TOOLKIT 分区）" }
Log ("partition 3 visible: {0:N0} bytes (LBA {1}..{2})" -f $part.Size, $part.Offset / 512, ($part.Offset / 512 + $part.Size / 512 - 1))

# ---------- 9. 按 U 盘实容量扩 NTFS 文件系统 ----------
$sizeMax = (Get-PartitionSupportedSize -DiskNumber $DiskNumber -PartitionNumber 3).SizeMax
if ($part.Size -lt $sizeMax) {
  Log ("resizing partition 3: {0:N0} -> {1:N0} bytes ..." -f $part.Size, $sizeMax)
  try {
    Resize-Partition -DiskNumber $DiskNumber -PartitionNumber 3 -Size $sizeMax -ErrorAction Stop
    Log "OK: Resize-Partition done"
  } catch {
    Fail ("Resize-Partition 失败: " + $_.Exception.Message)
  }
} else {
  Log "partition 3 already spans the disk; skip Resize-Partition"
}

$vol = Get-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -ErrorAction SilentlyContinue
if (-not $vol) { Fail "扩容后读不到 TOOLKIT 卷" }
$sizeMax2 = (Get-PartitionSupportedSize -DiskNumber $DiskNumber -PartitionNumber 3).SizeMax
if ($vol.Size -lt $sizeMax2) {
  Log ("growing NTFS: {0:N0} -> {1:N0} bytes ..." -f $vol.Size, $sizeMax2)
  try {
    Resize-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -Size $sizeMax2 -ErrorAction Stop
    Log "OK: Resize-Volume done"
  } catch {
    Fail ("NTFS 扩容失败: " + $_.Exception.Message)
  }
}

$vol = Get-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -ErrorAction SilentlyContinue
if (-not $vol) { Fail "最终读不到 TOOLKIT 卷" }
$diskGiB = $disk.Size / 1GB
$volGiB = $vol.Size / 1GB
Log ("OK: TOOLKIT now {0:N2} GiB NTFS (disk {1:N2} GiB, expected >= {2:N2} GiB)" -f $volGiB, $diskGiB, ($diskGiB - 1.2))
if ($volGiB -lt ($diskGiB - 1.2)) { Fail ("资料区容量偏小: {0:N2} GiB (磁盘 {1:N2} GiB)" -f $volGiB, $diskGiB) }

# ---------- 10. 文件抽查（TOOLKIT 根目录） ----------
$letter = $vol.DriveLetter
$assignedTemp = $false
if (-not $letter) {
  try {
    Add-PartitionAccessPath -DiskNumber $DiskNumber -PartitionNumber 3 -AssignDriveLetter -ErrorAction Stop
    Start-Sleep -Seconds 2
    $vol = Get-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3)
    $letter = $vol.DriveLetter
    if ($letter) { $assignedTemp = $true; Log ("assigned temporary drive letter {0}:" -f $letter) }
  } catch {
    Log ("WARN: 无法分配盘符做文件抽查: " + $_.Exception.Message)
  }
}
if ($letter) {
  $root = ($letter.ToString() + ':\')
  foreach ($n in @('launcher.json', '.easyefi', 'scripts', 'docs', 'entries', 'payloads')) {
    if (Test-Path -LiteralPath ($root + $n)) { Log ("OK: found " + $n) }
    else { Log ("WARN: missing " + $n) }
  }
  $j = Join-Path $root 'launcher.json'
  if (Test-Path -LiteralPath $j) { Log ("launcher.json size = {0} bytes" -f (Get-Item -LiteralPath $j).Length) }
  if ($assignedTemp) {
    try { Remove-PartitionAccessPath -DiskNumber $DiskNumber -PartitionNumber 3 -AccessPath ($letter.ToString() + ':') -ErrorAction SilentlyContinue } catch { }
  }
}

$d = Get-Disk -Number $DiskNumber
Log ("disk now: style={0} partitions={1} size={2:N0}" -f $d.PartitionStyle, ($d | Get-Partition -ErrorAction SilentlyContinue | Measure-Object).Count, $d.Size)

if ($imgSha) { Log ("image sha256: {0}" -f $imgSha) }
Log "=== ALL DONE ==="
Log "FLASH_RESULT=OK"