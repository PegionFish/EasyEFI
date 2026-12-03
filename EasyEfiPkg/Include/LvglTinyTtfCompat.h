/** @file
  Force-included by LvglLib so that LVGL's tiny_ttf wrapper compiles in an
  EDK2 tree. Added through [BuildOptions] -include, never by patching the
  upstream mirror (third_party/lvgl/src is pristine, SHA256-verified by
  third_party/lvgl/fetch.sh).

  src/libs/tiny_ttf/lv_tiny_ttf.c calls memcpy (:186) and floor (:244, :280,
  :469, :473) while including only ../../lvgl.h. Hosted builds get away with it
  through transitive glibc includes; EDK2 does not have <math.h> on the include
  path at all, so both become "call to undeclared function" on every tool chain.
  Silencing the warning is not an option: an implicit declaration compiles as
  returning int, which is wrong for both functions.

  floor/ceil go through __builtin_ so the compiler decides between an
  instruction and a call, and no libm dependency is introduced.
**/

#ifndef LVGL_TINYTTF_COMPAT_H
#define LVGL_TINYTTF_COMPAT_H

#include <string.h>

#define floor(x)  __builtin_floor(x)
#define ceil(x)   __builtin_ceil(x)

#endif /* LVGL_TINYTTF_COMPAT_H */
