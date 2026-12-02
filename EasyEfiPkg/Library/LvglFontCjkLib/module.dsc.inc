# LvglFontCjkLib module fragment (S22)
# 编码：UTF-8 **无 BOM**（本文件带中文注释，与包内其它已入库元文件一致；服务器
# Fedora 实建通过的先例见 docs/pins/S22-lvgl.md "元文件编码" 一节）。
# 硬约束只有"不得带 BOM"——BaseTools 读带 BOM 的 .dsc/.inf 会解析失败。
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
