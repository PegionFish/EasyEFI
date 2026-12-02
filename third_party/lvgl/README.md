# third_party/lvgl — LVGL 上游源码镜像（fetch 拉取，不入库）

EasyEFI 的 GUI 底座。这里**不放**任何上游文件（`.gitignore` 已排除 `src/` 与镜像根的
`lvgl.h / lv_version.h / lv_conf_template.h / LICENCE.txt`），源码由 `fetch.sh` 按锁定 tag
拉取并做 tarball SHA256 校验后解包：

```bash
bash third_party/lvgl/fetch.sh                       # 有外网（Windows 侧建议加 --proxy）
bash third_party/lvgl/fetch.sh --from-file ~/lvgl-9.2.2.tar.gz   # 无外网：用本地副本安装
bash third_party/lvgl/fetch.sh --force               # 强制重拉（幂等重建）
```

拉取完成后 `third_party/lvgl/src/.pin` 记录 repo/tag/tag_object/commit/tarball_sha256/
src_c_files/fetched_utc。**上游源码保持 PRISTINE（零补丁）**：任何需要改动 LVGL 的想法
都应改为 `lv_conf.h` 配置项、包装头或 `EasyEfiPkg/Library/LvglPortLib/` 的钩子实现；
确实绕不过去时走 leader 评审并在 `docs/pins/S22-lvgl.md` 记录补丁清单。

## 锁定版本

| 项 | 值 |
|---|---|
| tag | `v9.2.2`（annotated） |
| tag 对象 | `c98ab243621a2a948674da5339c15da88832f928` |
| commit | `7f07a129e8d77f4984fff8e623fd5be18ff42e74` |
| tarball SHA256 | `8a5e30223fd5b08cdeccb060f45b37a29868d6b1fdfc5bdbdf0dd89aaefb5a0e` |
| `src/**/*.c` | 311 个（fetch 后自检数量） |
| 许可 | MIT（`src/LICENCE.txt` 随包保留） |

完整取证与复现命令见 `docs/pins/S22-lvgl.md`；EDK2 侧接线见
`EasyEfiPkg/Library/LvglLib/LvglLib.inf` 头注释与 `EasyEfiPkg/Include/Library/LvglLib.h`。

## 为什么是 9.2.2 而不是最新的 9.6.0

1. **公共头树被重构。** 实测 v9.6.0 的仓库根目录新增了 `include/`（`include/lvgl/{core,display,
   draw,font,fs,indev,misc,...}`）与 `configs/`，v9.2.2 的 `src/**/*.h` 公共头布局不复存在。
   我们的移植层依赖的是 v9.2.x 的相对 include 语义：上游源文件用 `#include "../../lvgl.h"` /
   `#include "lv_conf_internal.h"` 这种**相对自身文件位置**的写法，包装头
   `Include/Library/LvglLib.h` 与 `lv_conf.h` 的定位（`LV_CONF_PATH` 相对 `src/` 回跳）也都是
   按这个布局算出来的。换到 9.6.0 这些路径全部要重算，`lv_conf_internal.h` 的查找逻辑同样变了。
2. **移植层已核实的 API 事实基于 9.2.2。** 自定义内存钩子是
   `lv_mem_init/lv_mem_deinit/lv_mem_add_pool/lv_mem_remove_pool/lv_malloc_core/lv_realloc_core/
   lv_free_core/lv_mem_monitor_core/lv_mem_test_core`（`src/stdlib/lv_mem.h`）；v9.2.2 **不存在**
   `lv_memcpy_core/lv_memset_core` 这类符号（string 侧 CUSTOM 要求实现 `lv_memcpy/lv_memset/...`）。
   换版本必须重新逐个核对，不能只改 tag。
3. **有可对照的 MIT 先例。** 设计笔记来源 MikeWuPing/UEFI_LVGL（LvglPkg）同样锁 v9.2.2，
   X64/AARCH64 + GOP + 自定义分配器的组合已被真机验证，移植风险最低。
4. **收益不匹配。** 9.3→9.6 的新增（矢量渲染改进、FS/Image 重构）对"高分屏可读中文 + 鼠标"
   这个目标没有直接价值，反而会把 S22 的改动面从"接线"扩大成"重写"。

结论：S22 锁 9.2.2；升级到 9.6.x 另立阶段，前置条件是（a）重新扫描并改写 `[Sources]` 与包装头
include 路径，（b）逐个核对 `src/stdlib/lv_mem.h` 钩子集与 tick/string API，（c）双架构真机复测。

## 重新 pin 的步骤（命令级）

```bash
# 0) Windows 侧（走本机 socks5 代理）取新 tag 的真值
TAG=v9.3.0
curl -s --socks5-hostname 127.0.0.1:10808 "https://api.github.com/repos/lvgl/lvgl/git/ref/tags/$TAG"
curl -s --socks5-hostname 127.0.0.1:10808 "https://api.github.com/repos/lvgl/lvgl/git/tags/<tag_object_sha>"
#   ↑ 从返回 JSON 里读 object.sha 作为权威 commit

# 1) 下载 tarball 并记录哈希（本机 CertUtil 或 sha256sum 皆可）
curl -L --socks5-hostname 127.0.0.1:10808 -o "lvgl-$TAG.tar.gz" \
     "https://codeload.github.com/lvgl/lvgl/tar.gz/refs/tags/$TAG"
certutil -hashfile "lvgl-$TAG.tar.gz" SHA256      # 或 sha256sum lvgl-$TAG.tar.gz

# 2) 改 third_party/lvgl/fetch.sh 的 5 个常量：
#    PIN_TAG / PIN_COMMIT / PIN_TAG_OBJ / TARBALL_SHA256 / SRC_C_COUNT
#    （SRC_C_COUNT 用新树实测：find src -name '*.c' -path '*/src/*' | wc -l）

# 3) 重装源码 + 重新生成 INF（生成物只由脚本重写，勿手改）
bash third_party/lvgl/fetch.sh --force
python3 scripts/gen-lvgl-sources.py            # 写 EasyEfiPkg/Library/LvglLib/LvglLib.inf
python3 scripts/gen-lvgl-sources.py --check    # 期望：与入库 INF 字节一致

# 4) 重新逐个核对 lv_conf.h 里的宏名是否仍存在于新树
#    （grep 方法见 EasyEfiPkg/Library/LvglLib/lv_conf.h 头注释）

# 5) 服务器验证（见 docs/pins/S22-lvgl.md 的复现命令），双架构 RELEASE 各一次
```

任何一步对不上（数量、符号、宏名）都必须先解决差异，再提交新的 pin 记录；
不要靠"多半还能编过"直接改 tag。
