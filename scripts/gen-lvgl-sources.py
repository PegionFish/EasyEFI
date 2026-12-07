#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""扫描 third_party/lvgl/src 下的上游 .c，生成 EasyEfiPkg/Library/LvglLib/LvglLib.inf。

LVGL 镜像（third_party/lvgl/src，由 third_party/lvgl/fetch.sh 按锁定 tag 拉取）
保持 PRISTINE，**一律不在 INF 里手工列文件**：换版本 = 重跑 fetch.sh + 本脚本。

用法（离线、仅标准库，py3.6+）:
    python3 scripts/gen-lvgl-sources.py                  # 生成/覆盖 INF
    python3 scripts/gen-lvgl-sources.py --check          # 只校验，不写盘（CI 用）
    python3 scripts/gen-lvgl-sources.py --src <dir>      # 指到别的解包树（如 .qwen/tmp/lvgl922）
    python3 scripts/gen-lvgl-sources.py --exclude 'lv_font_simsun*'
        可重复；fnmatch 只对**文件名**生效。--add 追加包内相对路径的额外源。

为什么 [Sources] 用 "../../../third_party/lvgl/src/..."（包外目录）:
    BaseTools 允许 INF 的 [Sources] 用 .. 跳出包目录：Common/Misc.py 的
    PathClass.__init__ 先调 MultipleWorkspace.getWs(ModuleDir, File)（注释即
    "Remove any '.' and '..' in path"），随后
        Path = normpath(join(Root, File))
        Root = normpath(CommonPath([Root, Path]))     # → 退到 WORKSPACE
        File = Path[len(Root)+1:]                     # → third_party/lvgl/src/x.c
    于是 SubDir = "third_party/lvgl/src"（**不含 ..**），ModuleAutoGen 里
    SubDirectory = join(OutputDir, File.SubDir) 得到的 obj 目录干净，构建树不会
    被 .. 污染。前提：解包路径真实存在（getWs 用 os.path.exists 判断），所以
    必须先跑 fetch.sh 再跑 build。若将来该机制在本 EDK2 版本上出问题，退路是
    把镜像软链/复制到 EasyEfiPkg/Library/LvglLib/lvgl/（先例 LvglPkg 的子模块
    做法）并把 SRC_REL_PREFIX 改回 "lvgl/src/"——只需改本文件顶部常量。

生成物保持纯 ASCII（模板自带英文注释，简化审查），行尾 LF。脚本末尾有 ASCII
自检，含非 ASCII 直接失败。注意理由：不是"BaseTools 读不了中文"——本仓库
Launcher.inf、LogLib/module.dsc.inc 等已入库且服务器实建通过的元文件本来就带
中文注释（详见 docs/pins/S22-lvgl.md 的元文件编码一节）。真正的硬约束只有一条：
.inf/.dsc 不得带 UTF-8 BOM。构建机是 Fedora（UTF-8），Windows 侧只编辑不编译。
"""

import argparse
import fnmatch
import io
import os
import sys

# 仓库根 = 本脚本所在 scripts/ 的上一级
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 默认扫描树（fetch.sh 的落地位置）与输出 INF
DEFAULT_SRC = os.path.join("third_party", "lvgl", "src")
DEFAULT_OUT = os.path.join("EasyEfiPkg", "Library", "LvglLib", "LvglLib.inf")

# INF 里 [Sources] 的相对前缀：相对 LvglLib.inf 所在目录（EasyEfiPkg/Library/LvglLib）
# ../../../ → WORKSPACE 根
SRC_REL_PREFIX = "../../../third_party/lvgl/src/"

# 首次生成后固定，重跑保持不变（改 GUID 会让 EDK2 认为是另一个模块）
FILE_GUID = "9B4C2E7A-1D63-4F85-90A2-6C7E4D5B81F3"

# 默认排除清单（对**文件名**做 fnmatch）。
# 说明：上游 src/font/lv_font_simsun_{14,16}_cjk.c 目前**不排除**——
# lv_conf.h 里 LV_FONT_SIMSUN_16_CJK=1 需要上游那份提供 lv_font_simsun_16_cjk
# 符号，作为中文显示的临时过渡。等 S22 的 CJK 字体流产出我们自己重生成的
# lv_font_simsun_16_cjk.c（补简体字形）并 --add 进来时，把
# "lv_font_simsun*" 放进这里，避免重复符号（先例项目就是这么做的）。
EXCLUDE_DEFAULTS = []

HEAD = """## @file
# LVGL v9 graphics library, built from the pristine upstream mirror under
# third_party/lvgl/src (fetched and SHA256-verified by third_party/lvgl/fetch.sh).
#
# GENERATED FILE - every part of it, including the [Sources] list, is rewritten
# by scripts/gen-lvgl-sources.py. Never edit this file by hand: change the
# script and rerun it. Reproduce byte-identical output with
#     python3 scripts/gen-lvgl-sources.py
# and verify without writing with
#     python3 scripts/gen-lvgl-sources.py --check
#
# NOTE: this generated file is kept pure ASCII as house style, NOT because
# BaseTools rejects non-ASCII - committed .inf/.dsc files in this repo carry
# Chinese comments and build fine on the server (docs/pins/S22-lvgl.md, meta
# file encoding). The one hard rule is no UTF-8 BOM.
# The LVGL mirror itself is pristine upstream code: never fix its warnings in
# place, silence them in [BuildOptions] below.

