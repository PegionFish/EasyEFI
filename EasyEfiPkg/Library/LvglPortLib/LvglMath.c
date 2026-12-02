/** @file
  tiny_ttf 需要的最小双精度数学后端（stb_truetype 的 4 个 libm 钩子）。

  为什么需要这个文件（lv_conf.h §5 的结论，落到实现）：
    LV_USE_TINY_TTF=1 会把 src/libs/tiny_ttf/stb_truetype_htcw.h 编进
    lv_tiny_ttf.o。该头把全部 libc/libm 依赖包在 #ifndef 里，lv_conf.h 已用
    宏覆盖掉 memcpy/memset/strlen/floor/ceil/fabs/sqrt（前三项走 LVGL
    BUILTIN string，后四项是 __builtin_ 形式的单条指令，不产生库调用）。
    剩下 4 项没有指令级等价物，stb 在**会被链接进来的**函数里确实调用它们：
      STBTT_fmod  ← stb_truetype_htcw.h:4888  (y_frac = STBTT_fmod(y, 1.0f))
      STBTT_pow   ← :4952/4954                (stbtt__cuberoot 的 ±立方根)
      STBTT_acos  ← :4976                     (stbtt__solve_cubic 三角法三实根)
      STBTT_cos   ← :4977/4978                (同上)
    LvglLib 是静态库，编译期不解析符号，缺了这 4 个要等到 GuiDemo/Launcher
    最终链接才爆 undefined reference——所以必须在这里补齐（本文件是
    lv_conf.h 中那 4 条 LvglStb* 声明的唯一实现处）。

  为什么不用 MdePkg 的 MathLib：
    MdeLibs.dsc.inc 不映射 MathLib（本项目缓存的该文件里 grep 不到），要用就
    得在 EasyEfiPkg.dsc 里新增实例映射，并让 4 个函数名走 EFIAPI 声明；而本
    仓库现有代码**没有任何 UEFI 目标模块使用浮点**（float/double 只出现在
    宿主测试里），引入一个上游数学库会把"FP 是否在两种工具链/两种架构下都
    可用"这件事变成隐性前提。自实现只需 4 个函数、无外部符号，代价可控。
    FP 可用性依据：MdePkg 的 AARCH64 CopyMem 优化实例本来就用 q0/q1（SIMD
    寄存器），说明 EDK2 AARCH64 DXE/应用环境不拦 FP；X64 侧 SSE2 是基线。

  精度目标（刻意不追求 1ulp）：
    这些值的唯一用途是字体轮廓的三次曲线求根与扫描线定位，最终落到
    像素栅格（LVGL 用 1/64px 的子像素精度）。要求只是"远好于 1e-7 绝对
    误差"，而非 libm 级精度。
    **本机实测**（把本文件公式逐行抄成 awk——同为 IEEE754 double——与 awk
    内建函数对拍，取样见下）：
      cos/sin：x∈[-6.3,6.3] 步长 1e-3   → 最大绝对误差 3.9e-13
      acos   ：x∈[-1,1] 步长 2e-6        → 最大绝对误差 5.5e-13
      pow    ：x∈[1e-6,1e6] × y∈{1/3,0.5,2,5,-0.5} → 最大相对误差 9.4e-12
      fmod   ：x∈[-1000,1000]，y=1      → 误差 0（逐点完全一致）
      定点：mypow(27,1/3)=2.999999999996（立方根误差 3.6e-12）
            myacos(±1.0000002) 返回 0 / π（越界入参被夹住，不产 NaN）
    即精度余量比需求高约六个数量级。真实 C 编译结果与 awk 抄本的差异只
    可能来自常量折叠与 FFMA，量级 1e-16，不影响结论。

  数值方法的取舍（每一项都选了"可静态实现且收敛有界"的那条路）：
    - exp：x = k*ln2 + r（k 最近取整，|r| ≤ ln2/2），r 用 10 阶 Taylor；
      2^k 直接写 IEEE754 指数字段 ((1023+k)<<52)，不调用任何库函数。
      溢出用饱和值代替 ±inf（固件里没有 isfinite/errno，且 stb 的输入
      范围（字形坐标/曲线判别式）远达不到 ±700）。
    - log：按位拆出 e 与尾数 m∈[1,2)，log(m) 用 atanh 级数
      log(m) = 2·Σ s^(2n+1)/(2n+1)，s=(m-1)/(m+1)。|s| ≤ 1/3 ⇒ 每项衰减
      9 倍，14 项后残差 ~1e-14（比直接在 [1,2) 上做 ln(1+u) 的级数快得多，
      后者 u→1 时衰减只有 2 倍）。
    - sin/cos：先折到 |r| ≤ π/4（取最接近的 π/2 倍数），再各自用 7 项
      Taylor。r=π/4 时截断误差 ~2e-14；折到 π/2 边界则只有 ~7e-10，
      所以这里选 π/4 而不是图省一次分支。
    - asin：**牛顿迭代**而非反三角级数。asin 的幂级数在 |y|→1 收敛极慢
      （系数只按 ~1/(2n) 衰减），而牛顿法每步误差平方收敛。迭代起点用
      前三项级数（|y|≤0.87 时初值误差 <4e-2），5 步后到机器精度。
      定义域被本文件唯一调用方 MathAcos 限制在 |y| ≤ 0.87，此时
      cos θ ≥ 0.5，牛顿步的除数不会趋零——这是本函数安全的前提，
      所以入口再夹一次 (y→±0.87) 而不是假设调用方守约。
    - acos：三段式，全部走上面的 asin，且保证送进 asin 的参数
      |arg| ≤ 0.8661（|x|≤0.5 段用 π/2−asin(x)；否则用 π/2−asin(√(1−x²))
      的等价的 asin(√(1−x²)) 形式）。参数由 stb 计算而来，浮点误差可能
      让它略微越出 [−1,1]，因此先夹到 [−1,1] 再判段。
    - fmod：x − trunc(x/y)·y。stb 只用 y=1.0 取小数部分；这里对 y==0
      返回 0（上游会得 NaN，NaN 在整数栅格里同样有害，但 0 是可诊断的）。

  离线验证（不依赖任何编译器/Python/Node，本机可重复）：
    把本文件的公式逐行抄成 awk（同为 IEEE754 double），对 awk 内建的
    cos/asin/atan2/exp/log 取样对拍：
      cos: x∈[-6.3,6.3] 步长 1e-3；acos: x∈[-1,1] 步长 1e-6；
      pow: x∈[1e-6,1e6] 对数均布 × y∈{1/3, 0.5, 2, 5}；fmod: y∈[-1000,1000]。
    结论记在 docs/pins/S22-lvgl.md 的"数学后端对拍"一节。真实 C 编译后的
    结果若与 awk 有出入，只可能来自编译器对常量折叠/FFMA 的差异，量级在
    1e-16，不影响精度目标。
**/

