## EasyEfiPkg 平台聚合器（leader 独占；模块经 !include 碎片接入，避免共享文件竞争）
[Defines]
  PLATFORM_NAME           = EasyEfiPkg
  PLATFORM_GUID           = E88CEE77-842D-4B27-A4BC-2083B97D64D6
  PLATFORM_VERSION        = 0.1
  DSC_SPECIFICATION       = 0x0001001b
  OUTPUT_DIRECTORY        = Build/EasyEfiPkg
  SUPPORTED_ARCHITECTURES = X64|AARCH64
  BUILD_TARGETS           = RELEASE|DEBUG
  SKUID_IDENTIFIER        = DEFAULT

# 标准基础库解析 + AARCH64 CompilerIntrinsicsLib NULL 链接（memcpy/memset）
!include MdePkg/MdeLibs.dsc.inc

[LibraryClasses]
  BaseLib|MdePkg/Library/BaseLib/BaseLib.inf
  BaseMemoryLib|MdePkg/Library/BaseMemoryLib/BaseMemoryLib.inf
  PrintLib|MdePkg/Library/BasePrintLib/BasePrintLib.inf
  MemoryAllocationLib|MdePkg/Library/UefiMemoryAllocationLib/UefiMemoryAllocationLib.inf
  UefiLib|MdePkg/Library/UefiLib/UefiLib.inf
  UefiBootServicesTableLib|MdePkg/Library/UefiBootServicesTableLib/UefiBootServicesTableLib.inf
  UefiRuntimeServicesTableLib|MdePkg/Library/UefiRuntimeServicesTableLib/UefiRuntimeServicesTableLib.inf
  UefiApplicationEntryPoint|MdePkg/Library/UefiApplicationEntryPoint/UefiApplicationEntryPoint.inf
  DevicePathLib|MdePkg/Library/UefiDevicePathLib/UefiDevicePathLib.inf
  DebugLib|MdePkg/Library/UefiDebugLibConOut/UefiDebugLibConOut.inf
  DebugPrintErrorLevelLib|MdePkg/Library/BaseDebugPrintErrorLevelLib/BaseDebugPrintErrorLevelLib.inf
  PcdLib|MdePkg/Library/BasePcdLibNull/BasePcdLibNull.inf
  SortLib|MdeModulePkg/Library/BaseSortLib/BaseSortLib.inf
  EfiCompatLib|EasyEfiPkg/Library/EfiCompatLib/EfiCompatLib.inf
  # JsonLib 依赖（edk2-stable202608 实测路径；S03 EDK2 适配器用）
  JsonLib|RedfishPkg/Library/JsonLib/JsonLib.inf
  Ucs2Utf8Lib|RedfishPkg/Library/BaseUcs2Utf8Lib/BaseUcs2Utf8Lib.inf
  RedfishCrtLib|RedfishPkg/PrivateLibrary/RedfishCrtLib/RedfishCrtLib.inf

[BuildOptions]
  GCC:*_*_*_CC_FLAGS = -DUEFI_BUILD

# ---- 模块碎片（各流独占自己的 module.dsc.inc）----
!include EasyEfiPkg/Library/Utf8Lib/module.dsc.inc
!include EasyEfiPkg/Library/EditorModelLib/module.dsc.inc
!include EasyEfiPkg/Library/ConfigCoreLib/module.dsc.inc
!include EasyEfiPkg/Library/ExecPathLib/module.dsc.inc
!include EasyEfiPkg/Library/VolumeModelLib/module.dsc.inc
!include EasyEfiPkg/Library/TuiScreenLib/module.dsc.inc
!include EasyEfiPkg/Library/TuiInputLib/module.dsc.inc
!include EasyEfiPkg/Library/TuiWidgetLib/module.dsc.inc
!include EasyEfiPkg/Library/ExecVolumeLib/module.dsc.inc
!include EasyEfiPkg/Library/ExecImageLib/module.dsc.inc
!include EasyEfiPkg/Library/LogLib/module.dsc.inc
!include EasyEfiPkg/Application/Launcher/module.dsc.inc
!include EasyEfiPkg/Application/FileManager/module.dsc.inc
!include EasyEfiPkg/Application/Editor/module.dsc.inc
!include boot/ShellRunner/module.dsc.inc

# ---- S22 图形 GUI 栈（顺序即依赖方向：纯逻辑层在前，LVGL 相关在后）----
# GuiCoreLib 不依赖 LVGL（只吃 Contract/GuiView.h），先合入保证 TUI 路径
# 不受 LVGL 接线影响；回滚杠杆：注释掉下面 6 行即回到纯 TUI 平台构建。
# 注意 LvglLib 的 [Components] 会让完整平台构建编 311 个上游 .c；
# build-one.sh 走 -m 单模块，日常验证不受影响。
# GuiDemo 只"能被编出来"：进不进 integrated 镜像由 scripts/integrate.sh +
# boot/startup.nsh 决定，那两处本轮按用户裁决保持未改（GUI 默认入口待 Demo
# 效果评审后再定），所以完整构建产出的 GuiDemo.efi 不会自动出现在镜像里。
!include EasyEfiPkg/Library/GuiCoreLib/module.dsc.inc
!include EasyEfiPkg/Library/LvglLib/module.dsc.inc
!include EasyEfiPkg/Library/LvglPortLib/module.dsc.inc
!include EasyEfiPkg/Library/LvglInputLib/module.dsc.inc
!include EasyEfiPkg/Library/LvglFontCjkLib/module.dsc.inc
!include EasyEfiPkg/Application/GuiDemo/module.dsc.inc
# GuiMini 同 GuiDemo：只保证"能被编出来"，进不进镜像仍由 integrate.sh + startup.nsh 决定。
# 缺这一行时它永不进平台构建，也就从未被任何真实工具链编译过（2026-12-08 x86_64 构建机发现）。
!include EasyEfiPkg/Application/GuiMini/module.dsc.inc