[Defines]
  INF_VERSION                    = 0x0001001b
  BASE_NAME                      = LvglLib
  FILE_GUID                      = %s
  MODULE_TYPE                    = BASE
  VERSION_STRING                 = 1.0
  LIBRARY_CLASS                  = LvglLib

[Packages]
  MdePkg/MdePkg.dec
  EasyEfiPkg/EasyEfiPkg.dec

[Sources]
  lv_conf.h
%s

[BuildOptions]
  #
  # lv_conf.h discovery. src/lv_conf_internal.h picks the config in this order:
  #   LV_CONF_PATH -> "lv_conf.h" (LV_CONF_INCLUDE_SIMPLE) -> ../../lv_conf.h
  # LV_CONF_PATH is used deliberately. All three branches expand to a QUOTED
  # include, which the compiler resolves relative to the directory of the file
  # holding the directive -- i.e. third_party/lvgl/src/ -- and only then through
  # the -I list. LV_CONF_INCLUDE_SIMPLE would therefore require this module's own
  # directory to be on the include path, which depends on whether a given
  # BaseTools revision prepends MetaFile.Dir to IncludePathList. This build must
  # not rest on that assumption, so the path below is written relative to src/
  # itself: no -I plumbing is needed here or in any consumer. Consumers get the
  # same macro from <Library/LvglLib.h>, guarded by #ifndef.
  #
  # Do NOT define LV_LVGL_H_INCLUDE_SIMPLE: upstream font/driver sources use it
  # to switch between #include "lvgl.h" and #include "../../lvgl.h", and the
  # mirror root is deliberately not on the include path here.
  #
  # Warning suppressions: the mirror is untouched upstream code, so its warnings
  # are silenced instead of fixed. -Wno-* / -Wno-error entries below are module
  # BuildOptions, appended after tools_def flags, and are what keep a pristine
  # -Wall build green. If a new compiler release trips a fresh warning, add a
  # narrow -Wno-<name> here (with a one-line reason) instead of patching LVGL.
  # CLANGDWARF needs -Wno-unknown-warning-option because several GCC-only
  # -Wno- names above do not exist in clang.
  # Both labels are given because this project builds X64 with CLANGDWARF and
  # AARCH64 with GCC; on tool chains where CLANGDWARF is part of the GCC family
  # the two lines simply merge, which is harmless (same flags).
  # Each entry stays on ONE line: no line continuation, so the INF parses the
  # same way on every BaseTools revision.
  #
  # -include LvglTinyTtfCompat.h supplies the memcpy/floor declarations that
  # lv_tiny_ttf.c assumes come from <string.h>/<math.h>. EDK2 puts no <math.h>
  # on the include path, so without it the mirror fails to compile on every
  # tool chain (2026-12-03: X64+CLANGDWARF, AARCH64+GCC, AARCH64+CLANGDWARF).
  # Silencing the warning is wrong, not just lazy: an implicit declaration
  # compiles as returning int. The name resolves through the package [Includes]
  # path -- a workspace-relative path fails because the compiler runs from the
  # Build directory, not from WORKSPACE.
  #
  # AARCH64+GCC only: MODULE_TYPE=BASE makes build_rule append $(CC_XIPFLAGS),
  # which tools_def sets to GCC_AARCH64_CC_XIPCOMMON = "-mstrict-align
  # -mgeneral-regs-only". tiny_ttf's stb_truetype_htcw.h uses float arithmetic,
  # and GCC refuses the combination outright ("'-mgeneral-regs-only' is
  # incompatible with the use of floating-point types", hit 2026-12-08 on the
  # x86_64 Arch host cross-building AARCH64). Replacing - with only
  # -mstrict-align is the upstream pattern for a BASE library that legitimately
  # needs VFP -- UnitTestFrameworkPkg/Library/CmockaLib.inf uses exactly that
  # value, CryptoPkg OpensslLib*.inf empties it. Nothing here runs before the
  # firmware enables FP: the only consumers are UEFI_APPLICATION modules.
  # CLANGDWARF needs no such line -- its AARCH64 XIPFLAGS is already just
  # -mstrict-align.
  #
  # The operator is "==", not "=": in EDK2's BuildOptions mini-language a value
  # beginning with "=" is what marks an OVERRIDE (ModuleAutoGenHelper.py
  # _ExpandBuildOption tests Options[Key].startswith("=")), so the single "="
  # form would merely APPEND -mstrict-align after the default and leave
  # -mgeneral-regs-only in place. Verified the hard way on 2026-12-08: the "="
  # form produced "-mstrict-align -mgeneral-regs-only -mstrict-align".
  GCC:*_*_AARCH64_CC_XIPFLAGS == -mstrict-align
  #
  GCC:*_*_*_CC_FLAGS = -include LvglTinyTtfCompat.h -DLV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h -Wno-unused -Wno-unused-but-set-variable -Wno-unused-parameter -Wno-maybe-uninitialized -Wno-format -Wno-sign-compare -Wno-type-limits -Wno-stringop-overflow -Wno-error
  CLANGDWARF:*_*_*_CC_FLAGS = -include LvglTinyTtfCompat.h -DLV_CONF_PATH=../../../EasyEfiPkg/Library/LvglLib/lv_conf.h -Wno-unknown-warning-option -Wno-unused -Wno-unused-but-set-variable -Wno-unused-parameter -Wno-maybe-uninitialized -Wno-format -Wno-sign-compare -Wno-type-limits -Wno-error

  #
  # LVGL has no C++ component enabled in lv_conf.h (thorvg/rlottie off), so no
  # .cpp from src/libs/thorvg is compiled and no C++ flags are needed here.
  # If a future lv_conf.h turn-on requires them, add CXX flags in this section.
  #