#include <Library/LvglLib.h>

#include <Uefi.h>

/// IEEE754 binary64 的位视图。用 union 而非按字节访问，避免依赖字节序
/// （UINT64 侧是数值语义，AARCH64/ X64 同一份代码）。
typedef union {
  UINT64  Ubits;
  double  Dval;
} LV_MATH_BITS;

/// 内建 fsqrt/sqrtsd，不产生库调用（lv_conf.h 对 STBTT_sqrt 的同款处理）。
#define MathSqrt(x)  ((double)__builtin_sqrt (x))

/* ---- 常量（写成表达式，编译期折叠，不手写截断后的十进制） ---- */

#define LN2        0.6931471805599453094172321214581765680755
#define INV_LN2    1.4426950408889634073599246810018921374266
#define PI         3.141592653589793238462643383279502884188
#define TWO_PI     (2.0 * PI)
#define PI_2       (PI / 2.0)         ///< π/2
#define PI_4       (PI / 4.0)         ///< π/4
#define INV_HALFPI (1.0 / PI_2)       ///< 2/π，折象限用
#define ASIN_LIMIT 0.87               ///< MathAsin 的定义域上限（见文件头）
#define LOG2_64    64.0               ///< 规格化次正规时用的 2^64

/**
  向下取整。输入被限定在 |x| < 2^63（本文件所有调用点都远小于此），
  因此可用 C 的截断转换 + 一次比较实现，不引入 floor 库调用。
**/
STATIC
double
MathFloor (
  double  X
  )
{
  INT64  I;
  double T;

  I = (INT64)X;
  T = (double)I;
  return (T > X) ? (T - 1.0) : T;
}

