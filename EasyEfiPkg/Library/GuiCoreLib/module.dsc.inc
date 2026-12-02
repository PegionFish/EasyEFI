# GuiCoreLib 模块碎片（S22；leader 聚合进 EasyEfiPkg.dsc，流负责人只改本文件）
# 纯逻辑视图模型：不依赖 LVGL，故排在 LvglLib 之前合入也不影响 TUI 路径。
[LibraryClasses]
  GuiCoreLib|EasyEfiPkg/Library/GuiCoreLib/GuiCoreLib.inf

[Components]
  EasyEfiPkg/Library/GuiCoreLib/GuiCoreLib.inf
