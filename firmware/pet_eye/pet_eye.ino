// ===========================================================
//  pet_eye.ino  —  桌宠像素眼睛 · ESP32 烧录版
//
//  硬件：ESP32-S3 + ST7735S 1.8" (128x160, 8pin SPI)
//  接线：SCK=12  MOSI=11  CS=10  DC=9  RES=8  BLK=7
//  内存：一帧 160x128x2 = 40KB，全部放内部 RAM
//
//  串口（115200）调试命令：
//    m <名字|序号>   切表情   例：m love / m 11
//    d <0-12>        切视线   时钟十二向：0 中 1 十二点 2 一点 3 两点 4 三点
//                             5 四点 6 五点 7 六点 8 七点 9 八点 10 九点 11 十点 12 十一点
//    b <0|1>         自动眨眼开关
//    h <0-360>       色相     默认 146（青绿）
//    l <0.4-1.3>     亮度
//    i               打印当前状态
//    ?               帮助
// ===========================================================
#include <Esp.h>
#include "font_bin.h"   /* 16x16 中文点阵（GB2312 6883 字），源 1.4MB 但只占 flash ~220KB */
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "pet_face.h"
#include "../../shared/servo_drv.h"
#include <FFat.h>   /* 10MB ffat 分区（0x610000，0x9E0000）。fs_probe 已实测可挂载 */
#include <Preferences.h>  /* 蓝牙禁用标记改存 NVS：这个板子的 FAT 分区现在写不进去 */
#include <WiFi.h>   /* 只用来做"射频体检"：扫一次 AP 就知道天线和前端好不好 */
#include <WiFiClientSecure.h>   /* 接 DeepSeek 要 TLS */
#include <HTTPClient.h>
#include <ArduinoJson.h>        /* POST 的 body 和回来的 JSON 都用它拼/拆，别手写 */

/* ---------------- 蓝牙（BLE）----------------
   用 Nordic UART Service（NUS）——这不是我发明的协议，是行业里"蓝牙串口"
   的通用壳子，UUID 全世界统一。好处是手机上随便一个蓝牙串口 App
   （Serial Bluetooth Terminal / nRF Connect / LightBlue）连上就能发文本命令，
   跟电脑上串口敲的一模一样，不用我另写一个 App。

   为什么命令要"过一道队列"而不是直接在蓝牙回调里改表情：
   蓝牙回调跑在另一个任务（另一个线程）里，跟渲染任务同时动 g_moodId /
   g_cur / g_tgt 会打架 —— 表现是偶尔闪一下怪形状，或者卡在半截。
   所以回调只把字节塞进环缓冲，主循环再拿出来当普通命令执行，全程单线程。 */
#define BLE_NAME    "PetEye"
#define NUS_SERVICE "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
#define NUS_RX      "6e400002-b5a3-f393-e0a9-e50e24dcca9e"   // 手机 → 板子
#define NUS_TX      "6e400003-b5a3-f393-e0a9-e50e24dcca9e"   // 板子 → 手机（通知）

#define RING_SZ 256
static char            g_ring[RING_SZ];
static volatile uint16_t g_rHead = 0, g_rTail = 0;
static portMUX_TYPE    g_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool   g_bleConnected = false;
static volatile bool   g_bleJustIn    = false;   // 刚连上（主循环处理完清零）
static volatile bool   g_bleJustOut   = false;   // 刚断开
static volatile bool   g_bleReset     = false;   // 连接状态变了，丢弃残留半条命令
static volatile uint32_t g_bleRxMs    = 0;       // 最后一次收到字节的时刻（用于无换行的命令补刀）
static BLECharacteristic *g_txChar = nullptr;

static String g_reply;   // 本次命令要回给手机的话

// ---------------- 引脚 ----------------
#define PIN_SCK   12
#define PIN_MOSI  11
#define PIN_CS    10
#define PIN_DC     9
#define PIN_RST   18
#define PIN_BLK    7
#define PIN_NECK  14        // 云台舵机信号（黄线）· 水平 PAN
#define PIN_TILT   8        // 云台舵机信号（黄线）· 竖直 TILT（RST占用18后换到这里）
#define PIN_TOUCH 13        // 头顶触摸板 OUT（TTP223，3V3 供电，高有效）
#define PIN_TOUCH2 17       // 下巴触摸板 OUT（第二个 TTP223）
                            /* 为什么是 17：18 是 TILT 舵机，13 已给头顶，
                               17 就在 18 上面一根，空着且不是启动脚。 */

/* 板载 BOOT 键（GPIO 0，按下为 LOW）。2026-12-06 加：
   不接屏幕、不配 WiFi 也能立刻看到"眼睛缩到左上角 + 下面打字"的效果。
   短按一下换一句，循环播放。注意：开机时按住 BOOT 会进下载模式，那是芯片
   出厂固化的行为，运行时短按不受影响。 */
#define PIN_BOOT   0

/* 启动保护变量（必须放在 setup 与命令处理之前，否则 C++ 报未声明） */
/* ==================== 启动保护（防"蓝牙崩溃 → 无限重启"） ====================
   背景：2026-11-15 晚，带蓝牙的固件在初始化蓝牙时崩溃，板子每 1.5 秒重启一次。
   因为崩在 setup 早期，屏幕反复白屏黑屏、USB 反复掉线，最后连新固件都烧不进去。

   这层保护的原理：RTC 内存（RTC_NOINIT_ATTR）在软复位时**不清零**。
   每次启动先 +1；只有蓝牙顺利起来才清零。
   如果连续 3 次都没走到"蓝牙起来"那一步，就认定这次启动有毒，
   直接跳过蓝牙，让眼睛和舵机先活下来 —— 用户永远能看见一双眼睛，而不是白屏。
   串口发 K 可以清计数并重启，重新试一次。

   这条保护比"查清 bug"更重要：先保证不把用户的东西搞成砖。
   ========================================================================== */
RTC_NOINIT_ATTR static uint32_t g_bootMagic;
RTC_NOINIT_ATTR static uint32_t g_bootCount;
/* 上次蓝牙初始化走到第几步。这个变量是整个诊断的核心：
   崩溃时串口会掉线、最后几条日志会丢，但 RTC 内存不会丢。
   下次启动把它打出来，就知道上次死在 1~9 的哪一步 —— 不依赖崩溃瞬间的日志。 */
RTC_NOINIT_ATTR static uint32_t g_bleStep;
#define BOOT_MAGIC 0xB1E5AFE1u
static bool g_bleSkipped = false;

/* ---- "蓝牙起不来"标记：存在 NVS 里，不存 FAT ----
   2026-11-16 换的。原因：这块板子的 FAT 分区现在一个文件都建不了
   （能挂上、10MB 全空、格式化也失败），写进去的 flag 等于没写。
   NVS 相反：连着崩了十几次、复位十几次，ble_lean 的计数一次都没丢。
   结论：这种"断电也不能丢"的小标记，NVS 比 FAT 可靠得多。 */
static bool nvsNobleFlag() {
  Preferences p;
  if (!p.begin("peteye", true)) return false;   // true = 只读
  bool v = (p.getUChar("noble", 0) == 1);
  p.end();
  return v;
}
static void nvsNobleSet(uint8_t v) {
  Preferences p;
  if (!p.begin("peteye", false)) return;
  p.putUChar("noble", v);
  p.end();
}

/* ---- 启动尝试次数：RTC 为主，NVS 兜底 ----
   2026-11-16 加的补丁。原来的计数只存在 RTC_NOINIT 里，指望"软复位不清零"。
   但这块板子的 RTC 内存**在崩溃复位时会被随机清掉**（实测出现过 magic 对不上、
   计数归零），于是一旦蓝牙每次都在 enable 里崩，"连崩 3 次就保护"这条永远触发
   不了 —— 串口发一次 K 就可能变成无限白屏重启。
   NVS 相反：连崩十几次、复位十几次，一个字节都没丢。所以让它兜底。 */
static uint8_t nvsTryGet() {
  Preferences p;
  if (!p.begin("peteye", true)) return 0;
  uint8_t v = p.getUChar("tryn", 0);
  p.end();
  return v;
}
static void nvsTrySet(uint8_t v) {
  Preferences p;
  if (!p.begin("peteye", false)) return;
  p.putUChar("tryn", v);
  p.end();
}
                            /* 为什么是 18 而不是 13：PINOUT.md 里 13 是 TB6612 的 BIN2
                               （底盘右轮方向），18 才是留给 TILT 的。13 现在空着，
                               但一旦接上底盘就撞车，别图省事。 */

/* 脖子（云台）角度。范围先卡保守一点：30~150，中间 90 是正前方。
   机械行程还没标定，宁可在里头活动，也别让舵机顶着壳一直较劲（会发热）。 */
#define NECK_MIN  30
#define NECK_MAX  150
#define NECK_HOME 90        /* PAN 还没标定，平视暂定 90。标完要改这里 */
static float g_neckPos = 90.0f;   // 实际正在输出的角
static float g_neckTgt = 90.0f;   // 想去的角
static uint32_t g_nextNeck = 0;   // 下次"东张西望"的时刻

/* 竖直轴（TILT）
   ★ 2026-11-15 21:45 真机标定结果：抬头 23 / 平视 62 / 低头 118，行程 95°。
   ★ 方向反直觉：**数值越大越低头**，平视落在 62 而不是 90 ——
     这是舵机臂装配角度决定的，别按"90 一定是水平"去想。
   ★ 这三个数必须跟 /servo.cfg 里的值保持一致：
     万一 FAT 挂了、或者用户敲了 c d 删文件，就会回落到这里。
     如果这里还写着老的 62/90/118，删文件之后会变成
     "抬不了头（下限被卡在平视点）+ 默认低头 28°" 的怪状态。 */
#define TILT_MIN   23
#define TILT_MAX  118
#define TILT_HOME  62
#define TILT_DOWN_SIGN  (+1)
  /* 低头方向。装法不同舵机转向相反，第一次试的时候如果"点头"变成"抬头"，
     把这里改成 (-1) 就行，不用动别的地方。2026-11-15 实测 +1 是对的。 */
static float g_tiltPos = 90.0f;
static float g_tiltTgt = 90.0f;
static uint32_t g_greetAt = 0;    // 蓝牙连上后"点头→笑"的换脸时刻（0 = 没在打招呼）

/* ================= /servo.cfg：把限位从源码搬进文件 =================
   为什么要有这一层：
     03-舵机标定.md 量出 lo/home/hi 之后，改的是 NECK_MIN / TILT_MIN 这类
     #define —— 必须重烧一次才生效，而且重烧就得插电脑、开 arduino-cli。
     桌上调试时这个循环太慢：量 → 记下来 → 拔线 → 重烧 → 再看，一轮五分钟。

   加了这层之后，"改限位"变成手机上一行命令：
       c p 42 92 138     改 PAN
       c t 66 90 112     改 TILT
       c s               存盘（不存 = 只活到这次断电）
       c d               删文件，回落编译默认值

   为什么用 FAT 不用 NVS：
     · 这 10MB 分区本来就闲着（fs_probe 已验证可挂载可写），NVS 只有 20KB，
       还跟 BLE/WiFi 的键值挤在一起
     · 以后音效、开机图、日志都能直接扔进同一个分区
     · 配置文件是人能读的文本，用 `c` 打完就能看，不用反编译

   安全底线：文件内容一律先过 cfgSanity()（0~180、lo<home<hi、行程≥20°）。
   任何一条不合格 → 整份文件作废、回落编译默认值。
   绝不允许"只读到一半"就把舵机放到一个可能顶壳的角上。 */
static int  g_panLo  = NECK_MIN,  g_panHi  = NECK_MAX,  g_panHome  = NECK_HOME;
static int  g_tiltLo = TILT_MIN,  g_tiltHi = TILT_MAX,  g_tiltHome = TILT_HOME;
static bool g_cfgMounted = false;
static const char *g_cfgSrc = "编译默认值";

/* 一组限位是否物理上讲得通。行程 < 20° 基本只有两种可能：
   量错脚了，或者量的时候舵机没上力 —— 两种都不该被当成标定结果。 */
static bool cfgSanity(int lo, int home, int hi) {
  if (lo < 0 || hi > 180) return false;
  if (!(lo < home && home < hi)) return false;
  if (hi - lo < 20) return false;
  return true;
}

/* 开机载入。三个出口都必须能回到"能用"的状态：
   挂不上 → 用编译默认值继续跑（屏幕/蓝牙完全不受影响）；
   没文件 → 同上；
   文件有错 → 整份作废 + 明确打印，不静默。 */
static void cfgLoad() {
  unsigned long t0 = millis();
  g_cfgMounted = FFat.begin(false);
  if (!g_cfgMounted) {
    /* 只有"从没格式化过"（换板 / 整片擦除）才会走到这里。
       格式化一次自愈，以后每次都是几十毫秒的普通挂载。 */
    g_cfgMounted = FFat.begin(true);
    if (g_cfgMounted) g_cfgSrc = "新格式化(空)";
  }
  unsigned long dt = millis() - t0;

  if (!g_cfgMounted) {
    Serial.printf("cfg: FAT 挂载失败（%lu ms），用编译默认值\n", dt);
    return;
  }
  File f = FFat.open("/servo.cfg", FILE_READ);
  if (!f) {
    Serial.printf("cfg: 挂载 ok %lu ms，无 /servo.cfg，用默认值 PAN %d/%d/%d TILT %d/%d/%d\n",
                  dt, g_panLo, g_panHome, g_panHi, g_tiltLo, g_tiltHome, g_tiltHi);
    return;
  }

  int plo = g_panLo, pho = g_panHome, phi = g_panHi;
  int tlo = g_tiltLo, tho = g_tiltHome, thi = g_tiltHi;
  while (f.available()) {
    String ln = f.readStringUntil('\n');
    ln.trim();
    if (!ln.length() || ln[0] == '#') continue;
    int eq = ln.indexOf('=');
    if (eq < 0) continue;
    String k = ln.substring(0, eq); k.trim();
    int v = ln.substring(eq + 1).toInt();
    if      (k == "pan_lo")    plo = v;
    else if (k == "pan_home")  pho = v;
    else if (k == "pan_hi")    phi = v;
    else if (k == "tilt_lo")   tlo = v;
    else if (k == "tilt_home") tho = v;
    else if (k == "tilt_hi")   thi = v;
    /* 不认识的键直接忽略 —— 以后加 field 时老固件不会因此报错 */
  }
  f.close();

  if (!cfgSanity(plo, pho, phi) || !cfgSanity(tlo, tho, thi)) {
    Serial.printf("cfg: 文件不合格（要 0~180、lo<home<hi、行程>=20）已作废；"
                  "读到 PAN %d/%d/%d TILT %d/%d/%d\n", plo, pho, phi, tlo, tho, thi);
    g_cfgSrc = "文件有错·已作废";
    return;
  }
  g_panLo = plo;  g_panHome = pho;  g_panHi = phi;
  g_tiltLo = tlo; g_tiltHome = tho; g_tiltHi = thi;
  g_cfgSrc = "/servo.cfg";
  Serial.printf("cfg: 载入 %lu ms  PAN %d/%d/%d  TILT %d/%d/%d\n",
                dt, g_panLo, g_panHome, g_panHi, g_tiltLo, g_tiltHome, g_tiltHi);
}

/* 存盘。只在 c s 时写 —— 不在每次改数时写。
   Flash 擦写寿命有限，而"调参数"是一次几十行的连续动作，
   每行都落盘等于拿寿命换方便，不划算。 */
static bool cfgSave() {
  if (!g_cfgMounted) return false;
  File f = FFat.open("/servo.cfg", FILE_WRITE);   /* FILE_WRITE 会先截断 */
  if (!f) return false;
  f.printf("# pet_eye 舵机限位（物理角 0~180，lo<home<hi）\n");
  f.printf("# 由 c s 写出；手改后要 c r 重读或重启才生效\n");
  f.printf("pan_lo=%d\npan_home=%d\npan_hi=%d\n", g_panLo, g_panHome, g_panHi);
  f.printf("tilt_lo=%d\ntilt_home=%d\ntilt_hi=%d\n", g_tiltLo, g_tiltHome, g_tiltHi);
  f.close();
  return true;
}

