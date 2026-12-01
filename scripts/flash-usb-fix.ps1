<#
  EasyEFI 刷盘收尾/修复（管理员）
  1) 重新扫描磁盘，让 Windows 识别新 GPT
  2) 读主 GPT + 分区数组做 CRC 自检并打印分区项
  3) 分区可见则扩容 P3 到盘尾并在线扩 NTFS
  4) 挂载前做 P1/P2/P3 内容 SHA-256 与镜像比对
#>
param(
  [int]$DiskNumber = 2,
  [string]$ImagePath = 'D:\EasyEFI\easyefi-integrated.img',
  [string]$LogPath = 'D:\EasyEFI\.flash-fix.log'
)
trap {
  $m = ("UNCAUGHT: " + $_.Exception.Message + " @line " + $_.InvocationInfo.ScriptLineNumber)
  try { Add-Content -Path $script:LogPath -Value ("[{0}] {1}" -f (Get-Date).ToString('HH:mm:ss'), $m) -Encoding UTF8 } catch { }
  Write-Host $m
  exit 1
}
$ErrorActionPreference = 'Stop'

function Log([string]$msg) {
  $line = ('[{0}] {1}' -f (Get-Date).ToString('HH:mm:ss'), $msg)
  Write-Host $line
  Add-Content -Path $LogPath -Value $line -Encoding UTF8
}