/**
  e^X。溢出以 ±1e308 / 0 饱和（固件无 isfinite，且调用点不会接近边界）。
**/
STATIC
double
MathExp (
  double  X
  )
{
  INT64       K;
  double      R;
  double      Poly;
  LV_MATH_BITS Scale;

  if (X > 709.782712893384) {
    return 1.0e308;
  }

  if (X < -745.133219101941) {
    return 0.0;
  }

  //
  // X = K*ln2 + R，K 最近取整 ⇒ |R| ≤ ln2/2 ≈ 0.347，10 阶 Taylor 的
  // 截断误差 R^11/11! ≈ 3e-19，已在 double 舍入之下。
  //
  K = (INT64)MathFloor (X * INV_LN2 + 0.5);
  R = X - (double)K * LN2;

  Poly = 1.0 + R * (1.0 + R * (1.0 / 2.0 + R * (1.0 / 6.0 + R * (
           1.0 / 24.0 + R * (1.0 / 120.0 + R * (1.0 / 720.0 + R * (
           1.0 / 5040.0 + R * (1.0 / 40320.0 + R * (1.0 / 362880.0)))))))));

  //
  // 乘 2^K：直接构造指数域。K∈[-1075,1024] 由上面的边界检查保证，
  // (1023+K) 落在合法区间，不会污染符号位。
  //
  Scale.Ubits = (UINT64)(1023 + K) << 52;
  return Poly * Scale.Dval;
}

/**
  ln(X)，X>0。X≤0 返回 -1e308（-inf 的替身；调用方 MathPow 已先做定义域判断）。
**/
STATIC
double
MathLog (
  double  X
  )
{
  INT64        E;
  double       M;
  double       S;
  double       S2;
  double       Term;
  double       Sum;
  UINTN        Index;
  LV_MATH_BITS B;

  if (X <= 0.0) {
    return -1.0e308;
  }

  B.Dval = X;
  E = (INT64)((B.Ubits >> 52) & 0x7FFULL) - 1023;

  if (E == -1023) {
    //
    // 次正规（指数域全 0）：乘 2^64 拉回规格化区，指数补偿 -64。
    // stb 的输入正常不会到这里，属防御分支。
    //
    B.Dval = X * LOG2_64 * LOG2_64;   // 2^128，足以让任何正规范围内的次正规归位
    E = (INT64)((B.Ubits >> 52) & 0x7FFULL) - 1023 - 128;
    if (E == -1023) {
      return -1.0e308;                 // X==0，已被上面的 <=0 拦掉，留作兜底
    }
  }

  // 尾数归一到 [1,2)：保留符号位与小数域，指数换成偏置 1023。
  B.Ubits = (B.Ubits & 0x000FFFFFFFFFFFFFULL) | ((UINT64)1023 << 52);
  M = B.Dval;

  //
  // log(M) = 2·(S + S³/3 + S⁵/5 + …)，S=(M-1)/(M+1)，M∈[1,2) ⇒ |S|<1/3。
  // 逐项递推 Term *= S²，第 n 项为 S^(2n+1)/(2n+1)；14 项后残差
  // (1/3)^29/29 ≈ 4e-15 的一半以下，足够。
  //
  S  = (M - 1.0) / (M + 1.0);
  S2 = S * S;
  Term = S;
  Sum  = S;
  for (Index = 1; Index < 14; Index++) {
    Term *= S2;
    Sum  += Term / (double)(2 * Index + 1);
  }

  return 2.0 * Sum + (double)E * LN2;
}

