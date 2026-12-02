/** @file
  LVGL 自定义 stdlib 内存钩子：lv_mem_*_core() 函数族基于 UEFI
  AllocatePool/FreePool 实现。

  为什么必须自定义（先例项目结论）：UEFI 内存池没有 realloc 语义
  （AllocatePool/FreePool 只有分配与释放，FreePool 甚至不需要尺寸），
  而 LVGL 的内置分配器（LV_STDLIB_BUILTIN 的 tlsf）要求预留一整块静态
  池，固件环境里不如直接挂系统池。因此 lv_conf.h（LvglLib 组维护）将
  LV_USE_STDLIB_MALLOC 设为 LV_STDLIB_CUSTOM，LVGL 转而要求适配层提供
  完整符号集（对照 lvgl/src/stdlib/clib/lv_mem_core_clib.c 的 CLIB 变体）：
    lv_malloc_core / lv_realloc_core / lv_free_core
    lv_mem_monitor_core / lv_mem_test_core
    lv_mem_init / lv_mem_deinit / lv_mem_add_pool / lv_mem_remove_pool

  realloc 的模拟：每块前多开 8 字节块头（UINT32 magic + UINT32 用户请求
  字节数），realloc = 分配新块 → 按 min(old, new) 拷贝 → 释放旧块。块头的
  作用有两个：
    - realloc 必须知道旧块有多大，否则收缩时无法决定拷贝长度；
    - free 前校验 magic，能挡住"把非本堆指针递进来"（一旦 FreePool 一个
      非池首地址，坏的是 DXE core 的池元数据，崩溃点会漂到离根因极远的
      下一次分配——这是移植层最不该省的一道闸）。

  LVGL 侧的尺寸/NULL 约定（对照 stdlib/lv_mem.c，本实现严格据此设计）：
    - lv_malloc(0) **不会**调到 lv_malloc_core：LVGL 直接返回 &zero_mem
      （一个全局哨兵对象），所以 core 收到的 size 恒 >= 1；本实现仍显式
      处理 size==0（见下），因为自检和未来的直接调用者会走这条路。
    - lv_realloc(p, 0) 也不会到 core：LVGL 先 lv_free(p) 再返回 &zero_mem。
    - lv_free(&zero_mem) 与 lv_free(NULL) 都在 LVGL 层被拦下，不会进
      lv_free_core。
    - **反向约定同样重要**：core 返回 NULL 时 LVGL 才认为分配失败；
      lv_realloc_core 失败必须返回 NULL 且**绝不释放原块**（否则 LVGL
      继续用已释放的指针）。本实现任何失败分支都遵守这条。
    - core 不得把 0 字节请求返回成"某个可 free 的指针"之外的东西：
      返回 &zero_mem 之类的全局地址会让上层把它当堆指针再 free，
      因此 size==0 时分配 LV_POOL_HDR_SIZE + 1 字节，返回真实的可释放指针。

  自检纪律：LvglPortInit() 在 lv_init() 之后立即跑 lv_mem_test()
  （先查 LVGL 自己的 zero_mem 哨兵是否被写坏，再调本文件的
  lv_mem_test_core 覆盖 NULL-realloc / 扩容 / 收缩 / 0 字节 / 外来指针
  五条路径并回读校验）。失败按**致命**错误中止初始化并回滚，理由是：
  钩子有缺陷时后续每一次 lv_malloc 都可能在错误的地址上写数据，
  表现是"用着用着花屏/随机死机"，比"根本没有 GUI"难查一个数量级；
  而 Init 阶段退回 TUI 是安全且用户可理解的降级。
  （lv_mem_test() 的 zero_mem 哨兵检查不会误报：lv_init 里
  lv_global_init 先把 memory_zero 置为 ZERO_MEM_SENTINEL，
  本移植的钩子从不写这块全局区。）
**/

#include <Library/LvglLib.h>

#include "Contract/LogOps.h"

#include <Uefi.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>

/// 块头尺寸：magic + 用户请求字节数，共 8 字节（AllocatePool 本身 8 字节
/// 对齐，头再占 8 字节 ⇒ 用户区仍然 8 字节对齐，LVGL 的结构体要求满足）。
#define LV_POOL_HDR_SIZE  8

/// 块头魔数 'L','V','G','B'（LvglGraphicsBlock）：小端写入后字节流为
/// "LVGB"，转储里肉眼可辨，便于实机取证。
#define LV_POOL_MAGIC  0x4C564742U

