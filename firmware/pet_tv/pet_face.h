// ===========================================================
//  pet_face.h  —  参数化像素眼睛 · ESP32 移植版
//  与浏览器版 eyes_v10.html 一一对应，不是重画，是逐段翻译
//
//  依赖：TFT_eSPI（User_Setup.h 见 README.md）
//  屏幕：ST7735S 128x160，横屏 160x128
// ===========================================================
#pragma once
#include <Arduino.h>
#include <TFT_eSPI.h>
#include <math.h>
#include <esp_system.h>
#include "moods.h"

// ---------------- 画布 ----------------
#define SCR_W 320            // 2.0" ST7789，setRotation(1) 横屏 320x240
#define SCR_H 240
/* 2026-11-27：PX 从常量 8 改成**可变值**（1 格多少像素）。
   为什么必须改：客户要"眼睛一边缩小一边飘到左上角"，缩小 = 每格像素变少。
   原来 PX 是 #define 8，写死在编译期，缩放只能靠先画大图再抽像素（太慢）。
   现在 40×30 格的逻辑不变，只把"一格画多大"变成运行时参数 ——
   眼睛的格子数、形状、表情全不用改，改这一个数就整体缩放了。
   8 是正常大小；缩到 3 时眼睛只有 3/8 大，正好塞进左上角。
   **保持 int**：像素风整数缩放才不糊，而且 57 处整数运算（min/max/整除）
   全部照常工作，不用一处一处改。代价是缩放是台阶式（8→7→6→5→4→3），
   但 60fps 配缓动曲线，看起来就是"一格一格缩小"，正好是像素味。 */
static int g_px = 8;
#define PX (g_px)

/* 2026-11-26 15:0x：眼睛整体位移（单位=格，1 格 8px）。
   为什么不再用 pushSprite 平移整幅画面：那样绿框/红线/fps 全跟着跑，
   人眼找不到参照物，还会把画面推到屏外裁掉一条边，看着像"画面变形/乱跳"。
   现在只动眼睛本身，屏幕上其它像素一个都不动 —— 说往右就只往右。 */
static float g_eyeSX = 0.0f;
static float g_eyeSY = 0.0f;

/* 2026-11-27：缩放时眼睛会"往左上跑"。
   原因：眼睛中心 14 格 × PX。PX 从 8 缩到 3 时，14×3=42px，
   而屏幕上眼睛该待的地方是按 14×8=112px 算的 —— 一缩就跑到左上去了。
   修法：把"缩放导致的位移"补回来。用 g_zoomCX/CY 记录缩放锚点（屏幕像素），
   眼睛中心 = 锚点 + (原格坐标 - 锚点格) × PX。
   这样缩放围绕锚点进行，位置不会漂。 */
/* 2026-11-27：缩放位移补偿。
   眼睛中心 = 格坐标 × PX。PX 从 8 缩到 3 时 14×3=42px，眼睛会跑到左上角。
   补法：加一个"像素偏移折算成格"的量（g_eyeOxG = 像素偏移 / PX），
   塞进格坐标里 —— 这样 57 处 `(EYE_CL + i) * PX` 全都自动带上偏移，
   一个都不用改。由 animZoomTick() 每帧更新。 */
static float g_eyeOxG = 0.0f;     // 水平补偿（格）
static float g_eyeOyG = 0.0f;     // 竖直补偿（格）

/* 2026-11-27 晚：视线位移的缩放系数。
   眼睛缩到左上角之后，12 个方位的位移（最大 6.5 格）会变成 ±19px，
   相对 18px 的小眼睛来说等于整只眼在角落里乱跳 —— 客户要的是"钉死在那个点"。
   所以缩得越小，视线幅度压得越狠（zoomT=1 时只剩 15%，还有一点点活气）。
   调整页里直接设 0，一个像素都不许动。 */
static float g_gazeDamp = 1.0f;

#define EYE_CL (14.0f + g_eyeSX + g_eyeOxG)         // 左眼中心（格）
#define EYE_CR (26.0f + g_eyeSX + g_eyeOxG)         // 右眼中心：两眼相距 12 格 = 96px
/* 2026-11-26：15.0 → 14.5。
   原因：形状的行范围是 -7..7，共 **15 行**（奇数）。竖直方向一行占 8px，
   15 行 = 120px；这 15 行的中心是"第 0 行"，而第 0 行覆盖 120~128px，
   它的中心在 124px —— 比屏心 120px 低了 4px。
   换成 14.5 之后第 0 行覆盖 116~124px，中心正好 120px。
   这就是"眼睛看着偏下半个格"的全部原因，改这一个数就够了。 */
#define EYE_CY (14.5f + g_eyeSY + g_eyeOyG)         // 14.5×8 = 116 → 15 行的中心落在 120px = 屏高一半
#define MAX_HEART 12

// ---------------- 配置 ----------------
struct FaceConfig {
  bool  blink   = true;
  bool  heart   = true;
  bool  zzz     = true;
  bool  sweat   = true;
  bool  qmark   = true;
  bool  dots    = true;
  bool  swapEye = true;      // 思考·大小眼互换
  float hue     = 241.0f;   // 2026-11-25：默认改成客户定的深蓝（原来是 146 绿）
  float lum     = 1.0f;
};
static FaceConfig faceCfg;

// ---------------- 调色板 ----------------
// 以后接取色器，只改这里的数值；下面的渲染代码一行都不用动。
// H/S/L 都是 0~1（H 是 0~360）；R/G/B 也是 0~1，最终由 rgb565() 量化。
struct Palette {
  float eyeH,  eyeS,  eyeL;                 // 眼睛主体
  float glowH, glowS, glowL;                // 眼皮顶部高光
  float iconH, iconS;                       // 问号 / 三点 / Zzz（亮度各自算）
  float tearR,  tearG,  tearB;              // 哭 · 泪滴
  float sweatR, sweatG, sweatB;             // 无语 · 汗滴
  float blushR, blushG, blushB;             // 害羞 · 腮红
  uint16_t heart[6];                        // 爱心 6 色
};
static Palette theme = {
  146.0f, 1.00f, 0.56f,                     // eye
  146.0f, 1.00f, 0.92f,                     // glow
  146.0f, 1.00f,                            // icon
  190/255.f, 245/255.f, 1.000f,             // tear
  120/255.f, 205/255.f, 245/255.f,          // sweat
  1.000f, 0.463f, 0.643f,                   // blush
  {0xFBF4, 0xFA6F, 0xFD99, 0xFEDC, 0xFC76, 0x5FF2}
};

// ---------------- 全局状态 ----------------
static float g_faceT = 0;                 // 虚拟 60fps 帧计数
/* 2026-11-26：四个新表情换脸时用「逐格溶解」，这两个变量保存溶解的起点和进度。
   g_disK < 0 表示没在溶解，渲染走原来的整块画法。 */
static EyeShape g_disA_L, g_disA_R;       // 溶解起点（上一张脸）
static float    g_disK = -1.0f;           // 溶解进度 0~1，<0 = 没在溶解
/* 溶解时长（毫秒）。网页滑块范围 60~900，串口 `g 500` 可以随时改，不用重编。 */
static float    g_disMs = 500.0f;
static float g_faceStepMs = 25.0f;        // 本帧实际间隔（ms），由主循环写入

/* 2026-11-26：整幅画面偏移（像素）。正数 = 画面往右/往下挪。
   为什么需要它：眼睛的坐标在数学上是准的（左眼中心 14 格=112px，
   右眼 26 格=208px，两眼中点正好 160px = 屏宽一半），但 ST7789 这块
   2.0" 模组的玻璃可视区和 GRAM 原点不一定对齐，几十块钱的小屏尤其常见。
   结果就是"代码居中、看起来偏左"。与其去猜硬件 offset 是多少，
   不如给一个运行时能拧的旋钮：串口 `o 8 0` 边看边调，调准了写死。 */
static int g_offX = 0, g_offY = 0;

struct LiveMood {
  EyeShape L, R;
  float dx, dy, lx, rx, ldy, rdy;
  Decor decor;
};

static LiveMood g_cur, g_tgt;
static float g_moodT = 1.0f, g_moodDur = 260.0f;
static int   g_moodId = M_NORMAL;
static float g_dirCur[2] = {0, 0}, g_dirTgt[2] = {0, 0};   // 单位向量：方向单独平滑
/* 2026-11-25 23:36：幅度恢复 6.5 格。
   之前压到 5.0 是为了迁就"只推中间 176 行"的局部推送，现在改回整屏推，
   眼睛可以按原设计看得更开（12 个钟面走满），屏幕 0~240 完全容得下。 */
static float g_ampCur = 6.5f, g_ampTgt = 6.5f;             // 幅度（格）：按表情分档单独平滑
static int8_t g_dirIdx = 0;                                // 当前方向号 0~12，i 命令要看它
static float g_dirT = 1.0f, g_dirDur = 260.0f;
static float g_blinkAmt = 0, g_blinkPhase = -1, g_nextBlink = 200;
static int   g_doubleBlink = 0;
static float g_qEnter = -1, g_thinkEnter = -1;
static float g_peekOff = 0, g_peekEnter = -1;   // 偷看横向偏移（实际值 + 进入时刻）

/* ---- v14 新增表情的运行态（对齐 eyes_v14.html） ---- */
static float g_winkHold  = 0;      // wink = 持续闭左眼的"状态"，不是周期动作：0 睁 → 1 闭
static float g_nonoT     = -1;     // 摇头起始帧（-1 = 还没起手）
static float g_nodT      = -1;     // 点头起始帧（一次性动作，点完自己回 normal）
static float g_startleT  = -1;     // 被吓一跳的起始帧
static float g_exEnter   = -1;     // 感叹号自己的入场时刻（比眼睛晚半拍冒出来）
static float g_shakeMix  = 0;      // 0 = 正常视线偏移；1 = 完全居中摇头
static float g_glitchSeed = 0;     // 故障：每 2 帧才换一次的切片种子

static TFT_eSprite* g_spr = nullptr;

struct DirDef { float x, y; };
/* 视线：时钟十二向（对齐网页 eyes_v14 的 DIRS），每 30° 一个点位。
   这里只存**单位向量**，实际位移 = 单位向量 × 当前幅度（见 dirAmpFor）。
   早先这张表直接写死 ±3.2 格、只有八个方向，网页早就十二向 6.5 了 —— 两边对不上。
   y 向下为正，所以"上"是 -1。
   顺序就是串口号，**不要改顺序**，d 命令 0~12 对应这张表。 */
static const DirDef DIRS[13] = {
  { 0.000f,  0.000f},   //  0 中
  { 0.000f, -1.000f},   //  1 12 点
  { 0.500f, -0.866f},   //  2  1 点
  { 0.866f, -0.500f},   //  3  2 点
  { 1.000f,  0.000f},   //  4  3 点
  { 0.866f,  0.500f},   //  5  4 点
  { 0.500f,  0.866f},   //  6  5 点
  { 0.000f,  1.000f},   //  7  6 点
  {-0.500f,  0.866f},   //  8  7 点
  {-0.866f,  0.500f},   //  9  8 点
  {-1.000f,  0.000f},   // 10  9 点
  {-0.866f, -0.500f},   // 11 10 点
  {-0.500f, -0.866f}    // 12 11 点
};

/* 幅度分档（单位：格，一格 14px）。和网页 DIR_AMP_* 一一对应：
   6.5 —— 普通表情，上下左右都够走到"眼睛快贴屏幕边"，屏幕还有富余。
   4.0 —— 带飘浮装饰的六个（泪 / 害羞 / 无语 / 困惑 / 睡 / 思考）。装饰跟得慢
          （Zzz 跟 0.70、问号 0.46、三点 0.60），眼睛跑太快会压到它们。
   6.0 —— 偷看，它自己还有 ±3 格横向探出，叠满会贴边。
   2.8 —— 惊讶 / 被吓：眼睛高 24~26 格撑满屏幕，上下只剩 4 格，再多就被切掉。 */
static float dirAmpFor(int m) {
  if (m == M_SURPRISE || m == M_STARTLE) return 2.8f;
  if (m == M_PEEK) return 6.0f;
  if (m == M_CRY || m == M_SHY || m == M_SPEECHLESS ||
      m == M_CONFUSED || m == M_SLEEP || m == M_THINK) return 4.0f;
  return 6.5f;
}

/* ---------------- 云台跟随（v13.1） ----------------
 * 头往哪边转，眼睛跟着瞟一点点；头到位了眼睛就回中。
 * 网页 eyes_v13.html 里同名逻辑，参数一一对应，改一边记得改另一边。
 *
 * 三重保险，确保绝不越出 v13 验证过的眼眶边界：
 *   1. NECK_MAX   单侧最多 2.2 格
 *   2. 衰减       pan 超过 NECK_REACH 后增益按 1/(1+(p/25)^2) 往下掉
 *   3. DIR_BUDGET 表情已占的位移 + 云台增量 超过 6.5 格就整个放弃叠加，
 *                让位给表情自己演的方向（汗滴、问号就是这么保住不撞的）
 */