// 帧率：40fps 稳，60 也跑得动但 SPI 会吃满（屏到后配合 40MHz 再提到 60）
#define TARGET_FPS 60

TFT_eSPI tft;
TFT_eSprite spr(&tft);

static uint32_t lastFrameMs = 0;
static uint32_t fpsCount = 0, fpsLast = 0;
static uint32_t fpsShown = 0;   // 上一秒的实际帧数（临时诊断用）

// 自动行为（桌宠要有活物感；串口一发命令就交还手动）
static bool     g_auto     = true;
static bool     g_showFps  = false;  // 左上角帧率字样，f 1 可开（2026-12-06 默认关，客户嫌挡眼睛）
static uint32_t g_nextMood = 0;
static uint32_t g_nextDir  = 0;

/* ---- 困 / 睡 三级递进 ---- */
static uint32_t g_lastPet     = 0;    // 最后一次互动（被摸 / 收到命令）
static uint8_t  g_drowseBlink = 0;    // 打瞌睡时已经合眼几次
static bool     g_asleep      = false;

/* ---- 摸太多次会烦（数字出处见下面 petTally） ---- */
static uint8_t  g_petCount = 0;
/* 温存链：摸第 2~3 下 -> love（爱心）；停手后 love 先淡成 happy，再缓成 normal。
   两段都用 700ms 插值，所以是"渐渐退去"，不是啪一下换脸。 */
static uint32_t g_warmAt   = 0;
static uint32_t g_petWin   = 0;

/* ==================== 好感度系统（从电视头移植）2026-11-30 ====================
   两本账：
     ① bond  关系底子 0~100  —— 涨得很慢，长期处出来的，决定"它把你当什么人"
     ② mood  今天心情 -50~+50 —— 变得快，摸一下立刻有反应
   阶段只看 bond：陌生 / 熟悉 / 亲近 / 依赖。
   屏幕小（160×128）不显示页面，全靠表情和动作体现 —— 客户要的就是"它会
   嫌弃你、也会黏你"，不是一条进度条。
   断电不丢：存 NVS，namespace = bond。 */
static uint8_t  g_bond      = 10;
static int8_t   g_mood      = 0;
static bool     g_wasAway   = false;
static bool     g_wasMad    = false;
static uint32_t g_lastSeen  = 0;   // 上次互动时刻（判"多久没见"）
static uint8_t  g_petStreak = 0;   // 连摸次数（烦了用）

/* 摸一下之后该给什么反应。定义放这里（不放函数旁边）是必须的：
   Arduino 会把函数原型自动提到文件最前面，类型也得先有定义，否则报
   "'BondReaction' does not name a type"。 */
enum BondReaction { BR_STRANGER, BR_LOVE, BR_HAPPY, BR_ANNOYED };

/* ==================== 中文字库 + 打字机（从电视头移植，适配 160×128） ====================
   1.8 寸屏只有 160 宽：一个汉字 16px，一行最多 9 个（9×17 = 153px）。
   所以聊天时让眼睛闭上，整块屏让给字 —— 睁着眼往眼睛上铺字会糊成一团，
   160×128 上没有别的排法。打完字过几秒自己睁眼。

   字库：GNU Unifont 11.0.03（GPLv2+ 带字体嵌入例外，免费商用），16×16 点阵，
   覆盖 GB2312 全部汉字。源文件 1.4MB，编译进 flash 只占约 220KB。 */
#define TXT_MAX_CH  120                  // 最多 120 个字
#define TXT_LEFT    3
#define TXT_TOP     42                   // 小眼降到 2px/格后占 y≈10~40，字从 42 往下排；4 行到 114，声波在 120
#define TXT_CW      17                   // 16px 字宽 + 1px 间距
#define TXT_LH      18
#define TXT_COLS    9                    // 一行 9 个汉字；6 行 = 54 字/屏

static uint16_t g_typeAt[TXT_MAX_CH];    // 每个字该出现的时刻(ms)
static uint8_t  g_typeRow[TXT_MAX_CH];
static uint8_t  g_typeCol[TXT_MAX_CH];
static uint16_t g_typeCp[TXT_MAX_CH];    // 每个字的 Unicode
static int      g_typeN  = 0;
static uint32_t g_typeT0 = 0;
static bool     g_typeOn = false;

/* 聊天模式：打字期间眼睛闭上，整块屏让给字。
   chatEndAt = 打完最后一句后再保留几秒，然后自己睁眼。 */
static bool     g_chatOn    = false;
static uint32_t g_chatEndAt = 0;

/* ==================== 聊天小眼：缩到左上角（2026-12-06） ====================
   2.0 电视头的效果：一说话，眼睛平滑缩到左上角，下半屏让出来显示字幕。
   1.8 因为 160×128 太小，11-30 移植时退让成"强制闭眼、字铺满屏"——
   代价是聊天时完全看不到表情，只剩一整块字，像在看终端。
   现在把 2.0 那套缩放数学搬过来，靠的是 pet_face.h 里 PX 从常量改成了变量。

   换算：眼睛中点格坐标 = (14+26)/2 = 20 格，Y = 16 格。
   要让中点落在目标像素 (cxT,cyT)：补偿格 = cxT/px − 20。

   2026-12-06 18:4x 对照 2.0 重算：
   2.0 是 320×240、8px/格 → 3px/格，缩小到 37.5%，眼睛从 60% 屏宽掉到 22%，
   所以"缩得很狠、飘得很明显"。
   原先把 1.8 写成 4→3 只有 75%，几乎没变小，只平移了一下 —— 这就是看着不像的原因。
   1.8 用 4→2（50%），配合 PX=2 的整格绘制，视觉占比才接近 2.0：
     大眼：双眼 24 格×4 = 96px（60% 屏宽），高 15 格×4 = 60px（47% 屏高）
     小眼：双眼 24 格×2 = 48px（30% 屏宽），高 15 格×2 = 30px（23% 屏高）
   2.0 小眼占 18.75% 屏高，1.8 取 23.4%，是整数像素下最接近的一档。
   落点按 2.0 的比例换算：(46/320, 48/240) = (14.4%, 20%) → 但 1.8 小眼半宽 24px，
   左边缘会出画，所以 X 从 23 挪到 28（17%），Y 取 25（19.5%）。 */
#define ZOOM_PX_BIG    4
#define ZOOM_PX_SMALL  2               // 2026-12-06：3→2。3 只缩 25%，看不出"飘"
#define ZOOM_IDLE_MS   10000           // 10 秒不说话就自己飘回大眼

static float    g_zoomT      = 0.0f;   // 0=全屏大眼，1=左上角小眼
static float    g_zoomTarget = 0.0f;
static uint32_t g_zoomIdleAt = 0;
static float    g_bigCX   = 80.0f, g_bigCY   = 64.0f;   // 大眼中心（屏正中）
static float    g_smallCX = 28.0f, g_smallCY = 24.0f;   // 小眼中心（左上角）

static void animZoomTick(uint32_t now) {
  /* 指数趋近，约 0.25 秒走完 90%。线性插值看着像机器在匀速平移。
     底数 0.82 与 2.0 一致；指数里用真实帧间隔，掉帧时速度不会变慢。 */
  float k = 1.0f - powf(0.82f, g_faceStepMs * 0.06f);
  if (k > 0.5f) k = 0.5f;
  g_zoomT += (g_zoomTarget - g_zoomT) * k;
  if (fabsf(g_zoomTarget - g_zoomT) < 0.002f) g_zoomT = g_zoomTarget;

  /* 整格缩：4 → 2，中间经过 3。像素风不能吃小数，否则边缘糊。 */
  int px = ZOOM_PX_BIG - (int)lroundf((float)(ZOOM_PX_BIG - ZOOM_PX_SMALL) * g_zoomT);
  if (px < ZOOM_PX_SMALL) px = ZOOM_PX_SMALL;
  g_px = px;

  float cxT = g_bigCX + (g_smallCX - g_bigCX) * g_zoomT;
  float cyT = g_bigCY + (g_smallCY - g_bigCY) * g_zoomT;
  g_eyeOxG = cxT / (float)px - 20.0f;
  g_eyeOyG = cyT / (float)px - 16.0f;

  /* 缩得越小，视线幅度压得越狠（2.0 同款：小眼只留 15% 摆幅）。
     不留这一手，小眼会在左上角来回跳，看着像抖，不像"在看"。 */
  g_gazeDamp = 1.0f - 0.85f * g_zoomT;

  /* 10 秒没说话 → 自己飘回变大，字一起收掉，不然会压在大眼睛上 */
  if (g_zoomTarget > 0.5f && g_zoomIdleAt &&
      (uint32_t)(now - g_zoomIdleAt) > ZOOM_IDLE_MS) {
    g_zoomTarget = 0.0f;
    g_zoomIdleAt = 0;
    g_typeOn     = false;
    Serial.println("zoom out (idle 10s)");
  }
}

static void zoomEnterChat(uint32_t now) {
  g_zoomTarget = 1.0f;
  g_zoomIdleAt = now ? now : 1;
  if (g_auto) g_nextMood = now + 12000;   // 缩着的时候别让自动换表情抢戏
}

/* UTF-8 解码：返回字符 Unicode，并把 i 推到下一个字符起点。
   4 字节（emoji）整段丢掉 —— 字库里没有，返回 0 让上层跳过，
   不然一个 😊 会变成 4 个方块占 4 格。 */
static uint16_t utf8Next(const char* s, int len, int* i) {
  unsigned char c = (unsigned char)s[*i];
  if (c < 0x80) { (*i)++; return c; }
  if ((c & 0xE0) == 0xC0 && *i + 1 < len) {
    uint16_t cp = ((uint16_t)(c & 0x1F) << 6) | ((unsigned char)s[*i+1] & 0x3F);
    *i += 2; return cp;
  }
  if ((c & 0xF0) == 0xE0 && *i + 2 < len) {
    uint16_t cp = ((uint16_t)(c & 0x0F) << 12) | ((uint16_t)((unsigned char)s[*i+1] & 0x3F) << 6)
               | ((unsigned char)s[*i+2] & 0x3F);
    *i += 3; return cp;
  }
  if ((c & 0xF8) == 0xF0 && *i + 3 < len) { *i += 4; return 0; }
  (*i)++; return 0xFFFD;
}

/* 二分查字库：命中返回序号，未命中返回 -1 */
static int fontFind(uint16_t cp) {
  int lo = 0, hi = FONT_N - 1;
  while (lo <= hi) {
    int mid = (lo + hi) >> 1;
    uint16_t v = FONT_INDEX[mid];
    if (v == cp) return mid;
    if (v < cp) lo = mid + 1; else hi = mid - 1;
  }
  return -1;
}

/* 画一个 16×16 点阵字。每字 32 字节，2 字节一行，bit15 = 最左列 */
static void fontDraw(uint16_t cp, int x, int y, uint16_t color) {
  int idx = fontFind(cp);
  if (idx < 0) return;
  const uint8_t* b = &FONT_BITS[idx * FONT_BYTES];
  for (int row = 0; row < 16; row++) {
    uint16_t bits = ((uint16_t)b[row*2] << 8) | b[row*2+1];
    for (int col = 0; col < 16; col++) {
      if (bits & (1U << (15 - col))) spr.drawPixel(x + col, y + row, color);
    }
  }
}

/* 排版：中文按字换行（中文没有空格分词，逐字排就对了） */
static void typeLayout(void) {
  for (int i = 0; i < g_typeN; i++) {
    g_typeRow[i] = (uint8_t)(i / TXT_COLS);
    g_typeCol[i] = (uint8_t)(i % TXT_COLS);
  }
}

/* 开始打一段话。字库没有的字（生僻字、符号）不占格 —— 宁可少一个字，
   也不要留一个空方块。 */
static void typeStart(const char* s, uint32_t now) {
  int byteLen = strlen(s);
  int bi = 0, n = 0;
  uint32_t acc = 0;
  while (bi < byteLen && n < TXT_MAX_CH) {
    uint16_t cp = utf8Next(s, byteLen, &bi);
    if (cp == 0) continue;
    if (cp != ' ' && fontFind(cp) < 0) continue;
    g_typeCp[n] = cp;
    g_typeAt[n] = (uint16_t)(acc > 60000 ? 60000 : acc);
    g_typeRow[n] = 0; g_typeCol[n] = 0;

    /* 停顿节奏：中文标点停久一点，读起来才像在说话 */
    if      (cp == '，' || cp == ',' || cp == '、') acc += 220;
    else if (cp == '。' || cp == '？' || cp == '！' || cp == '?' || cp == '!' || cp == '.') acc += 340;
    else if (cp == ' ') acc += 25;
    else acc += 90;
    n++;
  }
  g_typeN  = n;
  typeLayout();
  g_typeT0 = now;
  g_typeOn = true;
}

/* ==================== BOOT 键演示（2026-12-06） ====================
   不接屏幕、不配 WiFi，按一下板载 BOOT 就看得到完整效果：
   眼睛缩到左上角 → 下面逐字打出来 → 4 秒后自己飘回大眼。
   每按一次换下一句，循环。跟串口 `y <文字>` 完全同一条路，区别只是
   字符串来自这张表。 */
static const char* const BOOT_DEMO[] = {
  "你好呀，我是小眼睛。",
  "按一下 BOOT 键，我就在左上角跟你说话。",
  "眼睛缩小了，但还在眨、还在看你。",
  "这样下半块屏就能放下三四十个字。",
  "按一下换下一句，我会自己飘回去变大。",
};
#define BOOT_DEMO_N (int)(sizeof(BOOT_DEMO) / sizeof(BOOT_DEMO[0]))

static uint8_t  g_bootDemoIdx = 0;
static bool     g_bootDown    = false;  // 已确认按下的状态
static uint8_t  g_bootCnt     = 0;      // 连续同电平的轮数，当消抖
static uint32_t g_bootDownAt  = 0;      // 这一下按住的起点（判长按）
static bool     g_bootLongDone = false; // 这一下长按已经用掉了

/* 2026-12-06 19:2x：全部表情轮播。
   长按 BOOT 1 秒进入，每 2 秒换一个，25 个演完循环；再长按 / 短按一下退出。
   目的：不用串口一条条敲 `m <名字>`，肉眼一次看完所有表情和它们的装饰。 */
static bool     g_showAll   = false;
static uint8_t  g_showIdx   = 0;
static uint32_t g_showNext  = 0;

static void bootDemoStart() {
  const char* line = BOOT_DEMO[g_bootDemoIdx];
  g_bootDemoIdx = (uint8_t)((g_bootDemoIdx + 1) % BOOT_DEMO_N);
  g_chatOn = true;                         // 走聊天那条路 → 自动缩眼、自动飘回
  typeStart(line, millis());
  Serial.printf("[boot] demo %d/%d: %s\n", g_bootDemoIdx, BOOT_DEMO_N, line);
}

static void handleBootBtn(uint32_t now) {
  bool down = (digitalRead(PIN_BOOT) == LOW);

  /* 消抖：电平要连续 3 轮一致才采信。按下和松开都各算一次边沿，
     这样子"短按"可以在松手那一刻执行，手感更跟手。 */
  if (down != g_bootDown) {
    if (++g_bootCnt < 3) return;
    g_bootCnt  = 0;
    g_bootDown = down;
    if (down) {                            // 按下
      g_bootDownAt   = now ? now : 1;
      g_bootLongDone = false;
    } else {                               // 松开
      if (!g_bootLongDone) {
        if (g_showAll) {                   // 轮播中：短按退出
          g_showAll = false;
          Serial.println("[show] off");
          g_zoomTarget = 0.0f;
          g_nextMood = now + 3000;
          faceSetMood(M_NORMAL, 300.0f);
        } else {
          bootDemoStart();
        }
      }
      g_bootLongDone = false;
    }
    return;
  }
  g_bootCnt = 0;
  if (!g_bootDown || g_bootLongDone) return;

  /* 长按满 1 秒 → 切换轮播 */
  if ((uint32_t)(now - g_bootDownAt) >= 1000) {
    g_bootLongDone = true;
    g_showAll = !g_showAll;
    if (g_showAll) {
      g_showIdx  = 0;
      g_showNext = now;                    // 立刻演第一个
      g_chatOn = false; g_typeOn = false;  // 别让聊天字幕糊在轮播上（波形在 g_chatOn 关掉后就不画了）
      Serial.println("[show] on: 25 moods at small-eye corner, 2s each");
    } else {
      Serial.println("[show] off");
      g_zoomTarget = 0.0f;                 // 飘回大眼
      g_nextMood = now + 3000;             // 别刚退出就被自动行为立刻换掉
      faceSetMood(M_NORMAL, 300.0f);
    }
  }
}

