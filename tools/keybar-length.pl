#!/usr/bin/env perl
# keybar-length.pl —— 静态模拟 GuiViewKeyBarBuild 的缓冲占用（逐条照抄判据，不是重写逻辑）
#
# 为什么要有它：docs/guicore-host-test-triage.md 的 ① 说"键位条正文太长、缓冲只有 256"，
# 而把 GUI_VIEW_STATUS_CHARS 抬到多少、或要不要自适应省略分隔符，必须先知道各表**到底多长**。
# 本机没有 cc/make，跑不了 `make -f host.mk test`，所以这里用 perl 照抄 C 的判据把长度算出来：
#   KeyShownInBar (GuiView.c:702)  Zones==0 或 (Zones & Z_LIST) ⇒ 进底部条；Z_DLG 不进
#   KeyIsDup      (GuiView.c:724)  KeyText 与 DescZh 都相同 ⇒ 只出现一次（↑/↓ 这类成对键）
#   KeyZh         (GuiView.c:740)  键名不截括号；说明 CutParen=TRUE：第一个 '(' 或 '（' 处截、去尾随空格
#                                  再各夹 48 字符上限（GUI_VIEW_SMALL_CHARS，GuiView.h:67）
#   Build         (GuiView.c:777)  Need = Have + Kl + Dl + (Written?3:0) + 1；Need>Cap ⇒ Trunc+break
# 长度单位是 **UCS-2 字符**（C 侧 U16Len），不是 UTF-8 字节：perl 按 :encoding(UTF-8) 解码后
# length() 就是字符数，两者对齐。它是**静态模拟**：不链接、不运行 C，表格一改就自动跟着改。
#
# 它不是门禁（不进 check 流程，只用来给文档里的数字提供可复算的出处）：
#   - 只认 `CONST GUI_KEY_BINDING GuiViewKeys*[]` 这种写法，且第 4 列必须是本脚本认识的 Z_* 速写；
#     表结构一旦换写法，脚本**直接 die**而不是给一个悄悄算错的数。
#   - C 侧 KeyText/DescZh 若将来由别的宏拼出来，本脚本的字符串清洗就会失真——那时改本脚本，
#     并以 `make -f host.mk test` 的真实断言为准（docs/guicore-host-test-triage.md 的口径）。
use strict; use warnings; use utf8;
binmode(STDOUT, ':encoding(UTF-8)');

my $src = shift // 'EasyEfiPkg/Library/GuiCoreLib/GuiView.c';

# 容量与 SMALL 一律从契约头读，脚本里不再钉字面量：GUI_VIEW_STATUS_CHARS 由 256 抬到
# 288 那次，如果这里还写死 256，下一个跑本脚本的人会重新"发现"一条已经拍板关闭的溢出。
# 读不到就 die，而不是退回一个看着合理的默认值（本脚本的一贯口径）。
my ($hdr_cap, $hdr_small);
{
  my $hdr = do { use File::Basename; dirname(__FILE__) . '/../EasyEfiPkg/Include/Contract/GuiView.h'; };
  open(my $hh, '<:encoding(UTF-8)', $hdr) or die "open $hdr: $!\n";
  while (my $l = <$hh>) {
    $hdr_cap   = $1 if $l =~ /^#define\s+GUI_VIEW_STATUS_CHARS\s+(\d+)/;
    $hdr_small = $1 if $l =~ /^#define\s+GUI_VIEW_SMALL_CHARS\s+(\d+)/;
  }
  close $hh;
}
die "在契约头里找不到 GUI_VIEW_STATUS_CHARS（写法变了？同步改本脚本）\n" unless defined $hdr_cap;
die "在契约头里找不到 GUI_VIEW_SMALL_CHARS（写法变了？同步改本脚本）\n" unless defined $hdr_small;

my $cap = $hdr_cap;
for my $a (@ARGV) { $cap = $a if $a =~ /^\d+$/ }
open(my $fh, '<:encoding(UTF-8)', $src) or die "open $src: $!";
my @lines = <$fh>; close $fh;

# 区掩码（GuiView.c:486-490 + GuiView.h:220-229）：Z_LIST=bit0，所以 Z_NAV(=BASE=1|2|4) **也含** bit0。
my %Z = (Z_LIST => 1, Z_DLG => 8, Z_PAGE => 1|8, Z_NAV => 1|2|4, Z_ANY => 0);
my $SMALL = $hdr_small;