static const float NECK_GAIN  = 0.15f;   // 格 / 度。pan 12° → 约 1.5 格
static const float NECK_REACH = 25.0f;   // 衰减拐点（度）
static const float NECK_MAX   = 2.2f;    // 单侧上限（格）
static const float DIR_BUDGET = 6.5f;    // 眼神总位移预算
static float g_neckPanDeg = 0;           // 主程序写入的当前 PAN 角，-90~90

// ---------------- 小工具 ----------------
static inline float easeC(float k) {
  if (k <= 0) return 0;
  if (k >= 1) return 1;
  return k < 0.5f ? 4 * k * k * k : 1 - powf(-2 * k + 2, 3) / 2;
}
static inline void faceSetHue(float h) {
  faceCfg.hue = h;
  theme.eyeH = h; theme.glowH = h; theme.iconH = h;
  /* 2026-11-25 22:22：泪滴 / 汗滴 / 腮红原本从来没赋过值，三个数组一直是 0（黑），
     所以"哭"和"无语"画了也看不见，害羞也没有红晕。这里给固定色，不跟主色走：
       泪、汗 = 浅蓝（客户指定）
       腮红   = 粉
     想跟主色变的话，把这三行改成 h 系即可。 */
  theme.tearR  = 0.55f; theme.tearG  = 0.78f; theme.tearB  = 0.91f;
  theme.sweatR = 0.55f; theme.sweatG = 0.78f; theme.sweatB = 0.91f;
  theme.blushR = 1.00f; theme.blushG = 0.56f; theme.blushB = 0.66f;
}
static inline float rnd01() { return (esp_random() & 0xFFFF) / 65535.0f; }
static inline float clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

static inline uint16_t rgb565(float r, float g, float b) {
  if (r < 0) r = 0;
  if (r > 1) r = 1;
  if (g < 0) g = 0;
  if (g > 1) g = 1;
  if (b < 0) b = 0;
  if (b > 1) b = 1;
  return ((uint16_t)(r * 31 + 0.5f) << 11) |
         ((uint16_t)(g * 63 + 0.5f) << 5)  |
         (uint16_t)(b * 31 + 0.5f);
}

// HSL → RGB。网页版全是 hsla(h,100%,L%,a)，必须按 HSL 算，
// 直接拿 RGB 乘系数会把绿色压暗一大截（L=56% 的绿，max 通道其实是 1.0）
static void hslToRgb(float h, float s, float l, float& r, float& g, float& b) {
  h = fmodf(h, 360.0f);
  if (h < 0) h += 360.0f;
  if (l < 0) l = 0;
  if (l > 1) l = 1;
  if (s < 0) s = 0;
  if (s > 1) s = 1;
  float C = (1.0f - fabsf(2.0f * l - 1.0f)) * s;
  float X = C * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
  float m = l - C * 0.5f;
  switch ((int)(h / 60.0f) % 6) {
    case 0: r = C; g = X; b = 0; break;
    case 1: r = X; g = C; b = 0; break;
    case 2: r = 0; g = C; b = X; break;
    case 3: r = 0; g = X; b = C; break;
    case 4: r = X; g = 0; b = C; break;
    default:r = C; g = 0; b = X; break;
  }
  r += m; g += m; b += m;
}

// hsla(h,100%,L%,a) 叠在黑底上
static inline uint16_t hslTone(float h, float s, float l, float a) {
  float r, g, b;
  hslToRgb(h, s, l, r, g, b);
  return rgb565(r * a, g * a, b * a);
}

// 眼睛主体：亮度锁在 56%·lum，只有不透明度跟着 bright·edgeK 走
// （网页版 col(a) 是 hsla(h,100%,56*lum%,a)，l 和 alpha 是两个独立参数）
static inline uint16_t eyeTone(float a0) {
  return hslTone(theme.eyeH, theme.eyeS, theme.eyeL * faceCfg.lum, a0);
}
static inline uint16_t glowTone(float br) {
  return hslTone(theme.glowH, theme.glowS, min(0.97f, theme.glowL * br), 0.97f);
}
static inline uint16_t iconTone(float l, float a) { return hslTone(theme.iconH, theme.iconS, l, a); }

static uint16_t rainbowTone(int col, int row) {
  float h = g_faceT * 4.0f + col * 22.0f + row * 9.0f + 600.0f;
  float r, g, b;
  hslToRgb(h, 1.0f, 0.62f, r, g, b);      // l = min(74, 62*bright)%，alpha 恒为 1
  return rgb565(r, g, b);
}

// ---------------- 表情切换 ----------------
static void copyShape(EyeShape& d, const EyeShape& s) {
  for (int i = 0; i < EYE_COLS; i++) {
    d.top[i] = s.top[i]; d.bot[i] = s.bot[i];
    d.top2[i] = s.top2[i]; d.bot2[i] = s.bot2[i];
  }
}

/* ================= CEIL：眼睛最高 9 格 =================
   客户说眼睛"太高了"，要短一点。逻辑照搬网页版
   `像素眼睛-成品-9格蓝.html` 里的 ceilShape（CEIL=9），一格不差：

     1. 量出这只眼最高的那一列 hmax
     2. 只压顶：顶边 +d（d = hmax - 9），底边先不动
     3. 压完如果底边掉出地线 +7，整只往上提，把地线对齐回来
     4. 本来就不够 9 格的眼（闭眼的横线、wink 那只）hmax<=9，直接跳过

   放在 copyMood 里，25 个表情全部自动变矮，moods.h 一个数都不用改。
   想恢复原样：把 EYE_CEIL 改回 26。 */
#define EYE_CEIL   9.0f    // 眼睛最大高度（格）
#define EYE_GND    7.0f    // 常态眼下沿 = 全场共用地线

static void ceilEye(EyeShape& s) {
  float hmax = 0.0f, bmax = -99.0f;
  for (int i = 0; i < EYE_COLS; i++) {
    if (s.top[i] <= s.bot[i]) {
      float h = s.bot[i] - s.top[i];
      if (h > hmax) hmax = h;
      if (s.bot[i] > bmax) bmax = s.bot[i];
    }
  }
  if (hmax <= EYE_CEIL) return;               // 本来就矮，一根手指都不碰
  float d  = hmax - EYE_CEIL;
  float up = (bmax > EYE_GND) ? (bmax - EYE_GND) : 0.0f;
  for (int i = 0; i < EYE_COLS; i++) {
    if (s.top[i] > s.bot[i]) continue;        // 空列（99 / -99）原样不动
    float b2 = s.bot[i] - up;
    float t2 = s.top[i] + d - up;
    if (b2 - t2 < 1.0f) t2 = b2 - 1.0f;       // 最矮留 1 格，别压成负数
    s.top[i] = t2; s.bot[i] = b2;
  }

  /* 2026-11-26 14:4x：压完必须重新对中，否则整只眼会往下"坐"。
     算例（常态眼）：原始 -7..7，14 格高；要压到 9 格 → d=5，只压顶 →
     变成 -2..7，bbox 中心 = +2.5 格 = 20px 偏下。
     这正是"眼睛看着偏下、不在屏幕中间"的真凶：不是 EYE_CY 写错，
     是压缩本身把重心往下挪了半只眼的一半。
     做法：量出压缩后的 bbox，整体平移让中心回到行 0。高度不变（还是 9 格），
     25 个表情一次性全部站正。 */
  float cmin = 99.0f, cmax = -99.0f;
  for (int i = 0; i < EYE_COLS; i++) {
    if (s.top[i] > s.bot[i]) continue;
    if (s.top[i] < cmin) cmin = s.top[i];
    if (s.bot[i] > cmax) cmax = s.bot[i];
  }
  if (cmin <= cmax) {
    float c = (cmin + cmax) * 0.5f;
    if (fabsf(c) > 0.001f) {
      for (int i = 0; i < EYE_COLS; i++) {
        if (s.top[i] > s.bot[i]) continue;
        s.top[i] -= c; s.bot[i] -= c;
      }
    }
  }
}

static void copyMood(LiveMood& d, const MoodDef& m) {
  copyShape(d.L, m.L); copyShape(d.R, m.R);
  ceilEye(d.L); ceilEye(d.R);                 // ← 压到 9 格高
  d.dx = m.dx; d.dy = m.dy; d.lx = m.lx; d.rx = m.rx;
  d.ldy = m.ldy; d.rdy = m.rdy; d.decor = m.decor;
}

static void liveMood(LiveMood& out) {
  float k = easeC(g_moodT);
  for (int i = 0; i < EYE_COLS; i++) {
    out.L.top[i] = g_cur.L.top[i] + (g_tgt.L.top[i] - g_cur.L.top[i]) * k;
    out.L.bot[i] = g_cur.L.bot[i] + (g_tgt.L.bot[i] - g_cur.L.bot[i]) * k;
    out.R.top[i] = g_cur.R.top[i] + (g_tgt.R.top[i] - g_cur.R.top[i]) * k;
    out.R.bot[i] = g_cur.R.bot[i] + (g_tgt.R.bot[i] - g_cur.R.bot[i]) * k;
    /* 2026-11-26：第二段也插值。空列是 99/-99，插值时不会画（top2>bot2）。
       从「单段」切到「两段」时，第二段会从 99 一路降到目标值 —— 这中间
       数值虽然一直在降，但只要还 > bot2 就不画，落到位的瞬间才出现，
       看起来是"裂开"而不是"长出来"，可以接受。 */
    out.L.top2[i] = g_cur.L.top2[i] + (g_tgt.L.top2[i] - g_cur.L.top2[i]) * k;
    out.L.bot2[i] = g_cur.L.bot2[i] + (g_tgt.L.bot2[i] - g_cur.L.bot2[i]) * k;
    out.R.top2[i] = g_cur.R.top2[i] + (g_tgt.R.top2[i] - g_cur.R.top2[i]) * k;
    out.R.bot2[i] = g_cur.R.bot2[i] + (g_tgt.R.bot2[i] - g_cur.R.bot2[i]) * k;
  }
  out.dx  = g_cur.dx  + (g_tgt.dx  - g_cur.dx)  * k;
  out.dy  = g_cur.dy  + (g_tgt.dy  - g_cur.dy)  * k;
  out.lx  = g_cur.lx  + (g_tgt.lx  - g_cur.lx)  * k;
  out.rx  = g_cur.rx  + (g_tgt.rx  - g_cur.rx)  * k;
  out.ldy = g_cur.ldy + (g_tgt.ldy - g_cur.ldy) * k;
  out.rdy = g_cur.rdy + (g_tgt.rdy - g_cur.rdy) * k;
  out.decor = (g_moodT < 0.5f) ? g_cur.decor : g_tgt.decor;
}

static void faceSetMood(int id, float durMs = 260.0f) {
  if (id < 0 || id >= MOOD_COUNT) return;
  liveMood(g_cur);                  // 冻结当前插值结果作为新起点
  // 从"思考"切走时，画面上的形态是"标准大小眼 + 摆动相位"，
  // 只冻 liveMood 会先弹回标准大小眼再过渡（切到哪都"啪"一下）。
  // 这里把当前相位直接烘进起点：摆到哪儿就从哪儿接着走。
  if (g_moodId == M_THINK && faceCfg.swapEye && g_thinkEnter >= 0 && g_moodT >= 1) {
    float k = (1 - cosf((g_faceT - g_thinkEnter) / 14.0f)) / 2;
    for (int i = 0; i < EYE_COLS; i++) {
      float aT = MOOD_TABLE[M_THINK].L.top[i], aB = MOOD_TABLE[M_THINK].L.bot[i];
      float bT = MOOD_TABLE[M_THINK].R.top[i], bB = MOOD_TABLE[M_THINK].R.bot[i];
      g_cur.L.top[i] = aT + (bT - aT) * k;
      g_cur.L.bot[i] = aB + (bB - aB) * k;
      g_cur.R.top[i] = bT + (aT - bT) * k;
      g_cur.R.bot[i] = bB + (aB - bB) * k;
    }
  }
  copyMood(g_tgt, MOOD_TABLE[id]);
  g_moodT = 0; g_moodDur = durMs;
  g_moodId = id;
  g_qEnter = -1;
  g_thinkEnter = -1;
  g_peekEnter = -1;                 // 每次切进偷看都从"还没探出去"开始
}