/* 画已经打出来的字。返回是否还在打（用来决定要不要保持闭眼）。 */
static bool drawChatText(uint32_t now) {
  if (!g_typeOn || g_typeN <= 0) return false;

  uint32_t el = now - g_typeT0;
  int shown = 0;
  for (int i = 0; i < g_typeN; i++) if (el >= g_typeAt[i]) shown = i + 1;
  if (shown <= 0) return true;

  uint16_t color = spr.color565(185, 105, 255);   // 紫字（跟电视头一致）
  int lastIdx = -1;
  for (int i = 0; i < shown; i++) {
    int x = TXT_LEFT + g_typeCol[i] * TXT_CW;
    int y = TXT_TOP  + g_typeRow[i] * TXT_LH;
    if (y > SCR_H - 16) break;                    // 超出屏幕不画
    fontDraw(g_typeCp[i], x, y, color);
    lastIdx = i;
  }

  /* 光标：停顿时闪，打字时实心跟着走 */
  if (lastIdx >= 0) {
    int prevAt = g_typeAt[shown - 1];
    int nextAt = (shown < g_typeN) ? g_typeAt[shown] : (prevAt + 9999);
    bool pausing = (nextAt - prevAt) > 150;
    bool showCur = pausing ? (((el / 200) % 2) == 0) : true;
    int x = TXT_LEFT + (g_typeCol[lastIdx] + 1) * TXT_CW - 4;
    int y = TXT_TOP + g_typeRow[lastIdx] * TXT_LH;
    if (showCur && y <= SCR_H - 16)
      spr.fillRect(x, y + 2, 3, 13, color);
  }
  return shown < g_typeN;
}

/* ==================== Siri 式声波（从电视头移植，缩到 160 宽） ====================
   电视头那版放在右上角、宽 152px；1.8 寸屏只有 160 宽，而且聊天时整屏都是字，
   所以缩成屏幕最底下一条细波（y=120，高约 10px），宽度 120px。
   原理一样：三根正弦波叠加，中间振幅大两头收窄（包络 1-u²），
   时间推进 = 波形流动。待机时是一条几乎不动的细线。 */
static uint32_t g_waveListenAt = 0;
static bool     g_waveListening = false;

static void drawWave(uint32_t now, bool listening) {
  const int cx = 80;
  const int cy = 120;
  uint16_t col = spr.color565(180, 235, 255);   // 淡青，跟紫字区分

  static float amp = 0.0f, span = 12.0f;
  float ampT  = listening ? 5.0f : 1.0f;
  float spanT = listening ? 58.0f : 10.0f;
  amp  += (ampT - amp) * 0.12f;
  span += (spanT - span) * 0.12f;

  uint32_t t = now - g_waveListenAt;
  float phase = t * 0.012f;

  for (int layer = 0; layer < 2; layer++) {
    uint16_t c = layer == 0 ? spr.color565(255, 90, 130)
                            : spr.color565(120, 230, 180);
    float freq = 0.14f + layer * 0.05f;
    float off  = layer * 1.7f;
    for (int dx = -(int)span; dx <= (int)span; dx++) {
      float u = (float)dx / span;
      float env = 1.0f - u * u;
      if (env <= 0) continue;
      float y = amp * env * sinf(dx * freq - phase + off);
      int px = cx + dx, py = cy + (int)lroundf(y);
      if (px < 0 || px >= SCR_W || py < 0 || py >= SCR_H) continue;
      spr.drawPixel(px, py, c);
    }
  }
  if (!listening)
    spr.drawLine(cx - (int)span, cy, cx + (int)span, cy, col);
}

/* ==================== AI 对话（DeepSeek）从电视头移植 2026-11-30 ====================
   链路：手机蓝牙 / 电脑串口发 `u 你好`
        → 连 WiFi（配一次存 NVS，以后不用再烧固件）
        → HTTPS POST api.deepseek.com/chat/completions
        → 取 choices[0].message.content
        → 闭眼 + 一个字一个字打出来

   记忆：最近 6 轮上下文放 RAM，掉电就清。真正的长期记忆要接服务器，不在这版。
   setInsecure：不校验证书链。这玩具只发聊天文本，换 40KB RAM 和几百毫秒启动，
   值。真要做商用产品得换成根证书。

   ★ 这个 key 之前聊天里发出去过（等于公开）。要用的话先去平台作废旧 key、
     生成新的填进 AI_KEY，否则谁都能拿它刷你的账单。 */
#define AI_KEY          "sk-8a096956186544119b5dfb8c6cfd5c6e"
#define AI_HOST         "api.deepseek.com"
#define AI_PATH         "/chat/completions"
#define AI_MODEL        "deepseek-chat"
#define AI_HIST_ROUNDS  4                    // 屏太小，记 4 轮够了
#define AI_MAX_CHARS    48                   // 160×128 一屏 54 字，留点余量

/* 默认 WiFi 先留空字符串：客户用 `u wifi 名字|密码` 配一次，存 NVS。 */
#define AI_SSID_DEF     ""
#define AI_PASS_DEF     ""

static String   g_aiSsid, g_aiPass;
static bool     g_aiCfgLoaded = false;
static String   g_aiHist[AI_HIST_ROUNDS * 2];
static int      g_aiHistN = 0;

/* 人设空着 = 不往请求里塞 system，回什么就是 DeepSeek 默认的回答 */
static const char AI_PERSONA[] = "";

static void aiLoadCfg(void) {
  if (g_aiCfgLoaded) return;
  g_aiCfgLoaded = true;
  Preferences p;
  if (p.begin("aiwifi", true)) {
    g_aiSsid = p.getString("ssid", "");
    g_aiPass = p.getString("pass", "");
    p.end();
  }
  if (!g_aiSsid.length()) { g_aiSsid = AI_SSID_DEF; g_aiPass = AI_PASS_DEF; }
}

static bool aiSaveCfg(const String& ssid, const String& pass) {
  Preferences p;
  if (!p.begin("aiwifi", false)) return false;
  p.putString("ssid", ssid);
  p.putString("pass", pass);
  p.end();
  g_aiSsid = ssid; g_aiPass = pass; g_aiCfgLoaded = true;
  return true;
}

/* 连不上要能看出"为什么"。status=6 只是没连上，真正原因在 reason 里：
   15 密码错 / 201 没扫到 AP / 205 被踢。 */
static void aiWifiEvent(WiFiEvent_t e, WiFiEventInfo_t info) {
  if (e == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
    Serial.printf("[wifi] 断开 reason=%d\n", (int)info.wifi_sta_disconnected.reason);
  }
}

static bool aiWifiEnsure(void) {
  if (WiFi.status() == WL_CONNECTED) return true;
  static bool evHooked = false;
  if (!evHooked) { evHooked = true; WiFi.onEvent(aiWifiEvent); }
  aiLoadCfg();
  if (!g_aiSsid.length()) {
    say("AI: 没配 WiFi，先发 u wifi 名字|密码\n");
    return false;
  }
  say("WiFi 连 %s ...\n", g_aiSsid.c_str());
  WiFi.persistent(false);        // 别把凭据反复写 flash，寿命要紧
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);          // 省电换延迟：聊天要快
  WiFi.begin(g_aiSsid.c_str(), g_aiPass.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) {
    delay(100);
    if ((millis() - t0) % 1000 < 100) Serial.print('.');
  }
  Serial.println();
  if (WiFi.status() != WL_CONNECTED) {
    say("WiFi 失败 status=%d\n", (int)WiFi.status());
    return false;
  }
  say("WiFi ok %s  %dms  heap=%u\n", WiFi.localIP().toString().c_str(),
      (int)(millis() - t0), (unsigned)ESP.getFreeHeap());
  return true;
}

static void aiHistPush(bool isUser, const String& s) {
  if (g_aiHistN >= AI_HIST_ROUNDS * 2) {
    for (int i = 1; i < g_aiHistN; i++) g_aiHist[i - 1] = g_aiHist[i];
    g_aiHistN--;
  }
  g_aiHist[g_aiHistN++] = s;
  (void)isUser;
}

/* 发一次请求。成功返回 true，out 里是回话。 */
static bool aiAsk(const String& userText, String& out) {
  JsonDocument doc;
  doc["model"]       = AI_MODEL;
  doc["max_tokens"]  = 200;
  doc["temperature"] = 1.0f;
  doc["stream"]      = false;

  JsonArray msgs = doc["messages"].to<JsonArray>();
  if (AI_PERSONA[0]) {
    JsonObject o = msgs.add<JsonObject>();
    o["role"] = "system";
    o["content"] = AI_PERSONA;
  }
  for (int i = 0; i < g_aiHistN; i++) {
    JsonObject o = msgs.add<JsonObject>();
    o["role"]    = (i & 1) ? "assistant" : "user";
    o["content"] = g_aiHist[i];
  }
  {
    JsonObject o = msgs.add<JsonObject>();
    o["role"] = "user";
    o["content"] = userText;
  }

  String body;
  serializeJson(doc, body);
  Serial.printf("[ai] req %u bytes, hist=%d\n", (unsigned)body.length(), g_aiHistN);

  /* WiFiClientSecure 的 mbedtls 上下文 40KB 级别，放堆上，别吃任务栈 */
  WiFiClientSecure* cli = new WiFiClientSecure();
  if (!cli) { say("AI: 内存不够\n"); return false; }
  cli->setInsecure();
  cli->setTimeout(20000);

  HTTPClient https;
  https.setTimeout(20000);
  https.setConnectTimeout(12000);
  bool ok = false;

  if (!https.begin(*cli, "https://" AI_HOST AI_PATH)) {
    say("AI: https.begin 失败\n");
  } else {
    https.addHeader("Content-Type", "application/json");
    https.addHeader("Authorization", String("Bearer ") + AI_KEY);
    int code = https.POST(body);
    if (code != 200) {
      String err = https.getString();
      say("AI http %d %s\n", code, err.substring(0, 120).c_str());
    } else {
      String payload = https.getString();
      JsonDocument rdoc;
      DeserializationError e = deserializeJson(rdoc, payload);
      if (e) {
        say("AI: 解析失败 %s\n", e.c_str());
      } else {
        const char* c = rdoc["choices"][0]["message"]["content"] | "";
        if (c && *c) { out = c; ok = true; }
        else say("AI: 回话是空的\n");
      }
    }
    https.end();
  }
  delete cli;
  return ok;
}

/* 按"字"截断，不能按字节切 —— 会把汉字切半个，屏上变成乱码 */
static String aiTruncChars(const String& s, int n) {
  int len = s.length(), i = 0, cnt = 0;
  while (i < len && cnt < n) { utf8Next(s.c_str(), len, &i); cnt++; }
  return s.substring(0, i);
}

/* 主入口：发一句话，等回话，上屏 */
static void aiChat(const String& text) {
  String msg = text; msg.trim();
  if (!msg.length()) return;

  g_chatOn = true;
  typeStart("…", millis());           // 先打个省略号，"在想"

  if (!aiWifiEnsure()) {
    typeStart("没连上网络。", millis());
    return;
  }

  String reply;
  uint32_t t0 = millis();
  bool ok = aiAsk(msg, reply);
  uint32_t dt = millis() - t0;
  if (!ok) { typeStart("网络走神了，再说一次？", millis()); return; }

  reply = aiTruncChars(reply, AI_MAX_CHARS);
  aiHistPush(true,  msg);
  aiHistPush(false, reply);

  Serial.printf("[ai] %lums: %s\n", (unsigned long)dt, reply.c_str());
  typeStart(reply.c_str(), millis());
}

/* ==================== 表情分三层 ====================
   2026-11-16 15:05 重排。原来"能待住的"全塞进一个常驻池随机抽，于是彩虹眼、
   害羞、哭、生气每十几秒就来一次 —— 常见了就没有信息量，而且会盖掉
   "被摸才有反应"这条因果。成品应该安静，情绪要有由来。

   第 I 类 常态（IDLE_POOL）——没人理的时候自己演的，只许无聊的。
       2026-11-16 16:20 按用户要求扩到 9 个：加入开心、得意、轻视、闭眼、大眼睛。
       「轻视」和「生气」是同一副眼睛的两个版本（生气左右镜像成 V，轻视把右眼
       翻成和左眼一样，两只同向斜），所以它是情绪而不是动作，可以常驻。
       「闭眼」不进眨眼层，就是合上歇一会儿 —— 它也是睡着的前一步，见 autoMood。
   第 II 类 状态——**只能被事件触发**：触摸 / 串口命令 / Agent 说话 / 长时间没人理。
       永不随机出现。这是"跟它互动它才给表情"。
   第 III 类 彩蛋——不进任何池子，靠隐藏手势触发，见 handleTouch 末尾。
       故意不写进帮助、不写进文档：要自己玩出来才算彩蛋。 */
/* 2026-11-16 17:1x 调整：
   · wink（单眼眨）移出常态 —— 用户明确不喜欢"一横一竖"，动物也不会这样。
     表情本身保留，`m wink` 还能手动调、网页上还在，只是不再自己冒出来。
   · 权重从 9 个摊到 8 个：peek / think 各加一份，热闹一点。 */
static const uint8_t IDLE_POOL[] = {
  M_NORMAL, M_NORMAL, M_NORMAL, M_NORMAL,             // 8 份 ≈ 44%：大部分时间就是它
  M_NORMAL, M_NORMAL, M_NORMAL, M_NORMAL,
  M_HAPPY,  M_HAPPY,                                  // 开心
  M_BLINK,  M_BLINK,                                  // 闭眼：合上歇一会儿
  M_SMUG,                                             // 得意
  M_DESPISE,                                          // 轻视
  M_PEEK,  M_PEEK,                                    // 偷看（wink 已移出，见下）
  M_THINK,                                            // 发呆（原来 ×2，实测比 normal 还多，降回 1）
  M_SURPRISE,                                         // 大眼睛
};
/* 半常态：既不是"没事就在那儿"，也不是"必须有事件"。
   太久没人理，会有点无语 / 有点困惑；以后 Agent 也能直接调。概率压得很低。 */
static const uint8_t IDLE_RARE[] = { M_SPEECHLESS, M_CONFUSED };
/* 事件池：一下就走、看完自己回 normal 的。属于 II 类，但可以由 idle 偶发取用，
   因为它们自带回位、不会停在屏幕上变成"卡住的怪表情"。
   angry2 曾经也在这里，删掉了 —— 它是"被摸了 12 下之后"的反应，凭空出现等于
   无缘无故冲你发火，跟"情绪要有由来"直接冲突。 */
static const uint8_t EVENT_POOL[] = { M_NOD, M_NONO, M_STARTLE };

// ---------------- 命令通道 ----------------
/* 一句话回给"当前说话的人"：串口照常打印，蓝牙顺手攒进 g_reply 一起发回去。
   这样一条命令的代码只写一遍，两个通道都有反馈。 */
static void say(const char *fmt, ...) {
  char b[128];
  va_list ap; va_start(ap, fmt);
  vsnprintf(b, sizeof(b), fmt, ap);
  va_end(ap);
  Serial.print(b);
  if (g_reply.length() < 700) g_reply += b;   // 蓝牙会分块发，见 bleNotifyReply
}