/// 块头（就地映射在 Raw 首地址，不定义结构体指针以免别名歧义）。
typedef struct {
  UINT32  Magic;
  UINT32  Size;
} LV_POOL_HEADER;

/// 本堆的存活统计（单线程 DXE 环境，无需加锁；TPL 提升期间也不会重入
/// 本模块——LVGL 只在 TPL_APPLICATION 被驱动）。
STATIC UINT64   mHeapLiveBytes;    ///< 当前存活的用户请求字节数（含块头）
STATIC UINT64   mHeapLiveBlocks;   ///< 当前存活块数
STATIC UINT64   mHeapPeakBytes;    ///< 历史峰值（诊断 OOM 用）
STATIC UINT32   mHeapRejectLog;    ///< 外来指针告警节流计数（最多几条）

/// 分配失败日志节流：一次 GUI 会话最多记 3 条，避免在低内存时
/// 每条失败都写 NTFS（LOG 逐条 Flush，会放大卡顿）。
#define LV_HEAP_LOG_BUDGET  3

STATIC UINT32 mHeapAllocFailLog;

/**
  从用户指针安全取回块头；magic 不符时返回 FALSE（不猜测、不释放）。
**/
STATIC
BOOLEAN
LvHeapTake (
  CONST VOID    *User,
  LV_POOL_HEADER  **Hdr
  )
{
  LV_POOL_HEADER  *H;

  if (User == NULL) {
    return FALSE;
  }

  H = (LV_POOL_HEADER *)((UINT8 *)User - LV_POOL_HDR_SIZE);
  if (H->Magic != LV_POOL_MAGIC) {
    return FALSE;
  }

  *Hdr = H;
  return TRUE;
}

/**
  外来指针（magic 不符）统一处理：记有限条日志后**拒绝操作**。
  拒绝的后果最坏是一次内存泄漏；放行的后果是 FreePool 踩池元数据。
  两害相权取泄漏，并且把证据留在日志里（现场只有这一次机会）。
**/
STATIC
VOID
LvHeapReject (
  CONST CHAR8  *Op,
  CONST VOID   *Ptr
  )
{
  if (mHeapRejectLog < LV_HEAP_LOG_BUDGET) {
    mHeapRejectLog++;
    /* Op 是 CHAR8*：EDK2 PrintLib 里 %s 吃 CHAR16，窄串必须用 %a，
       否则会把 "realloc"/"free" 的头两个 UINT16 当宽字符打出来。 */
    LOG ("LVGLM", "%a got foreign ptr %p, refused (leak beats pool corruption)", Op, Ptr);
    DEBUG ((DEBUG_ERROR,
            "[LvglPort] lv_mem hook %a received non-heap pointer %p - operation "
            "refused, block leaked\n", Op, Ptr));
  }
}

/**
  初始化内存分配器。UEFI 内存池由固件 DXE core 维护，无需初始化，空操作。
**/
void
lv_mem_init (
  void
  )
{
  return;
}

/**
  反初始化内存分配器。无需操作（应用退出后固件统一回收；lv_deinit 前
  LVGL 已自行释放全部内部块）。
**/
void
lv_mem_deinit (
  void
  )
{
  return;
}

/**
  追加内存池。UEFI 池全局唯一且不可追加，恒返回 NULL（不支持）。
  LVGL 对 add_pool 失败有容错（仅 lv_mem_pool 机制不可用）。
**/
lv_mem_pool_t
lv_mem_add_pool (
  void    *mem,
  size_t  bytes
  )
{
  LV_UNUSED (mem);
  LV_UNUSED (bytes);
  return NULL;
}

/**
  移除内存池。不支持，空操作（与 lv_mem_add_pool 配对）。
**/
void
lv_mem_remove_pool (
  lv_mem_pool_t  pool
  )
{
  LV_UNUSED (pool);
  return;
}