my $table = '';
my %rows  = ();
for my $l (@lines) {
  chomp $l;
  if ($l =~ /^CONST GUI_KEY_BINDING\s+(GuiViewKeys\w+)\[\]/) { $table = $1; $rows{$table} = []; next; }
  if ($table && $l =~ /^\};/) { $table = ''; next; }
  next unless $table;
  next unless $l =~ /^\s*\{/;
  (my $c = $l) =~ s{//.*}{};
  my @f = split /,/, $c;
  next unless @f >= 7;
  my $zones = $f[3];  $zones =~ s/^\s+|\s+$//g;
  die "第 4 列 Zones 不是已知掩码：$zones（行：$l）\n" unless exists $Z{$zones};
  my ($key, $desc) = ($f[-2], $f[-1]);
  for ($key, $desc) { s/^\s+//; s/\s+$//; s/\}?\s*,?\s*$//; s/^"//; s/"$//; }
  push @{$rows{$table}}, { zones => $zones, mask => $Z{$zones}, key => $key, desc => $desc };
}

# KeyZh(CutParen=TRUE)：第一个 '(' 或 '（' 处截断，再去尾随空格，最后夹 48 字符
sub key_zh {
  my ($d, $cut_paren) = @_;
  if ($cut_paren) {
    my $i = index($d, '(');
    my $j = index($d, "\x{FF08}");
    my $cut = ($i >= 0 && $j >= 0) ? ($i < $j ? $i : $j) : ($i >= 0 ? $i : $j);
    $d = substr($d, 0, $cut) if defined($cut) && $cut >= 0;
    $d =~ s/\s+$//;
  }
  $d = substr($d, 0, $SMALL) if length($d) > $SMALL;
  return $d;
}
sub shown { my ($m) = @_; return ($m == 0 || ($m & 1)) ? 1 : 0; }

for my $t (sort keys %rows) {
  my @all = @{$rows{$t} || []};
  die "没解析到 $t（$src 的表结构变了？先修本脚本再用它的数）\n" unless @all;
  printf "%s：%d 条\n", $t, scalar @all;

  my @cand;
  my ($skipped_zone, $skipped_dup) = (0, 0);
  for my $i (0 .. $#all) {
    my $b = $all[$i];
    if (!shown($b->{mask})) { $skipped_zone++; next; }
    my $dup = 0;
    for my $j (0 .. $i - 1) {
      if ($all[$j]{key} eq $b->{key} && $all[$j]{desc} eq $b->{desc}) { $dup = 1; last }
    }
    if ($dup) { $skipped_dup++; next; }
    my $k = key_zh($b->{key}, 0);
    next if $k eq '';
    push @cand, { k => $k, d => key_zh($b->{desc}, 1), draw => $b->{desc} };
  }
  printf "  · Zones 过滤掉 %d 条、成对去重掉 %d 条 ⇒ 候选 %d 条\n",
    $skipped_zone, $skipped_dup, scalar @cand;

  my ($have, $written, $rendered, $need_at, $need_of) = (0, 0, 0, 0, 0);
  for my $c (@cand) {
    my $kl = length($c->{k});
    my $dl = length($c->{d}) ? length($c->{d}) + 1 : 0;
    my $need = $have + $kl + $dl + ($written ? 3 : 0) + 1;
    if ($need > $cap) { ($need_at, $need_of) = ($rendered + 1, $need) unless $need_at; last; }
    printf "    %2d. %-11s k=%-2d d=%-2d ⇒ 累计 %3d\n", $rendered + 1, $c->{k}, $kl, $dl, $need - 1;
    ($have, $written) = ($need - 1, 1); $rendered++;
  }

  # 全长（不因 break 提前退出）：分别算"说明截括号"与"说明保留全句"
  my ($cut, $raw, $fw, $ncut) = (0, 0, 0, 0);
  for my $c (@cand) {
    my $kl  = length($c->{k});
    my $dlc = length($c->{d}) ? length($c->{d}) + 1 : 0;
    my $dlr = length($c->{draw}) ? length($c->{draw}) + 1 : 0;
    $cut += $kl + $dlc + ($fw ? 3 : 0);
    $raw += $kl + $dlr + ($fw ? 3 : 0);
    $ncut++ if length($c->{d}) < length($c->{draw});
    $fw = 1;
  }
  printf "  ⇒ CAP=%d 实际渲染 %d 条，正文 %d 字符（含 NUL %d）", $cap, $rendered, $have, $have + 1;
  printf "；第 %d 条需要 %d ⇒ EFI_BUFFER_TOO_SMALL 且 break（其后整条不见）", $need_at, $need_of if $need_at;
  printf "\n  候选全上屏需要：截括号 %d 字符、不截括号 %d 字符（各含 NUL；被截的说明 %d 条）\n",
    $cut + 1, $raw + 1, $ncut;
  printf "  ⇒ 零截断所需 GUI_VIEW_STATUS_CHARS ≥ %d（截括号全长 + 8 字符零头）\n", $cut + 9;
}