static void faceSetDir(int d, float durMs = 260.0f) {
  if (d < 0 || d > 12) return;
  float k = easeC(g_dirT);
  g_dirCur[0] += (g_dirTgt[0] - g_dirCur[0]) * k;
  g_dirCur[1] += (g_dirTgt[1] - g_dirCur[1]) * k;
  g_dirTgt[0] = DIRS[d].x;            // 单位向量，幅度在渲染时乘上去
  g_dirTgt[1] = DIRS[d].y;
  g_dirIdx = (int8_t)d;
  g_dirT = 0; g_dirDur = durMs;
}

static inline int faceMoodId() { return g_moodId; }

/* 脖子联动：把"摇头说不"换算成舵机角度偏移（度）。
   曲线和眼睛那个 swingX 完全同源（3.6·e^(-t/38)·min(1,t/5)·sin(0.30t)），
   所以头和眼是一起甩的 —— 这才是同一个动作，不是两套动画各演各的。
   系数 4.0：眼睛那边 3.6 格是"脸的一半宽"，换算成本来只有 5.8°，
   太斯文了看不出在拒绝；放大到峰值约 14°，读起来才像"不"。
   没有舵机（或没接）时它只是个返回 0 的函数，不影响纯屏幕模式。 */
static inline float faceNeckSwingDeg() {
  if (g_nonoT < 0) return 0.0f;
  if (g_moodId != M_NONO && g_moodId != M_NONOBLINK) return 0.0f;
  float t = g_faceT - g_nonoT;
  return 3.6f * expf(-t / 38.0f) * min(1.0f, t / 5.0f) * sinf(t * 0.30f) * 4.0f;
}

/* 竖直轴联动：把"点头"换算成 TILT 舵机的角度偏移（度，低头为正）。
   ★ 曲线与渲染里那段 nodY 逐字同源：
       float k = fmodf(t, 15.0f) / 15.0f;
       nodY = 3.4f * sinf(k * M_PI) * (t < 15 ? 1.0 : 0.72);
     也就是 15 帧一下、共两下、第二下力度 0.72，头低下去和眼睛沉下去
     是同一帧开始、同一帧到底。写成同一个 t（都用 g_nodT 起算），
     以后哪边改了节拍，两边会一起改，不会跑成两套动画。

   为什么是"半正弦"而不是连续 sin：连续 sin 会正负交替，头上下抖四五次，
   那是打嗝不是点头。半正弦首尾精确落在 0，头能干净地停回原位。

   系数 2.9：眼睛那边 3.4 格换算成物理量本来只有 13° 的一半，
   放大到峰值约 9.9° —— SG90 带 1.78 寸屏的云台，10° 已经很明显，
   再大就会顶到壳（TILT 行程比 PAN 窄得多）。

   没有 TILT 舵机时它只是返回 0，纯屏幕模式完全不受影响。 */
static inline float faceNeckNodDeg() {
  if (g_nodT < 0) return 0.0f;
  if (g_moodId != M_NOD) return 0.0f;
  float t = g_faceT - g_nodT;
  if (t > 30.0f) return 0.0f;
  float k = fmodf(t, 15.0f) / 15.0f;
  return 3.4f * sinf(k * (float)M_PI) * (t < 15.0f ? 1.0f : 0.72f) * 2.9f;
}

// ---------------- 云台跟随 ----------------
// 由主循环每帧喂当前 PAN 角（合并版里就是 curPan），不喂就等于 0，行为和以前完全一样。
static inline void faceSetNeckPan(float deg) {
  g_neckPanDeg = clampf(deg, -90.0f, 90.0f);
}

/* 算出该给眼睛加多少格横向偏移。
 * baseDx 是表情自己已经占的位移，用来判断还有没有空间。 */
static inline float neckEyeOffset(float baseDx) {
  float p = g_neckPanDeg;
  if (p == 0) return 0;

  float w = 1.0f / (1.0f + (p * p) / (NECK_REACH * NECK_REACH));

  // 表情自己在演方向的（偷看 / 惊讶 / 带飘浮装饰的六个），只跟 35%，别抢戏
  float own = 1.0f;
  if (g_moodId == M_PEEK || g_moodId == M_SURPRISE ||
      g_moodId == M_CRY  || g_moodId == M_SHY      || g_moodId == M_SPEECHLESS ||
      g_moodId == M_CONFUSED || g_moodId == M_SLEEP || g_moodId == M_THINK) own = 0.35f;

  float off = clampf(p * NECK_GAIN * w * own, -NECK_MAX, NECK_MAX);
  if (fabsf(baseDx + off) > DIR_BUDGET) off = 0;   // 装不下就不加，绝不挤压已有画面
  return off;
}

// ---------------- 眨眼曲线 ----------------
static float blinkCurve(float p) {
  if (p < 0.30f) return easeC(p / 0.30f);
  if (p < 0.42f) return 1.0f;
  return 1.0f - easeC((p - 0.42f) / 0.58f);
}
// 单眼 wink：v14 起不是"眨一下"，而是**持续状态** —— 只要还在 wink，左眼就一直闭着，
// 切到任何别的表情才睁开。所以这里没有周期、没有左右轮换，只有一条 0/1 的平滑逼近。
// 早先是"周期 360 帧、左右眼轮着眨"，看着像在打拍子，不是 wink。
static const float WINK_TAU = 0.88f;     // 每帧残差保留比例：60fps 下约 15 帧（0.25s）走完 85%
// 眼皮式闭合：上缘全程下压，下缘后段才抬
static void blinkShape(const EyeShape& in, float amt, EyeShape& out) {
  if (amt <= 0.002f) { copyShape(out, in); return; }
  float c = 0; int n = 0;
  for (int i = 0; i < EYE_COLS; i++)
    if (in.top[i] <= in.bot[i]) { c += (in.top[i] + in.bot[i]) * 0.5f; n++; }
  if (!n) { copyShape(out, in); return; }
  float cy = c / n;
  float aT = min(1.0f, amt * 1.06f);
  float aB = min(1.0f, powf(amt, 2.6f));
  for (int i = 0; i < EYE_COLS; i++) {
    out.top[i] = in.top[i] + (cy - in.top[i]) * aT;
    out.bot[i] = in.bot[i] + (cy - in.bot[i]) * aB;
    /* 2026-11-26：第二段（只有「尖角 ><」用到）也要跟着合上，
       否则眨眼时主体压成一条线、两条小臂还留在原地，看着像裂开的花。 */
    out.top2[i] = in.top2[i];
    out.bot2[i] = in.bot2[i];
    if (in.top2[i] <= in.bot2[i]) {
      out.top2[i] = in.top2[i] + (cy - in.top2[i]) * aT;
      out.bot2[i] = in.bot2[i] + (cy - in.bot2[i]) * aB;
    }
  }
}

// ---------------- 画一只眼 ----------------
/* kw：横向缩放，1 = 原样。只有"被吓一跳"会传 <1 ——
   纵向拉长必须同时横向收窄，否则那只是"纵向放大"，不像被拽。
   注意 x 的写法 (i-6)*kw：kw=1 时等价于原来的 cx-6+i，一个像素都不变。 */
/* glitchAmp：>0 时逐行绘制并按横条错位（故障表情），0 = 正常的整列一笔。
   之所以在 drawEye 里做而不是像网页那样"整屏拷一份再逐条贴回"：
   这块 MCU 没有第二块 sprite 的内存，读回自己又会染色。
   而故障要撕的基本只有眼睛（其余区域本来全黑），逐行错位是等价且更省的做法。 */
static void drawEye(TFT_eSprite& g, const EyeShape& s, float cx,
                    float dx, float dy, float bright, bool rainbow,
                    float kw = 1.0f, float glitchAmp = 0.0f) {
  int cw = (int)ceilf(PX * kw);
  if (cw < 1) cw = 1;
  int lo = 99, hi = -1; float minTop = 99;
  for (int i = 0; i < EYE_COLS; i++) {
    if (s.top[i] <= s.bot[i]) {
      if (i < lo) lo = i;
      if (i > hi) hi = i;
      if (s.top[i] < minTop) minTop = s.top[i];
    }
  }
  if (hi < 0) return;
  int mT = (int)lroundf(minTop + dy + EYE_CY);

  // 故障用的确定性伪随机：同一条横带、同一帧，永远同一个数（左右眼才对得齐）
  auto bandRnd = [](int band, uint32_t salt) -> float {
    uint32_t h = (uint32_t)band * 2654435761u ^ ((uint32_t)g_glitchSeed * 40503u + salt * 97u);
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return (h & 0xFFFFu) / 65535.0f;
  };

  for (int i = lo; i <= hi; i++) {
    float t = s.top[i], b = s.bot[i];
    if (t > b) continue;
    float edgeK = (i == lo || i == hi) ? 0.58f : 1.0f;
    /* 亚像素定位（和网页 v12 的修法完全一致）：先乘 PX 再取整。
       X 在 11-14 已经改对了，Y 漏了 —— 竖直方向仍然是 lroundf(格号)*PX，
       只能整格跳 4px。眼睛上下浮动、上下瞟、点头、眨眼全在 Y 上，
       这就是"板子上没有网页那么顺"的最后一块短板。
       现在两轴都是 1px 精度，块本身仍是硬边 4px，形状一格没变。 */
    int x  = (int)lroundf((cx + (i - 6.0f) * kw + dx) * PX);
    int yT = (int)lroundf((t + dy + EYE_CY) * PX);
    int yB = (int)lroundf((b + dy + EYE_CY) * PX) + PX;
    if (yB <= yT) continue;

    int t0 = (int)lroundf(t + dy + EYE_CY);   // 格行号，只用于"贴顶/够不够高"这类判断
    int b0 = (int)lroundf(b + dy + EYE_CY);

    if (glitchAmp > 0) {
      int yOff = yT - t0 * PX;                // 让故障横条也吃上亚像素位移
      // 每 2 行算一"条"：条内偏移一致，才看得出是横条错位而不是噪点
      for (int rr = t0; rr <= b0; rr++) {
        int band = rr >> 1;
        if (bandRnd(band, 47) < 0.12f) continue;            // 缺行 → 黑缝
        float d = bandRnd(band, 11) * 2.0f - 1.0f;
        int ox = (int)lroundf(d * d * d * PX * 1.8f * glitchAmp);   // 立方：小位移多、大位移少
        uint16_t c = (rr == t0 && (b0 - t0) > 4)
                     ? glowTone(bright) : eyeTone(bright * edgeK);
        g.fillRect(x + ox, rr * PX + yOff, cw, PX, c);
      }
      continue;
    }

    int y = yT, row = t0;
    /* 2026-11-26：客户那 4 个表情（25~28）去掉顶沿高光。
       网页里它们是纯色块，一颗豆一个色，没有任何亮头；
       这里加高光是为了给老表情的"眼睛"一点玻璃感，对拼豆图纸是多余的一笔。 */
    if ((b0 - t0) > 4 && t0 <= mT + 1 && g_moodId < M_T2A) {   // 顶沿那一行的亮头
      g.fillRect(x, yT, cw, PX, glowTone(bright));
      y = yT + PX; row = t0 + 1;
    }
    if (y >= yB) continue;
    if (rainbow) {
      for (int yy = y; yy < yB; yy += PX) {
        g.fillRect(x, yy, cw, min(PX, yB - yy),
                   rainbowTone((int)lroundf(cx - 6 + i), row));
        row++;
      }
    } else {
      float a = bright * edgeK;
      g.fillRect(x, y, cw, yB - y, eyeTone(a));
    }
  }

  /* 2026-11-26：第二段 —— 尖角「><」同一列上断开的上下两臂。
     其他 25 个表情 top2 = 99 > bot2 = -99，这里第一句就 continue，零开销。
     位置算法和第一段完全一致（含亚像素取整），所以两段严丝合缝。 */
  for (int i = lo; i <= hi; i++) {
    float t2 = s.top2[i], b2 = s.bot2[i];
    if (t2 > b2) continue;
    int x2  = (int)lroundf((cx + (i - 6.0f) * kw + dx) * PX);
    int yT2 = (int)lroundf((t2 + dy + EYE_CY) * PX);
    int yB2 = (int)lroundf((b2 + dy + EYE_CY) * PX) + PX;
    if (yB2 <= yT2) continue;
    g.fillRect(x2, yT2, cw, yB2 - yT2, eyeTone(bright * 0.95f));
  }
}

/* ============ 逐格溶解（网页 drawEyeCellsBlend 的照搬版，稳定）============
   网页原文：
     for (i,r) of A:  if B 也有这一格 → 跳过；否则 k < order01 → 画
     for (i,r) of B:  k >= order01 → 画
   order01 = i/(w-1)*0.74 + r/(h-1)*0.14 + hash(i,r)*0.12
   其中 i / r 是**这只眼自己的图纸下标**（0..w-1），不是屏幕格号。 */