# MSVC/clang synthesise calls to memcpy/memset for struct copies and fill loops
# even in freestanding EFI builds; LVGL itself never calls the libc versions
# (LV_USE_STDLIB_STRING = LV_STDLIB_BUILTIN), so those symbols must come from
# CompilerIntrinsicsLib. Every DSC that links LvglLib needs the instance mapping.
[LibraryClasses]
  CompilerIntrinsicsLib
"""


def collect_sources(src_root, prefix, excludes, extra):
    """返回排序后的 [Sources] 行（确定性：不依赖文件系统枚举顺序）。"""
    if not os.path.isdir(src_root):
        sys.exit(
            "error: %s not found - run third_party/lvgl/fetch.sh first "
            "(offline: fetch.sh --from-file <tarball>)" % src_root
        )

    found = []
    skipped = []
    for dirpath, dirnames, filenames in os.walk(src_root):
        dirnames.sort()
        for name in filenames:
            if not name.endswith(".c"):
                continue  # .h 由依赖扫描覆盖；.cpp(thorvg) 当前无启用组件
            if any(fnmatch.fnmatch(name, pat) for pat in excludes):
                skipped.append(name)
                continue
            rel = os.path.relpath(os.path.join(dirpath, name), src_root)
            found.append(prefix + rel.replace(os.sep, "/"))

    if not found:
        sys.exit("error: no .c found under %s" % src_root)

    found.sort()
    lines = ["  " + s for s in found]
    lines += ["  " + e for e in extra]
    return lines, skipped, len(found)


def render(src_root, excludes, extra):
    lines, skipped, count = collect_sources(src_root, SRC_REL_PREFIX, excludes, extra)
    body = "\n".join(lines)
    text = HEAD % (FILE_GUID, body)
    bad = sorted({c for c in text if ord(c) > 127})   # py3.6: no str.isascii()
    if bad:
        sys.exit("error: generated INF would contain non-ASCII %r - keep the "
                 "template pure ASCII" % bad)
    return text.replace("\r\n", "\n"), count, skipped


def main():
    ap = argparse.ArgumentParser(description="Generate LvglLib.inf [Sources].")
    ap.add_argument("--src", default=DEFAULT_SRC,
                    help="mirror src dir (default: %s)" % DEFAULT_SRC)
    ap.add_argument("--out", default=DEFAULT_OUT,
                    help="INF to write (default: %s)" % DEFAULT_OUT)
    ap.add_argument("--exclude", action="append", default=[], metavar="GLOB",
                    help="skip .c whose *file name* matches GLOB (repeatable)")
    ap.add_argument("--add", action="append", default=[], metavar="PATH",
                    help="extra [Sources] entry, INF-relative (repeatable, e.g. "
                         "../Fonts/lv_font_simsun_16_cjk.c)")
    ap.add_argument("--check", action="store_true",
                    help="compare with the file on disk instead of writing")
    args = ap.parse_args()

    src_root = args.src if os.path.isabs(args.src) else os.path.join(ROOT, args.src)
    out_path = args.out if os.path.isabs(args.out) else os.path.join(ROOT, args.out)
    excludes = EXCLUDE_DEFAULTS + list(args.exclude)

    text, count, skipped = render(src_root, excludes, list(args.add))

    if args.check:
        try:
            with io.open(out_path, "r", encoding="ascii", newline="") as fp:
                current = fp.read().replace("\r\n", "\n")
        except (IOError, OSError):
            sys.exit("check failed: %s missing" % out_path)
        except UnicodeDecodeError:
            sys.exit("check failed: %s is not pure ASCII" % out_path)
        if current != text:
            cl, tl = current.count("\n"), text.count("\n")
            sys.exit("check failed: %s differs from generated output "
                     "(on-disk %d lines vs generated %d lines)"
                     % (out_path, cl, tl))
        print("%s is up to date (%d mirror .c)" % (out_path, count))
        return 0

    with io.open(out_path, "w", encoding="ascii", newline="\n") as fp:
        fp.write(text)
    print("%s: %d mirror sources + lv_conf.h%s"
          % (out_path, count, (", %d excluded" % len(skipped)) if skipped else ""))
    if skipped:
        print("excluded: %s" % ", ".join(sorted(set(skipped))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
