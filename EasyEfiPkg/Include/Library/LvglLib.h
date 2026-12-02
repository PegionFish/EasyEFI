/** @file
  LVGL 的统一包含入口（LvglLib 的门面头；S22）。

  为什么需要这么一个薄头
  ---------------------
  LVGL 的 `lv_conf_internal.h` 用**带引号**的 include 取配置：
    LV_CONF_PATH → "lv_conf.h"（LV_CONF_INCLUDE_SIMPLE）→ ../../lv_conf.h
  三条分支都先按"指令所在文件的目录"解析，也就是 `third_party/lvgl/src/`，
  然后才退到 -I 列表。本仓库的 lv_conf.h 在
  `EasyEfiPkg/Library/LvglLib/lv_conf.h`，既不在 src/ 里，也不能假设
  EDK2 会把模块目录放进 IncludePathList（该行为随 BaseTools 版本而变）。
  所以统一用 LV_CONF_PATH，且路径**相对 src/ 书写**：
      third_party/lvgl/src + ../../../ = 仓库根
  这样无论哪个模块、哪种工具链，都不需要额外的 -I 参数。

  LvglLib.inf 的 [BuildOptions] 里传的是同一个 -D（上游 .c 不会 include
  本头，只能靠命令行）；本头的定义带 #ifndef 守卫，两者同时存在时以
  命令行值为准，不会冲突。

  用法（消费方）
  -------------
    #include <Library/LvglLib.h>     // 必须是第一条 LVGL 相关 include
    ...
    lv_display_t *d = lv_display_get_default();

  纪律
  ----
  1. **契约头禁止 include 本头**（Contract/LvglPort.h、LvglInput.h、
     LvglFont.h、GuiView.h 都只暴露 EFI 原生类型）：不链接 LVGL 的模块
     ——纯逻辑库、宿主单测、工具代码——必须能安全 include 契约头。
     只有真的要用 LVGL 原生 API 的实现文件才 include 本头。
  2. 本头必须在任何 lvgl 头之前 include（含在 `<src/...>` 直接引用之前），
     否则 LV_CONF_PATH 还没定义，配置就会退回 `#error` 或上游默认值——
     后者尤其危险：默认 LV_COLOR_DEPTH=16、LV_USE_STDLIB_MALLOC=BUILTIN，
     与 GOP Blt 和我们的内存钩子都不匹配，而编译照样"成功"。
  3. 不要定义 LV_LVGL_H_INCLUDE_SIMPLE：上游字体/驱动源用它切换
     "lvgl.h" 与 "../../lvgl.h" 两种写法，镜像根刻意不在 -I 列表上。
**/

#ifndef EASYEFI_LVGL_LIB_H
#define EASYEFI_LVGL_LIB_H

//
// EFI 基础类型先行：LVGL 的头按 <stdint.h>/<stdbool.h> 取类型，
// MdePkg 提供这两个 freestanding 兼容头，但 Uefi.h 还会带上
// ASSERT/RETURN_STATUS 等本项目惯用的宏，顺序在前可避免任何
// "宏未定义就被展开" 的边角情况。
//
#include <Uefi.h>

#ifndef LV_CONF_PATH
#define LV_CONF_PATH  ../../../EasyEfiPkg/Library/LvglLib/lv_conf.h
#endif

//
// 相对本文件（EasyEfiPkg/Include/Library/）回溯三级即仓库根，
// 再进镜像根目录的 lvgl.h —— 它内部一律用 "src/xxx.h" 引用，
// 因此镜像根必须与 src/ 同级（fetch.sh 已保证，见 third_party/lvgl/.gitignore）。
//
#include "../../../third_party/lvgl/lvgl.h"

#endif /* EASYEFI_LVGL_LIB_H */