static float dissHash01(int i, int r) {
  uint32_t h = ((uint32_t)i * 73856093u) ^ ((uint32_t)r * 19349663u) ^ 0x9e3779b9u;
  h = (h ^ (h >> 13)) * 1274126177u;
  return (float)((h ^ (h >> 16)) & 0xffffu) / 65535.0f;
}
static float cellOrder01(int i, int r, int w, int h) {
  float a = (w > 1) ? ((float)i / (float)(w - 1)) * 0.74f : 0.0f;
  float b = (h > 1) ? ((float)r / (float)(h - 1)) * 0.14f : 0.0f;
  float v = a + b + dissHash01(i, r) * 0.12f;
  return v > 1.0f ? 1.0f : v;
}
static inline bool cellIn(const EyeShape& s, int i, int r) {
  if (i < 0 || i >= EYE_COLS) return false;
  if (s.top[i] <= s.bot[i] && r >= (int)ceilf(s.top[i]) && r <= (int)floorf(s.bot[i])) return true;
  if (s.top2[i] <= s.bot2[i] && r >= (int)ceilf(s.top2[i]) && r <= (int)floorf(s.bot2[i])) return true;
  return false;
}
static void shapeBounds(const EyeShape& s, int& lo, int& hi, int& rmin, int& rmax) {  lo = 99; hi = -1; rmin = 99; rmax = -99;
  for (int i = 0; i < EYE_COLS; i++) {
    bool a = (s.top[i] <= s.bot[i]), b = (s.top2[i] <= s.bot2[i]);
    if (!a && !b) continue;
    if (i < lo) lo = i;
    if (i > hi) hi = i;
    if (a)  { rmin = min(rmin, (int)ceilf(s.top[i]));  rmax = max(rmax, (int)floorf(s.bot[i])); }
    if (b)  { rmin = min(rmin, (int)ceilf(s.top2[i])); rmax = max(rmax, (int)floorf(s.bot2[i])); }
  }
  if (hi < 0) { lo = 0; hi = 0; rmin = 0; rmax = 0; }
}

/* 这只眼实际占的列中心（格）。12 列的画布中，合格的眼睛应该落在 5.5。
   客户这 4 个图纸里，尖顶 11 列、尖角 8 列，形状本身不是对称落位的，
   直接照抄表格偏移会让两只眼整体偏左 —— 用它自动补正。 */
static float shapeCenterCol(const EyeShape& s) {
  int lo = 99, hi = -1;
  for (int i = 0; i < EYE_COLS; i++) {
    if (s.top[i] <= s.bot[i] || s.top2[i] <= s.bot2[i]) {
      if (i < lo) lo = i;
      if (i > hi) hi = i;
    }
  }
  if (hi < 0) return 5.5f;
  return ((float)lo + (float)hi) * 0.5f;
}

static void drawEyeDissolve(TFT_eSprite& g, const EyeShape& A, const EyeShape& B,
                            float cx, float dx, float dy, float bright, float kw, float k) {
  int cw = (int)ceilf(PX * kw);
  if (cw < 1) cw = 1;
  uint16_t col = eyeTone(bright);

  int loA, hiA, tA, bA, loB, hiB, tB, bB;
  shapeBounds(A, loA, hiA, tA, bA);
  shapeBounds(B, loB, hiB, tB, bB);
  const int wA = hiA - loA + 1, hA = bA - tA + 1;
  const int wB = hiB - loB + 1, hB = bB - tB + 1;

  for (int i = 0; i < EYE_COLS; i++) {
    for (int r = tA; r <= bA; r++) {
      if (!cellIn(A, i, r)) continue;
      int li = i - loA, lr = r - tA;
      if (cellIn(B, loB + li, tB + lr)) continue;         // 两边都有 → 交给 B
      if (k >= cellOrder01(li, lr, wA, hA)) continue;     // 过点就消失
      g.fillRect((int)lroundf((cx + (i - 6.0f) * kw + dx) * PX),
                 (int)lroundf((r + dy + EYE_CY) * PX), cw, PX, col);
    }
  }
  for (int i = 0; i < EYE_COLS; i++) {
    for (int r = tB; r <= bB; r++) {
      if (!cellIn(B, i, r)) continue;
      int li = i - loB, lr = r - tB;
      if (k < cellOrder01(li, lr, wB, hB)) continue;
      g.fillRect((int)lroundf((cx + (i - 6.0f) * kw + dx) * PX),
                 (int)lroundf((r + dy + EYE_CY) * PX), cw, PX, col);
    }
  }
}

// ---------------- 像素位图 ----------------
static const uint8_t HEART_BITS[7] = {
  0b0110110, 0b1111111, 0b1111111, 0b1111111, 0b0111110, 0b0011100, 0b0001000
};
// #ff7ca6 #ff4d7d #ffb3cc #ffd9e6 #ff8fb4 #5cff92 的 RGB565

/* 2026-11-28 22:5x：客户不要实心菱形，要泰拉瑞亚/我的世界骨粉/
   星露谷那种"细长尖角闪光"。参考像素四角星样式重画成 11x11：
   中心一个亮块，四条细刺往上下左右伸出去，刺尖只剩 1px —— 这样才有
   "咻一下划过去"的锐利感，不是圆滚滚的菱形。
   11 位太长放不进 uint8_t，改用 uint16_t。 */
/* 从参考图量化出来的 9x9 纯十字四角星（客户说这版最好，保留）：
      ....#....
      ....#....
      ....#....
      ...###...
      #########
      ...###...
      ....#....
      ....#....
      ....#....
   黑描边不要 —— 屏是黑的，画黑边等于白画。 */
static const uint16_t STAR_BITS[9] = {
  0b000010000,
  0b000010000,
  0b000010000,
  0b000111000,
  0b111111111,
  0b000111000,
  0b000010000,
  0b000010000,
  0b000010000
};
#define STAR_W 9
#define MAX_STAR 10

static const uint8_t Z5_BITS[5] = {
  0b11111, 0b00010, 0b00100, 0b01000, 0b11111
};

// 困惑·问号的笔画点位（圆周采样 + 收尾竖线），运行时按弹簧整体缩放
static const float Q_PTS[34][2] = {
  {32.40f,4.66f},{32.41f,4.42f},{32.45f,4.18f},{32.53f,3.94f},{32.64f,3.73f},{32.78f,3.53f},
  {32.95f,3.35f},{33.14f,3.20f},{33.35f,3.07f},{33.58f,2.98f},{33.81f,2.92f},{34.06f,2.90f},
  {34.30f,2.91f},{34.54f,2.96f},{34.77f,3.04f},{34.99f,3.15f},{35.19f,3.29f},{35.36f,3.46f},
  {35.51f,3.65f},{35.63f,3.87f},{35.72f,4.09f},{35.78f,4.33f},{35.80f,4.57f},{35.79f,4.82f},
  {35.74f,5.06f},{35.66f,5.29f},{35.54f,5.50f},{35.42f,5.78f},{35.30f,6.06f},{35.18f,6.34f},
  {35.06f,6.61f},{34.94f,6.89f},{34.82f,7.17f},{34.70f,7.45f}
};
static const float Q_DOT_X = 34.70f, Q_DOT_Y = 9.05f;
static const float Q_AX = 34.10f, Q_AY = 8.75f;   // 缩放锚点（底部），弹起时往上长
/* 2026-11-25 23:36：位置恢复原样（整屏推之后不需要下移）。 */

// ---------------- 装饰 ----------------
struct HeartP {
  float birth, x0, y0, vy, amp, ph, fr, life;
  float exitA = -1, exitAge = -1;           // 离场时冻结的亮度 / 帧龄
  uint8_t unit, col;
};
static HeartP g_heart[MAX_HEART];
static int   g_heartN = 0;
static float g_heartNext = 0;
// 切走时不是清场，而是"停止撒心 + 停在半空 + 0.3s 淡出"
static float g_heartFade = 1;
static bool  g_heartOn = false;              // 只有真的进过「喜欢」才需要离场淡出

static void spawnHeart(float birth) {
  if (g_heartN >= MAX_HEART) return;
  HeartP& p = g_heart[g_heartN++];
  p.birth = birth;
  float r = rnd01();
  if (r < 0.60f)      p.y0 = 32 + rnd01() * 3;
  else if (r < 0.86f) p.y0 = 18 + rnd01() * 14;
  else                p.y0 = 6  + rnd01() * 12;
  p.vy   = -(0.30f + rnd01() * 0.16f);
  p.life = (p.y0 - 2) / fabsf(p.vy) * 1.18f;
  p.x0   = 2 + rnd01() * 34;
  p.amp  = 0.10f + rnd01() * 0.16f;
  p.ph   = rnd01() * 6.2832f;
  p.fr   = 0.07f + rnd01() * 0.06f;
  /* 2026-11-26 00:22：爱心放大。原来 unit = 2 或 3（整颗 14~21px），
     320×240 的屏上看着太小。改成 4 或 5（28~35px），放大近一倍。
     12 颗全屏时总面积约占屏幕 19%，不会糊。 */
  p.unit = (rnd01() < 0.45f) ? 4 : 5;
  p.col  = (rnd01() < 0.06f) ? 5 : (uint8_t)(rnd01() * 5);
}

static void facePrimeHearts() {
  for (int i = 0; i < 7; i++) spawnHeart(-rnd01() * 60.0f);
}

// 这颗心"因为自己寿命"该有多亮（不含离场淡出）
static float heartAlpha(const HeartP& p) {
  float age = g_faceT - p.birth;
  if (age < 0) return 0;
  float t = age / p.life;
  if (t >= 1) return 0;
  float a = t < 0.16f ? t / 0.16f : (t > 0.58f ? 1 - (t - 0.58f) / 0.42f : 1);
  float y = p.y0 + p.vy * age;
  if (y < 6) a *= max(0.0f, (y - 1) / 5);
  return a;
}

static void updateHearts(float dtF, bool spawn) {
  if (spawn) {
    if (g_heartNext <= 0 && g_heartN < MAX_HEART) {
      spawnHeart(g_faceT);
      g_heartNext = 15 + rnd01() * 16;
    }
    g_heartNext -= dtF;
    // 回收：过期的直接移除（离场阶段不回收，交给淡出）
    for (int i = g_heartN - 1; i >= 0; i--) {
      if (g_faceT - g_heart[i].birth > g_heart[i].life) {
        g_heart[i] = g_heart[--g_heartN];
      }
    }
  }
}

static void drawHearts(TFT_eSprite& g, float fade) {
  if (fade <= 0.01f) return;
  for (int i = 0; i < g_heartN; i++) {
    HeartP& p = g_heart[i];
    float age = g_faceT - p.birth;
    if (age < 0) continue;

    // 离场时把上飘速度降到 1/5：让爱心停在半空慢慢暗下去，
    // 而不是继续飞、飞进眼睛背后被整块遮掉。
    float ae = p.exitAge >= 0 ? p.exitAge + (age - p.exitAge) * 0.20f : age;

    float y = p.y0 + p.vy * ae;
    if (y < -4 || y > 34) continue;
    float x = p.x0 + sinf(ae * p.fr + p.ph) * p.amp * 4;

    float a = (p.exitA >= 0 ? p.exitA : heartAlpha(p)) * fade;
    if (a < 0.02f) continue;

    int px = (int)lroundf(x * PX), py = (int)lroundf(y * PX);
    if (px < -4 * PX || px > SCR_W + 4 * PX) continue;

    // 亮度按 a 缩放（网页是 rgba 透明度，这里换成颜色深浅）
    uint16_t c0 = theme.heart[p.col];
    float k = min(1.0f, a) * 0.95f;
    uint16_t c = rgb565(((c0 >> 11) & 31) / 31.0f * k,
                        ((c0 >> 5) & 63) / 63.0f * k,
                        (c0 & 31) / 31.0f * k);

    int u = p.unit;
    for (int r = 0; r < 7; r++) {
      uint8_t bits = HEART_BITS[r];
      for (int q = 0; q < 7; q++)
        if (bits & (0x40 >> q)) g.fillRect(px + q * u, py + r * u, u, u, c);
    }
  }
}

/* ---------------- 充电星星（照抄爱心运动） ----------------
   跟爱心一样：随机位置、正弦横摆、往上飘、淡入淡出、离场冻结。
   区别：菱形四角星、紫色系、unit 小一号（2~3 格 = 14~21px）。 */
