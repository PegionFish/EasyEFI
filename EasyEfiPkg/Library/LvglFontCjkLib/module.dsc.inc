# LvglFontCjkLib module fragment (S22)
# ASCII only: BaseTools parses meta files with the host locale.
# Lead wires this from EasyEfiPkg.dsc (that file is leader-owned):
#   !include EasyEfiPkg/Library/LvglFontCjkLib/module.dsc.inc
# 前提：同一模块类型下 LvglLib / LvglPortLib / EfiCompatLib / LogLib 均可解析
# （前三个分别由各自目录的 module.dsc.inc 提供，LogLib 是包内实现）。
[LibraryClasses]
  LvglFontCjkLib|EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf

# 无需 [Components]：本库只被上面的 LibraryClasses 映射按需拉入构建。
# 若要单独验证它能编译，在 [Components] 里加一行即可（不产生 .efi）：
# [Components]
#   EasyEfiPkg/Library/LvglFontCjkLib/LvglFontCjkLib.inf