static void printHelp() {
  say("---- pet_eye ----\n");
  say("m <name|idx>  切表情\n");
  say("d <0-12>      切视线（时钟十二向，0 中 / 1 十二点 / 4 三点 …）\n");
  say("b <0|1>       自动眨眼\n");
  say("h <0-360>     色相\n");
  say("l <0.4-1.3>   亮度\n");
  say("p <%d-%d>   转头（舵机真转，眼睛跟着瞟）\n", g_panLo, g_panHi);
  say("t <%d-%d>   抬头/低头（%d = 平视）\n", g_tiltLo, g_tiltHi, g_tiltHome);
  say("p +1 / t -1  相对微调一格（标定行程用，不受软限位挡）\n");
  say("c            看限位（FAT 配置文件状态）\n");
  say("c p|t <lo> <home> <hi>   改限位，立刻生效\n");
  say("c s 存盘   c r 重读   c d 删文件回默认\n");
  say("z             松两个舵机（不使力，手能拨）\n");
  say("f <0|1>       左上角帧率字样开关\n");
  say("a <0|1>       自动模式开关（自己演 / 只听你的）\n");
  say("K            清启动计数并重启（蓝牙被保护跳过时用）\n");
  say("w            射频体检：扫一次 WiFi（能扫到=射频好，蓝牙只是软件问题）\n");
  say("             触摸：头顶 GPIO13（看你→抬头→笑）· 下巴 GPIO17（缩一下→歪头→眯眼）\n");
  say("             同一次连续摸超过 4/8/12 下会依次不耐烦→生气→更生气，停手 25 秒消气\n");
  say("i             状态\n");
  for (int i = 0; i < MOOD_COUNT; i++) say("  %2d %s\n", i, MOOD_NAMES[i]);
}

static int findMood(const String& s) {
  for (int i = 0; i < MOOD_COUNT; i++)
    if (s.equalsIgnoreCase(MOOD_NAMES[i])) return i;
  /* 只有"全是数字"才当序号解析。
     原来的写法直接用 s.toInt()，而 toInt() 对 "zzz" 返回 0 ——
     于是打错表情名会静默变成 normal，看着像"命令生效了但表情没变"，
     很难查。现在打错会明确回 unknown mood。 */
  if (s.length() == 0) return -1;
  for (unsigned i = 0; i < s.length(); i++)
    if (!isDigit(s[i])) return -1;
  int n = s.toInt();
  if (n >= 0 && n < MOOD_COUNT) return n;
  return -1;
}

/* 串口和蓝牙最终都走这里。返回值没用，反馈全靠 say()。 */
static bool     g_touchLast  = false;
static uint32_t g_touchCool  = 0;
static uint32_t g_touchAt    = 0;

static bool     g_touch2Last = false;
static uint32_t g_touch2Cool = 0;
static uint32_t g_touch2At   = 0;

/* 摸一下的完整反应。抽出来是为了两件事：
   ① 头顶和下巴两套只差一个 head 参数，不用写两遍；
   ② 串口 `x` 命令能走同一条路 —— 不用真用手按也能验证/演示"摸太多次会烦"。 */
static void petReact(uint32_t now, bool head);

/* 好感度函数定义在文件后半段（要碰 g_mood 等），这里先声明给串口命令用 */
static const char* bondStageName(uint8_t b);

/* AI 对话定义在字体块后面，串口命令要先声明 */
static void aiChat(const String& text);
static void aiLoadCfg(void);

static void execCommand(String buf) {
  buf.trim();
  if (!buf.length()) return;
  char cmd = buf[0];
  String arg = buf.substring(1); arg.trim();

  /* 任何一条命令都算"有人在跟它说话"，但只读命令不算 ——
     否则我每隔几秒 `i` 查一次状态，它就永远睡不着了。 */
  bool readOnly = (cmd == '?' || cmd == 'i' || cmd == 'I' || cmd == 'x' || cmd == 'X'
                   || ((cmd == 'c' || cmd == 'C') && arg.length() == 0));
  if (!readOnly) {
    g_lastPet     = millis();
    g_drowseBlink = 0;
    if (g_asleep) { g_asleep = false; faceSetMood(M_STARTLE, 180.0f); }
  }

  /* 只有"真的要接管画面/舵机"的命令才关自动模式。
     2026-11-16 19:2x 实测踩坑：用户为了看仪表盘发了 `f 1`，机器人从此
     一动不动、只剩眨眼睛 —— 因为眨眼是渲染层自己跑的，不受 g_auto 管，
     表情和转头却全在自动模式里。于是"看一眼 fps"就把桌宠变成了标本。

     现在收紧成白名单：只有手动指定表情(m)、视线(d)、舵机(p/t)、松力(z)
     才算接管。f(仪表盘) / b(眨眼) / h(色相) / l(亮度) 都是设置项，
     调完它还得继续活；? / i / c 查询更不该影响行为。 */
  bool takeOver = (cmd == 'm' || cmd == 'M' || cmd == 'd' || cmd == 'D'
                   || cmd == 'p' || cmd == 'P' || cmd == 't' || cmd == 'T'
                   || cmd == 'z' || cmd == 'Z');
  if (takeOver) g_auto = false;

  switch (cmd) {
    /* s      开关全部表情轮播（等价于长按 BOOT 1 秒）
       轮播时每 2 秒换一个，25 个循环，串口同步打印名字。 */
    case 's': case 'S': {
      g_showAll = !g_showAll;
      if (g_showAll) {
        g_showIdx  = 0;
        g_showNext = millis();
        g_chatOn = false; g_typeOn = false;
        g_waveListenAt = 0;
        say("show all: on (small-eye corner, 2s each)\n");
      } else {
        say("show all: off\n");
        g_zoomTarget = 0.0f;
        g_auto     = true;                 // 轮播只接管画面，退出后要继续活
        g_nextMood = millis() + 3000;
        faceSetMood(M_NORMAL, 300.0f);
      }
      break;
    }
    case 'm': case 'M': {
      int id = findMood(arg);
      if (id >= 0) { faceSetMood(id); say("mood -> %s\n", MOOD_NAMES[id]); }
      else say("unknown mood\n");
      break;
    }
    case 'x': case 'X': {
      /* 模拟摸头顶。不给参数就摸一下，`x 12` 连摸 12 下 ——
         用来验证"陌生会嫌弃 / 熟了才脸红 / 连摸 5 下会烦"这条曲线，
         也用来给不摸它的人演示。注意：现在反应由 bond 决定，不再是固定剧本。 */
      int n = arg.length() ? constrain(arg.toInt(), 1, 30) : 1;
      bool wasAsleep = g_asleep;
      for (int i = 0; i < n; i++) petReact(millis(), true);
      g_touchAt = millis();                    // 让"抬手"那套回落也照样跑
      say("pet x%d -> bond=%u(%s) mood=%d streak=%u, 当前 %s (wasAsleep=%d)\n",
          n, (unsigned)g_bond, bondStageName(g_bond), (int)g_mood,
          (unsigned)g_petStreak, MOOD_NAMES[g_moodId], wasAsleep ? 1 : 0);
      break;
    }
    case 'd': case 'D': {
      int d = constrain(arg.toInt(), 0, 12);
      faceSetDir(d);
      say("dir -> %d\n", d);
      break;
    }
    case 'b': case 'B':
      faceCfg.blink = (arg.toInt() != 0);
      say("blink %s\n", faceCfg.blink ? "on" : "off");
      break;
    case 'h': case 'H':
      /* 卡在 0~360：超范围的色相在 hslTone 里会被隐式取模，
         算出来的颜色跟输入对不上，看着像"改色没反应"。 */
      faceCfg.hue = constrain(arg.toFloat(), 0.0f, 360.0f);
      faceSetHue(faceCfg.hue);
      say("hue %d\n", (int)faceCfg.hue);
      break;
    case 'l': case 'L':
      faceCfg.lum = constrain(arg.toFloat(), 0.3f, 1.4f);
      say("lum %.2f\n", faceCfg.lum);
      break;
    case 'i': case 'I':
      /* g_dirTgt 现在是单位向量，真实位移要乘幅度；打印时两个都给，
         不然只看到 (0.87,-0.50) 会以为方向没生效。 */
      say("mood=%s dir=%d vec=(%.2f,%.2f)x%.1f格 pan=%.0f eye+%.2f fps=%lu heap=%u ble=%d\n",
          MOOD_NAMES[g_moodId], g_dirIdx, g_dirTgt[0], g_dirTgt[1], g_ampCur,
          g_neckPanDeg, neckEyeOffset(g_dirTgt[0] * g_ampCur),
          (unsigned long)fpsShown, (unsigned)ESP.getFreeHeap(), g_bleConnected ? 1 : 0);
      say("tilt=%.0f nod=%.1f\n", g_tiltPos, faceNeckNodDeg());
      /* 情绪状态一眼看全：这一轮摸了几下、是不是困了、是不是睡了。
         调"摸太多次会烦"和"太久没人理会睡"的时候，没有这三个数就只能靠猜。 */
      /* 2026-11-16 19:2x 加 auto= —— 以前它不打印，机器人定住时只能靠猜
         （是睡着了？还是自动被某条命令关了？）。现在一行看全。 */
      say("bond=%u(%s) mood=%d streak=%u away=%d mad=%d\n",
          (unsigned)g_bond, bondStageName(g_bond), (int)g_mood,
          (unsigned)g_petStreak, g_wasAway ? 1 : 0, g_wasMad ? 1 : 0);
      say("drowsy=%d asleep=%d idle=%lus auto=%d\n",
          ((uint32_t)(millis() - g_lastPet) > 90000) ? 1 : 0,
          g_asleep ? 1 : 0, (unsigned long)((millis() - g_lastPet) / 1000), g_auto ? 1 : 0);
      say("cfg=%s pan=%d~%d tilt=%d~%d\n", g_cfgSrc, g_panLo, g_panHi, g_tiltLo, g_tiltHi);
      break;
    case 'p': case 'P': {
      /* p 现在是"真的转头"：舵机走到这个角度，眼睛顺带跟着瞟（云台视差）。
         以前 p 只改眼睛里的视差量，舵机纹丝不动 —— 因为舵机那时候压根没出过信号。
         p +3 / p -3 = 相对微调，用于标定行程（见下面 t 的说明）。
         相对模式下只卡物理 0~180，不卡当前软限位，否则永远走不出去、标不了。 */
      /* 空参数必须挡住：arg.toFloat() 对空串返回 0，再被 constrain 夹到下限，
         于是"手滑发了个 p"会让舵机猛地甩到最左边。这种意外动作比报错危险得多。 */
      if (!arg.length()) { say("用法 p <角度> 或 p +N / p -N\n"); break; }
      bool rel = arg.length() && (arg[0] == '+' || arg[0] == '-');
      float a;
      if (rel) {
        int step = arg.substring(1).toInt(); if (step == 0) step = 1;
        if (arg[0] == '-') step = -step;
        a = constrain(g_neckTgt + (float)step, 0.0f, 180.0f);
      } else {
        a = constrain(arg.toFloat(), (float)g_panLo, (float)g_panHi);
      }
      g_neckTgt = a;
      if (rel) {
        say("pan -> %d°  [限位 %d~%d]%s\n", (int)a, g_panLo, g_panHi,
            (a < g_panLo || a > g_panHi) ? " 超出" : "");
      } else {
        say("neck -> %d°\n", (int)a);
      }
      break;
    }
    case 't': case 'T': {
      /* 支持三种写法：
           t 100      绝对角度（卡在当前软限位内）
           t +1       相对 +1°（标定用：一格一格往上，卡在物理 0~180）
           t -1       相对 -1°
         标定的正确顺序：先往上微调到"机械到头了"，记下这个数；
         再往下微调到"到低了"，记下这个数；最后微调到眼睛平视的位置。
         然后 c t <低> <平视> <高> 设定，c s 保存。
         为什么相对模式不卡软限位：软限位就是我们要改的东西，
         被它挡住就永远走不出去，也标不出真实行程。 */
      /* 空参数同上：t 会让它猛抬头到下限，必须先挡。 */
      if (!arg.length()) { say("用法 t <角度> 或 t +N / t -N\n"); break; }
      bool rel = arg.length() && (arg[0] == '+' || arg[0] == '-');
      float a;
      if (rel) {
        int step = arg.substring(1).toInt(); if (step == 0) step = 1;
        if (arg[0] == '-') step = -step;
        a = constrain(g_tiltTgt + (float)step, 0.0f, 180.0f);
      } else {
        a = constrain(arg.toFloat(), (float)g_tiltLo, (float)g_tiltHi);
      }
      g_tiltTgt = a;
      if (rel) {
        say("tilt -> %d°  [限位 %d~%d]%s\n", (int)a, g_tiltLo, g_tiltHi,
            (a < g_tiltLo || a > g_tiltHi) ? " 超出" : "");
      } else {
        say("tilt -> %d°\n", (int)a);
      }
      break;
    }
    case 'c': case 'C': {
      /* 一条命令管四件事，全部走同一个 sanity 检查：
           c                 看当前生效值 + 文件从哪来的
           c p 42 92 138     改 PAN（立刻生效，不落盘）
           c t 66 90 112     改 TILT
           c s               写进 /servo.cfg
           c r               重新读文件（验证"写进去的"和"生效的"是否一致）
           c d               删文件 + 回落编译默认值
         为什么不给每个动作单独一个字母：BLE 上就一个输入框，
         短命令好敲，也不容易和 m/d/b/h/l/p/z/f/a/t 抢字母。 */
      String s = arg; s.trim();
      char sub = s.length() ? s[0] : 0;
      if (sub == 'p' || sub == 'P' || sub == 't' || sub == 'T') {
        int v[3] = {0, 0, 0};
        int got = sscanf(s.c_str() + 1, "%d %d %d", &v[0], &v[1], &v[2]);
        if (got != 3) { say("用法 c p <lo> <home> <hi>\n"); break; }
        if (!cfgSanity(v[0], v[1], v[2])) {
          say("拒绝 %d/%d/%d：要 0~180、lo<home<hi、行程>=20°\n", v[0], v[1], v[2]);
          break;
        }
        if (sub == 'p' || sub == 'P') {
          g_panLo = v[0]; g_panHome = v[1]; g_panHi = v[2];
        } else {
          g_tiltLo = v[0]; g_tiltHome = v[1]; g_tiltHi = v[2];
        }
        g_neckTgt = constrain(g_neckTgt, (float)g_panLo, (float)g_panHi);
        g_tiltTgt = constrain(g_tiltTgt, (float)g_tiltLo, (float)g_tiltHi);
        say("%s %d/%d/%d 已生效（未存盘，c s 存）\n",
            (sub == 'p' || sub == 'P') ? "PAN" : "TILT", v[0], v[1], v[2]);
      } else if (sub == 's' || sub == 'S') {
        say(cfgSave() ? "已写入 /servo.cfg\n" : "写盘失败（FAT 没挂上？）\n");
      } else if (sub == 'r' || sub == 'R') {
        cfgLoad();
        say("重读 -> PAN %d/%d/%d  TILT %d/%d/%d  来源 %s\n",
            g_panLo, g_panHome, g_panHi, g_tiltLo, g_tiltHome, g_tiltHi, g_cfgSrc);
      } else if (sub == 'd' || sub == 'D') {
        if (g_cfgMounted) FFat.remove("/servo.cfg");
        g_panLo = NECK_MIN;  g_panHi = NECK_MAX;  g_panHome = NECK_HOME;
        g_tiltLo = TILT_MIN; g_tiltHi = TILT_MAX; g_tiltHome = TILT_HOME;
        g_cfgSrc = "编译默认值";
        say("已删文件，回默认 PAN %d/%d/%d TILT %d/%d/%d\n",
            g_panLo, g_panHome, g_panHi, g_tiltLo, g_tiltHome, g_tiltHi);
      } else {
        say("cfg: %s   FAT %s\n", g_cfgSrc, g_cfgMounted ? "已挂载" : "未挂载");
        say("PAN  %d/%d/%d  行程 %d°\n", g_panLo, g_panHome, g_panHi, g_panHi - g_panLo);
        say("TILT %d/%d/%d  行程 %d°\n", g_tiltLo, g_tiltHome, g_tiltHi, g_tiltHi - g_tiltLo);
        say("c p|t <lo> <home> <hi>   c s 存   c r 重读   c d 删\n");
      }
      break;
    }
    case 'z': case 'Z':
      servoRelease(PIN_NECK);        // 松下力：不发热、不较劲，手可以随便拨
      servoRelease(PIN_TILT);
      say("both servos released\n");
      break;
    case 'f': case 'F':
      g_showFps = (arg.toInt() != 0);
      say("fps overlay %s\n", g_showFps ? "on" : "off");
      break;
    case 'a': case 'A':
      g_auto = (arg.toInt() != 0);
      if (g_auto) { g_nextMood = millis() + 1200; g_nextDir = millis() + 800; }
      say("auto %s\n", g_auto ? "on" : "off");
      break;
      case 'K': {
        /* 蓝牙被"启动保护"跳过之后，用这个清计数并重启，重新试一次。
           为什么不用 RST：RST 属于硬复位，能不能清 RTC 内存不确定，
           而这个命令 100% 有效。 */
        /* 删掉"蓝牙坏了"的标记，否则重启后还是会跳过 */
        nvsNobleSet(0);
        nvsTrySet(0);
        if (g_cfgMounted && FFat.exists("/noble.flag")) FFat.remove("/noble.flag");
        g_bootMagic = 0;
        g_bootCount = 0;
        g_bleStep   = 0;
        say("已清除蓝牙禁用标记与启动计数，2 秒后重启（会重试蓝牙）…\n");
        delay(1200);          // 通知/串口输出要时间送出去，别急着重启
        ESP.restart();
        break;
      }
      case 'w': {
        /* ===== 射频体检 =====
           蓝牙和 WiFi 共用同一个射频前端（同一根天线、同一套 PLL 和放大器）。
           所以扫一次 WiFi 就能定性：
             · 扫到 AP  → 射频是好的，蓝牙崩在软件层，有救
             · 一个都扫不到 / 直接崩 → 射频前端坏了，换板子或外挂模块
           扫完立刻关掉 WiFi，把内存还回去（WiFi 要吃掉 50~70KB）。 */
        say("WiFi 扫描中（约 3 秒）…\n");
        WiFi.persistent(false);
        WiFi.mode(WIFI_STA);
        WiFi.disconnect(true);
        delay(200);
        int n = WiFi.scanNetworks(false, false);
        if (n < 0) {
          say("!! scanNetworks 返回 %d（负数=失败）\n", n);
        } else if (n == 0) {
          say("!! 扫到 0 个 AP（射频可能有问题，或附近确实没有 WiFi）\n");
        } else {
          say("✅ 扫到 %d 个 AP → 射频前端正常\n", n);
          for (int i = 0; i < n && i < 6; i++)
            say("   %2d. %-20s %d dBm\n", i + 1,
                WiFi.SSID(i).c_str(), (int)WiFi.RSSI(i));
        }
        WiFi.scanDelete();
        WiFi.mode(WIFI_OFF);
        say("WiFi 已关闭，heap=%u\n", (unsigned)ESP.getFreeHeap());
        break;
      }
    case 'y': case 'Y': {
      /* 直接在屏上打一段话（不联网），用来验证字库/排版，焊东西时也能看效果。
         例：y 你好，我是小眼睛。 */
      if (!arg.length()) { say("用法 y <文字>\n"); break; }
      g_chatOn = true;
      typeStart(arg.c_str(), millis());
      say("type %u chars\n", (unsigned)g_typeN);
      break;
    }
    /* u                     看 AI 状态（配了没、记了几轮）
       u 你好                发给 DeepSeek，回话闭眼打出来
       u wifi 名字|密码      配网，存 NVS，以后不用再烧固件
       u clear               清掉对话记忆 */
    case 'u': case 'U': {
      String s = arg; s.trim();
      if (!s.length()) {
        aiLoadCfg();
        String ws = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString()
                  : String(g_aiSsid.length() ? "已配·未连" : "未配");
        say("AI hist=%d/%d WiFi=%s heap=%u\n",
            g_aiHistN, AI_HIST_ROUNDS * 2, ws.c_str(), (unsigned)ESP.getFreeHeap());
        say("u <话> 问它   u wifi 名字|密码 配网   u clear 清记忆\n");
        break;
      }
      if (s.startsWith("wifi ")) {
        String rest = s.substring(5); rest.trim();
        /* SSID 自己可能带空格，所以主分隔符用 |，没写 | 才退回第一个空格 */
        int sp = rest.indexOf('|');
        if (sp < 0) sp = rest.indexOf(' ');
        if (sp < 0) { say("用法 u wifi 名字|密码\n"); break; }
        String ssid = rest.substring(0, sp), pass = rest.substring(sp + 1);
        ssid.trim(); pass.trim();
        say(aiSaveCfg(ssid, pass) ? "WiFi 已存，正在连…\n" : "存 NVS 失败\n");
        WiFi.disconnect(true);
        aiWifiEnsure();
      } else if (s.equalsIgnoreCase("clear")) {
        g_aiHistN = 0;
        say("对话记忆已清\n");
      } else {
        aiChat(s);
      }
      break;
    }
    case '?': printHelp(); break;
    default: say("? for help\n"); break;
  }
}