/**
  分配 size 字节。块头（magic + 请求尺寸）多占 LV_POOL_HDR_SIZE 字节。
  size==0：LVGL 层不会调到这里（lv_malloc(0) 直接返回 &zero_mem），但
  自检/直接调用者会——这里返回一个**可安全 free 的 1 字节块**而不是 NULL，
  因为返回 NULL 会让调用者误判"分配失败"，而返回全局哨兵地址会让它把
  哨兵当堆指针再 free（双重灾难）。
  @param size  请求字节数
  @return 用户区指针；失败返回 NULL
**/
void *
lv_malloc_core (
  size_t  size
  )
{
  LV_POOL_HEADER  *Hdr;
  UINT64          Usable;
  UINT64          Total;

  // 块头用 UINT32 记尺寸，超 4GiB 的单块请求本移植不支持（LVGL 最大请求
  // 是字体/图像缓存，远小于此）。同时防 size + 块头在 size_t 上回绕。
  if (size > (size_t)(MAX_UINT32 - LV_POOL_HDR_SIZE)) {
    if (mHeapAllocFailLog < LV_HEAP_LOG_BUDGET) {
      mHeapAllocFailLog++;
      LOG ("LVGLM", "malloc %lu B rejected: over 4G single-block limit", (UINT64)size);
    }

    return NULL;
  }

  //
  // 块头的 Size 记**实际可交付**字节数（0 请求交付 1 字节）：free 与
  // realloc 的容量算术全部以它为准，分配量 = Size + HDR 恒成立，
  // 不会出现"记账与 FreePool 尺寸不符"的漂移。
  //
  Usable = (size == 0) ? 1 : (UINT64)size;
  Total  = Usable + LV_POOL_HDR_SIZE;
  Hdr    = AllocatePool ((UINTN)Total);
  if (Hdr == NULL) {
    if (mHeapAllocFailLog < LV_HEAP_LOG_BUDGET) {
      mHeapAllocFailLog++;
      LOG ("LVGLM", "malloc %lu B failed, live=%lu B blocks=%lu peak=%lu B",
           (UINT64)size, mHeapLiveBytes, mHeapLiveBlocks, mHeapPeakBytes);
    }

    return NULL;
  }

  Hdr->Magic = LV_POOL_MAGIC;
  Hdr->Size  = (UINT32)Usable;

  mHeapLiveBytes += Total;
  mHeapLiveBlocks++;
  if (mHeapLiveBytes > mHeapPeakBytes) {
    mHeapPeakBytes = mHeapLiveBytes;
  }

  return (void *)(Hdr + 1);
}

/**
  释放 lv_malloc_core/lv_realloc_core 返回的指针。
  NULL 容忍（与 free() 语义一致）；magic 不符一律拒绝（见 LvHeapReject）。
**/
void
lv_free_core (
  void  *p
  )
{
  LV_POOL_HEADER  *Hdr;

  if (p == NULL) {
    return;
  }

  if (!LvHeapTake (p, &Hdr)) {
    LvHeapReject ("free", p);
    return;
  }

  mHeapLiveBytes -= ((UINT64)Hdr->Size + LV_POOL_HDR_SIZE);
  mHeapLiveBlocks--;

  // 先清 magic 再 FreePool：use-after-free 的下一次 free 会被 magic 校验
  // 挡掉（池元数据被复用后首 8 字节通常已不是我们的值，但清空更确定）。
  Hdr->Magic = 0;
  Hdr->Size  = 0;
  FreePool (Hdr);
}

