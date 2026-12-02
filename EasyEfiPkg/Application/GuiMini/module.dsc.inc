# GuiMini module fragment (S22)
# English comments here are house style (matches LvglLib / LvglInputLib / GuiDemo),
# not a hard rule: the "BaseTools needs ASCII" claim is corrected in the "meta file
# encoding" section of docs/pins/S22-lvgl.md. The one real constraint is: no UTF-8 BOM.
#
# No [LibraryClasses] mapping is needed here. Every class GuiMini names in its INF is
# already mapped by the platform or by the fragment that owns it:
#   EasyEfiPkg.dsc                 UefiApplicationEntryPoint(23) UefiLib(20)
#                                  UefiBootServicesTableLib(21) BaseLib(16)
#                                  BaseMemoryLib(17) PrintLib(18) PcdLib(27)
#                                  EfiCompatLib(29)
#   Library/LogLib/module.dsc.inc  LogLib        (!included at DSC line 49)
#   Library/LvglLib/module.dsc.inc LvglLib + CompilerIntrinsicsLib (DSC line 64)
#   Library/LvglPortLib/module.dsc.inc  LvglPortLib  (DSC line 65)
#   Library/LvglInputLib/module.dsc.inc LvglInputLib (DSC line 66)
#
# Adding a mapping here would only duplicate the line in LvglLib's fragment, and a
# second instance of a library class in the same scope is a build error, not a no-op.
#
# Wiring the app into the platform build is ONE line in EasyEfiPkg/EasyEfiPkg.dsc
# (leader-owned; append it after the GuiDemo include at line 68):
#   !include EasyEfiPkg/Application/GuiMini/module.dsc.inc
[Components]
  EasyEfiPkg/Application/GuiMini/GuiMini.inf