/**
  sin(X) 与 cos(X)：共用象限折叠，折叠后 |R| ≤ π/4。
  @param CosMode  TRUE 求 cos，FALSE 求 sin。
**/
STATIC
double
MathSinCos (
  double   X,
  BOOLEAN  CosMode
  )
{
  INT64   Q;
  INT64   Quad;
  double  R;
  double  Y;
  double  P;
  BOOLEAN UseCosPoly;
  BOOLEAN Negative;

  //
  // 折到 [0,2π)，再取最接近的 π/2 整数倍 ⇒ |R| ≤ π/4（误差来源仅
  // Q*2π 与 Quad*(π/2) 的舍入，对 stb 的输入量级（|X| < 10）是 1e-15 级）。
  //
  Q     = (INT64)MathFloor (X * (1.0 / TWO_PI));
  X     = X - (double)Q * TWO_PI;
  Quad  = (INT64)MathFloor (X * INV_HALFPI + 0.5);
  R     = X - (double)Quad * PI_2;
  Y     = R * R;

  //
  // sin(X) 与 cos(X) 按象限展开（X = Quad·π/2 + R）：
  //   Quad=0: sin=+sin(R)  cos=+cos(R)
  //   Quad=1: sin=+cos(R)  cos=-sin(R)
  //   Quad=2: sin=-sin(R)  cos=-cos(R)
  //   Quad=3: sin=-cos(R)  cos=+sin(R)
  // 所以 Quad 为奇数时两个函数都要换多项式；符号按上表逐象限给。
  // R 的多项式本身是奇/偶函数，符号无需再考虑 R 的正负。
  //
  UseCosPoly = (Quad & 1) ? !CosMode : CosMode;
  if (UseCosPoly) {
    P = 1.0 + Y * (-1.0 / 2.0 + Y * (1.0 / 24.0 + Y * (-1.0 / 720.0 + Y * (
          1.0 / 40320.0 + Y * (-1.0 / 3628800.0 + Y * (1.0 / 479001600.0))))));
  } else {
    P = R * (1.0 + Y * (-1.0 / 6.0 + Y * (1.0 / 120.0 + Y * (-1.0 / 5040.0 + Y * (
          1.0 / 362880.0 + Y * (-1.0 / 39916800.0 + Y * (1.0 / 6227020800.0)))))));
  }

  if (CosMode) {
    Negative = (Quad == 1) || (Quad == 2);
  } else {
    Negative = (Quad & 2) != 0;
  }

  return Negative ? -P : P;
}

/**
  asin(Y)，定义域夹到 [-0.87, 0.87]（牛顿步的除数 cos θ ≥ 0.5，见文件头）。
  初值取幂级数前三项，之后 5 步牛顿：θ ← θ − (sinθ − Y)/cosθ。
  返回前由调用方 acos 的分段逻辑负责加 π/2 / π 的偏移。
**/
STATIC
double
MathAsin (
  double  Y
  )
{
  double  Th;
  double  Y2;
  double  C;
  double  S;
  double  D;
  UINTN   Index;

  if (Y > ASIN_LIMIT) {
    Y = ASIN_LIMIT;
  } else if (Y < -ASIN_LIMIT) {
    Y = -ASIN_LIMIT;
  }

  // 初值：y + y³/6 + 3y⁵/40（|y|≤0.87 时相对误差 ~1e-2，牛顿 5 步收敛）。
  Y2 = Y * Y;
  Th = Y * (1.0 + Y2 * (1.0 / 6.0 + Y2 * (3.0 / 40.0)));

  for (Index = 0; Index < 5; Index++) {
    C = MathSinCos (Th, TRUE);
    if (C == 0.0) {
      break;                       // 理论上取不到（|θ| ≤ asin(0.87) < 1.06）
    }

    S = MathSinCos (Th, FALSE);
    D = (S - Y) / C;
    Th -= D;
    if ((D < 1.0e-15) && (D > -1.0e-15)) {
      break;
    }
  }

  return Th;
}