/**
  重新分配为 new_size 字节，旧内容按 min(old, new) 保留。
  EDK2 无 ReallocatePool 语义，这里"分配-拷贝-释放"；分配失败时
  原块保持有效（与 C realloc 契约一致，也是 LVGL 判定失败的依据）。
  收缩跨块语义：AllocatePool/FreePool 没有"原地缩小"，所以收缩同样是
  分配新块+拷贝，只是新块更小——**旧块一定会被释放**，否则每次收缩都漏
  一整块（LVGL 的 lv_array/lv_ll 会反复收缩）。
  @param p         原指针（NULL 时等价 malloc）
  @param new_size  新尺寸（0 时等价 free 并返回 1 字节可释放块，
                   与 lv_malloc_core(0) 的约定一致；LVGL 层不会出现此调用）
  @return 新指针；失败返回 NULL 且原块不动
**/
void *
lv_realloc_core (
  void    *p,
  size_t  new_size
  )
{
  LV_POOL_HEADER  *Old;
  LV_POOL_HEADER  *New;
  void            *Alt;
  UINT64          Total;
  UINTN           CopyBytes;

  if (p == NULL) {
    return lv_malloc_core (new_size);
  }

  if (!LvHeapTake (p, &Old)) {
    // 外来指针：不猜尺寸、不释放、返回 NULL（LVGL 视同分配失败，
    // 原指针内容保持不变，不会二次损坏）。
    LvHeapReject ("realloc", p);
    return NULL;
  }

  if (new_size == 0) {
    // 语义上等价 free；返回 1 字节可释放块而不是 NULL，避免调用者把
    // "缩到 0" 读成失败后继续写原块（原块已释放）。
    //
    // 顺序必须是"先分配、后释放"：反过来的话 lv_malloc_core (1) 一旦失败，
    // 原块已经没了，调用者拿到的 NULL 会被读成"失败、原块仍可用"，
    // 于是继续读写一块已归还给池的内存——这是比 OOM 严重得多的悬垂。
    // LvHeapTake 只读校验，不改动计数，所以换序安全。
    Alt = lv_malloc_core (1);
    if (Alt == NULL) {
      return NULL;
    }

    lv_free_core (p);
    return Alt;
  }

  if (new_size > (size_t)(MAX_UINT32 - LV_POOL_HDR_SIZE)) {
    if (mHeapAllocFailLog < LV_HEAP_LOG_BUDGET) {
      mHeapAllocFailLog++;
      LOG ("LVGLM", "realloc %lu B rejected: over 4G single-block limit", (UINT64)new_size);
    }

    return NULL;
  }

  Total = (UINT64)new_size + LV_POOL_HDR_SIZE;   // new_size >= 1，恒 > 块头
  New   = AllocatePool ((UINTN)Total);
  if (New == NULL) {
    if (mHeapAllocFailLog < LV_HEAP_LOG_BUDGET) {
      mHeapAllocFailLog++;
      LOG ("LVGLM", "realloc %lu -> %lu B failed, live=%lu B blocks=%lu peak=%lu B",
           (UINT64)Old->Size, (UINT64)new_size, mHeapLiveBytes,
           mHeapLiveBlocks, mHeapPeakBytes);
    }

    return NULL;
  }

  CopyBytes = ((UINT64)Old->Size < (UINT64)new_size)
                ? (UINTN)Old->Size
                : (UINTN)new_size;

  New->Magic = LV_POOL_MAGIC;
  New->Size  = (UINT32)new_size;
  if (CopyBytes != 0) {
    CopyMem (New + 1, Old + 1, CopyBytes);
  }

  // 统计：先加新块再减旧块，峰值口径按"分配过程中同时存在两块"算，
  // 与真实占用一致（realloc 的瞬时峰值本就是 old+new）。
  mHeapLiveBytes += Total;
  mHeapLiveBlocks++;
  if (mHeapLiveBytes > mHeapPeakBytes) {
    mHeapPeakBytes = mHeapLiveBytes;
  }

  mHeapLiveBytes -= ((UINT64)Old->Size + LV_POOL_HDR_SIZE);
  mHeapLiveBlocks--;
  Old->Magic = 0;
  Old->Size  = 0;
  FreePool (Old);

  return (void *)(New + 1);
}

/**
  汇总堆状态。字段语义按"本堆（LVGL 侧）"口径填，UEFI 池的整体空闲量
  不归本模块统计，留 lv_mem_monitor() 预置的 0：
    used_cnt  = 当前存活块数
    max_used  = 历史峰值字节数（含块头）
    total_size = 同上峰值口径（LVGL 内置分配器里是"池总量"，本移植没有
                 固定池，用峰值最接近"这块堆一共吃掉多少"）
    free_* / used_pct / frag_pct = 无从统计，保持 0
  比 CLIB 变体的全零更有诊断价值：DIRECT 后备缓冲降级 PARTIAL 时，
  lv_mem_monitor 能回答"当时 LVGL 自己占了多少"。
**/
void
lv_mem_monitor_core (
  lv_mem_monitor_t  *mon_p
  )
{
  if (mon_p == NULL) {
    return;
  }

  mon_p->used_cnt = mHeapLiveBlocks;
  mon_p->max_used = mHeapPeakBytes;
  mon_p->total_size = mHeapPeakBytes;
  return;
}