struct StarP {
  float birth, x0, y0, vy, amp, ph, fr, life;
  float exitA = -1, exitAge = -1;
  uint8_t unit, col;
};
static StarP g_star[MAX_STAR];
static int   g_starN = 0;
static float g_starNext = 0;
static float g_starFade = 0;
static bool  g_starOn = false;              // 由主循环按"是否充电"写入
static bool  g_starEver = false;            // 进过充电态才需要离场淡出
static uint16_t STAR_COL[6] = {0};          // 首次用到时算 RGB565（4紫 + 2柔黄）

static void spawnStar(float birth) {
  if (g_starN >= MAX_STAR) return;
  StarP& p = g_star[g_starN++];
  p.birth = birth;
  float r = rnd01();
  /* 星星从眼睛周围冒出来：大部分在眼睛上方一带，少量靠下 */
  if      (r < 0.55f) p.y0 = 30 + rnd01() * 4;
  else if (r < 0.85f) p.y0 = 18 + rnd01() * 12;
  else                p.y0 = 8  + rnd01() * 10;
  p.vy   = -(0.26f + rnd01() * 0.14f);       // 比爱心慢一点点，充电是安静的
  p.life = (p.y0 - 2) / fabsf(p.vy) * 1.10f;
  p.x0   = 3 + rnd01() * 34;
  p.amp  = 0.08f + rnd01() * 0.14f;
  p.ph   = rnd01() * 6.2832f;
  p.fr   = 0.06f + rnd01() * 0.05f;
  p.unit = (rnd01() < 0.55f) ? 2 : 3;    // 9 格 x 2~3px：细尖星 18~27px
  /* 客户：加少许黄。黄只占约 1/4，且两种黄都压暗，别抢紫粉。 */
  {
    float cr = rnd01();
    if      (cr < 0.13f) p.col = 4;          // 奶黄
    else if (cr < 0.24f) p.col = 5;          // 蜜黄
    else                 p.col = (uint8_t)((cr - 0.24f) / 0.76f * 4);  // 紫/白
  }
}

static float starAlpha(const StarP& p) {
  float age = g_faceT - p.birth;
  if (age < 0) return 0;
  float t = age / p.life;
  if (t >= 1) return 0;
  float a = t < 0.18f ? t / 0.18f : (t > 0.55f ? 1 - (t - 0.55f) / 0.45f : 1);
  float y = p.y0 + p.vy * age;
  if (y < 5) a *= max(0.0f, (y - 1) / 4);
  return a;
}

static void updateStars(float dtF, bool spawn) {
  if (spawn) {
    if (g_starNext <= 0 && g_starN < MAX_STAR) {
      spawnStar(g_faceT);
      g_starNext = 18 + rnd01() * 18;         // 比爱心稀一点
    }
    g_starNext -= dtF;
    for (int i = g_starN - 1; i >= 0; i--)
      if (g_faceT - g_star[i].birth > g_star[i].life)
        g_star[i] = g_star[--g_starN];
  }
}

static void drawStars(TFT_eSprite& g, float fade) {
  if (fade <= 0.01f) return;
  if (STAR_COL[0] == 0) {
    STAR_COL[0] = rgb565(0.78f, 0.46f, 1.00f);   // 主紫
    STAR_COL[1] = rgb565(0.95f, 0.82f, 1.00f);   // 淡紫白
    STAR_COL[2] = rgb565(0.55f, 0.30f, 0.92f);   // 深紫
    STAR_COL[3] = rgb565(1.00f, 0.95f, 1.00f);   // 闪白
    /* 2026-11-28：客户要加少许黄，但不能比紫/粉扎眼。
       两种都压低饱和度：奶黄偏白、蜜黄偏暗，混在紫星里只是点缀。 */
    STAR_COL[4] = rgb565(1.00f, 0.96f, 0.55f);   // 奶黄（更纯的黄，红绿都高、蓝压低）
    STAR_COL[5] = rgb565(0.98f, 0.86f, 0.32f);   // 蜜黄（往黄拉，红绿接近、蓝更低）
  }
  for (int i = 0; i < g_starN; i++) {
    StarP& p = g_star[i];
    float age = g_faceT - p.birth;
    if (age < 0) continue;
    float ae = p.exitAge >= 0 ? p.exitAge + (age - p.exitAge) * 0.20f : age;
    float y = p.y0 + p.vy * ae;
    if (y < -4 || y > 34) continue;
    float x = p.x0 + sinf(ae * p.fr + p.ph) * p.amp * 4;
    float a = (p.exitA >= 0 ? p.exitA : starAlpha(p)) * fade;
    if (a < 0.02f) continue;
    int px = (int)lroundf(x * PX), py = (int)lroundf(y * PX);
    if (px < -4 * PX || px > SCR_W + 4 * PX) continue;
    uint16_t c0 = STAR_COL[p.col];
    float k = min(1.0f, a) * 0.95f;
    uint16_t c = rgb565(((c0 >> 11) & 31) / 31.0f * k,
                        ((c0 >> 5) & 63) / 63.0f * k,
                        (c0 & 31) / 31.0f * k);
    int u = p.unit;
    for (int r = 0; r < STAR_W; r++) {
      uint16_t bits = STAR_BITS[r];
      for (int q = 0; q < STAR_W; q++)
        if (bits & (1U << (STAR_W - 1 - q))) g.fillRect(px + q * u, py + r * u, u, u, c);
    }
  }
}

// 睡着·Zzz：三颗由大到小斜向上飘
static void drawZzz(TFT_eSprite& g, float ddx, float ddy, const LiveMood& sh) {
  const float T = 270.0f;
  float cyc = fmodf(g_faceT, T) / T;
  float rise = cyc;
  float fx = clampf(ddx * 0.52f + sh.dx * 0.35f, -1.9f, 1.9f);
  float fy = clampf(ddy * 0.35f + sh.dy * 0.35f, -1.3f, 1.3f);
  float fade = 1.0f;
  if (cyc > 0.76f) fade = max(0.0f, 1 - (cyc - 0.76f) / 0.24f);

  /* 2026-11-25 23:36：位置恢复原样（整屏推之后不需要压）。 */
  const float zx[3] = {29.6f, 32.6f, 35.2f};
  const float zy[3] = {10.0f, 6.6f, 3.7f};
  const float t0[3] = {0.03f, 0.19f, 0.34f};
  const float t1[3] = {0.13f, 0.29f, 0.44f};
  const float un[3] = {3.2f, 2.7f, 2.3f};

  for (int i = 0; i < 3; i++) {
    float a = cyc < t0[i] ? 0 : (cyc < t1[i] ? (cyc - t0[i]) / (t1[i] - t0[i]) : 1);
    a *= fade;
    if (a <= 0.02f) continue;
    float gx = zx[i] + fx + sinf(cyc * 7 + i) * 0.22f;
    float gy = zy[i] - rise + fy;
    if (gy < 0) continue;
    int ox = (int)lroundf(gx * PX), oy = (int)lroundf(gy * PX);   // 1px 精度，飘起来才连
    uint16_t c = iconTone(0.78f, a);           // Zzz：hsla(h,s%,78%,a)
    int u = max(1, (int)lroundf(un[i]));   // 网页是 3.2/2.7/2.3px，浏览器抗锯齿；这里取整成硬边
    for (int r = 0; r < 5; r++) {
      uint8_t bits = Z5_BITS[r];
      for (int q = 0; q < 5; q++)
        if (bits & (0x10 >> q)) g.fillRect(ox + q * u, oy + r * u, u, u, c);
    }
  }
}

/* ============ 生气符号（💢 四钩）============
   2026-11-26 客户《变形试验1》图纸 1:1 提取：7×7 网格、20 颗豆。
   位置照网页 DECOR_ANGER（x=29 格、y=9 格，乘 P 就是像素），在头右上方。
   颜色 #f0453c 红，按 alpha 淡入淡出。 */
static const uint8_t ANGRY_BITS[7] = {
  0b0010100, 0b0010100, 0b1110111, 0b0000000, 0b1110111, 0b0010100, 0b0010100
};

/* 2026-11-26 补动态（照网页 drawPixelMark 一比一换算到 60fps 帧）：
     ① 从中心往外逐颗渗出：最内 0.15s 起，最外 1.05s 起，单颗 0.55s 淡入
     ② 整体呼吸 0.88~1.00，周期约 8.2s（网页 now/1300 的真实周期）
     ③ 每颗豆各自微闪（频率按格子哈希撒开，不同步才像活物）
     ④ 每约 4.4s 整块"沉"一次（窄脉冲，pow 12）
   全部只影响这一颗符号，豆位仍是 20 颗、一格一颗。 */
static float markHash01(int i, int r) {
  uint32_t h = ((uint32_t)i * 73856093u) ^ ((uint32_t)r * 19349663u) ^ 0x9e3779b9u;
  h = (h ^ (h >> 13)) * 1274126177u;
  return (float)((h ^ (h >> 16)) & 0xffffu) / 65535.0f;
}

static float g_markBorn = -1e9f;     // 符号"出生"时刻（帧）
static float g_markSeen = -1e9f;     // 上一次还亮着的时刻（用来判"重新出现"）

/* 2026-11-26：符号改小 + 跟着眼睛走。
   原来按 7×7 格 ×8px = 56px，太大；现在一格只占 4px（PX/2），整块 28×28，
   并且挂在右眼右上方（和汗滴、问号同一套"跟着眼睛动"的坐标），
   眼睛往哪看、头怎么晃，符号一起过去。 */
static void drawAngryMark(TFT_eSprite& g, float alpha, float dx, float dy) {
  if (alpha <= 0.02f) { g_markBorn = -1e9f; g_markSeen = -1e9f; return; }
  if (g_faceT - g_markSeen > 16.0f) g_markBorn = g_faceT;
  g_markSeen = g_faceT;

  const float age = (g_faceT - g_markBorn) / 60.0f;
  const float breathe = 0.88f + 0.12f * sinf(g_faceT * 0.01282f);
  float dipS = sinf(g_faceT * 0.02381f);
  const float dip = 1.0f - 0.22f * powf(max(0.0f, dipS), 12.0f);

  const float bx = EYE_CR + 4.0f + dx;        // 右眼往右 4 格
  const float by = EYE_CY - 8.0f + dy;        // 眼睛上沿再往上 8 格
  const int   U  = PX / 2;                    // 一格 4px → 整块 28×28

  for (int r = 0; r < 7; r++) {
    uint8_t bits = ANGRY_BITS[r];
    for (int q = 0; q < 7; q++) {
      if (!(bits & (0x40 >> q))) continue;
      float ddx = (float)q - 3.0f, ddy = (float)r - 3.0f;
      float dd = sqrtf(ddx * ddx + ddy * ddy);
      float birth = dd * 0.20f + markHash01(q * 7 + r, q + r) * 0.16f;
      float p = (age - birth) / 0.55f;
      if (p <= 0.0f) continue;
      if (p > 1.0f) p = 1.0f;
      float hh = markHash01(q * 31 + r * 17, r * 5 + q);
      float flick = 0.88f + 0.12f * sinf(g_faceT * (0.075f + hh * 0.15f) + hh * 6.2832f);
      float a = alpha * p * breathe * dip * flick;
      if (a <= 0.02f) continue;
      uint16_t c = rgb565(0.94f * a, 0.27f * a, 0.24f * a);
      g.fillRect((int)lroundf((bx + q * 0.5f) * PX), (int)lroundf((by + r * 0.5f) * PX), U, U, c);
    }
  }
}

// 困惑·问号：整只按欠阻尼弹簧缩放，一次弹出来
struct SpringState { float kx, ky, a, y, wob; };
static SpringState qSpring(float t, float period) {
  const float WN = 19.0f / 60.0f, ZETA = 0.50f;
  const float WD = WN * sqrtf(1 - ZETA * ZETA), DZ = ZETA * WN;
  float k = 1 - expf(-DZ * t) * (cosf(WD * t) + (DZ / WD) * sinf(WD * t));
  float j = (k - 1) * 0.22f;
  SpringState s;
  s.kx = k * (1 - j); s.ky = k * (1 + j);
  s.a = 1; s.y = 0; s.wob = 0;
  if (t > 18) {
    float u = t - 18;
    s.wob = 0.42f * expf(-u / 9) * sinf(u * 0.58f);
  }
  float outStart = period - 15;
  if (t >= outStart) {
    float u = min(1.0f, (t - outStart) / 15.0f);
    float sc = 1 - 0.78f * powf(u, 1.25f);
    s.kx *= sc; s.ky *= sc;
    s.a = 1 - powf(u, 1.15f);
    s.y = -1.15f * u;
    s.wob *= 1 - u * 0.6f;
  }
  return s;
}