// ---------------- 串口 ----------------
static void handleSerial() {
  static String buf;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      g_reply = "";
      execCommand(buf);          // 里面自己 trim，空行会直接返回
      buf = "";
    } else if (buf.length() < 40) {
      buf += c;
    }
  }
}

// ---------------- 蓝牙 ----------------
/* 回调只做一件事：把字节塞进环缓冲，立刻返回。
   原因见文件头 —— 蓝牙回调在另一个任务里跑，不能直接改表情状态。 */
static void blePush(const uint8_t *p, size_t n) {
  portENTER_CRITICAL(&g_mux);
  for (size_t i = 0; i < n; i++) {
    uint16_t nx = (g_rHead + 1) % RING_SZ;
    if (nx == g_rTail) break;                 // 满了丢新字节：人手的命令不可能这么快
    g_ring[g_rHead] = (char)p[i];
    g_rHead = nx;
  }
  portEXIT_CRITICAL(&g_mux);
  g_bleRxMs = millis();
}

class RxCallback : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic *c) override {
    String v = c->getValue();
    blePush((const uint8_t *)v.c_str(), v.length());
  }
};

class SrvCallback : public BLEServerCallbacks {
  void onConnect(BLEServer *) override {
    g_bleConnected = true; g_bleJustIn = true;
    g_bleReset = true;        // 上一次连接残留的半条命令要丢掉
  }
  void onDisconnect(BLEServer *s) override {
    g_bleConnected = false; g_bleJustOut = true;
    g_bleReset = true;
    s->startAdvertising();     // 不重新广播，手机一断就再也连不回来
  }
};

/* 回话分块发。
   一条通知最多带 MTU-3 字节（手机常见 185 → 182，电脑 247 → 244）。
   帮助文本四百多字，不分块的话手机只能看到开头一小截，
   用户会以为"帮助被吃了一半"。这里按 150 字节切，连发几条。
   切的时候必须看字节，不能按字符数切 —— 一个汉字占 3 字节，
   从中间切开会变成乱码方框。 */
static size_t chunkLen(const String &s, size_t i, size_t maxN) {
  size_t n = 0;
  while (i + n < s.length() && n < maxN) {
    uint8_t c = (uint8_t)s[i + n];
    size_t clen = (c < 0x80) ? 1 : (c < 0xE0 ? 2 : (c < 0xF0 ? 3 : 4));
    if (n + clen > maxN) break;
    n += clen;
  }
  return n ? n : 1;          // 兜底，绝不让 i 原地打转
}

static void bleNotifyReply() {
  if (!g_txChar || !g_bleConnected || !g_reply.length()) { g_reply = ""; return; }
  const size_t CH = 150;
  for (size_t i = 0; i < g_reply.length(); ) {
    size_t n = chunkLen(g_reply, i, CH);
    g_txChar->setValue((uint8_t *)g_reply.c_str() + i, n);
    g_txChar->notify();
    i += n;
  }
  g_reply = "";
}

/* 每一步都打点 + flush。为什么这么啰嗦：
   panic/abort 的真实信息走 UART0，我们这边看不到；但如果我们自己的打点
   停在某一行，那一行就是崩溃点。flush 是必须的 —— USB CDC 有缓冲，
   不 flush 的话最后几条会跟着崩溃一起丢掉，我们就永远只看到"断在某处"。 */
