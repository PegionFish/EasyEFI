# LvglInputLib module fragment (S22)
# Encoding: UTF-8 without BOM. The only hard constraint is the missing BOM; the old
# "ASCII only, BaseTools parses meta files with the host locale" note was verified false
# for this repo (see docs/pins/S22-lvgl.md, "元文件编码"). This fragment is left in English
# as authored -- that is a style choice, not a toolchain requirement; the same directory is
# mostly Chinese already (LvglInputLib.inf 10 lines, InputKeyboard.c 277, README.md 86).
[LibraryClasses]
  LvglInputLib|EasyEfiPkg/Library/LvglInputLib/LvglInputLib.inf