/**
  分配器自检（lv_mem_test 的底层实现），覆盖五条关键路径：
    1. lv_realloc_core(NULL, n) 等价 malloc 的路径；
    2. 扩容 realloc（64 -> 128）后前 64 字节内容必须原样保留；
    3. 收缩 realloc（128 -> 32）后前 32 字节内容必须原样保留；
    4. 最小块（1 字节）与 0 字节请求：必须返回**非 NULL 且可 free** 的指针
       （LVGL 层把 size==0 截了走 &zero_mem，本钩子仍要保证直接被调时
       行为确定，见文件头的尺寸/NULL 约定）；
    5. 外来指针与块头损坏：free/realloc 必须**拒绝**（返回 NULL / 不释放），
       并且用 used_cnt 证明拒绝真的发生了。这一条是本移植最想要的证据：
       放行 = FreePool 拿到非池首地址 = 破坏 DXE 池元数据，崩溃点会漂到
       离根因极远的下一次分配；拒绝 = 至多泄漏一块。
  LvglPortInit() 每次初始化都执行；失败即致命错误（分配器不可信，
  后续一切 LVGL 分配都可能写到错误地址，退回 TUI 是唯一安全动作）。
  注意：本函数跑在 lv_init() 之后、任何 UI 对象创建之前，used_cnt
  基线包含 LVGL 自身的定时器/display 块，所以断言一律用"相对变化"，
  不用绝对值。
  @return LV_RESULT_OK 分配器工作正常；否则 LV_RESULT_INVALID
**/
lv_result_t
lv_mem_test_core (
  void
  )
{
  void             *p;
  void             *q;
  UINTN            Index;
  lv_mem_monitor_t Mon;
  UINTN            UsedBefore;
  UINTN            UsedAfter;
  UINTN            FakeBlock[4];

  //
  // 路径 1：NULL-realloc 等价 malloc——分配 64 字节并填充特征值 0xA5。
  //
  p = lv_realloc_core (NULL, 64);
  if (p == NULL) {
    LOG ("LVGLM", "selftest: realloc(NULL,64) failed");
    return LV_RESULT_INVALID;
  }

  SetMem (p, 64, 0xA5);

  //
  // 路径 2：扩容到 128——旧内容（前 64 字节）必须完整保留。
  //
  q = lv_realloc_core (p, 128);
  if (q == NULL) {
    lv_free_core (p);
    LOG ("LVGLM", "selftest: grow realloc 64->128 failed");
    return LV_RESULT_INVALID;
  }

  for (Index = 0; Index < 64; Index++) {
    if (((UINT8 *)q)[Index] != 0xA5) {
      lv_free_core (q);
      LOG ("LVGLM", "selftest: grow lost data at %d", (INT32)Index);
      return LV_RESULT_INVALID;
    }
  }

  //
  // 路径 3：收缩到 32——前 32 字节必须完整保留（跨 AllocatePool 搬家，
  // 收缩同样必须释放旧块，否则每次收缩漏一块）。
  //
  p = lv_realloc_core (q, 32);
  if (p == NULL) {
    lv_free_core (q);
    LOG ("LVGLM", "selftest: shrink realloc 128->32 failed");
    return LV_RESULT_INVALID;
  }

  for (Index = 0; Index < 32; Index++) {
    if (((UINT8 *)p)[Index] != 0xA5) {
      lv_free_core (p);
      LOG ("LVGLM", "selftest: shrink lost data at %d", (INT32)Index);
      return LV_RESULT_INVALID;
    }
  }

  //
  // 路径 4：最小块与 0 字节请求（必须可 free，且 free 后 used_cnt 归位）。
  //
  lv_mem_monitor (&Mon);
  UsedBefore = Mon.used_cnt;

  q = lv_malloc_core (1);
  if (q == NULL) {
    lv_free_core (p);
    LOG ("LVGLM", "selftest: malloc(1) failed");
    return LV_RESULT_INVALID;
  }

  SetMem (q, 1, 0x5A);
  if (((UINT8 *)q)[0] != 0x5A) {
    lv_free_core (p);
    lv_free_core (q);
    LOG ("LVGLM", "selftest: malloc(1) data lost");
    return LV_RESULT_INVALID;
  }

  lv_free_core (q);
  lv_mem_monitor (&Mon);
  if (Mon.used_cnt != UsedBefore) {
    // 计数不回来 = 有块没真正释放（或 free 多扣），说明簿记与
    // AllocatePool/FreePool 不成对，长时间跑 GUI 必然单调泄漏。
    lv_free_core (p);
    LOG ("LVGLM", "selftest: alloc/free not balanced (%d -> %d)",
         (INT32)UsedBefore, (INT32)Mon.used_cnt);
    return LV_RESULT_INVALID;
  }

  q = lv_malloc_core (0);
  if (q == NULL) {
    lv_free_core (p);
    LOG ("LVGLM", "selftest: malloc(0) returned NULL");
    return LV_RESULT_INVALID;
  }

  lv_free_core (q);

  // 路径 3 的 32 字节块此刻还活在 p 里：必须先归还再复用这个变量。
  // 直接覆盖 = 每次 LvglPortInit 漏 32 B（并让末尾 live= 那行诊断说谎），
  // 更要命的是下面 realloc(p,0) 释放的是新 8 字节块，而函数末尾
  // lv_free_core (p) 会把这块已还给池的内存再释放一次（池双重释放）。
  lv_free_core (p);

  p = lv_malloc_core (8);
  if (p == NULL) {
    LOG ("LVGLM", "selftest: malloc(8) for zero-realloc failed");
    return LV_RESULT_INVALID;
  }

  q = lv_realloc_core (p, 0);   // 等价 free(p) + 交付 1 字节可释放块
  if (q == NULL) {
    // realloc 的失败语义是"原块不动"，所以这里 p 仍归我们，先释放再退。
    lv_free_core (p);
    LOG ("LVGLM", "selftest: realloc(p,0) returned NULL");
    return LV_RESULT_INVALID;
  }

  p = NULL;                     // p 已被 realloc 释放，别再 free
  lv_free_core (q);

  //
  // 路径 5：外来指针必须被拒绝。构造一块"看起来像我们的块头但 magic 不对"
  // 的栈内存：FakeBlock[0] 充当块头，用户指针取 FakeBlock+1。
  // 校验两件事：(a) 不崩、不 FreePool 栈地址；(b) used_cnt 不变，
  // 证明拒绝分支真的执行了（而不是"碰巧释放了别的东西"）。
  //
  FakeBlock[0] = 0xDEADBEEFU;
  FakeBlock[1] = 0xFEEDFACEU;
  FakeBlock[2] = 0;
  FakeBlock[3] = 0;
  lv_mem_monitor (&Mon);
  UsedBefore = Mon.used_cnt;

  q = lv_realloc_core ((void *)&FakeBlock[1], 16);
  if (q != NULL) {
    // 拒绝失效：真把栈地址当堆块搬家了。绝不让这种构建跑起来。
    LOG ("LVGLM", "selftest: foreign ptr realloc was NOT rejected");
    return LV_RESULT_INVALID;
  }

  lv_free_core ((void *)&FakeBlock[1]);   // 必须被拒绝（不 FreePool 栈地址）
  lv_mem_monitor (&Mon);
  UsedAfter = Mon.used_cnt;
  if (UsedAfter != UsedBefore) {
    LOG ("LVGLM", "selftest: foreign ptr free changed used_cnt %d -> %d",
         (INT32)UsedBefore, (INT32)UsedAfter);
    return LV_RESULT_INVALID;
  }

  // 拒绝分支会占掉日志额度（本函数刻意触发 2 次），这里还回去，
  // 否则真运行期的 first-reject 反而是静默的。
  mHeapRejectLog    = 0;
  mHeapAllocFailLog = 0;

  // p 在路径 4 末尾已交给 realloc(p,0) 释放并置 NULL；这里的判空是
  // 把"p 是否仍持有活块"写成显式不变式，避免以后再插一条路径时
  // 悄悄回到双重释放。
  if (p != NULL) {
    lv_free_core (p);
  }

  LOG ("LVGLM", "selftest ok, live=%lu B blocks=%lu peak=%lu B",
       mHeapLiveBytes, mHeapLiveBlocks, mHeapPeakBytes);
  return LV_RESULT_OK;
}

/**
  内存拷贝/填充：**本文件刻意不定义** lv_memcpy_core / lv_memset_core。
  v9.2.2 没有这两个符号（CUSTOM string 后端要求实现的是不带 _core 的
  lv_memcpy/lv_memset/lv_memmove/lv_memcmp/…，见
  src/stdlib/lv_string.h 与 docs/lvgl-gui-design.md D6）。我们走
  LV_STDLIB_STRING=BUILTIN，定义它们只会留下一对永远不会被链接器选中的
  导出，且会让"本文件导出了什么"与 lv_conf.h 的口径互相矛盾。
  适配层内部要用就直调 EDK2 的 CopyMem/SetMem（文件里已是这么写的）。
**/