static void bleBegin() {
  /* 第一件必须做的事：把"经典蓝牙"那份内存还回去。
     只用 BLE 却把 BTDM 的整份内存扣着，会在 esp_bt_controller_init 里
     因为拿不到连续的内部 DMA RAM 而失败。ESP-IDF 官方 BLE 例程统统有这一行。
     实测能回收约 30KB。 */
  g_bleStep = 1; Serial.println("[BLE] 1 mem_release"); Serial.flush();
  esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

  g_bleStep = 2; Serial.println("[BLE] 2 BLEDevice::init"); Serial.flush();
  BLEDevice::init(BLE_NAME);

  g_bleStep = 3; Serial.printf("[BLE] 3 setMTU  heap=%u\n", (unsigned)ESP.getFreeHeap()); Serial.flush();
  BLEDevice::setMTU(247);      // 不协商 MTU 的话一条通知只能带 20 字节，回话会被截断

  g_bleStep = 4; Serial.println("[BLE] 4 createServer"); Serial.flush();
  BLEServer *server = BLEDevice::createServer();
  server->setCallbacks(new SrvCallback());

  g_bleStep = 5; Serial.println("[BLE] 5 createService"); Serial.flush();
  BLEService *svc = server->createService(NUS_SERVICE);

  g_bleStep = 6; Serial.println("[BLE] 6 rx char"); Serial.flush();
  BLECharacteristic *rx = svc->createCharacteristic(
      NUS_RX, BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  rx->setCallbacks(new RxCallback());

  g_bleStep = 7; Serial.println("[BLE] 7 tx char"); Serial.flush();
  g_txChar = svc->createCharacteristic(NUS_TX, BLECharacteristic::PROPERTY_NOTIFY);
  g_txChar->addDescriptor(new BLE2902());   // 少了这个描述符，iPhone 收不到通知

  g_bleStep = 8; Serial.println("[BLE] 8 svc start"); Serial.flush();
  svc->start();

  g_bleStep = 9; Serial.println("[BLE] 9 advertising"); Serial.flush();
  BLEAdvertising *adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(NUS_SERVICE);
  adv->setScanResponse(true);
  adv->setMinPreferred(0x06);   // iOS 连接间隔，Nordic 官方示例的建议值
  adv->setMinPreferred(0x12);
  BLEDevice::startAdvertising();

  g_bleStep = 10; Serial.println("[BLE] 10 done"); Serial.flush();
}

static void handleBle() {
  static String buf;
  /* 连接或断开过：把缓冲里那半条没发完的命令扔掉。
     不扔的话，上次"m ha"没打完的残渣会跟这次的"ppy"接成"m happy"，
     看着像闹鬼。 */
  if (g_bleReset) {
    g_bleReset = false;
    buf = "";
    portENTER_CRITICAL(&g_mux);
    g_rTail = g_rHead;
    portEXIT_CRITICAL(&g_mux);
  }
  bool got = false;
  while (true) {
    char c;
    portENTER_CRITICAL(&g_mux);
    if (g_rTail == g_rHead) { portEXIT_CRITICAL(&g_mux); break; }
    c = g_ring[g_rTail];
    g_rTail = (g_rTail + 1) % RING_SZ;
    portEXIT_CRITICAL(&g_mux);

    got = true;
    if (c == '\n' || c == '\r') {
      if (buf.length()) { g_reply = ""; execCommand(buf); buf = ""; bleNotifyReply(); }
    } else if (buf.length() < 48) {
      buf += c;
    }
  }
  /* 很多蓝牙串口 App 发命令不带换行。最后一个字节过去 40ms 还没等到换行，
     就把攒着的一串当命令执行 —— 不然会一直等，看着像"发了没反应"。 */
  if (!got && buf.length() && millis() - g_bleRxMs > 40) {
    g_reply = ""; execCommand(buf); buf = ""; bleNotifyReply();
  }
}

// ---------------- setup ----------------
void setup() {
  Serial.begin(115200);
  delay(200);
  /* 把 ESP-IDF 内核日志也导到 USB 串口上来。
     为什么需要：蓝牙初始化崩在协议栈内部，崩之前那几行内核错误（E (xxx) BT_CTRL: ...）
     才是真原因，而它们默认走 UART0（我们看不到）。这一行把它们改道到 USB。 */
  Serial.setDebugOutput(true);

  /* 上电 / 拔插 USB 时 RTC 内存会掉，magic 对不上就重新计数。
     连续软复位才会累积。
     2026-11-16：崩溃复位也可能把 RTC 清掉，所以计数同时从 NVS 取一次较大值，
     否则保护永远触发不了（见 nvsTryGet 上面的注释）。 */
  if (g_bootMagic != BOOT_MAGIC) { g_bootMagic = BOOT_MAGIC; g_bootCount = 0; g_bleStep = 0; }
  {
    uint8_t nvsTry = nvsTryGet();
    if (nvsTry > (uint8_t)g_bootCount) g_bootCount = nvsTry;   // RTC 被清了就信 NVS
  }
  g_bootCount++;

  Serial.println(F("\npet_eye boot"));
  Serial.printf("[boot] 本次是第 %u 次尝试启动，上次蓝牙走到第 %u 步\n",
                (unsigned)g_bootCount, (unsigned)g_bleStep);

  pinMode(PIN_BLK, OUTPUT);
  digitalWrite(PIN_BLK, HIGH);        // 背光先开，避免初始化时黑屏

  tft.init();
  tft.setRotation(1);                 // 1 或 3：屏幕方向不对就换另一个
  tft.fillScreen(TFT_BLACK);

  // 40KB 一帧，失败就是内存不够（多半被蓝牙/WiFi 吃了）
  spr.setColorDepth(16);
  if (!spr.createSprite(SCR_W, SCR_H)) {
    Serial.println(F("!! sprite alloc failed"));
    while (true) delay(1000);
  }
  spr.setSwapBytes(true);
  spr.fillSprite(TFT_BLACK);
  g_spr = &spr;

  faceSetHue(faceCfg.hue);
  /* 开机从"闭眼"睁开：上电直接蹦出两只睁开的眼太硬，420ms 缓缓睁开像刚醒。
     做法是把当前形态冻成 blink（一条横线），再切 normal ——
     faceSetMood 内部会 liveMood 冻结起点，于是插值就是"从横线长开"。 */
  copyMood(g_cur, MOOD_TABLE[M_BLINK]);
  copyMood(g_tgt, MOOD_TABLE[M_BLINK]);
  g_moodId = M_BLINK; g_moodT = 1;
  faceSetMood(M_NORMAL, 420);
  facePrimeHearts();          // 喜欢表情一进去就有爱心，不用等两秒

  Serial.printf("sprite ok, free heap = %u\n", (unsigned)ESP.getFreeHeap());

  /* 云台舵机：GPIO14，50Hz，14 位。
     注意分辨率必须是 14 —— S3 的 LEDC 上限就是 14 位，
     写 16 位 ledcAttach 会静默失败，引脚上永远 0V（2026-11-15 踩过，查了两天）。 */
  /* ★ 顺序不能反：先把限位从 /servo.cfg 读出来，再 attach 舵机。
     反过来的话，第一帧会用编译默认值（30~150）把舵机甩到某个角，
     而真实安全行程可能只有 42~138 —— 那第一下就是顶着壳上电。 */
  cfgLoad();
  bondLoad();                 /* 读出好感度账本（断电不丢）；必须在舵机 attach 之前
                                 也好 —— 它只碰 NVS，不影响舵机限位 */
  g_neckPos = g_neckTgt = (float)g_panHome;
  g_tiltPos = g_tiltTgt = (float)g_tiltHome;

  /* 下拉很关键：触摸板没接的时候 13 号脚是浮空的，
     浮空输入会随机读到高电平 → 莫名其妙自己笑。下拉之后没接线就永远是低。 */
  pinMode(PIN_TOUCH, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH2, INPUT_PULLDOWN);   // 下巴，同样必须下拉
  pinMode(PIN_BOOT, INPUT_PULLUP);       // 板载 BOOT 键：松开为高，按下为低

  servoAttach(PIN_NECK);
  servoWriteDeg(PIN_NECK, (int)g_neckPos);
  Serial.printf("neck servo ok @ GPIO%d, %d°\n", PIN_NECK, (int)g_neckPos);

  /* 第二个舵机。没接线也照样 attach —— 引脚上只是空转脉冲，不会报错，
     等线接上就立刻能用，省得"忘了烧这版"。 */
  servoAttach(PIN_TILT);
  servoWriteDeg(PIN_TILT, (int)g_tiltPos);
  Serial.printf("tilt servo ok @ GPIO%d, %d° (range %d~%d, home %d)\n",
                PIN_TILT, (int)g_tiltPos, g_tiltLo, g_tiltHi, g_tiltHome);

  /* 帮助必须在 cfgLoad 之后打：帮助里的限位范围是动态读 g_panLo/g_tiltLo 的，
     放前面会把编译默认值当成实际生效值报出来，查日志时会被误导。 */
  printHelp();

  /* 蓝牙最后开：它一开就吃掉七十多 KB 内部 RAM，前面几张分配都抢在它前头，
     免得"先开蓝牙、再要 40KB 帧缓冲"时运气不好。 */
  /* 蓝牙怎么处理，三种情况：
     ① FAT 里有 /noble.flag → 已经确认过蓝牙起不来，**直接跳过**。
        这是关键改进：以前每次断电开机都要白试 3 次（屏幕白一下、闪几下、约 4 秒），
        现在直接把结论存在 flash 里，开机立刻出眼睛。
     ② 连续 3 次没跑过初始化 → 这次跳过，并把"蓝牙坏了"写进 flag，下次就不用再试。
     ③ 其它 → 正常尝试。
     想重新试蓝牙：串口发 K（会删掉 flag、清计数、重启）。 */
  bool flagBroken = nvsNobleFlag() || (g_cfgMounted && FFat.exists("/noble.flag"));
  if (flagBroken || g_bootCount >= 3) {
    g_bleSkipped = true;
    nvsTrySet(0);                            // 已经定案，次数不用再记
    if (!flagBroken) {
      nvsNobleSet(1);                        // 主力：NVS，掉电不丢
      if (g_cfgMounted) {                    // 顺手再写一份 FAT（现在写不进，留着不碍事）
        File f = FFat.open("/noble.flag", FILE_WRITE);
        if (f) { f.print("ble broken 2026-11-16 (enable, step 30)\n"); f.close(); }
      }
    }
    Serial.printf("[保护] 跳过蓝牙（%s）。眼睛和舵机正常；串口发 K 可重试。\n",
                  flagBroken ? "已记录蓝牙起不来" : "连续失败，已记录");
  } else {
    nvsTrySet((uint8_t)g_bootCount);   // 先记账再动硬件：崩了下次也知道试过几次
    bleBegin();
    nvsTrySet(0);         // 走到这里说明蓝牙初始化没崩 —— 本次启动成功，计数清零
    g_bootCount = 0;
  }
  Serial.printf("BLE %s, free heap = %u\n",
                g_bleSkipped ? "SKIPPED" : "on", (unsigned)ESP.getFreeHeap());

  // 首帧的 dt 不能从 0 开始算：Serial 等待 + tft.init + 分配 40KB 已经过去几百毫秒，
  // 否则第一帧会一次推进十几个帧号，表现为"开机莫名眨一下"或爱心一进场就老了一截。
  lastFrameMs = millis();
  g_nextMood = millis() + 3000;
  g_nextDir  = millis() + 1200;
  g_nextNeck = millis() + 5000;      // 开机 5 秒后开始东张西望
  g_lastPet  = millis();             // 困/睡计时从开机算起，别一上电就 90 秒
}

// ---------------- 自动行为 ----------------
/* 2026-11-14 22:26 加：桌宠要有"活物感"。
   自动模式下每隔几秒换表情、换视线，节奏刻意做得长短不一 ——
   固定 3 秒一次会读出"定时器"的味道，随机反而像在发呆。
   一旦从串口发命令，自动模式立刻关闭，交还手动控制。 */
static void autoMood(uint32_t now) {
  /* 温存链没走完之前，不许抽新表情。
     实测：爱心 2.6s 降成笑脸后，自动模式 3.2s 就把它抽成了"发呆"，
     笑脸一闪而过 —— 这条链要连着演完才算数。 */
  if (g_warmAt) {
    g_nextMood = now + 200;          // 200ms 后再看，别每帧空转
    return;
  }

  /* ---- 三级递进：清醒 → 困（闭眼）→ 睡着 ----
     直接跳 sleep 会读成"突然关机"。合眼一下、再合一下、第三下没睁开，
     才像真的困了。这三个数字是手感，不是文献：90 秒开始困、
     闭三下（约 4~6 秒）睡着。 */
  uint32_t idle = (uint32_t)(now - g_lastPet);

  if (idle > 180000) idle = 180000;                     // 3 分钟封顶，防溢出乱来

  if (idle > 90000) {
    /* 眼皮越来越重：每次合得更久，睁开的间隔越来越短。
       第一次 1.2 秒，第二次 2.1 秒，第三次就合不上了。 */
    int k = (int)g_drowseBlink;                              // 0,1,2
    if (g_moodId == M_BLINK) {                               // 刚闭完这一下
      g_drowseBlink++;
      if (g_drowseBlink >= 3) {                              // 第三次没睁开 = 睡着
        g_asleep = true;
        faceSetMood(M_SLEEP, 1.0f);
        g_nextMood = now + 3600000;                          // 睡着了就别再换表情
        Serial.println("idle -> sleep");
        return;
      }
      faceSetMood(M_NORMAL, 1.0f);                           // 又睁开一下
      g_nextMood = now + 1600 - k * 400 + random(0, 600);
    } else {
      faceSetMood(M_BLINK, 1.0f);                            // 这一下比上一下更久
      g_nextMood = now + 1200 + k * 900 + random(0, 500);
    }
    return;
  }

  int n;
  int r = random(0, 100);
  bool ev   = r < 11;                                   // 11% 小动作（点头/摇头/一惊）
  bool rare = !ev && r < 18;                            //  7% 半常态（无语/困惑）
                                                        // 剩下 84% 常态九选一
  for (int tries = 0; tries < 3; tries++) {
    n = ev   ? (int)EVENT_POOL[random(0, sizeof(EVENT_POOL))]
      : rare ? (int)IDLE_RARE[random(0, sizeof(IDLE_RARE))]
             : (int)IDLE_POOL[random(0, sizeof(IDLE_POOL))];
    if (n != g_moodId) break;                       // 抽到同一个 = 看着像没反应，重抽
  }
  if (ev)                g_nextMood = now + 1600 + random(0, 1200);  // 让事件先演完再换
  else if (rare)         g_nextMood = now + 3000 + random(0, 2500);
  else if (n == M_BLINK) g_nextMood = now + 1100 + random(0, 900);   // 闭眼不能站太久
  else                   g_nextMood = now + 3800 + random(0, 4200);   // 3.8~8s：活泼档
  faceSetMood(n);
}

/* ==================== 仿生注视引擎 ====================
   依据（都是实测数据，不是拍脑袋）：
   · 猫（Blakemore & Donaghy 1980）：>4° 的扫视几乎都带一次头转，头动滞后眼动
     **30ms**；眼动结束后眼睛反向转回来，保持注视方向（补偿增益 0.96）。
   · 灵长类（Bizzi 1971）：眼先头后 20~40ms。这是"triggered gaze shift"。
   · 人类自由看场景（Henderson & Hollingworth 1998；Dorr et al. 2010）：
     注视平均 240~330ms、众数 230ms，右偏分布，很短和很长的都少；
     扫视幅度平均 4.6°；**中心偏置**（大部分注视落在画面中部）。
   · 变色龙（Ott et al. 1998）：用"走走停停"的扫视扫描；一旦锁定目标，
     头转向目标、双眼汇聚；目标移动时**用头追，不用眼追**。
   
   我们的硬件只有两个自由度（无 roll）。但屏幕上的眼睛可以画到任何方向，
   所以生物学的"眼-头分配"正好能实现：小角度只动眼，大角度头主转、眼只带偏移。
   ====================================================== */

struct GazeSpot { int8_t dir; int8_t dPan; int8_t dTilt; uint8_t w; };

/* 2026-11-16 17:0x：原来这里是 9 个"兴趣点"，从里面随机抽一个跳过去。
   问题在于钟面上只有 9 个点、12 个位置，相邻位置经常没有点可选 ——
   于是每次跳都跨 3 格以上，看着就是"左上、右下、左上"。实测平均跨 3.27 格。

   现在改成：沿着钟面**一步一格**地走，方向按"哪个方向更值得看"加权 ——
   它就会顺着边缘挪过去，而不是瞬移。变成真正的 scanpath（Noton & Stark 1971：
   注视路径是重复的、连续的序列，不是逐个独立的随机点）。
   下面这张表只剩一件事：每个时钟方向"有多值得看"。
   它面对的是比它大十几倍的活人，所以上半圈权重高得多。 */
static const uint8_t DIR_W[13] = {
  /* 0 中 */ 6,
  /* 1 十二点 */ 6, /* 2 一点 */ 5, /* 3 两点 */ 4,
  /* 4 三点 */ 3,   /* 5 四点 */ 2, /* 6 五点 */ 1,
  /* 7 六点 */ 1,   /* 8 七点 */ 1, /* 9 八点 */ 2,
  /* 10 九点 */ 3,  /* 11 十点 */ 4, /* 12 十一点 */ 5
};

static uint32_t g_gazeAt   = 0;      // 下一次换注视点
static uint32_t g_neckLag  = 0;      // 头开始动的时刻（眼先头后）
static bool     g_neckPend = false;
static float    g_pendPan  = 0, g_pendTilt = 0;

/* 时钟圈上的距离（1 到 6，越过 12 点算最短） */
static int dirRingDist(int a, int b) {
  if (a == 0 || b == 0) return 3;             // 中 → 某向：算中等幅度
  int d = (a > b) ? (a - b) : (b - a);
  return (d > 6) ? (12 - d) : d;
}

/* 方向 → 头该去哪（相对平视）。和原来兴趣点表里的数一致：
   3 点方向 pan +26、12 点方向 tilt -12；正上方额外多抬一点（它得仰视人）。 */
/* ==================== 抬头基准 ====================
   2026-11-16 18:4x。用户："他总是低头，应该抬头大于低头。"

   实测先纠正一件事：低头一次都没有（tilt 从不超过 67，平均 53）。真正的问题是
   **62 是"水平视线"**——机器人摆在桌上、人站在它上方，所以"平视"在观者眼里
   就是往下看。而 dir=0（中心）占了 50% 的时间，等于一半时间在看桌面。

   所以不改 tiltHome（那是标定值：晨昏垂头、触摸回落都要它），另立一个
   "看向基准" = tiltHome - 14。所有自动注视、触摸反应都以它为中心，
   只有睡觉用 tiltHome + 9（那是真的垂头）。

   这样：平视 48、斜上 38、正上 24、下方 60 —— 整条曲线往上平移 14°，
   相对关系一点没变。 */
#define LOOK_UP_DEG 14.0f
static inline float tiltLook() { return (float)g_tiltHome - LOOK_UP_DEG; }

static void dirToNeck(int d, float &pan, float &tilt) {
  pan  = (float)g_panHome  + DIRS[d].x * 26.0f;
  tilt = tiltLook() + DIRS[d].y * 12.0f;
  if (d == 1) tilt = tiltLook() - 22.0f;
  pan  = (float)constrain(pan,  (float)g_panLo,  (float)g_panHi);
  tilt = (float)constrain(tilt, (float)g_tiltLo, (float)g_tiltHi);
}

/* ==================== 注视节律 ====================
   2026-11-16 17:0x 重做（第二次，第一次不够）。

   用户的原话："它现在频率太高、总是东张西望、没有目的性，像一个随机程序在抽搐。"

   文献（都是实测数据）：
   · 静止的猫平均注视 ~303ms、约 2.7 次/秒（Collewijn 1971，
     经 Fowler et al. 2009 引用）。听起来快，但那是**眼睛**在小范围里跳，
     而且：
   · 猫的眼睛偏离中线不超过 20°，能"hold fixation quite constant for up to
     several seconds"——一个注视保持好几秒（Stryker & Blakemore 1972）。
   · 4° 以上的扫视几乎都带头转，头滞后约 30ms；**小于 4° 的扫视不带头**
     （Blakemore & Donaghy 1980）。
   · 注视路径是**连续的、可重复的序列**，不是一个一个独立的随机点
     （Noton & Stark 1971，scanpath）。

   → 所以真正的形状是：大部分时间不动；动的时候只挪一点；挪的方向有偏好；
     头只在眼睛快跟不上时才补。原来是反的：每 1~2 秒动一次、每次跨 3 格以上、
     每次还带舵机一起转 —— 看着就是个随机数生成器。

   这一版做四件事：
     ① 50% 的节拍什么都不做
     ② 动就沿钟面**走一格**（30°），偶尔两格，很少三格以上
     ③ 往哪个方向走，按"那边更值得看"加权 → 它自然往上半圈（你脸上）聚
     ④ 一格只动眼，两格以上或眼睛偏出 14° 才让头跟                          */
static void gazePick(uint32_t now) {
  int r = random(0, 100);

  /* ① 三分之一的节拍什么都不做。50% 时像老年猫，34% 是"活泼但没抽风"的位置。 */
  if (r < 34) {
    g_gazeAt = now + 1500 + random(0, 2400);
    return;
  }

  /* ② 15% 的节拍：回到正前方看你一眼。
     这是整段里唯一"有目的"的动作 —— 没东西可看的时候，活物会回头确认那个人
     还在不在。也顺手解决一个几何问题：钟面上的走动到不了 0 号（正中），
     没有这一步，它的眼睛会永远偏 30°。 */
  /* 实际占比 = (42-34)/66 ≈ 8%，不是注释里写的 15%。
     原来写 r<58，等于 24% 的扫视都在"回正"——实测下来 pan 老是被拉回 0，
     睡觉时就成了正襟危坐。降下来。 */
  bool reCentre = (r < 42);

  /* 困了（60 秒没互动）就不再回头确认你在不在 —— 快睡着的猫不巡视。
     这条同时修掉了睡姿：回正会把脖子一起拉回正中，于是"先回正再睡"。 */
  if (reCentre && (uint32_t)(now - g_lastPet) > 60000) reCentre = false;

  int cur;
  int dist;
  if (reCentre) {
    cur  = 0;
    dist = 3;                                   // 中枢 → 正中，按中等幅度算
  } else {
    /* ③ 走几步：一格 30°，偶尔两格，很少三格以上 */
    int step;
    if (r < 88)      step = 1;                  // 54%：一格（30°），只动眼
    else if (r < 97) step = 2;                  // 11%：两格，头轻微跟
    else             step = 3 + random(0, 3);   //  3%：换了主意，去看另一片

    cur = g_dirIdx;
    if (cur < 1) cur = random(0, 2) ? 1 : 12;   // 在正中时先挑一个斜上方起步

    /* 每一步的走向按目标位置的权重掷骰子 —— 往上半圈走的概率更大。
       不是"禁止往下看"，而是"往下看要更偶然"。 */
    for (int i = 0; i < step; i++) {
      int cwIdx  = ((cur - 1 + 1)  % 12) + 1;
      int ccwIdx = ((cur - 1 + 11) % 12) + 1;
      int wCw = DIR_W[cwIdx], wCcw = DIR_W[ccwIdx];
      bool goCw = (random(0, wCw + wCcw) < wCw);
      cur = goCw ? cwIdx : ccwIdx;
    }
    dist = dirRingDist(g_dirIdx, cur);
  }

  /* Main sequence：幅度越大，动作越久（生物 2.1ms/度、20° 约 110ms）。 */
  faceSetDir(cur, 70.0f + 11.0f * (float)dist);

  /* ④ 头该不该跟上：一格只动眼（猫的 4° 以下扫视不带头）；
     两格以上、或者眼睛已经偏出头 14° 了才补。 */
  float wantPan, wantTilt;
  dirToNeck(cur, wantPan, wantTilt);
  bool needHead = (dist >= 2)
               || (fabsf(wantPan  - g_neckTgt) > 14.0f)
               || (fabsf(wantTilt - g_tiltTgt) > 10.0f);
  if (needHead) {
    g_pendPan  = wantPan;
    g_pendTilt = wantTilt;
    g_neckPend = true;
    g_neckLag  = now + 100 + random(0, 60);      // 眼先头后
  } else {
    g_neckPend = false;                          // 这一下只动眼
  }

  /* 抬头时顺手把表情带上去：好奇本来就是"抬头 + 瞪眼"一起发生的。 */
  if (needHead && wantTilt <= tiltLook() - 8.0f && faceMoodId() == M_NORMAL)
    faceSetMood(M_PEEK, 300);

  /* ⑤ 注视时长：一格 2~5 秒，走得远一点就停久一点。
     猫的 303ms 是**主动观察**（有猎物、有动静）；这里没东西可看，
     长时间盯着才是常态。 */
  g_gazeAt = now + 1200 + 480 * dist + random(0, 1600);   // 1.2~3.9s，比安静档短一半
}

/* 原来这里还有一个 gazeMicro（每 1 秒左右把眼睛挪 ±1 格当"微扫视"）。
   删掉了：真实的微扫视只有 0.5° 左右，而我们最小的步长是 30° ——
   那不是微扫视，是每秒钟扭头看一眼旁边，正是"东张西望"的主要来源。
   现在靠 gazePick 里的 40% 空转 + 邻域加权来构成"安静地看"。 */

/* ==================== 摸太多次会烦 ====================
   不是拍脑袋定的数，三条都能查到出处：

   · **第 4 下** —— Oregon Humane Society 的行为说明写得很直白：
     "猫能享受前三次抚摸，第四下就咬你"。所以第 4 次不是"生气"，
     是**第一次不耐烦**：移开视线 + 轻视。这是警告，不是发作。
   · **第 8 下** —— University of Lincoln 用 34 只猫做过实测（8 个部位、
     每处 15 次一秒抚摸），主人摸时猫的负面行为**中位数 8.5 次**。
     到这一步才真的生气。
   · **第 12 下** —— 还不松手就恼了，加抖一抖。
     参考值：猫对头部的耐受约 15 下，这是把上限拿来当"别再摸了"的点。

   窗口 45 秒（一次连续的"撸"），停手 25 秒计数归零 ——
   猫也是这样，气一会儿就忘，不会记仇到明天。 */
static uint8_t petTally(uint32_t now) {
  /* 注意别写 `g_petWin = now | 1`：那会让 now 是偶数时窗口起点比 now 大 1ms，
     下一次算出来是 -1，转成 uint32 变成"四万多年前"，窗口立刻被重置 ——
     `x 13` 连摸 13 下就永远停在第 1 下，一次都升不了级。踩过。 */
  if (!g_petWin || (uint32_t)(now - g_petWin) > 45000) {
    g_petWin = now;
    g_petCount = 0;
  }
  if (g_petCount < 250) g_petCount++;
  return g_petCount;
}

static void autoBehavior(uint32_t now) {
  /* 聊天期间不自己换表情 —— 否则打到一半被"随机换脸"顶掉，
     屏幕会闪一下眼睛再接着打，看着像坏了。 */
  if (g_chatOn) return;
  /* 停手一会儿，气就消了。手动模式下也要走，所以放在 g_auto 判断之前。
     2026-11-30 改为跟好感度的连摸计数走（原来那套 g_petCount 只按次数演，
     现在反应由 bond 决定，恢复表情也要跟着 streak）。 */
  if (g_petStreak && g_lastSeen && (uint32_t)(now - g_lastSeen) > 25000) {
    g_petStreak = 0;
    if (g_moodId == M_ANGRY || g_moodId == M_ANGRY2 || g_moodId == M_DESPISE) {
      faceSetMood(M_NORMAL, 400.0f);
      g_nextMood = now + 2500;
      g_tiltTgt  = tiltLook();
      g_neckTgt  = (float)g_panHome;
      Serial.println("calmed down");
    }
  }

  /* 温存链：love 到点降成 happy，happy 到点再降成 normal，两段都是 700ms 插值。
     爱心不是"消失"，是慢慢褪成一个笑脸，再褪回平时的样子。
     放在 g_auto 判断之前：手动模式下摸完也该自己退，不然会定在那儿。 */
  if (g_warmAt && (int32_t)(now - g_warmAt) >= 0) {
    if (g_moodId == M_LOVE) {
      faceSetMood(M_HAPPY, 700.0f);
      g_warmAt = now + 2200;
      Serial.println("warm -> happy");
    } else if (g_moodId == M_HAPPY || g_moodId == M_SHY) {
      faceSetMood(M_NORMAL, 700.0f);
      g_warmAt = 0;
      g_nextMood = now + 2600;      // 回正常后先安静一会儿，别立刻抽新表情
      Serial.println("warm -> normal");
    } else {
      g_warmAt = 0;                 // 期间被别的表情顶掉（生气/彩蛋），链就断掉
    }
  }

  if (!g_auto) return;

  /* 睡着了就别再东张西望 —— 眼睛乱瞟的机器人看起来不像睡着，像宕机。 */
  if (g_asleep) {
    /* 不把脖子扳回正中：它困在哪个方向就在哪个方向睡着。
       动物不会"先回正再睡"，我们也不该。只让头慢慢往下沉一点（睡着肌肉放松）。 */
    g_tiltTgt = (float)constrain(g_tiltHome + 9, g_tiltLo, g_tiltHi);
    return;
  }
  if ((int32_t)(now - g_nextMood) >= 0) autoMood(now);

  /* 困了（90 秒没互动）就不再换注视点 —— 睡着那一刻朝向哪就停在哪。
     以前困着还在扫视，睡着方向是随机的，看起来像"被摆正了"。 */
  bool drowsy = (uint32_t)(now - g_lastPet) > 90000;
  if (!drowsy && (int32_t)(now - g_gazeAt) >= 0) gazePick(now);
}

/* ==================== 头顶触摸 ====================
   触摸不是"触发一个表情"，是一串有先后顺序的反应 —— 这是"神态"的核心：
     ① 眼睛立刻回中（看见你了）
     ② 头抬起来（注意你）
     ③ 眯眼笑（高兴）
     ④ 1.3 秒后回落、把控制权交回自动
   分开演就是三个独立动作；连起来才像"它发现你在摸它"。
   
   TTP223 点动模式：手按住出高、松开变低。所以只认"上升沿"，
   否则按住不放会每帧触发一次。冷却 1.4 秒防止抖动连发。
   （状态变量 g_touch* 提到文件前面了，因为 `x` 命令也要用。） */

/* ---- 第 III 类：彩蛋。不进任何池子，只认手势 ----
   条件就写在这下面，故意**不写进帮助、不写进文档、不写进 README**。
   彩蛋的乐趣在于自己玩出来，写在说明书里就等于没有。 */
static uint32_t g_eggSeqT[6];
static uint8_t  g_eggSeqP[6];
static uint8_t  g_eggSeqN   = 0;
static uint32_t g_eggBothAt = 0;
static uint32_t g_eggChinAt = 0;

static void eggSeqPush(uint8_t pin, uint32_t now) {
  if (g_eggSeqN < 6) {
    g_eggSeqT[g_eggSeqN] = now; g_eggSeqP[g_eggSeqN] = pin; g_eggSeqN++;
  } else {
    for (int i = 1; i < 6; i++) { g_eggSeqT[i-1] = g_eggSeqT[i]; g_eggSeqP[i-1] = g_eggSeqP[i]; }
    g_eggSeqT[5] = now; g_eggSeqP[5] = pin;
  }
}

/* 最近 5 次是"头、下巴、头、下巴、头"这样交替，且全程不超过 4 秒 */
static bool eggAlternating() {
  if (g_eggSeqN < 5) return false;
  uint32_t span = g_eggSeqT[g_eggSeqN-1] - g_eggSeqT[g_eggSeqN-5];
  if (span > 4000) return false;
  for (int i = 1; i < 5; i++)
    if (g_eggSeqP[g_eggSeqN-1-i] == g_eggSeqP[g_eggSeqN-i]) return false;
  return true;
}

/* ==================== 好感度：账本与阶段 ====================
   和电视头同一套算法，只是这里不画页面 —— 160×128 放不下，也不需要。
   客户看到的差别是：一上来摸它会躲，混熟了才脸红冒爱心，摸太多会烦。 */

static uint8_t bondStageIdx(uint8_t b) {
  if (b < 25) return 0;   // 陌生
  if (b < 50) return 1;   // 熟悉
  if (b < 75) return 2;   // 亲近
  return 3;               // 依赖
}
static const char* bondStageName(uint8_t b) {
  switch (bondStageIdx(b)) {
    case 0: return "stranger";
    case 1: return "familiar";
    case 2: return "close";
    default: return "attached";
  }
}

/* 断电不丢：存 NVS。天天不关机也不写坏 —— 只在摸的时候写一次，一天几十次。 */
static void bondLoad(void) {
  Preferences p;
  if (!p.begin("bond", true)) { g_lastSeen = millis(); return; }
  g_bond    = p.getUChar("bond", 10);
  g_mood    = (int8_t)p.getChar("mood", 0);
  g_wasAway = (p.getUChar("away", 0) == 1);
  g_wasMad  = (p.getUChar("mad",  0) == 1);
  p.end();
  g_lastSeen = millis();          // 开机算"刚见到"，不沿用上次的绝对时间
  Serial.printf("[bond] load bond=%u mood=%d stage=%s\n",
                (unsigned)g_bond, (int)g_mood, bondStageName(g_bond));
}

static void bondSave(void) {
  Preferences p;
  if (!p.begin("bond", false)) return;
  p.putUChar("bond", g_bond);
  p.putChar("mood",  (char)g_mood);
  p.putUChar("away", g_wasAway ? 1 : 0);
  p.putUChar("mad",  g_wasMad  ? 1 : 0);
  p.end();
}

/* 每次互动都刷新"见到你"的时刻；超过 24 小时没见，攒一笔"你很久没回来" */
static void bondTouch(uint32_t now) {
  if (g_lastSeen && (uint32_t)(now - g_lastSeen) > 86400000UL) {
    g_wasAway = true;
    g_mood    = (int8_t)constrain((int)g_mood - 12, -50, 50);
    Serial.println("[bond] you were away > 24h");
  }
  g_lastSeen = now;
  g_wasMad   = false;             // 回来哄一下气就消
}

/* 摸一下之后该给什么反应。只记账 + 出结论，动作交给 petReact 做。
   返回类型刻意写 uint8_t 而不是 BondReaction —— Arduino 自动生成的原型会插到
   文件最前面，那里还没有 enum 定义，写枚举名会编译不过（踩过）。 */
static uint8_t bondPet(bool head, uint32_t now) {
  (void)head;
  bondTouch(now);
  g_petStreak++;
  uint8_t st = bondStageIdx(g_bond);
  BondReaction r;

  if (g_petStreak >= 5) {                       // 连摸太多：跟真的小动物一样会烦
    r = BR_ANNOYED;
    g_mood   = (int8_t)constrain((int)g_mood - 8, -50, 50);
    g_wasMad = true;
  } else if (st == 0) {                         // 底子浅：躲开 + 嫌弃
    r = BR_STRANGER;
    g_mood = (int8_t)constrain((int)g_mood - 3, -50, 50);
  } else if (st >= 2 && g_mood >= 10) {         // 够熟 + 心情好：脸红冒爱心
    r = BR_LOVE;
    g_mood = (int8_t)constrain((int)g_mood + 6, -50, 50);
  } else {                                      // 一般：开心
    r = BR_HAPPY;
    g_mood = (int8_t)constrain((int)g_mood + 4, -50, 50);
  }

  /* 底子涨得极慢：心情够好、而且不是连摸，才 +1。
     这条是"养成"的关键 —— 一次摸不满，得处几十次才升一档。 */
  if (g_mood >= 15 && g_petStreak <= 3) {
    g_bond = (uint8_t)constrain((int)g_bond + 1, 0, 100);
  }
  bondSave();
  Serial.printf("[bond] pet#%u bond=%u(%s) mood=%d -> react=%d\n",
                (unsigned)g_petStreak, (unsigned)g_bond, bondStageName(g_bond),
                (int)g_mood, (int)r);
  return r;
}

/* 停手 25 秒 = 这一次互动结束，连摸计数清零 */
static void bondTick(uint32_t now) {
  if (g_petStreak && g_lastSeen && (uint32_t)(now - g_lastSeen) > 25000) {
    g_petStreak = 0;
  }
}

static void petReact(uint32_t now, bool head) {
  bool woke = g_asleep;                     // 刚才是不是睡着的
  g_asleep      = false;
  g_drowseBlink = 0;
  g_lastPet     = now;                      // 有人来了，困/睡的计时重来
  g_neckPend    = false;                    // 取消还没执行的下一次注视

  if (woke) {
    /* 被弄醒：先一惊，再慢慢回神。不笑 —— 刚醒的人不会先笑。
       弄醒算一次见面（bondTouch），但不计入"连摸"，因为这是你把它吵醒，
       不是它愿意被摸。 */
    bondTouch(now);
    faceSetDir(0, 140.0f);
    faceSetMood(M_STARTLE, 180.0f);
    g_tiltTgt = (float)constrain(tiltLook() - 6, g_tiltLo, g_tiltHi);
    g_neckTgt = (float)g_panHome;
    g_gazeAt  = now + 2400;
    Serial.println(head ? "touch head (woke)" : "touch chin (woke)");
  } else {
    /* 反应由"关系底子 + 今天心情"决定，不再是"摸第几下就演第几套"。
       同一个动作，陌生期和亲密期给的东西完全不同 —— 这才有养成感。 */
    BondReaction r = (BondReaction)bondPet(head, now);
    switch (r) {
      case BR_ANNOYED:
        /* 连摸 5 下：真恼了，抖一下，头往后躲 */
        faceSetMood(M_ANGRY2, 200.0f);
        g_tiltTgt = (float)constrain(tiltLook() + 6, g_tiltLo, g_tiltHi);
        g_neckTgt = (float)g_panHome;
        g_gazeAt  = now + 1600;
        break;

      case BR_STRANGER:
        /* 底子浅（陌生）：不看你，眼睛溜走 + 嫌弃 */
        faceSetDir(head ? 3 : 0, 300.0f);
        faceSetMood(M_DESPISE, 260.0f);
        g_tiltTgt = tiltLook();
        g_neckTgt = (float)constrain(g_panHome + 10, NECK_MIN, NECK_MAX);
        g_gazeAt  = now + 2200;
        break;

      case BR_LOVE:
        /* 够熟 + 心情好：脸红、爱心、头主动往你手上靠 */
        faceSetDir(0, 120.0f);
        faceSetMood(M_LOVE, 320.0f);
        g_tiltTgt = (float)constrain(tiltLook() - (head ? 9 : 3), g_tiltLo, g_tiltHi);
        g_neckTgt = (float)constrain(g_panHome + (head ? 0 : 14), NECK_MIN, NECK_MAX);
        g_gazeAt  = now + 2400;
        g_warmAt  = now + 2600;              // 2.6 秒后开始退：love -> happy -> normal
        break;

      default:
        /* 一般：摸头就抬头看你笑，挠下巴就舒服得歪过去。
           两种反应刻意做得不一样，不能雷同。 */
        if (head) {
          faceSetDir(0, 90.0f);
          g_tiltTgt = (float)constrain(tiltLook() - 12, g_tiltLo, g_tiltHi);
          g_neckTgt = (float)g_panHome;
          faceSetMood(M_HAPPY, 220.0f);
          g_gazeAt  = now + 2600;
        } else {
          g_tiltTgt = (float)constrain(tiltLook() + 7, g_tiltLo, g_tiltHi);
          g_neckTgt = (float)constrain(g_panHome + 18, NECK_MIN, NECK_MAX);
          faceSetMood(M_SHY, 240.0f);
          g_gazeAt  = now + 1800;
        }
        break;
    }
  }

  /* 第 1 下也把温存链起点立好：只摸一下不动它，它自己会笑一会儿再回神。 */
  if (!g_warmAt) g_warmAt = now + 3000;

  /* 反应别被自动模式下一帧就盖掉 */
  if (g_auto) g_nextMood = now + 2200;
}

/* ==================== 触摸过滤层 ====================
   2026-11-16 18:2x 加。起因：准备用海绵胶把触摸板贴到头上，用户担心
   "贴上去会一直感应"。

   TTP223 是最便宜的一档电容触摸，**没有基线跟踪**：上电校准一次，之后
   介质厚度变了、压力变了、温度变了，它自己不会修。海绵胶厚、有气泡、
   压力不均，正好把这个缺点放大 —— 输出会在阈值附近抖，表现就是
   "没人碰，它自己一秒笑一次"。

   换胶是治本（UV 胶点四角，中间悬空）。这一层是止损：装进壳里之后
   也不至于抽风。四道，全是纯过滤，正常触摸（100ms~1s）一条都碰不到：

     ① 30ms 去抖       连续 3 帧为高才算按下。人手触摸 100ms 以上，感觉不到
     ② 上电静默        开机那一刻已经是高的，等它掉下来一次才启用
     ③ 卡住检测        持续高 2 秒 = 压着/贴死，此后不再触发
     ④ 抖动熔断        3 秒内触发 5 次 = 不是人手，静默 8 秒

   坑：时间戳不能用 `now | 1`。millis() 为偶数时它比 now 大 1ms，下一秒
   算差值得到 -1，转成 uint32 就变成"四十多万秒前"，立刻误判卡住。
   这里统一用 `now + 1` 占位 + **有符号**比较。 */

struct TouchCh {
  uint8_t  lvl;      // 连续高帧数
  uint32_t hiAt;     // 高电平开始时刻（0 = 当前不是高）
  bool     stuck;
  bool     armed;    // 上电时已经高 -> 掉下来一次才置 true
  uint8_t  burst;    // 3 秒窗口内的触发次数
  uint32_t burstT;
  uint32_t muteAt;
};
static TouchCh g_tch[2];

static bool touchFilter(int ch, bool raw, uint32_t now) {
  TouchCh &t = g_tch[ch];

  if (raw) {
    if (t.lvl < 3) t.lvl++;
    if (!t.hiAt) t.hiAt = now + 1;                 // +1 占位，别用 0

    if ((int32_t)(now - t.hiAt) > 2000) t.stuck = true;   // ③
    if (!t.armed) return false;                           // ②
    if (t.stuck)  return false;                           // ③
    if ((int32_t)(now - t.muteAt) < 0) return false;      // ④
    return t.lvl >= 3;                                    // ①
  }

  t.lvl   = 0;
  t.hiAt  = 0;
  t.stuck = false;
  t.armed = true;                                  // 掉下来过 = 正式启用
  return false;
}

static void touchBurstTick(int ch, uint32_t now) {
  TouchCh &t = g_tch[ch];
  if (!t.burstT || (int32_t)(now - t.burstT) > 3000) { t.burstT = now + 1; t.burst = 1; }
  else t.burst++;

  if (t.burst >= 5) {                              // ④ 人手不会 3 秒摸 5 下
    t.muteAt  = now + 8000;
    t.burst   = 0;
    t.burstT  = 0;
    Serial.println("touch muted (bouncing or stuck)");
  }
}

static void handleTouch(uint32_t now) {
  bool v1 = touchFilter(0, digitalRead(PIN_TOUCH),  now);   // 头顶
  bool v2 = touchFilter(1, digitalRead(PIN_TOUCH2), now);   // 下巴

  /* 彩蛋 A：两块一起按住不放 —— 它"卡住了" */
  if (v1 && v2) {
    if (!g_eggBothAt) g_eggBothAt = now + 1;
    else if ((int32_t)(now - g_eggBothAt) > 1500 && g_moodId != M_GLITCH) {
      faceSetMood(M_GLITCH, 1500.0f);
      if (g_auto) g_nextMood = now + 3000;
      g_eggBothAt = 0;
      g_touchAt = g_touch2At = 0;
      Serial.println("egg");
    }
  } else {
    g_eggBothAt = 0;
  }

  /* 彩蛋 B：只按住下巴，一直不松手（真的 5 秒）—— 它在等你。
     2026-11-16 18:3x 修：这里原来是 `now | 1` + 无符号比较，now 为偶数时
     时间戳比 now 大 1ms，而主循环一轮不到 1ms，同一毫秒内第二次进来
     差值变成 4294967295，于是"按一下就死鱼眼"，命中率 50%。 */
  if (v2 && !v1) {
    if (!g_eggChinAt) g_eggChinAt = now + 1;
    else if ((int32_t)(now - g_eggChinAt) > 5000 && g_moodId != M_DEAD) {
      faceSetMood(M_DEAD, 2800.0f);
      if (g_auto) g_nextMood = now + 4200;
      g_eggChinAt = 0;
      g_touch2At  = 0;
      Serial.println("egg");
    }
  } else {
    g_eggChinAt = 0;
  }

  /* 头顶优先。两个一起摸时只演头顶那套，并且顺手取消下巴的回落，
     否则两套动作会在同一帧里互相覆盖，看起来像抽搐。 */
  if (v1 && !g_touchLast && (int32_t)(now - g_touchCool) >= 0) {
    g_touchCool = now + 1400;
    g_touchAt   = now;
    g_touch2At  = 0;
    touchBurstTick(0, now);
    petReact(now, true);
  } else if (v2 && !g_touch2Last && (int32_t)(now - g_touch2Cool) >= 0) {
    g_touch2Cool = now + 1400;
    g_touch2At   = now;
    g_touchAt    = 0;
    touchBurstTick(1, now);
    petReact(now, false);
  }
  /* 彩蛋 C：头、下巴交替摸（像在逗它）—— 连摸 5 次、4 秒内 */
  if ((v1 && !g_touchLast) || (v2 && !g_touch2Last)) {
    eggSeqPush(v1 ? 1 : 0, now);
    if (eggAlternating() && g_moodId != M_RAINBOW) {
      faceSetMood(M_RAINBOW, 3000.0f);
      if (g_auto) g_nextMood = now + 4400;
      g_eggSeqN = 0;
      Serial.println("egg");
    }
  }

  g_touchLast  = v1;
  g_touch2Last = v2;

  if (g_touchAt && (uint32_t)(now - g_touchAt) > 1300) {     // ④ 头顶回落
    g_touchAt = 0;
    g_tiltTgt = tiltLook();
    if (g_auto) g_nextMood = now + 1800;
  }
  if (g_touch2At && (uint32_t)(now - g_touch2At) > 1100) {   // ④ 下巴回落（快一点，像缩一下就回来了）
    g_touch2At = 0;
    g_tiltTgt  = tiltLook();
    g_neckTgt  = (float)g_panHome;
    if (g_auto) g_nextMood = now + 1500;
  }
}

// ---------------- loop ----------------
void loop() {
  handleSerial();
  handleBle();          // 蓝牙来的命令也在主线程执行，跟串口完全同一条路

  uint32_t now = millis();
  handleBootBtn(now);   // 板载 BOOT 键：按一下演一遍"缩眼 + 打字"
  handleTouch(now);     // 摸头：看你→抬头→笑；摸下巴：缩→歪头→眯眼。两个都摸时头顶优先
  bondTick(now);        // 停手 25 秒 = 这次互动结束，连摸计数清零

  /* 手机连上/断开的反应放在主循环做，不在蓝牙回调里做 ——
     回调在另一个任务，直接改表情状态会跟渲染打架。 */
  if (g_bleJustIn) {
    g_bleJustIn = false;
    /* 有人来了先点一下头（有 TILT 就是真低头，没 TILT 就只是眼睛沉一下），
       0.9 秒后自己切笑脸。比"直接蹦个笑脸"像个人 —— 打招呼是有顺序的。 */
    faceSetMood(M_NOD);
    g_greetAt = now + 900;
    if (g_auto) g_nextMood = now + 1800;        // 别让自动模式马上把它盖掉
    Serial.println("BLE connected");
  }
  if (g_greetAt && (int32_t)(now - g_greetAt) >= 0) {
    g_greetAt = 0;
    faceSetMood(M_HAPPY);                       // 点头演完接笑脸
    if (g_auto) g_nextMood = now + 2200;
  }
  if (g_bleJustOut) {
    g_bleJustOut = false;
    g_auto = true;                              // 手机走了，恢复自己演
    g_nextMood = now + 1500;
    g_nextDir  = now + 600;
    Serial.println("BLE disconnected");
  }

  /* 全部表情轮播（长按 BOOT 进入）：每 2 秒换一个，25 个循环。
     2026-12-06 19:5x 按用户要求改成**固定在左上角小眼状态**轮播 ——
     要看的是"每个表情缩小后长什么样"，不是大眼版。
     g_zoomIdleAt 保持 0：不然 10 秒超时会把眼睛放大回去。
     轮播期间不让自动行为插嘴，否则它随手一换就把当前这个盖掉。 */
  if (g_showAll) {
    g_zoomTarget = 1.0f;
    g_zoomIdleAt = 0;
    if ((int32_t)(now - g_showNext) >= 0) {
      faceSetMood(g_showIdx, 220.0f);
      Serial.printf("[show] %2d/%d %s\n", (int)g_showIdx, (int)MOOD_COUNT,
                    MOOD_NAMES[g_showIdx]);
      g_showIdx  = (uint8_t)((g_showIdx + 1) % MOOD_COUNT);
      g_showNext = now + 2000;
    }
  } else {
    autoBehavior(now);
  }

  /* 眼先头后：眼睛已经转过去 100~160ms 了，头才开始跟。
     水平（pan）和竖直（tilt）一起动 —— 以前只动 pan，所以只会左右摆头。 */
  if (g_auto && g_neckPend && (int32_t)(now - g_neckLag) >= 0) {
    g_neckPend = false;
    g_neckTgt  = g_pendPan;
    g_tiltTgt  = g_pendTilt;
  }

  uint32_t dt = now - lastFrameMs;
  if (dt < (1000 / TARGET_FPS)) return;
  lastFrameMs = now;

  g_faceStepMs = (float)dt;
  g_faceT += dt * 60.0f / 1000.0f;    // 虚拟 60fps 帧号，动画节拍全靠它

  /* 脖子：目标角 = 命令/巡视给的角 + 摇头表情的摆动。
     摆动来的时候必须"直接跟"，不能过平滑 —— swing 是 0.35 秒内左右甩完的，
     用 0.2 秒的时间常数去追，幅度会被吃掉一半，看着像头懒得动。 */
  float sw = faceNeckSwingDeg();
  float neckTarget = constrain(g_neckTgt + sw, (float)g_panLo, (float)g_panHi);
  if (fabsf(sw) > 0.05f) {
    if (fabsf(neckTarget - g_neckPos) > 0.2f) {
      g_neckPos = neckTarget;
      servoWriteDeg(PIN_NECK, (int)lroundf(g_neckPos));
      faceSetNeckPan(g_neckPos - (float)g_panHome);
    }
  } else if (fabsf(neckTarget - g_neckPos) > 0.05f) {
    g_neckPos += (neckTarget - g_neckPos) * (1.0f - powf(0.86f, dt * 60.0f / 1000.0f));
    servoWriteDeg(PIN_NECK, (int)lroundf(g_neckPos));
    faceSetNeckPan(g_neckPos - (float)g_panHome);
  }

  /* 竖直轴：目标角 = 手动给的角 + 点头曲线。
     平滑系数分两档：点头正在演的时候用 0.72（跟手，不然 250ms 的一个来回
     会被平滑吃掉一半幅度，看着像"头懒得点"）；静止时用 0.86，跟脖子一致，
     慢慢回位才不像机械臂。 */
  float nodDeg = faceNeckNodDeg() * (float)TILT_DOWN_SIGN;
  /* 呼吸：±1.2°、约 4 秒一个来回。肉眼看不出在动，但头永远不是一块石头。
     静止的舵机看久了就是"关机了"，这一点点漂移是活物感的一半。 */
  float breath = g_auto ? 1.2f * sinf(g_faceT * 0.030f) : 0.0f;
  float tiltTarget = constrain(g_tiltTgt + nodDeg + breath, (float)g_tiltLo, (float)g_tiltHi);
  if (fabsf(tiltTarget - g_tiltPos) > 0.05f) {
    float k = (fabsf(nodDeg) > 0.05f) ? 0.72f : 0.86f;
    g_tiltPos += (tiltTarget - g_tiltPos) * (1.0f - powf(k, dt * 60.0f / 1000.0f));
    servoWriteDeg(PIN_TILT, (int)lroundf(g_tiltPos));
  }

  /* 聊天时不再闭眼 —— 改成眼睛缩到左上角（2.0 那套），下半屏让给字。
     animZoomTick 每帧推进缩放，必须放在 faceRender 之前：这一帧的 PX 才是对的。 */
  animZoomTick(now);

  faceRender();

  /* ---- 聊天文字 ----
     小眼钉在左上角，字从 y=42 往下排 4 行；打完留 4 秒读，然后飘回大眼。
     2026-12-06 18:5x 补上 2.0 的一个细节：**缩到一半以上才铺字**。
     不设这个门槛的话，眼睛刚起步、还占着大半屏，第一行字就已经压上去了。 */
  if (g_chatOn) {
    zoomEnterChat(now);
    if (g_zoomT > 0.55f) {                 // 2.0 同款门槛
      bool typing = drawChatText(now);
      if (!g_waveListenAt) g_waveListenAt = now;
      drawWave(now, typing);               // 还在打 = 波形动；打完 = 一条细线
      if (typing) {
        g_chatEndAt = now + 4000;
      } else if (g_chatEndAt && (int32_t)(now - g_chatEndAt) >= 0) {
        g_chatOn        = false;
        g_chatEndAt     = 0;
        g_waveListenAt  = 0;
        g_typeOn        = false;
        g_zoomTarget    = 0.0f;   // 飘回大眼
        g_zoomIdleAt    = 0;
        faceSetMood(M_NORMAL, 320.0f);
        g_nextMood = now + 2400;
        Serial.println("[chat] done, zoom out");
      }
    }
  }

  /* 左上角帧率字样：开发期留着看得见性能，正式摆桌上用 f 0 关掉。
     关掉时连 setCursor/printf 都不走，省一点是一点。 */
  if (g_showFps) {
    /* 2026-11-16 19:35：回退成只有帧率一行。
       舵机角度 / 芯片温度 / 剩余堆那三行是调试用的，展示时挡眼睛，撤掉。 */
    spr.setTextColor(TFT_WHITE, TFT_BLACK);
    spr.setCursor(2, 2);
    spr.printf("%2lufps", (unsigned long)fpsShown);
  }

  spr.pushSprite(0, 0);

  fpsCount++;
  if (now - fpsLast >= 1000) {
    fpsLast = now;
    fpsShown = fpsCount;
    fpsCount = 0;
  }
}