static void drawQ(TFT_eSprite& g, float kx, float ky, float ox, float oy, float alpha) {
  if (alpha <= 0.02f || kx <= 0.03f || ky <= 0.03f) return;
  int w = max(1, (int)lroundf(PX * kx));
  int h = max(1, (int)lroundf(PX * ky));
  uint16_t c = iconTone(0.74f, alpha);
  for (int i = 0; i < 34; i++) {
    float X = Q_AX + (Q_PTS[i][0] - Q_AX) * kx + ox;
    float Y = Q_AY + (Q_PTS[i][1] - Q_AY) * ky + oy;
    g.fillRect((int)lroundf(X * PX) - (w >> 1),
               (int)lroundf(Y * PX) - (h >> 1), w, h, c);
  }
  uint16_t cd = iconTone(0.93f, alpha);
  g.fillRect((int)lroundf((Q_AX + (Q_DOT_X - Q_AX) * kx + ox) * PX) - (w >> 1),
             (int)lroundf((Q_AY + (Q_DOT_Y - Q_AY) * ky + oy) * PX) - (h >> 1), w, h, cd);
}

// 思考·三点：相位差 1/3 周期，依次抬起并变亮变大
static void drawDots(TFT_eSprite& g, float ox, float oy, float alpha) {
  if (alpha <= 0.02f) return;
  /* 2026-11-25 23:36：基点恢复 5.45（整屏推之后不需要下移）。 */
  const float baseX = 30.40f, baseY = 5.45f, gap = 3.05f;
  for (int k = 0; k < 3; k++) {
    float ph = g_faceT * 0.104f - k * 2.094f;
    float s = max(0.0f, sinf(ph));
    float e = s * s * (3 - 2 * s);
    float x = baseX + k * gap + ox;
    float y = baseY - e * 1.25f + oy;
    float sz = 1.02f + 0.72f * e;
    float a = alpha * (0.52f + 0.48f * e);
    int px = (int)lroundf((x - sz / 2) * PX);
    int py = (int)lroundf((y - sz / 2) * PX);
    int ww = (int)lroundf(sz * PX);
    g.fillRect(px, py, ww, ww, iconTone(0.64f + 0.28f * e, a));
  }
}

// ---------------- v14 新表情的绘制部件 ----------------

/* 死鱼眼：两只 X。
   网页版 W_=6 / H_=11，逐行 2 格横条拼对角线 —— 逐点画会成虚线，横向要 2 格宽才连得上。
   先铺一块黑底：形状是空壳，不铺底会把上一帧的竖条余晖透出来。 */
static void drawDeadX(TFT_eSprite& g, float cx, float dx, float dy) {
  const int W_ = 6, H_ = 11;
  float x0 = cx - W_ * 0.5f + dx;
  float y0 = EYE_CY - H_ * 0.5f + dy;

  g.fillRect((int)lroundf((x0 - 1.2f) * PX), (int)lroundf((y0 - 1.6f) * PX),
             (int)lroundf(PX * (W_ + 2.4f)), (int)lroundf(PX * (H_ + 3.2f)), TFT_BLACK);

  uint16_t c = rgb565(0.588f, 0.588f, 0.588f);      // THEME.dead = #969696
  for (int r = 0; r < H_; r++) {
    float u  = (float)r / (H_ - 1);
    float xa = x0 + W_ * u;            // 左上 → 右下
    float xb = x0 + W_ * (1.0f - u);   // 右上 → 左下
    int yy = (int)lroundf((y0 + r) * PX);
    g.fillRect((int)lroundf((xa - 0.5f) * PX), yy, PX * 2, PX, c);
    g.fillRect((int)lroundf((xb - 0.5f) * PX), yy, PX * 2, PX, c);
  }
}

/* 被吓一跳右上角的感叹号：7 排渐窄矩形 + 一个独立方点。
   半宽 1.0 格 → 0.5 格（整宽 2.0 → 1.0）；排与排之间留 ≥1 格的口子，
   不然缩放后会连成一整根锥形棒；方点也必须跟条尾分开，否则成了"T 字"。
   缩放锚点 (ax, ay) 取最下沿：弹起时往上长，不往眼睛那边挤。 */
static void drawExcl(TFT_eSprite& g, float kx, float ky, float ox, float oy, float alpha) {
  if (alpha <= 0.02f || kx <= 0.03f || ky <= 0.03f) return;
  const float ax = 34.15f, ay = 9.80f;
  const int   N  = 7;
  const float y0 = 2.50f, y1 = 7.05f;

  uint16_t c = rgb565(1.000f * alpha, 0.894f * alpha, 0.471f * alpha);   // #ffe478
  for (int i = 0; i < N; i++) {
    float ra = y0 + (y1 - y0) * i / N;
    float rb = y0 + (y1 - y0) * (i + 1) / N;
    float hw = 1.00f - 0.50f * i / (N - 1);
    float X0 = ax - hw * kx + ox, X1 = ax + hw * kx + ox;
    float Y0 = ay + (ra - ay) * ky + oy, Y1 = ay + (rb - ay) * ky + oy;
    g.fillRect((int)lroundf(X0 * PX), (int)lroundf(Y0 * PX),
               max(1, (int)lroundf((X1 - X0) * PX)),
               max(1, (int)lroundf((Y1 - Y0) * PX) + 1), c);   // +1 盖住排间缝隙
  }
  // 下面那个点：一整块方点（横向不跟着缩，不然会缩成 1px 的点看不出是感叹号）
  float dX = ax + ox, dY = ay + (8.55f - ay) * ky + oy;
  int rw = max(2, (int)lroundf(PX * kx * 0.62f * 2.0f));
  g.fillRect((int)lroundf(dX * PX) - (rw >> 1), (int)lroundf(dY * PX) - (rw >> 1), rw, rw, c);
}