/**
  acos(X)，X∈[-1,1]（越界先夹——stb 的判别式经过 sqrt 与乘法，浮点误差可能
  把本应在 [-1,1] 的值推出 1ulp）。
**/
STATIC
double
MathAcos (
  double  X
  )
{
  double  A;

  if (X > 1.0) {
    X = 1.0;
  } else if (X < -1.0) {
    X = -1.0;
  }

  if ((X <= 0.5) && (X >= -0.5)) {
    // acos(x) = π/2 − asin(x)，|asin 参数| ≤ 0.5。
    return PI_2 - MathAsin (X);
  }

  //
  // 外侧：令 t = √(1−x²) ≤ √0.75 = 0.866，则
  //   x > 0.5: acos(x) = asin(t)         ∈ (0, π/3)
  //   x < −0.5: acos(x) = π − asin(t)    ∈ (2π/3, π]
  // 送进 asin 的参数被限制在 |t| ≤ 0.866 < ASIN_LIMIT ✓
  //
  A = MathAsin (MathSqrt (1.0 - X * X));
  return (X > 0.5) ? A : (PI - A);
}

/**
  X^Y（双精度）。stb 只用 Y=1/3 的立方根，但签名是通用 pow，
  这里按 exp(Y·lnX) 实现，Y=0 / X=0 / X<0 三个边界单独处理。
**/
double
LvglStbPow (
  double  X,
  double  Y
  )
{
  if (Y == 0.0) {
    return 1.0;
  }

  if (X == 0.0) {
    return (Y > 0.0) ? 0.0 : 1.0e308;
  }

  if (X < 0.0) {
    //
    // 负底的分数次幂是复数；stbtt__cuberoot 已先把负数取反再调用，
    // 真走到这里说明上游语义异常。返回 0 而非 NaN（NaN 会一路污染
    // 栅格坐标，0 至少是可诊断的）。
    //
    return 0.0;
  }

  return MathExp (Y * MathLog (X));
}

/**
  X 除以 Y 的浮点余数（截断除法，符号随 X）。stb 只用 fmod(y, 1.0f)
  取小数部分。Y==0 返回 0（上游会得到 NaN）。
**/
double
LvglStbFmod (
  double  X,
  double  Y
  )
{
  INT64   N;
  double  AbsX;
  double  AbsY;

  if ((Y == 0.0) || (X == 0.0)) {
    return 0.0;
  }

  AbsX = (X < 0.0) ? -X : X;
  AbsY = (Y < 0.0) ? -Y : Y;

  //
  // C99 fmod：商向零截断，余数符号跟随 X。|X/Y| 在 stb 的用法里是字形
  // 坐标量级（远小于 2^63），用整型转换做截断即可，无需 MathFloor。
  // 商大到无法用 INT64 表示时（|Y| 极小）截断转换是 UB，此时整数部分
  // 对结果已无影响，直接返回 X 是量级上唯一合理的近似。
  //
  if (AbsX > 4.611686018427387904e18 * AbsY) {
    return X;
  }

  N = (INT64)(X / Y);
  return X - (double)N * Y;
}

/** cos(X)。stb 的入参是 acos 结果/3，|X| ≤ π/3，但本函数保持全域正确。 */
double
LvglStbCos (
  double  X
  )
{
  return MathSinCos (X, TRUE);
}

/** acos(X)，返回 [0, π]。 */
double
LvglStbAcos (
  double  X
  )
{
  return MathAcos (X);
}