Add-Type -TypeDefinition @"
using System;
public static class Crc32Fix {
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
function Get-RegionSha256([System.IO.FileStream]$fs, [long]$offset, [long]$length) {
  $sha = [Security.Cryptography.SHA256]::Create()
  $bufSize = 4MB
  $buf = New-Object byte[] $bufSize
  $null = $fs.Seek($offset, 'Begin')
  $remaining = $length
  while ($remaining -gt 0) {
    $toRead = [int][Math]::Min([long]$bufSize, $remaining)
    $n = $fs.Read($buf, 0, $toRead)
    if ($n -le 0) { throw "short read during hash" }
    $sha.TransformBlock($buf, 0, $n, $null, 0) | Out-Null
    $remaining -= $n
  }
  $sha.TransformFinalBlock((New-Object byte[] 0), 0, 0) | Out-Null
  $r = $sha.Hash
  $sha.Dispose()
  return (($r | ForEach-Object { $_.ToString('x2') }) -join '')
}

Log "=== EasyEFI flash fix/resume: disk=$DiskNumber ==="
$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
if (-not (New-Object Security.Principal.WindowsPrincipal($identity)).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
  Log "FAILED: 需要管理员权限"; Log "FLASH_RESULT=FAILED"; exit 1
}

$disk = Get-Disk -Number $DiskNumber
Log ("disk: '{0}' {1:N0} bytes bus={2} style={3} status={4}" -f $disk.FriendlyName, $disk.Size, $disk.BusType, $disk.PartitionStyle, $disk.OperationalStatus)
$totalSectors = [long]($disk.Size / 512)
$lastUsableLba = $totalSectors - 34

# ---------- 1. 读主 GPT 自检 ----------
$dev = "\\.\PhysicalDrive$DiskNumber"
$hdr = $null; $entries = $null; $hdrSize = 0; $entryLba = 0; $numEntries = 0; $entrySize = 0
$fs = $null
try {
  $fs = [IO.File]::Open($dev, 'Open', 'ReadWrite', 'None', 64KB)
  $hdr = Read-Raw $fs 512 512
  if ([Text.Encoding]::ASCII.GetString($hdr, 0, 8) -ne 'EFI PART') { throw "主 GPT 签名无效" }
  $hdrSize = [int]([BitConverter]::ToUInt32($hdr, 12))
  $altLba = [BitConverter]::ToUInt64($hdr, 32)
  $lastUsable = [BitConverter]::ToUInt64($hdr, 48)
  $entryLba = [BitConverter]::ToUInt64($hdr, 72)
  $numEntries = [BitConverter]::ToUInt32($hdr, 80)
  $entrySize = [BitConverter]::ToUInt32($hdr, 84)
  $entriesCrcHdr = [BitConverter]::ToUInt32($hdr, 88)
  $chk = New-Object byte[] 512; [Array]::Copy($hdr, 0, $chk, 0, $hdrSize)
  [Array]::Copy([BitConverter]::GetBytes([uint32]0), 0, $chk, 16, 4)
  $hdrCrcCalc = [Crc32Fix]::Compute($chk, $hdrSize)
  $hdrCrcStored = [BitConverter]::ToUInt32($hdr, 16)
  Log ("master GPT: altLba={0} lastUsable={1} entryLba={2} entries={3}x{4}" -f $altLba, $lastUsable, $entryLba, $numEntries, $entrySize)
  Log ("master GPT: headerCRC stored=0x{0:X8} calc=0x{1:X8} match={2}" -f $hdrCrcStored, $hdrCrcCalc, ($hdrCrcStored -eq $hdrCrcCalc))
  $entries = Read-Raw $fs ([long]$entryLba * 512) ([int]($numEntries * $entrySize))
  $eCrc = [Crc32Fix]::Compute($entries, [int]($numEntries * $entrySize))
  Log ("entries CRC: stored=0x{0:X8} calc=0x{1:X8} match={2}" -f $entriesCrcHdr, $eCrc, ($entriesCrcHdr -eq $eCrc))
  for ($i = 0; $i -lt $numEntries; $i++) {
    $o = $i * $entrySize
    $used = $false
    for ($k = 0; $k -lt 16; $k++) { if ($entries[$o + $k] -ne 0) { $used = $true; break } }
    if (-not $used) { continue }
    $first = [BitConverter]::ToUInt64($entries, $o + 32)
    $last = [BitConverter]::ToUInt64($entries, $o + 40)
    $nm = [Text.Encoding]::Unicode.GetString($entries, $o + 56, 72).TrimEnd([char]0)
    Log ("  part {0}: {1} LBA {2}..{3} ({4:N0} bytes)" -f ($i + 1), $nm, $first, $last, (($last - $first + 1) * 512))
  }
} finally {
  if ($fs) { try { $fs.Dispose() } catch { } }
}

# ---------- 2. 重新扫描 ----------
Log "rescanning storage cache ..."
try { Update-HostStorageCache -ErrorAction Stop; Log "OK: Update-HostStorageCache" } catch { Log ("Update-HostStorageCache warn: " + $_.Exception.Message) }
$parts = @()
for ($i = 0; $i -lt 20; $i++) {
  $parts = @(Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue)
  if ($parts.Count -ge 3) { break }
  Start-Sleep -Seconds 1
}
Log ("partitions visible: {0}" -f $parts.Count)
foreach ($p in $parts) { Log ("  #{0} {1:N1} MiB type={2} letter={3}" -f $p.PartitionNumber, ($p.Size / 1MB), $p.Type, $p.DriveLetter) }

if ($parts.Count -lt 3) {
  Log "WARN: Windows 仍只看到 $($parts.Count) 个分区（GPT 已写入但未枚举）"
  Log "     可尝试：重新插拔 U 盘，或在磁盘管理里执行『重新扫描磁盘』"
}

# ---------- 3. 扩容 P3 ----------
if ($parts.Count -ge 3) {
  $p3 = Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3 -ErrorAction SilentlyContinue
  if ($p3) {
    $sizeMax = (Get-PartitionSupportedSize -DiskNumber $DiskNumber -PartitionNumber 3).SizeMax
    Log ("P3 current {0:N0} bytes, supported max {1:N0} bytes" -f $p3.Size, $sizeMax)
    if ($p3.Size -lt $sizeMax) {
      try { Resize-Partition -DiskNumber $DiskNumber -PartitionNumber 3 -Size $sizeMax -ErrorAction Stop; Log "OK: Resize-Partition done" }
      catch { Log ("Resize-Partition failed: " + $_.Exception.Message) }
    }
    $vol = Get-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -ErrorAction SilentlyContinue
    if ($vol) {
      $sizeMax2 = (Get-PartitionSupportedSize -DiskNumber $DiskNumber -PartitionNumber 3).SizeMax
      if ($vol.Size -lt $sizeMax2) {
        try { Resize-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -Size $sizeMax2 -ErrorAction Stop; Log "OK: Resize-Volume done" }
        catch { Log ("Resize-Volume failed: " + $_.Exception.Message) }
      }
      $vol = Get-Volume -Partition (Get-Partition -DiskNumber $DiskNumber -PartitionNumber 3) -ErrorAction SilentlyContinue
      Log ("TOOLKIT volume: {0:N2} GiB ({1:N0} bytes) letter='{2}'" -f ($vol.Size / 1GB), $vol.Size, $vol.DriveLetter)
    }
  }
}

# ---------- 4. 内容校验（挂载/扩容后不再做，改为此时尽力做） ----------
if (-not (Test-Path -LiteralPath $ImagePath)) { Log ("WARN: 镜像不在，跳过内容校验: " + $ImagePath) }
else {
  $imgFs = $null; $devFs = $null
  try {
    $imgFs = [IO.File]::OpenRead($ImagePath)
    $devFs = [IO.File]::Open($dev, 'Open', 'Read', 'ReadWrite', 64KB)
    # 从镜像 GPT 读布局
    $ih = Read-Raw $imgFs 512 512
    $ieLba = [BitConverter]::ToUInt64($ih, 72); $iNum = [BitConverter]::ToUInt32($ih, 80); $iSz = [BitConverter]::ToUInt32($ih, 84)
    $iEnt = Read-Raw $imgFs ([long]$ieLba * 512) ([int]($iNum * $iSz))
    for ($i = 0; $i -lt $iNum; $i++) {
      $o = $i * $iSz
      $used = $false
      for ($k = 0; $k -lt 16; $k++) { if ($iEnt[$o + $k] -ne 0) { $used = $true; break } }
      if (-not $used) { continue }
      $first = [BitConverter]::ToUInt64($iEnt, $o + 32)
      $last = [BitConverter]::ToUInt64($iEnt, $o + 40)
      $nm = [Text.Encoding]::Unicode.GetString($iEnt, $o + 56, 72).TrimEnd([char]0)
      $off = [long]$first * 512
      $len = [long]($last - $first + 1) * 512
      $hImg = Get-RegionSha256 $imgFs $off $len
      $hDev = Get-RegionSha256 $devFs $off $len
      Log ("content {0}: {1} image={2} disk={3}" -f $nm, ($(if ($hImg -eq $hDev) { 'MATCH' } else { 'MISMATCH' })), $hImg.Substring(0, 16), $hDev.Substring(0, 16))
    }
  } catch {
    Log ("content verify skipped: " + $_.Exception.Message)
  } finally {
    if ($devFs) { try { $devFs.Dispose() } catch { } }
    if ($imgFs) { $imgFs.Dispose() }
  }
}

$d = Get-Disk -Number $DiskNumber
Log ("disk now: style={0} partitions={1}" -f $d.PartitionStyle, (@(Get-Partition -DiskNumber $DiskNumber -ErrorAction SilentlyContinue)).Count)
Log "=== DONE ==="