// ---------------- 渲染一帧 ----------------
static void faceRender() {
  TFT_eSprite& g = *g_spr;
  g.fillSprite(TFT_BLACK);

  // 过渡推进
  if (g_moodT < 1) g_moodT = min(1.0f, g_moodT + g_faceStepMs / g_moodDur);
  if (g_dirT  < 1) g_dirT  = min(1.0f, g_dirT  + g_faceStepMs / g_dirDur);

  /* ---- 一次性动作的自动收场 ----
     受惊 / 摇头 / 点头 都是"演完就回默认"，不是会一直挂着的状态。
     判定用 g_moodId（目标表情），跟网页版 moodName 那三段一一对应。
     收手时机都挑在曲线本身的零点上，切走不会掐断半下。 */
  if (g_moodId == M_STARTLE) {
    if (g_startleT < 0) g_startleT = g_faceT;
    else if (g_faceT - g_startleT >= 40) faceSetMood(M_NORMAL);
  } else if (g_moodId != M_NORMAL) {
    g_startleT = -1;
  } else if (g_startleT >= 0 && g_faceT - g_startleT > 70) {
    g_startleT = -1;
  }

  bool isShakeMood = (g_moodId == M_NONO || g_moodId == M_NONOBLINK);
  if (isShakeMood) {
    if (g_nonoT < 0) g_nonoT = g_faceT;
    else if (g_faceT - g_nonoT >= 62) faceSetMood(M_NORMAL);   // sin(t*0.30) 的第 6 个零点
  } else if (g_moodId != M_NORMAL) {
    g_nonoT = -1;
  } else if (g_nonoT >= 0 && g_faceT - g_nonoT > 90) {
    g_nonoT = -1;
  }

  if (g_moodId == M_NOD) {
    if (g_nodT < 0) g_nodT = g_faceT;
    else if (g_faceT - g_nodT >= 32) faceSetMood(M_NORMAL);    // 两下点完（headNod 在 t>30 已归零）
  } else if (g_moodId != M_NORMAL) {
    g_nodT = -1;
  } else if (g_nodT >= 0 && g_faceT - g_nodT > 80) {
    g_nodT = -1;
  }

  LiveMood sh;
  liveMood(sh);

  /* =========================================================
     2026-11-26 客户《变形试验1》前 4 个表情的「会变」部分 —— 1:1 移植，不是自创：
       M_T2A    双 T 1.0s → 尖角 >< 2.6s，循环；在 >< 那段会眨眼
       M_T2C    双 T 1.0s → 尖顶 ^^ 2.6s，循环；在 ^^ 那段会眨眼
       M_CMARK  尖顶 ^^ 静止 + 生气符号（符号的渗/呼吸在 drawAngryMark 里）；^^ 会眨眼
       M_ABLUSH 尖角 >< 静止 + 腮红（网页这个场景没开眨眼，所以不眨）
     网页设置 S.morph='cut'：到点直接换图，不做插值。这里同样硬切。
     眨眼也照网页：2 格高的横杠（箭头 8 格宽、尖顶 11 格宽），约 95ms，直接换。
     ========================================================= */
  if (g_moodId == M_T2A || g_moodId == M_T2C || g_moodId == M_CMARK) {
    static int   seqMood = -1;
    static float seqT0   = 0;
    if (seqMood != (int)g_moodId) { seqMood = (int)g_moodId; seqT0 = g_faceT; }

    const MoodDef* alt = nullptr;
    if (g_moodId == M_T2A) alt = &MOOD_TABLE[M_ABLUSH];   // 尖角 ><
    if (g_moodId == M_T2C) alt = &MOOD_TABLE[M_CMARK];    // 尖顶 ^^

    /* ---------- 一套设计好的节奏（帧，60fps = 1 秒 60 帧）----------
       0 双 T 停        150   2.5s   ← 让人看清"这是双 T"
       1 溶解成另一张    30   0.5s   ← 逐格溶解
       2 另一张停下      54   0.9s
       3 眨一下           6   0.1s   ← 合上就睁开
       4 另一张停下      72   1.2s
       5 再眨一下         6   0.1s
       6 另一张停下      54   0.9s
       7 溶解回双 T      30   0.5s
       一轮 6.7 秒。眨眼放在"另一张脸"的后半段，
       先亮一会儿再眨，不会刚变过来就闭眼（那样像没看清就没了）。 */
    static const float DUR[8] = {150, 30, 54, 6, 72, 6, 54, 30};
    float total = 402.0f;
    float p = fmodf(g_faceT - seqT0, total);
    int st = 0; float acc = 0;
    while (st < 7 && p >= acc + DUR[st]) { acc += DUR[st]; st++; }

    bool blinking = (st == 3 || st == 5);
    bool showAlt  = (alt != nullptr) && (st >= 1 && st <= 6);

    if (g_moodId == M_CMARK) {                 // ^^ + 生气符号：形状不变，只定期眨
      blinking = (fmodf(g_faceT - seqT0, 180.0f) < 6.0f);
      showAlt  = false;
    }

    if (blinking) {
      // 横杠：箭头 8 格宽（第 2~9 列），尖顶 11 格宽（第 1~11 列）
      const int w  = (g_moodId == M_T2C || g_moodId == M_CMARK) ? 11 : 8;
      const int c0 = (w == 11) ? 1 : 2;
      for (int e = 0; e < 2; e++) {
        EyeShape& s = (e == 0 ? sh.L : sh.R);
        for (int i = 0; i < EYE_COLS; i++) {
          s.top[i] = 99; s.bot[i] = -99;
          s.top2[i] = 99; s.bot2[i] = -99;
        }
        for (int i = c0; i < c0 + w && i < EYE_COLS; i++) { s.top[i] = 6; s.bot[i] = 7; }
      }
      g_disK = -1.0f;                 // 眨眼时不做溶解，免得两件事叠一起
    } else {
      // 目标脸：这段的前 1 秒是双 T，之后才换成尖角/尖顶
      const EyeShape* tL = &MOOD_TABLE[g_moodId].L;
      const EyeShape* tR = &MOOD_TABLE[g_moodId].R;
      if (showAlt) { tL = &alt->L; tR = &alt->R; }

      /* 换脸的那一刻：把"上一帧显示的脸"存成溶解起点，进度归零。
         之后 9.6 帧（160ms）里逐格交替，这就是网页的逐格溶解。 */
      static int lastTgt = -999;
      static float disT0 = 0;
      int tgtId = showAlt ? (2000 + (g_moodId == M_T2A ? (int)M_ABLUSH : (int)M_CMARK))
                          : (int)g_moodId;
      if (tgtId != lastTgt) {
        g_disA_L = sh.L; g_disA_R = sh.R;
        lastTgt = tgtId;
        disT0 = g_faceT;
        g_disK = 0.0f;
      }
      if (g_disK >= 0.0f) {
        /* 时长：网页那颗滑块的默认值是 160ms（60~900 可调）。
           160ms 在 39fps 的板子上只有 6 帧，看着像"闪一下"。
           这里取 500ms（30 帧），扫过去的每一格都看得见 —— 参数本身是网页自带的，
           只是把滑块往右推，不是另发明一套。 */
        g_disK = (g_faceT - disT0) / max(6.0f, g_disMs * 0.06f);   // ms → 60fps 帧
        if (g_disK >= 1.0f) g_disK = -1.0f;
      }

      for (int e = 0; e < 2; e++) {
        EyeShape& s = (e == 0 ? sh.L : sh.R);
        const EyeShape& src = (e == 0 ? *tL : *tR);
        copyShape(s, src);
      }
      sh.dx = showAlt ? alt->dx : MOOD_TABLE[g_moodId].dx;
      sh.dy = showAlt ? alt->dy : MOOD_TABLE[g_moodId].dy;
      sh.lx = showAlt ? alt->lx : MOOD_TABLE[g_moodId].lx;
      sh.rx = showAlt ? alt->rx : MOOD_TABLE[g_moodId].rx;
    }
  }

  // 思考：大小眼互换
  if (faceCfg.swapEye && g_moodId == M_THINK && g_moodT >= 1) {
    if (g_thinkEnter < 0) g_thinkEnter = g_faceT;
    float k = (1 - cosf((g_faceT - g_thinkEnter) / 14.0f)) / 2;
    for (int i = 0; i < EYE_COLS; i++) {
      float aT = MOOD_TABLE[M_THINK].L.top[i], aB = MOOD_TABLE[M_THINK].L.bot[i];
      float bT = MOOD_TABLE[M_THINK].R.top[i], bB = MOOD_TABLE[M_THINK].R.bot[i];
      sh.L.top[i] = aT + (bT - aT) * k;
      sh.L.bot[i] = aB + (bB - aB) * k;
      sh.R.top[i] = bT + (aT - bT) * k;
      sh.R.bot[i] = bB + (aB - bB) * k;
    }
    sh.decor = DECOR_SWAP;
  }

  /* 2026-11-26：客户这 4 个表情按实测列中心自动回正。
     之前直接照搬网页的 lx/rx（-1/+1、-0.5/+1.5），但图纸本身偏左半格到一格，
     结果两只眼整体往左歪，怎么调都像"斜视"。这里改成量完再补，谁都不用手算。 */
  if (g_moodId >= M_T2A) {
    sh.lx += 5.5f - shapeCenterCol(sh.L);
    sh.rx += 5.5f - shapeCenterCol(sh.R);
  }

  float dtF = g_faceStepMs * 60.0f / 1000.0f;

  /* 位移 = 单位向量 × 幅度（对齐网页：切表情改的是幅度、转视线改的是方向）。
     幅度单独平滑（0.84^dt，约 0.3s 到位），所以从惊喜切到普通表情时眼睛是
     "慢慢往外走"，不是啪地跳出去；反过来也不会一下子撞到眼眶边。 */
  g_ampTgt = dirAmpFor(g_moodId);
  g_ampCur += (g_ampTgt - g_ampCur) * (1.0f - powf(0.84f, dtF));
  float ux = g_dirCur[0] + (g_dirTgt[0] - g_dirCur[0]) * easeC(g_dirT);
  float uy = g_dirCur[1] + (g_dirTgt[1] - g_dirCur[1]) * easeC(g_dirT);
  float ddx = ux * g_ampCur * g_gazeDamp;
  float ddy = uy * g_ampCur * g_gazeDamp;

  // 偷看：整体缓慢横移，探出→缩回→再探出→停→换边
  // 以前偏移是直接加到 ex 上的，相位落在哪就从哪起跳，从别的表情切进来会瞬移；
  // 切走时又会"啪"地弹回中间。现在偏移单独存成 g_peekOff，目标由相位算、
  // 实际值按时间常数平滑跟随，进出都是连续的。
  float peekTgt = 0;
  if (g_moodId == M_PEEK) {
    if (g_peekEnter < 0) g_peekEnter = g_faceT;
    float pt = fmodf(g_faceT - g_peekEnter, 380.0f) / 380.0f;
    if      (pt < 0.16f) peekTgt = 3.0f * easeC(pt / 0.16f);
    else if (pt < 0.21f) peekTgt = 3.0f - (pt - 0.16f) / 0.05f * 0.7f;
    else if (pt < 0.27f) peekTgt = 2.3f + (pt - 0.21f) / 0.06f * 0.7f;
    else if (pt < 0.46f) peekTgt = 3.0f;
    else if (pt < 0.56f) peekTgt = 3.0f * (1 - (pt - 0.46f) / 0.10f);
    else if (pt < 0.64f) peekTgt = -2.2f * easeC((pt - 0.56f) / 0.08f);
    else if (pt < 0.84f) peekTgt = -2.2f;
    else                 peekTgt = -2.2f * (1 - (pt - 0.84f) / 0.16f);
  }
  g_peekOff += (peekTgt - g_peekOff) * (1.0f - powf(0.80f, dtF));

  /* 摇头：横向摆动，整个头在摆而不是"眼睛在看某处"。
     曲线 3.6·e^(-t/38)·min(1,t/5)·sin(0.30t)：起手 5 帧渐入（不然第一下是硬切），
     之后指数衰减，约 62 帧（1.04s）走完三个来回。
     同时用 g_shakeMix 把"视线偏移"压掉 —— 不压的话，眼睛是斜着甩，
     看着像在瞟，不像摇头。0.45 取刻意快：3 帧压掉 91%，67ms 就归中。 */
  float swingX = 0;
  if (isShakeMood && g_nonoT >= 0) {
    float t = g_faceT - g_nonoT;
    swingX = 3.6f * expf(-t / 38.0f) * min(1.0f, t / 5.0f) * sinf(t * 0.30f);
  }
  g_shakeMix += ((isShakeMood ? 1.0f : 0.0f) - g_shakeMix) * (1.0f - powf(0.45f, dtF));
  float baseEx = ddx + g_peekOff;                 // 表情自带的视线
  /* 2026-11-27 晚：脖子补偿也要乘 g_gazeDamp。
     不然聊天时头一转，左上角那只小眼会被"补偿"着推走几格，就不叫钉死了。 */
  float ex = (baseEx + neckEyeOffset(baseEx) * g_gazeDamp) * (1.0f - g_shakeMix) + swingX;

  // 自动眨眼
  // 闭眼(blink)、睡着(sleep)、摇头 本身就是一条横线/一直在甩，再叠眨眼很别扭。
  /* 2026-11-26：客户那 4 个表情里，前三个（t2a/t2c/cmark）的眨眼是"横杠硬切"，
     由上面的序列块自己管，这里必须排除掉通用的"慢慢压扁"，否则两套会打架。 */
  bool eyesShut = (g_moodId == M_BLINK || g_moodId == M_SLEEP || isShakeMood ||
                   g_moodId == M_T2A || g_moodId == M_T2C || g_moodId == M_CMARK);
  if (faceCfg.blink && !eyesShut) {
    g_nextBlink -= g_faceStepMs * 60.0f / 1000.0f;
    if (g_nextBlink <= 0 && g_blinkPhase < 0) {
      g_blinkPhase = 0;
      g_doubleBlink = (rnd01() < 0.20f) ? 1 : 0;
    }
    if (g_blinkPhase >= 0) {
      g_blinkPhase += g_faceStepMs * 60.0f / 1000.0f / 24.0f;
      if (g_blinkPhase >= 1) {
        g_blinkPhase = -1; g_blinkAmt = 0;
        if (g_doubleBlink > 0) { g_doubleBlink--; g_nextBlink = 8; }
        else g_nextBlink = 150 + (int)(rnd01() * 210);
      } else {
        g_blinkAmt = blinkCurve(g_blinkPhase);
      }
    }
  } else {
    g_blinkAmt = 0; g_blinkPhase = -1;
    // 退出闭眼表情时重新掷计时，避免一睁眼立刻补眨一下
    if (eyesShut) g_nextBlink = 150 + (int)(rnd01() * 210);
  }

  /* 亮度恒定。原来这里有个"呼吸"（0.84~1.00 慢正弦，1.6 秒一轮），
     在 1.8 寸屏上看着像屏幕在闪，已经去掉（网页 v14.4 同步）。 */
  float bright = 1.0f;

  /* ---- 抖动 ----
     晕（DECOR_SHAKE）：0.9 格，规则小幅晃。生气二级沿用同一档。 */
  float jx = 0, jy = 0;
  if (sh.decor == DECOR_SHAKE) {
    jx = (rnd01() - 0.5f) * 0.9f;
    jy = (rnd01() - 0.5f) * 0.9f;
  }

  float winkL = 0, winkR = 0;
  float sqL = g_blinkAmt, sqR = g_blinkAmt;

  if (sh.decor == DECOR_SHY) {
    float v = max(0.0f, sinf(g_faceT / 72.0f));
    float m = powf(v, 8) * 0.20f;
    sqL = sqR = min(0.95f, g_blinkAmt + m);
  }
  if (sh.decor == DECOR_SMUG) {
    float v = max(0.0f, sinf(g_faceT / 45.0f));
    float m = powf(v, 14) * 0.42f;
    sqL = min(0.95f, g_blinkAmt + m);
    sqR = min(0.95f, g_blinkAmt + m * 1.15f);
  }
  if (sh.decor == DECOR_CONFUSED) {
    sh.ldy = sinf(g_faceT / 58.0f) * 0.85f;
    sh.rdy = sinf(g_faceT / 79.0f + 1.7f) * 0.85f;
  }
  /* wink = 持续闭左眼的状态，不是"眨一下"。
     目标只看 g_moodId（目标表情），不看 sh.decor（插值中的表情）——
     decor 要过半才翻面，用它的话切走那半程左眼还死死闭着，翻面那一帧才弹开，就是硬切。
     0.88^dt 指数逼近：60fps 下约 15 帧（0.25s）走完 85%。
     切进来是上眼皮一路盖下来，切走是一路抬起来，两头都不跳格。 */
  {
    float winkGoal = (g_moodId == M_WINK) ? 1.0f : 0.0f;
    g_winkHold += (winkGoal - g_winkHold) * (1.0f - powf(WINK_TAU, dtF));
    if (g_winkHold < 0.004f) g_winkHold = 0;
    winkL = g_winkHold;                       // 只闭左眼（WINK 的语义就是单眼）
  }

  EyeShape L, R;
  blinkShape(sh.L, min(1.0f, sqL + winkL), L);
  blinkShape(sh.R, min(1.0f, sqR + winkR), R);

  // ---- 爱心先画，压在最底层 ----
  // 判定用 g_moodId（目标表情）而不是 sh.decor（插值中的表情）：
  // decor 是"过半才翻面"的，用它会让前半程还满亮度飘、后半程才开始淡，中间有个断点。
  if (g_moodId == M_LOVE && faceCfg.heart) {
    g_heartOn = true;
    g_heartFade = min(1.0f, g_heartFade + dtF * 0.060f);          // 淡入 ≈ 0.28s
    for (int i = 0; i < g_heartN; i++) { g_heart[i].exitA = -1; g_heart[i].exitAge = -1; }
    updateHearts(dtF, true);
  } else if (g_heartOn && g_heartN > 0) {
    g_heartFade = max(0.0f, g_heartFade - dtF * 0.055f);          // 淡出 ≈ 0.30s
    for (int i = 0; i < g_heartN; i++) {
      if (g_heart[i].exitA < 0) {                                 // 离场第一帧：把亮度钉住
        float own = heartAlpha(g_heart[i]);
        if (own > 0.01f) { g_heart[i].exitA = max(own, 0.45f); g_heart[i].exitAge = g_faceT - g_heart[i].birth; }
      }
    }
  }
  if (g_heartOn && g_heartN > 0) {
    drawHearts(g, g_heartFade);
    if (g_heartFade <= 0) { g_heartN = 0; g_heartOn = false; }    // 淡干净了才真正回收
  }

  /* ---- 充电星星：跟爱心同一套淡入淡出，只是触发条件换成"在充电" ---- */
  if (g_starOn) {
    g_starEver = true;
    g_starFade = min(1.0f, g_starFade + dtF * 0.050f);            // 淡入 ≈ 0.33s
    for (int i = 0; i < g_starN; i++) { g_star[i].exitA = -1; g_star[i].exitAge = -1; }
    updateStars(dtF, true);
  } else if (g_starEver && g_starN > 0) {
    g_starFade = max(0.0f, g_starFade - dtF * 0.045f);            // 淡出 ≈ 0.37s
    for (int i = 0; i < g_starN; i++) {
      if (g_star[i].exitA < 0) {
        float own = starAlpha(g_star[i]);
        if (own > 0.01f) { g_star[i].exitA = max(own, 0.45f); g_star[i].exitAge = g_faceT - g_star[i].birth; }
      }
    }
  }
  if (g_starEver && g_starN > 0) {
    drawStars(g, g_starFade);
    if (g_starFade <= 0) { g_starN = 0; g_starEver = false; }
  }

  /* ---- 点头：只改纵向位移，不改眼形 ----
     读的是"脖子在动"，跟摇头（改横向 ex）是同一套思路的竖版。
     曲线是"半个正弦"而不是连续 sin：连续 sin 会正负交替，眼睛上下抖四五次，
     那是打嗝不是点头。一下 = sin(kπ)，首尾精确落在 0；15 帧一下、共两下，
     第二下力度 0.72（真人点头第二下都会轻一点）。 */
  float nodY = 0;
  if (g_moodId == M_NOD && g_nodT >= 0) {
    float t = g_faceT - g_nodT;
    if (t <= 30.0f) {
      float k = fmodf(t, 15.0f) / 15.0f;
      nodY = 3.4f * sinf(k * (float)M_PI) * (t < 15.0f ? 1.0f : 0.72f);
    }
  }

  /* ---- 被吓一跳：果冻拉长（66 帧时间轴）----
       p  0~10  猛拉长（easeOutBack，冲到 1 再收住）
       p 10~40  保持超长 —— 这 0.5 秒是"瞪着你"的时间
       p 40~50  快速收回（同时 g_moodId 已回 normal，形状 26→14 格一起缩）
       p 50~57  继续压到 -0.45：比默认还扁，这是"橡皮筋弹回来"的关键
       p 57~66  弹回 0
     sy=1.22 → 26×1.22 = 31.7 格（屏幕 32 格，刚好填满不截断；
                再高就顶出框，两端被切平，反而像断掉的荧光管）
     kw=0.80 → 纵向拉长必须横向收窄，否则只是"纵向放大"，不像被拽。 */
  float jbKW = 1.0f, jbY = 0.0f;
  if (sh.decor == DECOR_JBLOB && g_startleT >= 0) {
    float p = g_faceT - g_startleT;
    float inf;
    if (p < 10.0f) {
      float k = p / 10.0f, c1 = 1.3f, c3 = c1 + 1.0f;
      inf = 1.0f + c3 * powf(k - 1, 3) + c1 * powf(k - 1, 2);
    } else if (p < 40.0f) {
      inf = 1.0f;
    } else if (p < 50.0f) {
      float k = (p - 40.0f) / 10.0f; inf = 1.0f - k * k * (3.0f - 2.0f * k);
    } else if (p < 57.0f) {
      float k = (p - 50.0f) / 7.0f;  inf = -0.45f * k * k * (3.0f - 2.0f * k);
    } else if (p < 66.0f) {
      float k = (p - 57.0f) / 9.0f;  inf = -0.45f * (1.0f - k) * (1.0f - k);
    } else {
      inf = 0.0f;
    }
    float sy = 1.0f + 0.22f * inf;
    jbKW = 1.0f - 0.20f * inf;
    jbY  = -1.1f * inf;
    for (int i = 0; i < EYE_COLS; i++) {
      L.top[i] *= sy; L.bot[i] *= sy;
      R.top[i] *= sy; R.bot[i] *= sy;
    }
  }

  /* ---- 故障：横条错位 ----
     不是"晕"那种整体小幅晃，是画面本身被切断重接。
     90 帧（1.5s）一轮里炸三段（0~10% / 38~46% / 74~80%）—— 一次炸太久像在抖，
     短促几下才像"接触不良"。每 2 帧才换一次切片：每帧都换的话错位全糊成噪点，
     "横条"这个结构就读不出来了。 */
  float glitchAmp = 0;
  if (sh.decor == DECOR_GLITCH) {
    float ph = fmodf(g_faceT, 90.0f) / 90.0f;
    bool burst = ph < 0.10f || (ph > 0.38f && ph < 0.46f) || (ph > 0.74f && ph < 0.80f);
    if (burst) { g_glitchSeed = floorf(fmodf(g_faceT, 90.0f) * 0.5f); glitchAmp = 1.0f; }
  }

  bool rb = (sh.decor == DECOR_RAINBOW && g_moodT > 0.35f);
  float eyeDY = ddy + sh.dy + jy + jbY + nodY;
  if (g_disK >= 0.0f && (g_moodId == M_T2A || g_moodId == M_T2C)) {
    // 换脸那 160ms：旧脸逐格消失、新脸逐格出现
    drawEyeDissolve(g, g_disA_L, L, EYE_CL + sh.lx, ex + sh.dx + jx, eyeDY + sh.ldy, bright, jbKW, g_disK);
    drawEyeDissolve(g, g_disA_R, R, EYE_CR + sh.rx, ex + sh.dx + jx, eyeDY + sh.rdy, bright, jbKW, g_disK);
  } else {
    drawEye(g, L, EYE_CL + sh.lx, ex + sh.dx + jx, eyeDY + sh.ldy, bright, rb, jbKW, glitchAmp);
    drawEye(g, R, EYE_CR + sh.rx, ex + sh.dx + jx, eyeDY + sh.rdy, bright, rb, jbKW, glitchAmp);
  }

  // ---- 故障 · 信号溢出：3 道白线 ----
  if (glitchAmp > 0) {
    uint16_t wc = rgb565(0.90f * 0.55f, 1.0f * 0.55f, 0.94f * 0.55f);
    for (int i = 0; i < 3; i++) {
      float h = (sinf(g_glitchSeed * 11.0f + i * 3.7f) * 43758.5f);
      h = h - floorf(h);                                   // 伪随机 0~1
      int ly = (int)lroundf(h * SCR_H / PX) * PX;
      g.fillRect(0, ly, SCR_W, PX, wc);
    }
  }

  /* ---- 死鱼眼：形状是空壳，drawEye 一个像素都没画，这里把两只 X 补上 ----
     位移跟正常眼睛完全同一套，所以它照样能被时钟方向指挥、被云台带着瞟。 */
  if (sh.decor == DECOR_DEAD) {
    drawDeadX(g, EYE_CL + sh.lx, ex + sh.dx + jx, eyeDY + sh.ldy);
    drawDeadX(g, EYE_CR + sh.rx, ex + sh.dx + jx, eyeDY + sh.rdy);
  }

  /* ---- 被吓一跳 · 右上角感叹号 ----
     符号比眼睛晚半拍冒出来（decor 在过渡到一半才上线），这个"晚"是对的：
     先被吓，才看见"!"。
     生命周期：弹簧走完（约 22 帧）后再停 6 帧，然后用 12 帧退场，共约 0.6 秒。
     它是那一下的爆点，不是状态，必须自己退场 —— 一直挂着像画面卡住了。
     眼睛该一直保持受惊形状，符号不该。 */
  if (sh.decor == DECOR_JBLOB) {
    if (g_exEnter < 0) g_exEnter = g_faceT;
    float t = max(0.0f, g_faceT - g_exEnter);
    float out = (g_moodId == M_STARTLE)
                ? min(1.0f, max(0.0f, (34.0f - t) / 12.0f))
                : max(0.0f, 1.0f - g_moodT * 2.2f);
    if (out > 0.01f) {
      const float WN = 26.0f / 60.0f, ZT = 0.42f;
      float WD = WN * sqrtf(1.0f - ZT * ZT), DZ = ZT * WN;
      float k = 1.0f - expf(-DZ * t) * (cosf(WD * t) + (DZ / WD) * sinf(WD * t));
      float jj = (k - 1.0f) * 0.30f;                       // 纵向拉长、横向收窄，才像"惊"
      float kx = max(0.0f, k * (1.0f - jj)), ky = max(0.0f, k * (1.0f + jj));
      // 落稳后一次快速左右抖，像被人拍了一下还在晃
      float wob = (t > 12.0f) ? 0.55f * expf(-(t - 12.0f) / 9.0f) * sinf((t - 12.0f) * 0.95f) : 0.0f;
      drawExcl(g, kx, ky, wob + ex * 0.18f + sh.dx * 0.5f, ddy * 0.20f + sh.dy * 0.4f, out);
    }
  } else {
    g_exEnter = -1;                       // 离开就复位，下次进来重新计时
  }

  // ---- 生气符号（四钩）----
  /* 2026-11-26：跟着表情过渡淡入（g_moodT 0→1），切走时立刻消失。 */
  if (sh.decor == DECOR_ANGRY_MARK) drawAngryMark(g, g_moodT, ddx, ddy);

  // ---- 泪滴 ----
  if (sh.decor == DECOR_TEAR) {
    float cyc = fmodf(g_faceT, 96.0f) / 96.0f;
    for (int k = 0; k < 2; k++) {
      float ph = fmodf(cyc + k * 0.5f, 1.0f);
      if (ph > 0.8f) continue;
      float y0 = EYE_CY + sh.dy + 6;
      /* 2026-11-25 23:36：恢复 7 格下落（整屏推之后不需要缩短）。 */
      float y = y0 + ph * 7;
      float a = 0.92f - 0.55f * (ph / 0.8f);
      uint16_t c = rgb565(theme.tearR * a, theme.tearG * a, theme.tearB * a);
      for (int e = 0; e < 2; e++) {
        float cx = (e == 0 ? EYE_CL : EYE_CR) - 0.5f;
        g.fillRect((int)lroundf((cx + ddx) * PX), (int)lroundf(y * PX),
                   PX * 2, PX * 3, c);
      }
    }
  }

  // ---- 害羞腮红 ----
  if (sh.decor == DECOR_SHY) {
    uint16_t c = rgb565(theme.blushR * 0.85f, theme.blushG * 0.85f, theme.blushB * 0.85f);
    for (int e = 0; e < 2; e++) {
      float cx = (e == 0 ? EYE_CL - 3.8f : EYE_CR + 0.8f);
      g.fillRect((int)lroundf((cx + ex) * PX),
                 (int)lroundf((EYE_CY + 7.6f + sh.dy) * PX), PX * 3, PX, c);
    }
  }

  // ---- 腮红（客户图纸 ablush：两颊各 2×2 粉块，位置同网页 left=6 / right=33、row=20）----
  if (sh.decor == DECOR_BLUSH) {
    uint16_t c = rgb565(theme.blushR, theme.blushG, theme.blushB);
    const float bx[2] = { EYE_CL - 8.0f, EYE_CR + 7.0f };
    for (int e = 0; e < 2; e++)
      for (int r = 0; r < 2; r++)
        for (int q = 0; q < 2; q++)
          g.fillRect((int)lroundf((bx[e] + q + ex) * PX),
                     (int)lroundf((EYE_CY + 4.0f + r + sh.dy) * PX), PX, PX, c);
  }

  // ---- Zzz ----
  if (sh.decor == DECOR_ZZZ && faceCfg.zzz) drawZzz(g, ddx, ddy, sh);

  // ---- 汗滴 ----
  if (sh.decor == DECOR_SWEAT && faceCfg.sweat) {
    float cyc = fmodf(g_faceT, 150.0f) / 150.0f;
    float bx = EYE_CR + 5 + ddx;
    float by = EYE_CY - 8 + cyc * 5;
    float a = cyc < 0.75f ? 0.95f : 0.95f * (1 - (cyc - 0.75f) / 0.25f);
    uint16_t c = rgb565(theme.sweatR * a, theme.sweatG * a, theme.sweatB * a);
    g.fillRect((int)lroundf(bx * PX), (int)lroundf(by * PX), PX, PX, c);
    g.fillRect((int)lroundf((bx - 1) * PX), (int)lroundf((by + 1) * PX), PX * 3, PX * 2, c);
  }

  // ---- 困惑 · 问号 ----
  if (sh.decor == DECOR_CONFUSED && faceCfg.qmark) {
    if (g_qEnter < 0) g_qEnter = g_faceT;
    static const float QCYC[5] = {152, 206, 168, 232, 188};
    static const float QTOT = 946;
    float tt = fmodf(g_faceT - g_qEnter, QTOT);
    if (tt < 0) tt += QTOT;
    int idx = 0; float acc = 0;
    while (idx < 5 && tt >= acc + QCYC[idx]) { acc += QCYC[idx]; idx++; }
    if (idx > 4) idx = 4;
    float local = tt - acc;
    float period = QCYC[idx];

    SpringState st = qSpring(local, period);
    float outA = (g_moodId == M_CONFUSED) ? 1.0f : max(0.0f, 1 - g_moodT * 2.2f);
    if (st.a > 0.01f && outA > 0) {
      drawQ(g, st.kx, st.ky, ddx * 0.46f + st.wob, ddy * 0.32f + st.y, st.a * outA);
    }
  }

  // ---- 思考 · 三点 ----
  if (sh.decor == DECOR_SWAP && faceCfg.dots) {
    float outA = (g_moodId == M_THINK) ? 1.0f : max(0.0f, 1 - g_moodT * 2.2f);
    if (outA > 0) drawDots(g, ddx * 0.42f, ddy * 0.28f + sinf(g_faceT / 53.0f) * 0.16f, outA);
  }
}
