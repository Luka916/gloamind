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
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "pet_face.h"
#include "font_zh.h"
#include "font_bin.h"      // 2026-11-27：Unifont 16x16 全中文字库（6779字，免费商用）
#include "../../shared/servo_drv.h"
#include <FFat.h>   /* 10MB ffat 分区（0x610000，0x9E0000）。fs_probe 已实测可挂载 */
#include <Preferences.h>  /* 蓝牙禁用标记改存 NVS：这个板子的 FAT 分区现在写不进去 */
#include <WiFi.h>   /* 只用来做"射频体检"：扫一次 AP 就知道天线和前端好不好 */
#include <WiFiClientSecure.h>   /* 2026-11-27：接 DeepSeek 要 TLS */
#include <HTTPClient.h>
#include <ArduinoJson.h>        /* POST 的 body 和回的 JSON 都用它拼/拆，别手写 */
#include <Wire.h>               /* 2026-11-28：PCF8563 时钟走 I2C */
#include <esp_sntp.h>            /* sntp_get_sync_status()：判断 NTP 真同步完了没 */

/* ==================== BJD 电视头：没有云台 ====================
   客户要的是一个挂在娃娃脖子上的小电视，固定不动。
   所以把舵机输出全部变成空操作：
     - 角度、注视目标、睡觉垂头这些数值照算（不删代码，改动最小）
     - 但一个电平都不往外发，引脚悬空也不会乱抖
   想以后加回云台（比如汽车桌宠），把 HAS_GIMBAL 改成 1 就行。
   servoGlideTo 不重定义：它内部调 servoWriteDeg，被吃掉后只剩纯计算，
   正好让"眼睛跟着头转"的数值逻辑继续工作，只是头不动。 */
#define HAS_GIMBAL 0
#if !HAS_GIMBAL
  #define servoAttach(p)
  #define servoWriteDeg(p, d)
  #define servoRelease(p)
#endif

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
static bool g_starForce = false;   // `star 1` 强制开充电星星（演示用，放这里因为命令处理要用）
static uint16_t g_batPct = 0xFFFF;   // 0xFFFF = 还没测（提前声明，好感度页要用）
static uint8_t g_page = 0;           // 0=正常 1=左界面(好感度) 2=右界面(待定)
static uint8_t g_bond = 10;            // 好感度底子（提前声明，命令要用）
static int8_t  g_mood = 0;             // 今天心情
static bool   g_wasAway = false, g_wasMad = false;

// ---------------- 引脚 ----------------
#define PIN_SCK   12
#define PIN_MOSI  11
#define PIN_CS    10
#define PIN_DC     9
#define PIN_RST    8
#define PIN_BLK    7
#define PIN_NECK  14        // 云台舵机信号（黄线）· 水平 PAN
#define PIN_TILT  18        // 云台舵机信号（黄线）· 竖直 TILT
#define PIN_TOUCH 5         // 头顶触摸板 OUT（TTP223，BJD 单跑 GPIO5；原 13 让给麦克风）
#define PIN_TOUCH2 17       // 下巴触摸板 OUT
/* 2026-11-27：客户要"摸左脸看左、摸右脸看右"，左右各加一个 TTP223。
   四个触摸板 VCC 全并 3V3、GND 全并 GND，只有 OUT 各走各的，不能并。 */
#define PIN_TOUCH_L 15      // 左脸（摸它 → 眼睛看 9 点方向）
#define PIN_TOUCH_R 16      // 右脸（摸它 → 眼睛看 3 点方向）
/* 2026-11-26 15:1x：把板载 BOOT 键（GPIO0）当"位置微调键"。
   为什么要这个：改眼睛位置本来要我发串口命令、用户看、再回报，一来一回好几分钟。
   直接把键交给用户：按一下挪 4px，按到看着正了喊一声，我读值写死。
   长按 1 秒切方向（右→下→左→上），屏幕右上角实时显示当前数值。
   运行时读 GPIO0 不会进下载模式 —— 下载模式只在复位那一刻采样。 */
#define PIN_BOOT  0

/* 2026-11-27 晚：BOOT 键现在只用来调两个"钉死的眼睛中心"。
   2026-11-27 23:1x：客户说默认的小眼位置（46,48）已经是最完美的，不用调。
     所以这两项都关掉 —— 开机直接进正常表情，BOOT 不会再把画面带进调整页，
     只剩"按住 20 秒关机"。以后要再调：串口发 `e 1`（小眼）/ `e 2`（大眼），
     按住 3 秒退出；调完的值会存 NVS，断电不丢。
   ADJ_AUTO_ENTER     1 = 开机自动弹调整页
   ADJ_BOOT_TAP_ENTER 1 = 正常模式点一下 BOOT 进调整页 */
#define ADJ_AUTO_ENTER      0
#define ADJ_BOOT_TAP_ENTER  0

// ---- 麦克风 INMP441（I2S 输入，BJD 单用来做"说话唤醒 + 固定命令词"）----
#define PIN_MIC_SCK 4       // BCLK
#define PIN_MIC_WS  6       // LRCLK
#define PIN_MIC_SD  13      // DATA

// ---- 电量检测（电池 B+ 经 100k/100k 分压后进 ADC）----
#define PIN_VBAT    2       // ADC1_CH2，客户把电阻接在 GPIO2（2026-11-28），不用挪线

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
static bool     g_showFps  = true;   // 左上角帧率字样，f 0 可关（正式摆桌上时关掉）
static uint32_t g_nextMood = 0;
static uint32_t g_nextDir  = 0;

/* 2026-11-25 23:24：顺序轮播（r 命令）。
   随机抽肉眼看不出"每个表情都演过"，验收和给客户演示都需要按顺序走一遍。
   g_seqMode 打开后 autoMood 不抽随机，按 0→24 递增，每个停 SEQ_DWELL 毫秒。 */
static bool     g_seqMode  = false;
static int      g_seqIdx   = -1;
static const uint32_t SEQ_DWELL = 7000;

/* 2026-11-26：标尺模式（q 命令）。用来一锤定音判断"到底是眼睛画偏了，
   还是这块屏的玻璃可视区不在 GRAM 原点"。
   打开后面画上是纯几何图形：中心十字 + 左右两个等距白方块 + 上下刻度。
   判断方法只有一句：红竖线到左玻璃边的距离，和到右玻璃边的距离，一样宽吗？
     一样宽 → 眼睛的坐标没问题，是偏移旋钮没调（用 o 命令拧）
     左边窄 → 整幅画面要往右挪
   标尺本身也吃 g_offX/g_offY，所以它显示的就是"校正之后"的位置。 */
static bool     g_ruler     = false;
static bool     g_measure   = false;   // q 2：眼睛照常画，但叠上理论框

/* 开机/关机动画状态（drawWelcome / drawBye 在文件后面，状态得先声明，命令里要用） */
static uint8_t  g_anim     = 0;     // 0=正常 1=welcome 2=bye
static uint32_t g_animT0   = 0;
static bool     g_powerOff = false; // 关机动画演完，画面保持黑

/* 2026-11-27：聊天模式的"眼睛缩到左上角"状态（提前声明，命令里要用） */
static float    g_zoomT      = 0.0f;   // 当前缩放进度：0=全屏大，1=左上角小
static float    g_zoomTarget = 0.0f;   // 目标
static uint32_t g_zoomIdleAt = 0;      // 进聊天模式的时间，用于 10 秒超时

/* ==================== 两个"钉死"的眼睛中心（2026-11-27 晚） ====================
   客户的要求：不管正常眼睛当下在 12 个方位的哪一个，缩到左上角都必须落在
   **同一个固定点**上；这个点他要自己用 BOOT 键一格一格调。

   所以把两个位置都提成"屏幕像素坐标"的变量，不再散落在算式里：
     g_bigCX/g_bigCY   —— 正常大眼的中心。160,120 = 屏幕正中（数学上就是正的）
     g_smallCX/CY      —— 左上角小眼的中心。默认 46,48
   两个都存 NVS，断电不丢；串口 `e` 能进调整页，BOOT 键挪，调好了直接跑。

   ★ 为什么以前会"越用越偏左"：旧版 BOOT 短按就是挪眼睛（一步 4px，方向靠长按换），
     客户按 BOOT 测关机的时候其实一路在把眼睛往左挪，而且只有重启才复位。
     现在短按只在调整页里生效，正常模式按 BOOT 不会动眼睛。 */
static float g_bigCX   = 160.0f, g_bigCY   = 120.0f;
static float g_smallCX = 46.0f,  g_smallCY = 48.0f;

static bool    g_adjMode = false;      // 调整页开着
static uint8_t g_adjPage = 1;          // 0=大眼 1=左上角小眼
static uint8_t g_adjAxis = 0;          // 当前按键方向：0=右 1=下 2=左 3=上
static const char* ADJ_NAME[4] = {"R", "D", "L", "U"};
static bool    g_adjDirty = false;     // 有改动还没落盘
static uint32_t g_adjSaveAt = 0;       // 停手 0.9 秒后自动存，别每按一下写一次 flash

/* 位置存 NVS（namespace 短，NVS 名字上限 15 字符） */
static void eyePosLoad(void) {
  Preferences p;
  if (p.begin("eyepos", true)) {
    g_bigCX   = p.getFloat("bcx", 160.0f);
    g_bigCY   = p.getFloat("bcy", 120.0f);
    g_smallCX = p.getFloat("scx", 46.0f);
    g_smallCY = p.getFloat("scy", 48.0f);
    p.end();
  }
}
static void eyePosSave(void) {
  Preferences p;
  if (p.begin("eyepos", false)) {
    p.putFloat("bcx", g_bigCX);
    p.putFloat("bcy", g_bigCY);
    p.putFloat("scx", g_smallCX);
    p.putFloat("scy", g_smallCY);
    p.end();
    g_adjDirty = false;
  }
}
/* 这两个在文件后面才定义（要用到 tiltLook/舵机），先声明给串口命令用 */
static void eyePosEnter(int page);
static void eyePosExit(void);
/* AI 对话（定义在后面，命令里要先叫） */
static void aiChat(const String& text);
static bool aiSaveCfg(const String& ssid, const String& pass);
static bool aiWifiEnsure(void);

/* ---- 困 / 睡 三级递进 ---- */
static uint32_t g_lastPet     = 0;    // 最后一次互动（被摸 / 收到命令）
static uint8_t  g_drowseBlink = 0;    // 打瞌睡时已经合眼几次
static bool     g_asleep      = false;

/* ==================== 聊天文字：打字机 + 像素中文字库（2026-11-27） ====================
   字库：GNU Unifont 11.0.03（GPLv2+ 带字体嵌入例外，免费商用），16x16 点阵，
         覆盖 GB2312 全部 6779 个汉字/符号。转成紧凑二进制放在 font_bin.h。
   打字节奏：普通字 55ms，逗号后停 220ms，句号/问号/感叹号后停 340ms。
   光标只在停顿时闪，打字时实心跟着走 —— 这是"像人在想"的关键。

   中文一个字 3 字节 UTF-8，要先解码成 Unicode，再二分查字库拿点阵。 */
#define TXT_MAX_CH  160                  // 最多 160 个字（中文）；屏上实际能放 9 行 x 18 列 = 162
#define TXT_LEFT    8
#define TXT_TOP     76                   // 躲开左上角缩小的眼睛（占 y≈10~58）
#define TXT_CW      17                   // 16px 字宽 + 1px 间距
#define TXT_LH      18
#define TXT_COLS    18                   // (320 - 8*2) / 17 ≈ 17，留点余量

static const char* g_typeText = "";
static uint16_t    g_typeAt[TXT_MAX_CH];   // 每个字该出现的时刻(ms)
static uint8_t     g_typeRow[TXT_MAX_CH];
static uint8_t     g_typeCol[TXT_MAX_CH];
static uint16_t    g_typeCp[TXT_MAX_CH];   // 每个字的 Unicode（UTF-8 解码后）
static int         g_typeN    = 0;         // 字数（不是字节数）
static uint32_t    g_typeT0   = 0;
static bool        g_typeOn   = false;

/* UTF-8 解码：返回字符 Unicode，并推进 i 到下一个字符起点 */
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
  if ((c & 0xF8) == 0xF0 && *i + 3 < len) {
    /* 4 字节：emoji 都在这。字库里没有，返回 0 让上层整段跳过。
       以前这里只前进 1 字节，一个 😊 会变成 4 个替换符占 4 格 —— 就是客户看到的"空格"。 */
    *i += 4; return 0;
  }
  (*i)++; return 0xFFFD;   // 非法字节，显示替换符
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

/* 画一个 16x16 点阵字。字模每字 32 字节，每 2 字节一行，bit15 = 最左列 */
static void fontDraw(uint16_t cp, int x, int y, uint16_t color) {
  int idx = fontFind(cp);
  if (idx < 0) return;                       // 字库没有就跳过（不画方块）
  const uint8_t* b = &FONT_BITS[idx * FONT_BYTES];
  for (int row = 0; row < 16; row++) {
    uint16_t bits = ((uint16_t)b[row*2] << 8) | b[row*2+1];
    for (int col = 0; col < 16; col++) {
      if (bits & (1U << (15 - col))) spr.drawPixel(x + col, y + row, color);
    }
  }
}

/* 排版：中文按字换行（不需要按词，中文没有空格分词） */
static void typeLayout(void) {
  for (int i = 0; i < g_typeN; i++) {
    g_typeRow[i] = (uint8_t)(i / TXT_COLS);
    g_typeCol[i] = (uint8_t)(i % TXT_COLS);
  }
}

static void typeStart(const char* s, uint32_t now) {
  int byteLen = strlen(s);
  int bi = 0, n = 0;
  uint32_t acc = 0;
  while (bi < byteLen && n < TXT_MAX_CH) {
    uint16_t cp = utf8Next(s, byteLen, &bi);
    if (cp == 0) continue;                       // emoji / 4 字节字符：整段丢掉
    if (cp != ' ' && fontFind(cp) < 0) continue; // 字库没有的字（生僻字、符号）不占格
    g_typeCp[n] = cp;
    g_typeAt[n] = (uint16_t)(acc > 60000 ? 60000 : acc);
    g_typeRow[n] = 0; g_typeCol[n] = 0;

    // 停顿节奏：中文标点停得久一点，跟关机动画那版一致
    if      (cp == '，' || cp == ',' || cp == '、') acc += 220;
    else if (cp == '。' || cp == '？' || cp == '！' || cp == '?' || cp == '!' || cp == '.') acc += 340;
    else if (cp == ' ') acc += 25;
    else acc += 90;                          // 中文比英文慢一点，看得清
    n++;
  }
  g_typeN = n;
  typeLayout();
  g_typeT0 = now;
  g_typeOn = true;
}

/* zoomEnterChat 定义在文件后半段（要碰 g_zoomTarget/g_nextMood），这里先声明 */
static void zoomEnterChat(uint32_t now);

// ==================== AI 对话（DeepSeek）2026-11-27 ====================
/* 链路：手机蓝牙/电脑串口发 `x 你好`
        → 连 WiFi（一次，之后复用）
        → HTTPS POST https://api.deepseek.com/chat/completions
        → 取 choices[0].message.content
        → 眼睛缩左上角 + 气泡里一个字一个字打出来

   记忆：先做"最近 6 轮上下文"，存在 RAM 里，掉电就清。
   真正长期记忆（记住每一句话）以后接服务器/NVS，不在这版。

   为什么用 setInsecure()：不做证书链校验。代价是理论上可被中间人，
   家用玩具、只发聊天文本，换 40KB RAM 和几百毫秒启动时间，值。 */

#define AI_KEY          "sk-8a096956186544119b5dfb8c6cfd5c6e"
#define AI_HOST         "api.deepseek.com"
#define AI_PATH         "/chat/completions"
#define AI_MODEL        "deepseek-chat"      // 这个 key 实际路由到 deepseek-flash
#define AI_HIST_ROUNDS  6                    // 记住最近 6 轮（12 条消息）
#define AI_MAX_CHARS    150                  // 屏上 9 行 x 18 列 = 162 字，留点余量

/* WiFi 先留空：第一次用 `x wifi 名字 密码` 配一次，存 NVS，以后不用再烧固件。 */
#define AI_SSID_DEF     "iQOO Z10 Turbo+"   /* 2026-11-27 测试用手机热点，交付前清空 */
#define AI_PASS_DEF     "decode916182"

static String   g_aiSsid, g_aiPass;
static bool     g_aiCfgLoaded = false;
static String   g_aiHist[AI_HIST_ROUNDS * 2];
static int      g_aiHistN = 0;
static uint32_t g_aiLastMs = 0;

/* 2026-11-28 00:0x：客户要"原汁原味的 DeepSeek"，先把人设清空。
   空字符串 = 不往请求里塞 system 消息，回什么就是 DeepSeek 默认的回答。
   以后要人设，把这段填回中文描述就行。 */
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

/* 存 WiFi。密码可以有空格（取第一个空格后的全部），SSID 不能有空格 —— 够用了。 */
static bool aiSaveCfg(const String& ssid, const String& pass) {
  Preferences p;
  if (!p.begin("aiwifi", false)) return false;
  p.putString("ssid", ssid);
  p.putString("pass", pass);
  p.end();
  g_aiSsid = ssid; g_aiPass = pass; g_aiCfgLoaded = true;
  return true;
}

/* 连不上的时候必须知道"为什么断的"。status=6 只是"没连上"，
   真正的原因在事件回调的 reason 里：
     15  4WAY_HANDSHAKE_TIMEOUT  → 密码错（最常见）
     2   AUTH_EXPIRE             → 认证超时，通常也是密码/加密不匹配
     201 NO_AP_FOUND             → 压根没扫到（信道 12/13 或已关热点）
     205 CONNECTION_FAIL         → 被 AP 踢了（PMF/802.11w 要求最典型） */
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
    say("AI: 没配 WiFi，先发 u wifi 名字 密码\n");
    return false;
  }
  say("WiFi 连 %s ...\n", g_aiSsid.c_str());
  WiFi.persistent(false);        // 别把凭据反复写 flash，寿命要紧
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);          // 省电换延迟：聊天要快，不要 200ms 抖动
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

/* 把历史裁剪成最多 12 条，最老的先丢 */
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
  doc["max_tokens"]  = 240;
  doc["temperature"] = 1.0f;
  doc["stream"]      = false;

  JsonArray msgs = doc["messages"].to<JsonArray>();
  if (AI_PERSONA[0]) {                     // 人设空着就不发 system，保持原味
    JsonObject o = msgs.add<JsonObject>();
    o["role"] = "system";
    o["content"] = AI_PERSONA;
  }
  for (int i = 0; i < g_aiHistN; i++) {
    JsonObject o = msgs.add<JsonObject>();
    o["role"]    = (i & 1) ? "assistant" : "user";   // 0=user 1=assistant 交替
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

  /* WiFiClientSecure 对象 40KB 级别的 mbedtls 上下文，放堆上，别吃任务栈 */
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
      Serial.printf("[ai] resp %u bytes\n", (unsigned)payload.length());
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

/* 把 UTF-8 串按"字"截断到 n 个字（不能按字节切，会把汉字切半个） */
static String aiTruncChars(const String& s, int n) {
  int len = s.length(), i = 0, cnt = 0;
  while (i < len && cnt < n) { utf8Next(s.c_str(), len, &i); cnt++; }
  return s.substring(0, i);
}

/* 主入口：发一句话，等回话，上屏 */
static void aiChat(const String& text) {
  String msg = text; msg.trim();
  if (!msg.length()) return;

  g_aiLastMs = millis();
  zoomEnterChat(g_aiLastMs);          // 先把眼睛缩过去，客户能立刻看到"在听"
  typeStart("…", millis());           // 打一个省略号当"在想"

  if (!aiWifiEnsure()) { typeStart("没连上网络。", millis()); return; }

  String reply;
  uint32_t t0 = millis();
  bool ok = aiAsk(msg, reply);
  uint32_t dt = millis() - t0;
  if (!ok) { typeStart("网络走神了，再说一次？", millis()); return; }

  reply = aiTruncChars(reply, AI_MAX_CHARS);
  aiHistPush(true,  msg);
  aiHistPush(false, reply);

  Serial.printf("[ai] %lums: %s\n", (unsigned long)dt, reply.c_str());
  say("AI(%lums) %s\n", (unsigned long)dt, reply.c_str());

  zoomEnterChat(millis());            // 重新刷 10 秒倒计时
  typeStart(reply.c_str(), millis());
}


/* 圆角矩形气泡。TFT_eSPI 没有原生圆角填充，用"中间矩形 + 四角圆盘"拼出来。
   半径 8px ≈ 字高 16px 的一半，是 iMessage/微信那个温和的圆角比例。
   不要尖角 —— 客户明确说不要。 */
static void roundRect(int x, int y, int w, int h, int r, uint16_t fill, uint16_t edge) {
  if (w <= 0 || h <= 0) return;
  /* 填充：横竖两条矩形条 + 四个角的实心圆 */
  spr.fillRect(x + r, y, w - 2*r, h, fill);
  spr.fillRect(x, y + r, w, h - 2*r, fill);
  spr.fillCircle(x + r,     y + r,     r, fill);
  spr.fillCircle(x + w-1-r, y + r,     r, fill);
  spr.fillCircle(x + r,     y + h-1-r, r, fill);
  spr.fillCircle(x + w-1-r, y + h-1-r, r, fill);
  /* 描边：四条直线 + 四个圆弧（只画轮廓，画一圈圆再盖回内部） */
  spr.drawFastHLine(x + r, y,         w - 2*r, edge);
  spr.drawFastHLine(x + r, y + h - 1, w - 2*r, edge);
  spr.drawFastVLine(x,         y + r, h - 2*r, edge);
  spr.drawFastVLine(x + w - 1, y + r, h - 2*r, edge);
  for (int a = 0; a < 90; a += 6) {
    float rad = a * 3.14159f / 180.0f;
    int dx = (int)lroundf(r * cosf(rad)), dy = (int)lroundf(r * sinf(rad));
    spr.drawPixel(x + r - dx,     y + r - dy,     edge);
    spr.drawPixel(x + w-1-r + dx, y + r - dy,     edge);
    spr.drawPixel(x + r - dx,     y + h-1-r + dy, edge);
    spr.drawPixel(x + w-1-r + dx, y + h-1-r + dy, edge);
  }
}

static void drawChatText(uint32_t now) {
  if (!g_typeOn || g_typeN <= 0) return;

  uint32_t el = now - g_typeT0;
  int shown = 0;
  for (int i = 0; i < g_typeN; i++) if (el >= g_typeAt[i]) shown = i + 1;
  if (shown <= 0) return;

  /* 还在打字 → 续上活跃时间，否则十几秒的话会被 10 秒空闲判定中途踢回 */
  if (shown < g_typeN) g_zoomIdleAt = now;

  /* 2026-11-27 晚：客户说气泡框"没有颜色，就是和屏幕一样的黑色"。
     所以这里不画任何矩形/描边，直接黑底上打紫字 —— 看起来就是字浮在屏上。
     （roundRect 留着，客户以后想要实心框再把它打开就行。） */

  uint16_t color = spr.color565(185, 105, 255);   // 紫字（客户指定的文字颜色）
  int lastIdx = -1;
  for (int i = 0; i < shown; i++) {
    int x = TXT_LEFT + g_typeCol[i] * TXT_CW;
    int y = TXT_TOP + g_typeRow[i] * TXT_LH;
    if (y > 226) break;                      // 超出屏幕不画
    fontDraw(g_typeCp[i], x, y, color);
    lastIdx = i;
  }

  /* 光标：只有停顿时闪；打字时实心跟着走 */
  if (lastIdx >= 0) {
    int prevAt = g_typeAt[shown - 1];
    int nextAt = (shown < g_typeN) ? g_typeAt[shown] : (prevAt + 9999);
    bool pausing = (nextAt - prevAt) > 150;
    bool showCur = pausing ? (((el / 200) % 2) == 0) : true;
    int x = TXT_LEFT + (g_typeCol[lastIdx] + 1) * TXT_CW - 3;
    int y = TXT_TOP + g_typeRow[lastIdx] * TXT_LH;
    if (showCur && y <= 226)
      spr.fillRect(x, y + 2, 3, 13, spr.color565(185, 105, 255));
  }
}

/* ==================== Siri 式声波（2026-11-27） ====================
   位置：右上角，眼睛右边缘(~64px)到屏幕右边缘(320px)之间居中 → cx≈192。
   两段状态：
     ① 机器人正在打字 → 待机：一个小椭圆（安静，几乎不动）
     ② 打完字、停一下 → 展开成一条长椭圆，里面正弦波流动，表示"在听你说话"
   原理：SiriWave 的核心就是多根正弦波叠加，中间胖两头细。
         y = 振幅 × sin(x×频率 - 时间×速度) × 包络(中间1两头0)
   振幅从 0 平滑涨到最大 = 椭圆"张开"的过程。 */
static uint32_t g_waveListenAt = 0;     // 进入聆听状态的时间（打字完成后）
static bool     g_waveListening = false;

/* 画声波。t=当前毫秒；listening=false待机(小椭圆) true聆听(展开波动) */
static void drawWave(uint32_t now, bool listening) {
  /* 2026-11-28：客户说波离小眼太近、被眼睛右边的特殊标志挡住。
     小眼实际右缘约 76px（PX=3 时），原来 cx=192/span=108 → 左缘 84px，只差 8px。
     现在 cx=232/span=76 → 左缘约 156px，空隙 80px；右缘 308px，离屏边还留 12px。 */
  const int cx = 232;
  const int cy = 32;
  uint16_t col = spr.color565(180, 235, 255);   // 淡青，跟紫色字区分

  /* 振幅/宽度随状态平滑过渡：指数趋近，约0.4秒展开完 */
  static float amp = 0.0f, span = 14.0f;
  float ampT = listening ? 13.0f : 2.0f;
  float spanT = listening ? 76.0f : 12.0f;
  amp  += (ampT - amp) * 0.12f;
  span += (spanT - span) * 0.12f;

  uint32_t t = now - g_waveListenAt;
  float phase = t * 0.012f;              // 波形流动速度（SiriWave speed≈0.2的感觉）

  /* 画三根正弦波叠加（红绿蓝错相，叠出 Siri 那种彩色感），中间胖两头细 */
  for (int layer = 0; layer < 3; layer++) {
    uint16_t c = layer == 0 ? spr.color565(255, 90, 130)
              : layer == 1 ? spr.color565(120, 230, 180)
              :             spr.color565(150, 190, 255);
    float freq = 0.09f + layer * 0.02f;
    float off  = layer * 1.7f;
    for (int dx = -(int)span; dx <= (int)span; dx++) {
      float u = (float)dx / span;                     // -1..1
      float env = 1.0f - u * u;                       // 包络：中间1，两头0 → 椭圆
      if (env <= 0) continue;
      float y = amp * env * sinf(dx * freq - phase + off);
      int px = cx + dx, py = cy + (int)lroundf(y);
      spr.drawPixel(px, py, c);
      spr.drawPixel(px, py + 1, c);                   // 加粗一点，像素屏才看得见
    }
  }
  /* 椭圆轮廓线：待机时能看出是个小椭圆 */
  if (!listening)
    spr.drawEllipse(cx, cy, (int)span, 10, spr.color565(100, 160, 210));
}

/* 预览：中文句子，带逗号和句号，能看出打字停顿。
   以后接 AI，把模型返回的 UTF-8 中文传进 typeStart() 即可，字库是通用的。 */
static const char TXT_DEMO[] =
  "你好呀！我是你的小电视。我会眨眼，也会到处看。摸摸我的头，我就会开心。你说的话，我都会记住哦。";

/* ---- 摸太多次会烦（数字出处见下面 petTally） ---- */
static uint8_t  g_petCount = 0;
/* 温存链：摸第 2~3 下 -> love（爱心）；停手后 love 先淡成 happy，再缓成 normal。
   两段都用 700ms 插值，所以是"渐渐退去"，不是啪一下换脸。 */
static uint32_t g_warmAt   = 0;
static uint32_t g_petWin   = 0;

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
  say("o <x> <y>     整幅画面偏移（像素，正数往右/往下）——画面看着偏就拧它\n");
  say("q <0|1>       标尺模式（中心十字 + 左右等距白块，量屏有没有偏）\n");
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
    case 'm': case 'M': {
      int id = findMood(arg);
      if (id >= 0) { faceSetMood(id); say("mood -> %s\n", MOOD_NAMES[id]); }
      else say("unknown mood\n");
      break;
    }
    case 'x': case 'X': {
      /* 模拟摸头顶。不给参数就摸一下，`x 12` 连摸 12 下 ——
         用来验证"第 4 下不耐烦 / 第 8 下生气 / 第 12 下更生气"这条曲线，
         也用来给不摸它的人演示。 */
      int n = arg.length() ? constrain(arg.toInt(), 1, 30) : 1;
      bool wasAsleep = g_asleep;
      for (int i = 0; i < n; i++) {
        petReact(millis(), true);
        if (g_petCount == 4 || g_petCount == 8 || g_petCount == 12)
          say("  第 %u 下 -> %s\n", (unsigned)g_petCount, MOOD_NAMES[g_moodId]);
      }
      g_touchAt = millis();                    // 让"抬手"那套回落也照样跑
      say("pet x%d, 这一轮第 %u 下，当前 %s (wasAsleep=%d)\n",
          n, (unsigned)g_petCount, MOOD_NAMES[g_moodId], wasAsleep ? 1 : 0);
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
      say("pet=%u/45s drowsy=%d asleep=%d idle=%lus auto=%d\n",
          (unsigned)g_petCount, (g_petWin && (uint32_t)(millis() - g_lastPet) > 90000) ? 1 : 0,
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
    /* 2026-11-27：`v` 测试眼睛缩放动画（z 已被舵机释放占用，改用 v=view）。
       v      → 缩到左上角（模拟开始聊天）
       v 0    → 飘回放大
       不接 AI 也能看效果。 */
    case 'v': case 'V': {
      if (arg.length() && arg.toInt() == 0) {
        g_zoomTarget = 0.0f;
        g_zoomIdleAt = 0;
        g_typeOn     = false;          // 飘回去时文字一起收掉
        say("zoom out\n");
      } else {
        zoomEnterChat(millis());
        say("zoom in (chat mode, 10s idle -> back)\n");
      }
      break;
    }
    /* 2026-11-27：`y` 打字机预览（客户今天要看的那个）。
       为什么不用 t：t 已经是抬头舵机角度，改了会撞。y 取"typing"。
       y  → 缩到左上角 + 打一段英文（重复发会重头打） */
    case 'y': case 'Y': {
      if (g_zoomT < 0.55f) zoomEnterChat(millis());
      typeStart(TXT_DEMO, millis());
      say("type preview (%d chars)\n", g_typeN);
      break;
    }
    /* 2026-11-27 晚：`e` 眼睛位置调整页（Eye position）
       e      → 进/出切换（进的时候默认小眼页）
       e 1    → 小眼页（左上角，P1）
       e 2    → 大眼页（正常眼中心，P0）
       e 0    → 退出，回正常表情
       e s    → 立刻存 NVS 并报数值
       页里用 BOOT 键：短按挪一格、按住 0.7s 换方向、双击换页。 */
    case 'e': case 'E': {
      if (arg.length() == 0) {
        if (g_adjMode) eyePosExit(); else eyePosEnter(1);
      } else if (arg.charAt(0) == 's' || arg.charAt(0) == 'S') {
        eyePosSave();
        say("saved big=%.0f,%.0f small=%.0f,%.0f\n",
            (double)g_bigCX, (double)g_bigCY, (double)g_smallCX, (double)g_smallCY);
      } else {
        int m = arg.toInt();
        if (m == 0) eyePosExit();
        else if (m == 2) eyePosEnter(0);
        else eyePosEnter(1);
      }
      break;
    }
    case 'f': case 'F':
      g_showFps = (arg.toInt() != 0);
      say("fps overlay %s\n", g_showFps ? "on" : "off");
      break;
    /* 2026-11-26 15:4x：`s` 播关机动画（闭眼 → BYE → CRT 塌缩）然后黑屏；
       `s 0` 从黑屏叫醒 —— 真机上是客户拨开关断电，这条只是给我自己测。 */
    case 's': case 'S': {
      if (arg.length() && arg.toInt() == 0) {
        g_powerOff = false;
        g_anim = 0;
        tft.fillScreen(TFT_BLACK);
        faceSetMood(M_NORMAL, 300.0f);
        say("wake\n");
      } else {
        g_powerOff = false;
        g_auto = false;
        g_anim = 2;
        g_animT0 = millis();
        say("bye\n");
      }
      break;
    }
    case 'a': case 'A':
      g_auto = (arg.toInt() != 0);
      if (g_auto) { g_nextMood = millis() + 1200; g_nextDir = millis() + 800; }
      say("auto %s\n", g_auto ? "on" : "off");
      break;
    /* 2026-11-26：`g <毫秒>` 调逐格溶解的时长（网页那颗滑块，60~900）。
       不改画面结构，只改"扫过去多快"，所以随时可调、立刻生效，不用重编。 */
    case 'g': case 'G': {
      float v = arg.length() ? arg.toFloat() : g_disMs;
      if (v < 60)  v = 60;
      if (v > 900) v = 900;
      g_disMs = v;
      say("dissolve %dms\n", (int)v);
      break;
    }
    /* 2026-11-26 14:2x：`o <x> <y>` 整幅画面偏移（像素），正数往右/往下。
       用途：这块 2.0" 屏的玻璃可视区不在 GRAM 原点，代码里明明居中，
       看起来却偏左。边看边拧，调到两边留白一样宽就写死。
       `o` 不带参数 = 报当前值。 */
    case 'o': case 'O': {
      if (arg.length()) {
        int a = 0, b = g_offY;
        int sp = arg.indexOf(' ');
        if (sp < 0) sp = arg.indexOf(',');
        if (sp > 0) { a = arg.substring(0, sp).toInt(); b = arg.substring(sp + 1).toInt(); }
        else        { a = arg.toInt(); }
        g_offX = constrain(a, -160, 160);
        g_offY = constrain(b, -120, 120);
        // 只移眼睛（格）。1 格 = 8px。
        g_eyeSX = g_offX / (float)PX;
        g_eyeSY = g_offY / (float)PX;
      }
      say("offset x=%d y=%d\n", g_offX, g_offY);
      break;
    }
    /* q 0 关 / q 1 标尺（只看几何）/ q 2 测量（眼睛 + 理论绿框） */
    case 'q': case 'Q': {
      int v = arg.length() ? arg.toInt() : (g_ruler || g_measure ? 0 : 1);
      g_ruler   = (v == 1);
      g_measure = (v == 2);
      say("mode %s\n", g_ruler ? "ruler" : (g_measure ? "measure" : "normal"));
      break;
    }
    /* 2026-11-25 23:24：`r 1` 顺序轮播 25 个表情，每个 7 秒，循环。
       `r 0` 关掉回到随机。不关自动模式（r 不在 takeOver 白名单里），
       但要求 g_auto 为真才跑，所以打开时顺手把 g_auto 也置真。 */
    case 'r': case 'R': {
      int v = arg.length() ? arg.toInt() : 1;
      g_seqMode = (v != 0);
      if (g_seqMode) {
        g_auto = true;
        g_asleep = false;                 // 别让它一边轮播一边睡
        g_drowseBlink = 0;
        g_lastPet = millis();             // 困睡计时清零，否则轮播到一半会掉进睡觉分支
        g_seqIdx = -1;
        g_nextMood = millis() + 300;
      }
      say("seq %s\n", g_seqMode ? "on (order 0-28, 7s each)" : "off");
      break;
    }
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
            say("   %2d. %-20s %d dBm ch%d\n", i + 1,
                WiFi.SSID(i).c_str(), (int)WiFi.RSSI(i), (int)WiFi.channel(i));
        }
        WiFi.scanDelete();
        WiFi.mode(WIFI_OFF);
        say("WiFi 已关闭，heap=%u\n", (unsigned)ESP.getFreeHeap());
        break;
      }
    /* 2026-11-27 23:4x：`u` = AI 对话（utter，说一句话）。
       为什么不用 c/b/x：c 是舵机配置、b 是眨眼、x 是"模拟摸头"，全占了。
       u                    看状态（配了没、记了几轮）
       u 你好               发给 DeepSeek，回话缩左上角打出来
       u wifi 名字 密码     配网，存 NVS，以后不用再烧固件
       u clear              清掉对话记忆 */
    case 'u': case 'U': {
      String s = arg; s.trim();
      if (!s.length()) {
        aiLoadCfg();
        /* 注意：这里必须用 String 接住。WiFi.localIP().toString() 是临时对象，
           取 c_str() 存成 const char* 会变成野指针（打印出来是乱码）。 */
        String ws = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString()
                  : String(g_aiSsid.length() ? "已配·未连" : "未配");
        say("AI  hist=%d/%d  WiFi=%s  heap=%u\n",
            g_aiHistN, AI_HIST_ROUNDS * 2, ws.c_str(), (unsigned)ESP.getFreeHeap());
        say("u <话> 问它   u wifi 名字|密码 配网   u clear 清记忆\n");
        break;
      }
      if (s.startsWith("wifi ")) {
        String rest = s.substring(5); rest.trim();
        /* SSID 自己可能带空格（"iQOO Z10 Turbo+" 就是），所以主分隔符用 |，
           没写 | 才退回"第一个空格"。密码里一般没空格，够用。 */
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
    /* 2026-11-28：`k` = 时间屏（clock）。客户挑的方案 C，极简大字。
       k     进时间屏（会自己连 WiFi 对时）
       k 0   退出，回正常表情。只认小写 k —— 大写 K 早被"键盘/按键"命令占了 */
    case 'k': {
      String a = arg; a.trim();
      if (a.length() && a.toInt() == 0) { clockExit(); say("clock off\n"); }
      else { clockEnter(); say("clock on\n"); }
      break;
    }
    /* 2026-11-28：`j` = 读电池电压（测试用）。只报原始读数，不改显示。
       用来验证 100k/100k 焊对没：电池 4.2V 时 GPIO1 应读到约 2.1V。 */
    case 'j': case 'J': {
      uint32_t sum = 0;
      for (int i = 0; i < 16; i++) { sum += analogReadMilliVolts(PIN_VBAT); delayMicroseconds(300); }
      int halfMv = (int)(sum / 16);
      say("VBAT adc=%dmV  battery≈%dmV (%.2fV)\n", halfMv, halfMv * 2, halfMv * 2 / 1000.0);
      break;
    }
    /* 2026-11-28：`star 1` 强制开充电星星，`star 0` 关（交给电压自动判断）。
       给客户拍视频用，不用真的插着充电器。 */
    case 'N': case 'n': {
      String a = arg; a.trim();
      if (a == "1") { g_starForce = true;  g_starOn = true;  say("star on\n"); }
      else if (a == "0") { g_starForce = false; g_starOn = false; say("star off\n"); }
      else say("star 1=on 0=auto\n");
      break;
    }
    /* 2026-11-28：数字键切页。`0`看好感度状态，`1`正常 `2`左(好感度) `3`右(待定) */
    case '1': g_page = 0; g_auto = true;  say("page normal\n"); break;
    case '2': g_page = 1; g_auto = false; say("page bond\n"); break;
    case '3': g_page = 2; g_auto = false; say("page right\n"); break;
    case '0': say("bond=%u stage=%s mood=%d away=%d mad=%d\n",
                  g_bond, bondStage(g_bond), g_mood, g_wasAway, g_wasMad); break;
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
  /* 板载 RGB（GPIO48）关掉。
     没人驱动它时这根线是悬空的，旁边 SPI 跑 80MHz，串扰进来就被当成数据，
     WS2812 于是随机亮色（白红蓝绿乱跳）。这里主动发一帧全 0，之后就老实了。
     注意：GPIO48 只能给这个灯用，别往外接线（接了会跟着一起闪）。 */
  rgbLedWrite(48, 0, 0, 0);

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

  /* 眼睛的两个"钉死中心"从 NVS 读回来（上次 BOOT 调好的值）。
     没有记录就用默认：大眼 160,120（数学正中）、小眼 46,48（左上角）。 */
  eyePosLoad();
  Serial.printf("[eyepos] big=%.0f,%.0f  small=%.0f,%.0f\n",
                (double)g_bigCX, (double)g_bigCY, (double)g_smallCX, (double)g_smallCY);

  // 40KB 一帧，失败就是内存不够（多半被蓝牙/WiFi 吃了）
  /* 2026-11-25 21:52：回到 16 位色。
     8 位色虽然读得快，但推屏时还要现场转换成 16 位，多一道 CPU 开销，
     实测反而从 38.5 掉到 36.5。像素画本来颜色就不多，16 位更划算。 */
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
  bondLoad();                 // 2026-11-28：读出好感度（断电不丢）

  Serial.printf("sprite ok, free heap = %u\n", (unsigned)ESP.getFreeHeap());

  /* 云台舵机：GPIO14，50Hz，14 位。
     注意分辨率必须是 14 —— S3 的 LEDC 上限就是 14 位，
     写 16 位 ledcAttach 会静默失败，引脚上永远 0V（2026-11-15 踩过，查了两天）。 */
  /* ★ 顺序不能反：先把限位从 /servo.cfg 读出来，再 attach 舵机。
     反过来的话，第一帧会用编译默认值（30~150）把舵机甩到某个角，
     而真实安全行程可能只有 42~138 —— 那第一下就是顶着壳上电。 */
  cfgLoad();
  g_neckPos = g_neckTgt = (float)g_panHome;
  g_tiltPos = g_tiltTgt = (float)g_tiltHome;

  /* 下拉很关键：触摸板没接的时候 13 号脚是浮空的，
     浮空输入会随机读到高电平 → 莫名其妙自己笑。下拉之后没接线就永远是低。 */
  pinMode(PIN_TOUCH, INPUT_PULLDOWN);
  pinMode(PIN_TOUCH2, INPUT_PULLDOWN);   // 下巴，同样必须下拉
  pinMode(PIN_TOUCH_L, INPUT_PULLDOWN);  // 左脸
  pinMode(PIN_TOUCH_R, INPUT_PULLDOWN);  // 右脸

  // BOOT 键当调节键用：上拉，没按时是高电平，按下变低
  pinMode(PIN_BOOT, INPUT_PULLUP);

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

  /* 2026-11-26 15:4x：上电先演街机开机 LOGO，3.5 秒后自己交还给表情。 */
  g_anim   = 1;
  g_animT0 = millis();
  g_auto   = true;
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

  /* 顺序轮播：0→24 一个不漏，每个停 SEQ_DWELL。走 faceSetMood 的默认 320ms
     过渡，所以切换和随机模式一样是渐变的，不是硬切。 */
  if (g_seqMode) {
    if ((int32_t)(now - g_nextMood) >= 0) {
      g_seqIdx = (g_seqIdx + 1) % MOOD_COUNT;
      faceSetMood(g_seqIdx, 320.0f);
      say("seq %d/%d %s\n", g_seqIdx, MOOD_COUNT - 1, MOOD_NAMES[g_seqIdx]);
      g_nextMood = now + SEQ_DWELL;
    }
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
    /* 2026-11-25 23:24：原来这三处是 1.0f = 1 毫秒过渡，等于硬切 ——
       表现是"眨眼眨着忽然跳到别的位置"，用户一眼看出不丝滑。
       困的时候本该更慢（眼皮重），所以合眼 360ms、睁眼 420ms、彻底睡 700ms。 */
    if (g_moodId == M_BLINK) {                               // 刚闭完这一下
      g_drowseBlink++;
      if (g_drowseBlink >= 3) {                              // 第三次没睁开 = 睡着
        g_asleep = true;
        faceSetMood(M_SLEEP, 700.0f);
        g_nextMood = now + 3600000;                          // 睡着了就别再换表情
        Serial.println("idle -> sleep");
        return;
      }
      faceSetMood(M_NORMAL, 420.0f);                         // 又睁开一下
      g_nextMood = now + 1600 - k * 400 + random(0, 600);
    } else {
      faceSetMood(M_BLINK, 360.0f);                           // 这一下比上一下更久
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
  if (g_anim || g_powerOff) return;    // 开机/关机动画期间不许自动行为抢画面

  /* 停手一会儿，气就消了。手动模式下也要走，所以放在 g_auto 判断之前。 */
  if (g_petCount && (uint32_t)(now - g_petWin) > 25000) {
    g_petCount = 0;
    if (g_moodId == M_ANGRY || g_moodId == M_ANGRY2) {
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
     以前困着还在扫视，睡着方向是随机的，看起来像"被摆正了"。

     2026-11-26 15:3x BUGFIX：顺序轮播（r 1）时要**无视困意**。
     轮播开着的时候没人在摸它，几十秒后 idle 就过 90 秒，
     drowsy 变 true → 这里整段跳过 → 眼睛永远钉在最后那个方向（实测卡在 dir=4 正右），
     而表情还在照常一个个换。表现就是"表情会变，眼神不动，老往一边看"。
     演示 / 验收时最容易被当成"视线功能坏了"。 */
  bool drowsy = !g_seqMode && (uint32_t)(now - g_lastPet) > 90000;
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

static void bondPet(bool head, uint32_t now);   // 前向声明（定义在后面）
static void petReact(uint32_t now, bool head) {
  bool woke = g_asleep;                     // 刚才是不是睡着的
  g_asleep      = false;
  g_drowseBlink = 0;
  g_lastPet     = now;                      // 有人来了，困/睡的计时重来
  g_neckPend    = false;                    // 取消还没执行的下一次注视

  uint8_t n = petTally(now);                // 这是这一轮连续摸的第几下

  /* 2026-11-28：好感度系统接管摸头反应（底子+心情决定，不再是固定脚本）。
     醒来的那一惊保留，其余交给 bondPet。 */
  if (!woke) {
    bondPet(head, now);
    return;
  }

  if (woke) {
    /* 被弄醒：先一惊，再慢慢回神。不笑 —— 刚醒的人不会先笑。 */
    faceSetDir(0, 140.0f);
    faceSetMood(M_STARTLE, 180.0f);
    g_tiltTgt = (float)constrain(tiltLook() - 6, g_tiltLo, g_tiltHi);
    g_neckTgt = (float)g_panHome;
    g_gazeAt  = now + 2400;
    Serial.println(head ? "touch head (woke)" : "touch chin (woke)");
  } else if (n >= 12) {
    /* 还不松手：真恼了，抖一下 */
    faceSetMood(M_ANGRY2, 200.0f);
    g_tiltTgt = (float)constrain(tiltLook() + 6, g_tiltLo, g_tiltHi);
    g_neckTgt = (float)g_panHome;
    g_gazeAt  = now + 1600;
    Serial.println(head ? "touch head (angry2)" : "touch chin (angry2)");
  } else if (n >= 8) {
    /* 第 8 下：生气，不再抬头看你 */
    faceSetDir(0, 200.0f);
    faceSetMood(M_ANGRY, 200.0f);
    g_tiltTgt = (float)constrain(tiltLook() + 4, g_tiltLo, g_tiltHi);
    g_neckTgt = (float)g_panHome;
    g_gazeAt  = now + 1600;
    Serial.println(head ? "touch head (angry)" : "touch chin (angry)");
  } else if (n >= 2 && n <= 3) {
    /* 第 2~3 下：喜欢上了 —— 爱心起来，头往你手上靠。
       再往下摸就烦了（第 4 下 despise），所以这一段只有两下的窗口。 */
    faceSetDir(0, 120.0f);
    faceSetMood(M_LOVE, 320.0f);
    g_tiltTgt = (float)constrain(tiltLook() - (head ? 9 : 3), g_tiltLo, g_tiltHi);
    g_neckTgt = (float)constrain(g_panHome + (head ? 0 : 14), NECK_MIN, NECK_MAX);
    g_gazeAt  = now + 2400;
    g_warmAt  = now + 2600;                 // 2.6 秒后开始退：love -> happy -> normal
    Serial.println(head ? "touch head (love)" : "touch chin (love)");
  } else if (n >= 4) {
    /* 第 4 下：第一次不耐烦 —— 不抬头了，眼睛溜走 */
    if (head) faceSetDir(3, 320.0f);        // 眼睛往右移开，不看你
    faceSetMood(M_DESPISE, 260.0f);
    g_tiltTgt = tiltLook();
    g_neckTgt = (float)constrain(g_panHome + 10, NECK_MIN, NECK_MAX);
    g_gazeAt  = now + 2200;
    Serial.println(head ? "touch head (despise)" : "touch chin (despise)");
  } else if (head) {
    faceSetDir(0, 90.0f);                                   // ① 看你
    g_tiltTgt  = (float)constrain(tiltLook() - 12, g_tiltLo, g_tiltHi); // ② 抬头
    g_neckTgt  = (float)g_panHome;
    faceSetMood(M_HAPPY, 220.0f);                           // ③ 笑
    g_gazeAt   = now + 2600;
    Serial.println("touch head");
  } else {
    /* 下巴被挠：缩一下、歪头、眯眼。和头顶那套刻意做得不一样 ——
       摸头是"抬头看你"，挠下巴是"舒服得歪过去"，两种反应不能雷同。 */
    g_tiltTgt  = (float)constrain(tiltLook() + 7, g_tiltLo, g_tiltHi);
    g_neckTgt  = (float)constrain(g_panHome + 18, NECK_MIN, NECK_MAX);
    faceSetMood(M_SHY, 240.0f);
    g_gazeAt   = now + 1800;
    Serial.println("touch chin");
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

// ---------------- 左右脸触摸：摸哪边看哪边 ----------------
/* 2026-11-27 客户需求：摸左脸眼睛看左，摸右脸眼睛看右。
   做法：按住期间把视线方向钉在 9 点(dir 10) / 3 点(dir 4)，
   松开立刻回正(dir 0)。自动巡视在按住期间让位（g_nextDir 推后），
   否则 gazPick 会在半秒内把眼睛抢走，看着像"摸了没反应"。

   TTP223 点动输出：按住高、松开低。用简单的 3 次确认防抖，
   不用 touchFilter —— 那套有 2 秒 stuck 保护，会把"一直摸着"误判成卡住。 */
static void handleSideTouch(uint32_t now) {
  static int  cntL = 0, cntR = 0;
  static bool heldL = false, heldR = false;

  bool rawL = digitalRead(PIN_TOUCH_L);
  bool rawR = digitalRead(PIN_TOUCH_R);

  cntL = rawL ? min(cntL + 1, 5) : max(cntL - 1, 0);
  cntR = rawR ? min(cntR + 1, 5) : max(cntR - 1, 0);

  bool nowL = (cntL >= 3);
  bool nowR = (cntR >= 3);

  static uint32_t holdLAt = 0, holdRAt = 0;
  static bool firedL = false, firedR = false;
  if (heldL && !holdLAt) { holdLAt = now; firedL = false; }
  if (!heldL) { holdLAt = 0; firedL = false; }
  if (heldR && !holdRAt) { holdRAt = now; firedR = false; }
  if (!heldR) { holdRAt = 0; firedR = false; }
  if (heldL && holdLAt && !firedL && (now - holdLAt) > 10000) {
    firedL = true;
    g_page = (g_page == 1) ? 0 : 1;
    g_auto = (g_page == 0);
    Serial.printf("page -> %d (left hold 10s)\n", g_page);
  }
  if (heldR && holdRAt && !firedR && (now - holdRAt) > 10000) {
    firedR = true;
    g_page = (g_page == 2) ? 0 : 2;
    g_auto = (g_page == 0);
    Serial.printf("page -> %d (right hold 10s)\n", g_page);
  }

  if (nowL != heldL || nowR != heldR) {
    heldL = nowL; heldR = nowR;
    if (heldL && !heldR) {
      faceSetDir(10, 180.0f);            // 9 点 = 正左
      g_nextDir = now + 300000;          // 按住期间别让自动巡视抢
    } else if (heldR && !heldL) {
      faceSetDir(4, 180.0f);             // 3 点 = 正右
      g_nextDir = now + 300000;
    } else {
      faceSetDir(0, 260.0f);             // 松开（或两边同时摸）回正
      g_nextDir = now + 600;             // 半秒后恢复自动巡视
    }
    g_lastPet = now;                     // 顺手把"困"计时清零
    Serial.printf("side touch L=%d R=%d\n", heldL ? 1 : 0, heldR ? 1 : 0);
  }
}

// ==================== 好感度系统 2026-11-28 23:5x ====================
/* 客户要的不是"摸一下加一分"的进度条（那种几天就腻），而是两本账：
     ① 关系底子 bond  —— 变得很慢，长期处出来的，0~100
     ② 今天心情 mood  —— 变得快，现在摸它立刻有反应，-50~+50
   阶段只看 bond，不显示数字，只显示"陌生/熟悉/亲近/依赖"。
   具体记忆记几件小事（久没回来、上次惹生气），下次会提。
   低电量(<30%)没精打采 —— 那是电量，不是不理你。 */
static uint32_t g_lastSeen = 0;    // 上次互动时刻（用于"几天不理"）
static uint8_t  g_petStreak= 0;    // 连摸次数（烦了用）

/* 阶段：只看底子，不看心情 */
static const char* bondStage(uint8_t b) {
  if (b < 25) return "陌生";
  if (b < 50) return "熟悉";
  if (b < 75) return "亲近";
  return "依赖";
}
static uint8_t bondStageIdx(uint8_t b) {
  if (b < 25) return 0;
  if (b < 50) return 1;
  if (b < 75) return 2;
  return 3;
}

/* 从 NVS 读回（断电不丢） */
static void bondLoad(void) {
  Preferences p;
  if (!p.begin("bond", true)) return;
  g_bond     = p.getUChar("bond", 10);
  g_mood     = (int8_t)p.getChar("mood", 0);
  g_wasAway  = (p.getUChar("away", 0) == 1);
  g_wasMad   = (p.getUChar("mad", 0) == 1);
  p.end();
  g_lastSeen = millis();           // 开机算"刚见到"，不用上次的绝对时间
}
static void bondSave(void) {
  Preferences p;
  if (!p.begin("bond", false)) return;
  p.putUChar("bond", g_bond);
  p.putChar("mood", (char)g_mood);
  p.putUChar("away", g_wasAway ? 1 : 0);
  p.putUChar("mad",  g_wasMad  ? 1 : 0);
  p.end();
}

/* 每次互动都刷新"见到你"的时间；超过一天没见，攒下"久别"记忆 */
static void bondTouch(uint32_t now) {
  if (g_lastSeen && (now - g_lastSeen) > 86400000UL) {   // 24 小时
    g_wasAway = true;
    g_mood    = (int8_t)constrain(g_mood - 12, -50, 50); // 有点委屈
  }
  g_lastSeen = now;
  g_wasMad   = false;                                     // 回来哄一下就好
}

/* 摸头/下巴：按"底子 + 心情"决定反应，不再是无脑 love */
static void bondPet(bool head, uint32_t now) {
  bondTouch(now);
  g_petStreak++;
  uint8_t st = bondStageIdx(g_bond);

  /* 连摸太多会烦 —— 跟真的小动物一样 */
  if (g_petStreak >= 5) {
    faceSetMood(M_ANGRY2, 200.0f);
    g_mood = (int8_t)constrain(g_mood - 8, -50, 50);
    g_wasMad = true;
    Serial.println("bond: too many pets -> angry");
  }
  /* 底子浅：躲开 + 嫌弃 */
  else if (st == 0) {
    faceSetDir(3, 300.0f);
    faceSetMood(M_DESPISE, 260.0f);
    g_mood = (int8_t)constrain(g_mood - 3, -50, 50);
    Serial.println("bond: stranger -> despise");
  }
  /* 底子够 + 心情好：脸红 + 爱心 */
  else if (st >= 2 && g_mood >= 10) {
    faceSetMood(M_LOVE, 320.0f);
    g_warmAt = now + 2600;
    g_mood = (int8_t)constrain(g_mood + 6, -50, 50);
    Serial.println("bond: close + good mood -> love");
  }
  /* 一般熟：开心 */
  else {
    faceSetMood(M_HAPPY, 220.0f);
    g_mood = (int8_t)constrain(g_mood + 4, -50, 50);
    Serial.println("bond: happy");
  }
  /* 底子涨得很慢：只有心情好 + 不是连摸，才 +1 */
  if (g_mood >= 15 && g_petStreak <= 3) {
    g_bond = (uint8_t)constrain(g_bond + 1, 0, 100);
  }
  bondSave();
  if (g_auto) g_nextMood = now + 2200;
}

/* 停手一会儿：连摸计数清零（隔 25 秒算"新的一次互动"） */
static void bondTick(uint32_t now) {
  if (g_petStreak && g_lastSeen && (now - g_lastSeen) > 25000) g_petStreak = 0;
  /* 低电量没精打采：那是电量，不改好感度 */
}

// ==================== 界面页：左=好感度，右=待定 ====================
static void drawBondPage(void) {
  spr.fillSprite(TFT_BLACK);
  uint16_t cHi  = spr.color565(185, 110, 255);   // 紫（阶段）
  uint16_t cDim = spr.color565(150, 155, 175);   // 灰（说明）
  uint16_t cGrn = spr.color565(60, 230, 110);    // 绿（心情好）

  clockTextCenter("它现在的心事", 28, cHi);
  clockTextCenter(bondStage(g_bond), 58, cHi);

  /* 心情条：用方块画，不显示数字 */
  int x0 = 70, y = 100, w = 180;
  spr.drawRect(x0, y, w, 8, cDim);
  int m = (int)((g_mood + 50) * w / 100);
  spr.fillRect(x0 + 1, y + 1, constrain(m - 2, 0, w - 2), 6,
               g_mood >= 0 ? cGrn : spr.color565(255, 110, 130));

  /* 具体记忆（不写数字，只写它记得的事） */
  int my = 128;
  if (g_wasAway) { clockTextCenter("你很久没回来了", my, cDim); my += 20; }
  if (g_wasMad)  { clockTextCenter("上次摸太多，它生气了", my, cDim); my += 20; }
  if (g_batPct <= 30) clockTextCenter("它有点没精神（电量低）", my, cDim);
  else if (!g_wasAway && !g_wasMad) clockTextCenter("一切都好", my, cDim);

  clockTextCenter("按住左脸10秒返回", 200, spr.color565(90, 90, 110));
}

static void drawRightPage(void) {
  spr.fillSprite(TFT_BLACK);
  clockTextCenter("右边的页面", 90, spr.color565(185, 110, 255));
  clockTextCenter("功能待定", 120, spr.color565(150, 155, 175));
  clockTextCenter("按住右脸10秒返回", 200, spr.color565(90, 90, 110));
}

// ---------------- 标尺（q 命令，只用于对齐，交付前删掉） ----------------
static void drawRuler() {
  spr.fillSprite(TFT_BLACK);

  // 四边框：贴着 sprite 的物理边界，用来量"内容有没有出界"
  spr.drawRect(0, 0, SCR_W, SCR_H, 0x7BEF);

  // 中心十字（红）。屏宽一半 160 / 屏高一半 120
  int cx = SCR_W / 2, cy = SCR_H / 2;
  spr.drawFastVLine(cx, 0, SCR_H, TFT_RED);
  spr.drawFastHLine(0, cy, SCR_W, TFT_RED);

  // 左右等距的两个白方块：到左右玻璃边的留白肉眼一比就看出来
  spr.fillRect(16,      cy - 10, 20, 20, TFT_WHITE);
  spr.fillRect(SCR_W - 36, cy - 10, 20, 20, TFT_WHITE);

  // 顶部刻度：每 40px 一根短竖线，40 的整数倍画长一点
  for (int x = 0; x <= SCR_W; x += 40) {
    bool major = ((x % 80) == 0);
    spr.drawFastVLine(x, 0, major ? 14 : 7, 0x7BEF);
  }

  // 底部左右标 L / R，确认画面没被镜像
  spr.setTextColor(TFT_WHITE, TFT_BLACK);
  spr.setTextSize(3);
  spr.setCursor(10, SCR_H - 34);
  spr.print("L");
  spr.setCursor(SCR_W - 30, SCR_H - 34);
  spr.print("R");

  // 当前偏移量直接写在中间，拍照给我就能定死
  spr.setTextSize(2);
  spr.setCursor(cx + 6, cy + 6);
  spr.printf("o %d %d", g_offX, g_offY);
  spr.setTextSize(1);          // 恢复，否则左上角 fps 会被放大成巨型字
}

// ---------------- 测量模式（q 2）：眼睛 + 理论框同屏 ----------------
/* 2026-11-26 14:3x：用户报"红线贴着右眼左边缘、整对眼睛偏左"。
   光看数字对不出来，索性把"代码认为眼睛该在哪"直接画在屏幕上：
     · 绿框  = M_NORMAL 的理论占位（列 3~8 共 6 格 = 48px 宽，行 -7~7 共 15 格）
     · 红竖线 = 屏宽正中 160px
   眼睛正好装进绿框、红线正好落在两框中间 = 眼睛没偏；
   眼睛比绿框往左 = 真的是坐标偏，我按差多少补多少。 */
static void drawMeasure() {
  /* 2026-11-26 14:4x：框改成按"压缩之后的真实眼形"算。
     原来按未压缩的 15 行画，比实际眼睛高一倍，看起来像眼睛偏下 —— 那是框的错。
     现在框就是眼睛此刻占的每一个像素，贴不上才是真偏。 */
  int lo, hi, rmin, rmax;
  uint16_t g = tft.color565(0, 255, 0);

  shapeBounds(g_cur.L, lo, hi, rmin, rmax);
  if (hi >= 0) {
    int x0 = (int)lroundf((EYE_CL + lo - 6.0f) * PX);
    int x1 = (int)lroundf((EYE_CL + hi - 6.0f) * PX) + PX - 1;
    int y0 = (int)lroundf((rmin + EYE_CY) * PX);
    int y1 = (int)lroundf((rmax + EYE_CY) * PX) + PX - 1;
    spr.drawRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1, g);
  }
  shapeBounds(g_cur.R, lo, hi, rmin, rmax);
  if (hi >= 0) {
    int x0 = (int)lroundf((EYE_CR + lo - 6.0f) * PX);
    int x1 = (int)lroundf((EYE_CR + hi - 6.0f) * PX) + PX - 1;
    int y0 = (int)lroundf((rmin + EYE_CY) * PX);
    int y1 = (int)lroundf((rmax + EYE_CY) * PX) + PX - 1;
    spr.drawRect(x0, y0, x1 - x0 + 1, y1 - y0 + 1, g);
  }

  // 屏宽正中：红线。它应该不偏不倚落在两个绿框中间那条缝的正中
  // 2026-11-26 15:0x：红/黄线**不再画进 sprite**，改到 push 之后直接画在屏上，
  // 这样它们钉死在屏幕物理位置，不跟着 g_offX/g_offY 一起跑。
  // 之前整幅画面一起移，用户找不到参照物，只能说"你在乱动"。
}

// ============== 复古街机开机 / 关机动画（千禧年街机 LOGO 味） ==============
/* 2026-11-26 15:4x：客户要"街机开场 logo"那种复古风格。
   拆成那个年代真正在做的事，不是随便加个淡入：
     ① CRT 上电：屏幕中间先出一条亮线，再"膨"地展开成整屏（老电视就是这个声）
     ② 白闪回落：亮到过曝，再快速暗下去，屏幕留下网格
     ③ 字幕逐字弹出：每个字母带红/青错位（RGB 分离），像劣质显像管的色边
     ④ PRESS START 闪烁：黄/品红交替，下面一根加载条
     ⑤ 扫描线：每 3 行压一条暗线，整块画面立刻有"显像管"的颗粒感
   关机反向来一遍：闭眼 → 打字 BYE → CRT 垂直塌缩成一条线 → 黑。 */

static inline uint16_t cCyan()  { return spr.color565(0, 225, 255); }
static inline uint16_t cMag()   { return spr.color565(255, 45, 200); }
static inline uint16_t cDeep()  { return spr.color565(20, 60, 160); }
static inline uint16_t cGrid()  { return spr.color565(8, 22, 46); }
static inline uint16_t cYel()   { return spr.color565(255, 230, 40); }

/* 扫描线：每 3 行一条，颜色压到接近黑。不能全黑，全黑就成了百叶窗。 */
static void scanOverlay() {
  for (int y = 1; y < SCR_H; y += 3)
    spr.drawFastHLine(0, y, SCR_W, spr.color565(3, 6, 14));
}

/* RGB 分离字：红往左跑 2px、青往右跑 2px，最后主色压中间。
   顺序不能反 —— 主色必须最后画，否则被红青盖成紫的。
   2026-11-27：主色从白色改成青色（客户说白闪刺眼，青色柔和且是主题色）。 */
static void rgbText(int x, int y, const char* s, uint16_t mid = 0) {
  spr.setTextColor(spr.color565(255, 35, 70));
  spr.setCursor(x - 2, y); spr.print(s);
  spr.setTextColor(spr.color565(0, 190, 255));
  spr.setCursor(x + 2, y); spr.print(s);
  spr.setTextColor(mid ? mid : TFT_WHITE);
  spr.setCursor(x, y); spr.print(s);
}

static void drawWelcome(uint32_t el) {
  const int cx = SCR_W / 2, cy = SCR_H / 2;
  spr.fillSprite(TFT_BLACK);

  /* 2026-11-27：客户不要任何"闪一下"的过场 —— 亮线展开、白闪、深蓝淡出
     全部删掉。开机就是干净黑底，直接逐字出 WELCOME。 */

  /* ④ WELCOME 逐字母弹出（每 110ms 一个，从 t=0 直接开始） */
  const char* W = "WELCOME";
  const int   N = 7, CW = 24;
  int x0 = cx - (N * CW) / 2;
  int y0 = cy - 34;
  int shown = (int)(el / 110);
  if (shown > N) shown = N;

  spr.setTextSize(4);
  for (int i = 0; i < shown; i++) {
    char c[2] = { W[i], 0 };
    rgbText(x0 + i * CW + 5, y0, c);
  }

  /* ⑤ 底部 PRESS START：等字母出齐再开始闪 */
  if (shown >= N) {
    uint32_t t2 = el - (N * 110);
    if ((t2 / 260) % 2 == 0) {
      spr.setTextSize(2);
      const char* P = "PRESS  START";
      int w = 11 * 12;                       // GLCD 6*2 = 12px/字
      spr.setTextColor(cMag());
      spr.setCursor(cx - w / 2, cy + 48); spr.print(P);
      spr.setTextColor(cYel());
      spr.setCursor(cx - w / 2, cy + 47); spr.print(P);
    }
  }

  /* ⑥ 加载条：时间轴自己走，表示"在读盘" */
  int bw = 200, bx = cx - bw / 2, by = SCR_H - 34;
  spr.drawRect(bx, by, bw, 10, cDeep());
  int fill = (int)(bw * (float)el / 2800.0f * 0.98f);
  if (fill > 2) spr.fillRect(bx + 1, by + 1, fill, 8, cCyan());

  scanOverlay();
}

/* 一个 32×32 汉字，按 k（0=没出现，1=全出现）逐格溶出来。
   用和表情切换同一套 cellOrder01 —— 视觉语言统一，才叫"丝滑"，
   不然眼睛是溶解、字是硬弹，两种语言打架。 */
static void drawGlyph32(int idx, int x, int y, float k) {
  if (k <= 0.0f) return;
  for (int r = 0; r < 32; r++) {
    uint32_t bits = ZH_GLYPH[idx][r];
    if (!bits) continue;
    for (int c = 0; c < 32; c++) {
      if (!(bits & (1u << (31 - c)))) continue;
      if (cellOrder01(c, r, 32, 32) >= k) continue;
      spr.fillRect(x + c, y + r, 1, 1, TFT_WHITE);
    }
  }
}

/* 整屏按 8×8 格溶解消失。k=0 原样，k=1 全黑。 */
static void dissolveMask(float k) {
  if (k <= 0.0f) return;
  if (k > 1.0f) k = 1.0f;
  const int GX = SCR_W / PX, GY = SCR_H / PX;
  for (int gy = 0; gy < GY; gy++)
    for (int gx = 0; gx < GX; gx++)
      if (cellOrder01(gx, gy, GX, GY) < k)
        spr.fillRect(gx * PX, gy * PX, PX, PX, TFT_BLACK);
}

/* 2026-11-27 打字机节奏：每个字"整字瞬间蹦出"（不是像素溶解），
   字和字之间用**不等间隔**制造"人在边想边打"的停顿感。
   查到的做法（复用其中精髓）：快速连打几个 → 停 → 慢一点 → 停 → 最后一个字。
   这里给 9 个字排了时间表，单位 ms（相对打字开始）：
     不再聊一会儿了  0/130/260/390/520/650/780   ← 连打，130ms 一个
     [停 520]                                      ← 光标闪
     吗              1800                          ← 单独一个，慢
     [停 620]                                      ← 光标闪，最后犹豫一下
     ？              3040                          ← 收尾
   光标：打字时实心，停顿时才闪 —— 这是"停顿感"最容易被忽略的一半。 */
static const uint16_t TYPE_AT[ZH_N] = {
    0, 130, 260, 390, 520, 650, 780, 1800, 3040
};

static void drawBye(uint32_t el) {
  const int cx = SCR_W / 2, cy = SCR_H / 2;
  const int ZH_Y  = cy - 16;
  const int ZH_X0 = (SCR_W - ZH_N * ZH_SIZE) / 2;    // 9×32=288，居中留 16
  const int TYPE_T0 = 1400;                          // 打字开始时刻
  const int TYPE_END = TYPE_T0 + 3040;               // 4440：问号蹦出的时刻

  if (el < TYPE_END + 160) {
    /* 汉字打字机：逐字整字蹦出，带两处停顿 */
    int32_t t = (int32_t)el - TYPE_T0;
    int shown = 0;
    for (int i = 0; i < ZH_N; i++) if (t >= (int32_t)TYPE_AT[i]) shown = i + 1;

    for (int i = 0; i < shown; i++)
      drawGlyph32(i, ZH_X0 + i * ZH_SIZE, ZH_Y, 1.0f);   // k=1 → 整字一次画完

    /* 光标：离下一个字还远（>250ms）说明在停顿，这时才闪；
       正在连打时保持实心，跟在最后一个字后面。 */
    if (shown > 0 && shown < ZH_N) {
      int32_t wait = (int32_t)TYPE_AT[shown] - t;
      bool inPause = (wait > 250);
      bool show = inPause ? ((el / 200) % 2 == 0) : true;
      if (show) {
        int cxu = ZH_X0 + shown * ZH_SIZE - 4;
        spr.fillRect(cxu, ZH_Y + 6, 4, 20, cCyan());
      }
    }
    scanOverlay();
    return;
  }

  if (el < 6200) {
    /* 停留 2 秒：整句都在，光标继续闪。客户这句话要看得完。 */
    for (int i = 0; i < ZH_N; i++) drawGlyph32(i, ZH_X0 + i * ZH_SIZE, ZH_Y, 1.0f);
    if ((el / 260) % 2 == 0)
      spr.fillRect(ZH_X0 + ZH_N * ZH_SIZE - 4, ZH_Y + 6, 3, 20, cCyan());
    scanOverlay();
    return;
  }

  if (el < 7000) {
    /* 汉字反过来溶掉 */
    float k = (float)(el - 5400) / 800.0f;
    if (k > 1.0f) k = 1.0f;
    for (int i = 0; i < ZH_N; i++)
      drawGlyph32(i, ZH_X0 + i * ZH_SIZE, ZH_Y, 1.0f - k);
    return;
  }

  if (el < 7400) {
    /* BYE 大字，带一点抖动（显像管不稳）。
       2026-11-26 16:0x：客户说"拜拜后面就不要跟那个白屏了，直接就拜拜就黑屏"，
       所以底下的 SEE YOU 和后面那段 CRT 塌缩白线全部删掉，BYE 演完直接黑。 */
    int jit = (int)(sinf(el * 0.06f) * 1.5f);
    spr.setTextSize(5);
    int w = 3 * 30;
    rgbText(cx - w / 2 + jit, cy - 28, "BYE");
    scanOverlay();
    return;
  }
}

// ============== 眼睛缩放到左上角 / 飘回（iOS 灵动岛那种形变） ==============
/* 2026-11-27 客户需求（原话）：
   "检测到聊天之后就把眼睛当前的位置移到左上角，他原来是大的，但是他要变小还要移动到
    某个固定的位置，如果这个形状是动态的话，还要保持动态，一边移动一边变小，
    这种丝滑的效果，想要变大也是保持动态然后一边移动一边变大。"
   隔 10 秒没说话就飘回原位变大；再说话又飘回去变小。

   关键技术选择（为什么不用"截图再缩放"）：
     截图缩放 = 眼睛变成一张静态图，不眨眼、不转眼 → 客户明确说"要保持动态"。
     正确做法 = 每帧重新画眼睛，只是"一格从 8px 变成 3px"。
     因为所有绘制都是 `格坐标 × PX`，改 PX 就整体缩放，形状逻辑一行都不用动，
     眨眼、视线、呼吸动画全部照常跑 —— 这就是"边缩小边动"。

   位置补偿的数学：
     眼睛中心 = 格坐标 × PX。PX 从 8→3 时，14 格的位置从 112px 变 42px，
     整体会往左上跑。所以按"目标像素位置 / 当前 PX"反算格偏移 g_eyeOxG，
     塞进 EYE_CL 宏里，定位就精确了（见 pet_face.h）。
*/
#define ZOOM_PX_BIG    8
#define ZOOM_PX_SMALL  3
#define ZOOM_IDLE_MS   10000           // 10 秒不说话就飘回

static void animZoomTick(uint32_t now) {
  /* 平滑趋近目标：指数衰减。用 0.82 的底数，约 0.25 秒走完 90%。
     不用线性插值 —— 线性会读出"机器在匀速移动"，指数才有"被吸过去"的手感。 */
  float k = 1.0f - powf(0.82f, (float)g_faceStepMs * 0.06f);
  if (k > 0.5f) k = 0.5f;
  g_zoomT += (g_zoomTarget - g_zoomT) * k;
  if (fabsf(g_zoomTarget - g_zoomT) < 0.002f) g_zoomT = g_zoomTarget;

  /* 缩放：整数台阶 8→7→6→5→4→3。像素风就该整格缩，小数会糊。 */
  int px = ZOOM_PX_BIG - (int)lroundf((float)(ZOOM_PX_BIG - ZOOM_PX_SMALL) * g_zoomT);
  if (px < ZOOM_PX_SMALL) px = ZOOM_PX_SMALL;
  g_px = px;

  /* 位置：目标像素 ÷ 当前 PX - 原格坐标 = 补偿格数。
     起终点改成 g_bigCX/CY 与 g_smallCX/CY —— 这两个是"钉死的像素坐标"，
     跟当下视线在哪个方位完全无关，所以 12 个方位缩过来都落在同一个点上。 */
  float cxT = g_bigCX + (g_smallCX - g_bigCX) * g_zoomT;
  float cyT = g_bigCY + (g_smallCY - g_bigCY) * g_zoomT;
  g_eyeOxG = cxT / (float)px - 20.0f - g_eyeSX;      // 20 格 = 两眼中点（14 与 26 的平均）
  g_eyeOyG = cyT / (float)px - 14.5f - g_eyeSY;

  /* 缩得越小，视线幅度压得越狠：不留这一点点，小眼会在角落里来回跳。
     15% 还能看出"眼睛在轻微瞟"，但位置始终贴着那个固定点。 */
  g_gazeDamp = 1.0f - 0.85f * g_zoomT;

  /* 10 秒没说话 → 自己飘回变大。文字一起收掉，不然会压在大眼睛上。 */
  if (g_zoomTarget > 0.5f && g_zoomIdleAt &&
      (uint32_t)(now - g_zoomIdleAt) > ZOOM_IDLE_MS) {
    g_zoomTarget = 0.0f;
    g_zoomIdleAt = 0;
    g_typeOn     = false;
    Serial.println("zoom out (idle 10s)");
  }
}

/* 进入/保持聊天状态：眼睛缩到左上角。每次收到用户的话就调用刷新计时。 */
static void zoomEnterChat(uint32_t now) {
  g_zoomTarget = 1.0f;
  g_zoomIdleAt = now ? now : 1;
  if (g_auto) g_nextMood = now + 12000;    // 缩着的时候别让自动换表情抢戏，飘回来就恢复随机
}

// ==================== 时间屏（方案 C · 极简大字）2026-11-28 ====================
/* 客户从四个方案里挑了 C：上面一行"月份 日"，中间一个超大时间。
   他明确交代三件事：
     ① 不要 TOUCH 那个提示
     ② 不要时间下面那条横线
     ③ 全部像素字（我们本来就是 16x16 点阵，放大也是整格放大，不会糊）

   时间从哪来：进这个页才连 WiFi + 阿里云 NTP，一次 10 秒内搞定。
   不加 PCF8563（省 17 块、少占地方），代价是断电后要重新对时 ——
   没对上之前屏上先显示 --:--，对上就自动跳成真时间。 */

static bool     g_clockMode  = false;   // 在时间屏里
static uint8_t  g_clockStage = 0;       // 1=还没表（显示 --:--）  3=有表了
static uint8_t  g_ntpStage   = 0;       // 0=没开始  1=等 NTP 回来  2=校准完
static uint32_t g_clockT0    = 0;

/* ---------------- PCF8563 实时时钟（I2C，地址 0x51）----------------
   客户要的：断电也记得时间，别每次都连 WiFi。
   模块 4 根线：VCC→3V3  GND→GND  SDA→GPIO2  SCL→GPIO3

   不走第三方库（RTClib 会多吃十几 KB Flash），直接读寄存器：
     0x02 秒(bit7=VL，1 表示掉过电、时间不可信)  0x03 分  0x04 时
     0x05 日  0x06 星期  0x07 月(bit7=世纪)  0x08 年
   全是真的 BCD 编码，不是二进制，所以每次都要 0x23 → 23 这样转。 */
#define PCF_ADDR     0x51
#define PIN_RTC_SDA  1       // 2026-11-28：GPIO2 让给电量检测，SDA 改 GPIO1
#define PIN_RTC_SCL  3

static bool g_rtcOk   = false;   // 模块在不在、通不通
static bool g_rtcTime = false;   // 里面的时间可不可信（VL 位）

/* ESP32 的 Arduino 内核没有 setTime()（那是 AVR 才有的），
   设系统时间只能走 settimeofday()。 */
static void setSystemTime(time_t t) {
  struct timeval tv;
  tv.tv_sec  = t;
  tv.tv_usec = 0;
  settimeofday(&tv, NULL);
}

static uint8_t bcd2bin(uint8_t v) { return (uint8_t)((v >> 4) * 10 + (v & 0x0F)); }
static uint8_t bin2bcd(uint8_t v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static bool rtcBegin(void) {
  Wire.begin(PIN_RTC_SDA, PIN_RTC_SCL);
  Wire.beginTransmission(PCF_ADDR);
  g_rtcOk = (Wire.endTransmission() == 0);
  if (!g_rtcOk) { Serial.println("[rtc] 没找到 PCF8563（没插或 SDA/SCL 反了）"); return false; }
  Serial.println("[rtc] PCF8563 在线");
  return true;
}

/* 读时间。成功返回 true，并把值塞进 tm（已经是正常十进制）。 */
static bool rtcRead(struct tm* out) {
  if (!g_rtcOk) return false;
  Wire.beginTransmission(PCF_ADDR);
  Wire.write((uint8_t)0x02);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)PCF_ADDR, (uint8_t)7) != 7) return false;

  uint8_t sec  = Wire.read();
  uint8_t min  = Wire.read();
  uint8_t hour = Wire.read();
  uint8_t day  = Wire.read();
  uint8_t wd   = Wire.read();
  uint8_t mon  = Wire.read();
  uint8_t year = Wire.read();

  bool vl = (sec & 0x80);          // 掉过电的标志
  g_rtcTime = !vl;
  if (vl) return false;            // 时间不可信，别拿去显示

  out->tm_sec  = bcd2bin(sec & 0x7F);
  out->tm_min  = bcd2bin(min & 0x7F);
  out->tm_hour = bcd2bin(hour & 0x3F);
  out->tm_mday = bcd2bin(day & 0x3F);
  out->tm_wday = (wd & 0x07) - 1;  if (out->tm_wday < 0) out->tm_wday = 6;
  out->tm_mon  = bcd2bin(mon & 0x1F) - 1;   // tm_mon 是 0~11
  out->tm_year = bcd2bin(year) + 100;       // 2000 年以后
  out->tm_isdst = 0;
  return (out->tm_mon >= 0 && out->tm_mon < 12);
}

/* 把时间写回芯片（NTP 对好时顺手校准，以后断电还能记住） */
static bool rtcWrite(const struct tm* t) {
  if (!g_rtcOk) return false;
  Wire.beginTransmission(PCF_ADDR);
  Wire.write((uint8_t)0x02);
  Wire.write(bin2bcd((uint8_t)t->tm_sec) & 0x7F);   // 清 VL
  Wire.write(bin2bcd((uint8_t)t->tm_min));
  Wire.write(bin2bcd((uint8_t)t->tm_hour));
  Wire.write(bin2bcd((uint8_t)t->tm_mday));
  Wire.write((uint8_t)(t->tm_wday + 1));
  Wire.write(bin2bcd((uint8_t)(t->tm_mon + 1)));
  Wire.write(bin2bcd((uint8_t)(t->tm_year % 100)));
  if (Wire.endTransmission() != 0) return false;
  g_rtcTime = true;
  return true;
}

static const char* MON_EN[12] = {
  "JANUARY", "FEBRUARY", "MARCH",     "APRIL",   "MAY",      "JUNE",
  "JULY",    "AUGUST",   "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"
};

/* 放大绘制一个字。为什么不直接 16x16 乘倍数：
   Unifont 的半角字形（数字/字母）只占左边 7 列，上下还各空 3~4 行，
   直接放大出来又小又偏左。所以这里先裁掉左右空白列，行保持原样
   —— 行不动是为了让数字和冒号还站在同一条基线上。 */
static int glyphDrawCropped(uint16_t cp, int x, int y, int s, uint16_t color, int bold = 0) {
  int idx = fontFind(cp);
  if (idx < 0) return 0;
  const uint8_t* b = &FONT_BITS[idx * FONT_BYTES];
  int minX = 16, maxX = -1;
  for (int r = 0; r < 16; r++) {
    uint16_t bits = ((uint16_t)b[r*2] << 8) | b[r*2+1];
    for (int c = 0; c < 16; c++)
      if (bits & (1U << (15 - c))) { if (c < minX) minX = c; if (c > maxX) maxX = c; }
  }
  if (maxX < 0) return 0;
  /* bold：每格往右下各多铺 bold 像素。像素字体不能换字重，
     加粗只能靠把笔画撑粗一点 —— 撑 1px 在 6 倍体上是"粗一点点"，
     撑 2px 就糊成一团了。 */
  for (int r = 0; r < 16; r++) {
    uint16_t bits = ((uint16_t)b[r*2] << 8) | b[r*2+1];
    for (int c = minX; c <= maxX; c++)
      if (bits & (1U << (15 - c)))
        spr.fillRect(x + (c - minX) * s, y + r * s, s + bold, s + bold, color);
  }
  return (maxX - minX + 1) * s;
}

/* 在固定宽度的槽里居中画一个字（等宽排版，1 和 8 看起来才齐） */
static void glyphSlot(uint16_t cp, int slotX, int slotW, int y, int s, uint16_t color, int bold = 0) {
  int idx = fontFind(cp);
  if (idx < 0) return;
  const uint8_t* b = &FONT_BITS[idx * FONT_BYTES];
  int minX = 16, maxX = -1;
  for (int r = 0; r < 16; r++) {
    uint16_t bits = ((uint16_t)b[r*2] << 8) | b[r*2+1];
    for (int c = 0; c < 16; c++)
      if (bits & (1U << (15 - c))) { if (c < minX) minX = c; if (c > maxX) maxX = c; }
  }
  if (maxX < 0) return;
  int w = (maxX - minX + 1) * s;
  int ox = slotX + (slotW - w) / 2 - bold / 2;   // 加粗多出来的那 1px 也居中
  for (int r = 0; r < 16; r++) {
    uint16_t bits = ((uint16_t)b[r*2] << 8) | b[r*2+1];
    for (int c = minX; c <= maxX; c++)
      if (bits & (1U << (15 - c)))
        spr.fillRect(ox + (c - minX) * s, y + r * s, s + bold, s + bold, color);
  }
}

/* 一行小字（scale 1，半角 8px 步进 / 全角 16px 步进），整行水平居中 */
static void clockTextCenter(const char* s, int y, uint16_t color) {
  int len = strlen(s), bi = 0, w = 0;
  while (bi < len) { uint16_t cp = utf8Next(s, len, &bi); if (cp) w += (cp < 0x2E80) ? 8 : 16; }
  int x = (SCR_W - w) / 2;
  bi = 0;
  while (bi < len) {
    uint16_t cp = utf8Next(s, len, &bi);
    if (!cp) continue;
    glyphDrawCropped(cp, x, y, 1, color);
    x += (cp < 0x2E80) ? 8 : 16;
  }
}

/* ---------------- 电量圆环 2026-11-28 23:4x ----------------
   参考手机上那种绿色圆形电量：细灰底环 + 绿色已充段 + 正中数字。
   客户要求：绿色、居中、字要极小、状态栏版要小。
   两套尺寸用同一个函数，只传半径和字号：
     大环(时间屏)  r=30, 字=2倍(3x5→6x10, %号3x5)
     小环(状态栏)  r=9,  字=1倍(3x5, 不画%号)
   数字不用 Unifont 16x16（太大），用自绘 3x5 极小像素字体。 */

/* 3x5 像素数字/符号。每个数 5 行，每行 3 bit（bit2=最左列）。
   0-9 是数字，10 是 '%'（3x5 也画得下），11 是空格。 */
static const uint8_t TINY[12][5] = {
  {0b111,0b101,0b101,0b101,0b111},   // 0
  {0b010,0b110,0b010,0b010,0b111},   // 1
  {0b111,0b001,0b111,0b100,0b111},   // 2
  {0b111,0b001,0b111,0b001,0b111},   // 3
  {0b101,0b101,0b111,0b001,0b001},   // 4
  {0b111,0b100,0b111,0b001,0b111},   // 5
  {0b111,0b100,0b111,0b101,0b111},   // 6
  {0b111,0b001,0b010,0b010,0b010},   // 7
  {0b111,0b101,0b111,0b101,0b111},   // 8
  {0b111,0b101,0b111,0b001,0b111},   // 9
  {0b101,0b101,0b010,0b101,0b101},   // % (极小叉叉)
  {0b000,0b000,0b000,0b000,0b000}    // space
};

/* 画一个 3x5 字符，unit 是每像素边长（1=3x5px, 2=6x10px） */
static void tinyChar(int ch, int x, int y, int unit, uint16_t c) {
  if (ch < 0 || ch > 11) return;
  for (int r = 0; r < 5; r++) {
    uint8_t bits = TINY[ch][r];
    for (int q = 0; q < 3; q++)
      if (bits & (1U << (2 - q))) spr.fillRect(x + q * unit, y + r * unit, unit, unit, c);
  }
}

/* 画圆环 + 中间数字。
   r      环半径
   digitU 数字像素边长（大环 2，小环 1）
   showPct 要不要画 '%'（小环不画，空间不够） */
static void drawBatteryRing(int cx, int cy, int pct, int r, int digitU,
                            bool showPct, uint16_t colOn, uint16_t colOff) {
  if (pct > 100) return;                     // 还没测到就不画
  /* 底环：细，1px 点（不画 2x2 方块，那样太粗像锯齿） */
  for (int deg = 0; deg < 360; deg++) {
    float a = deg * 3.14159265f / 180.0f;
    spr.drawPixel(cx + (int)lroundf(cosf(a) * r),
                  cy + (int)lroundf(sinf(a) * r), colOff);
  }
  /* 已充段：从正上方 -90° 顺时针，亮绿 */
  int lit = (int)lroundf(pct * 3.6f);
  for (int deg = -90; deg < -90 + lit; deg++) {
    float a = deg * 3.14159265f / 180.0f;
    spr.drawPixel(cx + (int)lroundf(cosf(a) * r),
                  cy + (int)lroundf(sinf(a) * r), colOn);
  }
  /* 中间数字，整体居中（数字 3*digitU 宽 + 可选 % 3*digitU 宽） */
  int nd = (pct >= 100) ? 3 : 2;
  int chars[4] = {0, 0, 0, 0};
  if (pct >= 100) { chars[0]=1; chars[1]=0; chars[2]=0; }
  else { chars[0]=pct/10; chars[1]=pct%10; }
  int n = nd + (showPct ? 1 : 0);
  int w = n * 3 * digitU;                      // 字符间不留空，紧贴才紧凑
  int x = cx - w / 2;
  int y = cy - (5 * digitU) / 2;
  for (int i = 0; i < nd; i++) { tinyChar(chars[i], x, y, digitU, colOn); x += 3 * digitU; }
  if (showPct) tinyChar(10, x, y + digitU, digitU, colOn);   // % 比数字再小一号、下沉一点
}

/* 绿色（手机充电环那种）：亮绿 + 深灰底 */
static uint16_t BAT_GREEN  = 0;
static uint16_t BAT_GRAY   = 0;
static void batteryRingColors(void) {
  if (!BAT_GREEN) {
    BAT_GREEN = spr.color565(60, 230, 110);    // 亮绿
    BAT_GRAY  = spr.color565(48, 58, 52);      // 暗灰绿底
  }
}

/* 进时间屏 */
static void clockEnter(void) {
  g_clockMode  = true;
  g_auto       = false;         // 时间屏上别让表情轮播抢戏
  g_zoomTarget = 0.0f;          // 从聊天小眼退回大眼
  g_zoomIdleAt = 0;
  g_typeOn     = false;
  g_clockT0    = millis();
  g_clockStage = 1;             // 先当没表
  g_ntpStage   = 0;

  /* 第一步：问 RTC。有它就秒开，不用等网 —— 这是装 PCF8563 的全部意义。 */
  if (rtcBegin()) {
    struct tm t;
    if (rtcRead(&t)) {
      setSystemTime(mktime(&t));   // 把 RTC 时间灌进系统时钟，之后它自己走
      g_clockStage = 3;
      say("RTC 有表 %04d-%02d-%02d %02d:%02d\n",
          t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
    } else {
      say("RTC 在，但没时间（掉过电 / 没装纽扣电池）\n");
    }
  }

  /* 第二步：后台连 WiFi 校准。屏上已经显示时间了，这一步不挡画面。 */
  if (WiFi.status() == WL_CONNECTED) {
    configTime(8 * 3600, 0, "ntp.aliyun.com", "ntp1.aliyun.com", "pool.ntp.org");
    g_ntpStage = 1;
  } else {
    aiLoadCfg();
    if (g_aiSsid.length()) {
      WiFi.persistent(false);
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(false);
      WiFi.begin(g_aiSsid.c_str(), g_aiPass.c_str());   // 非阻塞，屏上照常刷
      say("时间屏：后台连 WiFi 校准 %s\n", g_aiSsid.c_str());
    } else {
      say("时间屏：没配 WiFi\n");
    }
  }
}

static void clockExit(void) {
  g_clockMode  = false;
  g_clockStage = 0;
  g_ntpStage   = 0;
  g_auto       = true;
  g_nextMood   = millis() + 800;
}

/* 每帧推进：连上 WiFi → 起 NTP → 拿本地时间 */
static void clockTick(uint32_t now) {
  if (!g_clockMode) return;

  /* WiFi 连上了就起 NTP（只起一次） */
  if (g_ntpStage == 0 && WiFi.status() == WL_CONNECTED) {
    configTime(8 * 3600, 0, "ntp.aliyun.com", "ntp1.aliyun.com", "pool.ntp.org");
    g_ntpStage = 1;
  }

  /* 等 NTP 真回话。这里必须用 sntp_get_sync_status()，
     不能只靠 getLocalTime() 成不成功 —— 因为装了 RTC 之后，
     系统时间一开始就是"真的"，getLocalTime 立刻就能返回，会误判成同步完成。 */
  if (g_ntpStage == 1) {
    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
      struct tm t;
      if (getLocalTime(&t, 0) && t.tm_year > 100) {
        setSystemTime(mktime(&t));
        rtcWrite(&t);                    // 顺手把 RTC 校准，以后断电也准
        g_clockStage = 3;
        say("NTP 校准完成并写回 RTC：%04d-%02d-%02d %02d:%02d\n",
            t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min);
      }
      g_ntpStage = 2;
    }
  }
}

/* ---------------- 电池电量 ----------------
   ESP32 的 ADC 顶多 3.3V，锂电满电 4.2V，直接怼进去会烧。
   必须两个 100k 串起来分压（4.2V → 2.1V），中间那点接 GPIO1。
   焊好以后把下面这个宏改 1，时间屏右下角就会出百分比。
   没焊还开着的话，读数会在 0~100 之间乱跳 —— 所以默认关。 */
#define HAS_VBAT_SENSE 1   // 2026-11-28：电阻已焊并验证 3.99V，打开显示

static uint32_t g_batAt  = 0;

static void batteryUpdate(uint32_t now) {
#if HAS_VBAT_SENSE
  if (g_batAt && now - g_batAt < 5000) return;   // 5 秒更新一次就够
  g_batAt = now;
  uint32_t sum = 0;
  for (int i = 0; i < 8; i++) { sum += analogReadMilliVolts(PIN_VBAT); delayMicroseconds(200); }
  int mv = (int)(sum / 8) * 2;                   // 分压 1:1，读到的是一半
  /* 锂电曲线太非线性，这里用分段折线：4.20=100 3.90=75 3.70=40 3.50=10 3.30=0 */
  int pct;
  if      (mv >= 4200) pct = 100;
  else if (mv >= 3900) pct = 75 + (mv - 3900) * 25 / 300;
  else if (mv >= 3700) pct = 40 + (mv - 3700) * 35 / 200;
  else if (mv >= 3500) pct = 10 + (mv - 3500) * 30 / 200;
  else if (mv >= 3300) pct = (mv - 3300) * 10 / 200;
  else                 pct = 0;
  /* 线断了会读到 0V —— 电池不可能真 0V 还能开机，判为无效，
     不画圆环也不显示 00（客户不要看到 00）。 */
  if (mv < 2500) g_batPct = 0xFFFF;
  else           g_batPct = (uint16_t)constrain(pct, 0, 100);
  /* 2026-11-28：充电时电压会顶到 4.15V 以上，拔掉后慢慢掉。
     用一个阈值 + 回差判断，星星只在"在充电"时飘。
     加上 g_starForce 方便手动演示（串口 `star 1`）。 */
  if (!g_starForce) {
    if (mv >= 4150)      g_starOn = true;     // 插着充电器
    else if (mv <= 4000) g_starOn = false;    // 拔掉，回差 150mV 防抖
  }
#else
  (void)now;
#endif
}

/* ==================== 鱼形充电特效（时间屏专用）2026-11-29 ====================
   客户给的参考图：左边鱼头（朝左）、右边鱼尾（朝右），中间 8 根绿色音量柱
   高低起伏，能量"从右往左"持续灌输。
   鱼头鱼尾是白色点阵线条 —— 从参考图量化成 15x11 位图，黑底上不画描边。
   只在时间屏 + 充电时出现；不充电时这里是电量圆环。 */

/* 15 列 x 11 行点阵（bit14=最左列）。从参考图量化、再手工清理噪点。 */
static const uint16_t FISH_HEAD[11] = {
  0b000000111000000,   //      ###
  0b000011000110000,   //    ##   ##
  0b001100111001100,   //  ##  ###  ##
  0b011001111100110,   // ##  ####  ##
  0b110011001100011,   //##  ##  ##  ##
  0b110011111100011,   //##  ####  ##   ← 眼睛那格
  0b110011001100011,   //##  ##  ##  ##
  0b011001100100110,   // ##  ## #  ##
  0b001100111001100,   //  ##  ###  ##
  0b000011000110000,   //    ##   ##
  0b000000111000000    //      ###
};
static const uint16_t FISH_TAIL[11] = {
  0b110000000000011,   //##         ##
  0b110000000000111,   //##        ###
  0b011000000001110,   // ##       ###
  0b001100000011100,   //  ##     ###
  0b000110000111000,   //   ##   ###
  0b000011111110000,   //    ######
  0b000011111110000,   //    ######
  0b000110000111000,   //   ##   ###
  0b001100000011100,   //  ##     ###
  0b011000000001110,   // ##       ###
  0b110000000000011    //##         ##
};

/* 画 15x11 点阵鱼，unit 是每格边长（2 = 30x22px） */
static void fishSprite(const uint16_t bits[11], int x, int y, int unit, uint16_t c) {
  for (int r = 0; r < 11; r++)
    for (int q = 0; q < 15; q++)
      if (bits[r] & (1U << (14 - q)))
        spr.fillRect(x + q * unit, y + r * unit, unit, unit, c);
}

/* 鱼充电特效：整个宽约 200px，居中放时间屏下方 */
static void drawFishCharge(uint32_t now) {
  uint16_t cFish = spr.color565(200, 215, 230);   // 鱼：淡灰白点阵
  uint16_t cBar  = spr.color565(60, 235, 105);    // 柱：亮绿
  uint16_t cBarD = spr.color565(30, 90, 50);      // 柱底暗绿

  const int unit = 2;                 // 每格 2px → 鱼 30x22
  const int fishW = 15 * unit;
  const int barN = 8, barGap = 9, barW = 5;
  const int midW = barN * barGap;
  const int total = fishW * 2 + midW + 16;        // 两边各留 8px
  int x0 = (SCR_W - total) / 2;
  int y  = 182;                                    // 时间屏下方
  int fishY = y + (22 - 11 * unit) / 2 + 4;

  /* 鱼头（左） */
  fishSprite(FISH_HEAD, x0, fishY, unit, cFish);
  /* 鱼尾（右） */
  fishSprite(FISH_TAIL, x0 + fishW + midW + 16, fishY, unit, cFish);

  /* 中间 8 根音量柱。能量从右往左：波峰随时间往左移 → sin(x*0.9 + t*0.28) */
  float t = now * 0.001f;
  int bx = x0 + fishW + 8;
  for (int i = 0; i < barN; i++) {
    float v = sinf(i * 0.9f + t * 2.2f) * 0.5f + 0.5f;   // 0..1
    v = 0.18f + v * 0.82f;
    int h = (int)lroundf(v * 22);                          // 柱高 4~22px
    spr.fillRect(bx + i * barGap, y + 11 - h / 2, barW, h, cBarD);
    spr.fillRect(bx + i * barGap, y + 11 - h / 2, barW, max(2, h / 3), cBar);
  }
}

/* 画整个时间屏：只有两行字，其余全黑 */
static void drawClockScreen(uint32_t now) {
  spr.fillSprite(TFT_BLACK);

  /* 2026-11-28：客户要"紫色 + 加粗一点点"。
     时间用聊天页那支紫（185,110,255）保持全机一致；
     日期压暗一档（120,80,180），远看是一行陪衬，不抢大字。 */
  uint16_t cDim = spr.color565(120, 80, 180);    // 日期：暗紫
  uint16_t cNum = spr.color565(185, 110, 255);   // 时间：亮紫（和聊天气泡同色）

  struct tm t;
  bool have = (g_clockStage == 3) && getLocalTime(&t, 0) && t.tm_year > 100;

  /* 下面：12:34，一个数字一个槽，每槽 8 列 × 6 倍 = 48px，
     五个槽共 240px，居中起始 40。冒号也在 48 的槽里，视觉自然留空。 */
  const int S  = 6;         // 放大倍数
  const int SW = 8 * S;     // 槽宽 48
  const int tw = SW * 5;    // 总宽 240
  int tx = (SCR_W - tw) / 2;
  const int BOLD = 1;       // 笔画各边撑粗 1px

  /* 垂直居中要按"墨迹"算，不能按 16 行格子算。
     Unifont 的数字只占第 4~13 行（10 行有笔画，上下各空 3~4 行），
     拿格子居中会让数字整体往下掉 —— 之前 TY=93 实际落在 117~189，
     中心 153，比屏幕中心低了 33px，所以客户说"偏下"。
     现在直接让这 10 行墨迹的中心对准 120。 */
  const int INK_TOP = 4;    // 数字第一行有笔画的格子
  const int INK_ROW = 10;   // 笔画共占 10 行
  const int inkH   = INK_ROW * S + BOLD;
  const int TY     = SCR_H / 2 - inkH / 2 - INK_TOP * S;

  char hh[3] = {0, 0, 0}, mm[3] = {0, 0, 0};
  if (have) {
    snprintf(hh, sizeof(hh), "%02d", t.tm_hour);
    snprintf(mm, sizeof(mm), "%02d", t.tm_min);
  } else {
    strcpy(hh, "--"); strcpy(mm, "--");
  }

  glyphSlot(hh[0], tx + 0 * SW, SW, TY, S, cNum, BOLD);
  glyphSlot(hh[1], tx + 1 * SW, SW, TY, S, cNum, BOLD);
  glyphSlot(':',   tx + 2 * SW, SW, TY, S, cNum, BOLD);
  glyphSlot(mm[0], tx + 3 * SW, SW, TY, S, cNum, BOLD);
  glyphSlot(mm[1], tx + 4 * SW, SW, TY, S, cNum, BOLD);

  /* 日期跟着时间走：大字墨迹上沿再往上 GAP 像素，就是日期墨迹的下沿。
     这样以后改字体大小/加粗，日期会自动跟着挪，不会撞一起。 */
  const int GAP       = 30;
  const int dateY     = TY + INK_TOP * S - GAP - (14 + 1);   // 大写字母笔画到第 14 行
  char dateBuf[24];
  if (have) {
    snprintf(dateBuf, sizeof(dateBuf), "%s %d", MON_EN[t.tm_mon % 12], t.tm_mday);
  } else {
    snprintf(dateBuf, sizeof(dateBuf), "---- --");
  }
  clockTextCenter(dateBuf, dateY, cDim);

  /* 充电时：鱼形特效（鱼头+绿柱+鱼尾，能量从右往左）。
     没充电：还是电量圆环。客户说鱼只在时间屏出现。 */
#if HAS_VBAT_SENSE
  batteryUpdate(now);
  if (g_starOn || g_starForce) {
    drawFishCharge(now);
  } else if (g_batPct <= 100) {
    batteryRingColors();
    drawBatteryRing(SCR_W / 2, 190, (int)g_batPct,
                    34, 3, true, BAT_GREEN, BAT_GRAY);
  }
#endif

  (void)now;
}

// ==================== 调整页：用 BOOT 键把两个眼睛中心钉死 ====================
/* 画一串中文/英文小字（16px 点阵，和聊天页同一套字库）。
   中文一格 16px，ASCII 半宽 8px —— 混排不会松得像撒了芝麻。 */
static void drawZh(const char* s, int x, int y, uint16_t color) {
  int len = strlen(s), bi = 0;
  int cx = x;
  while (bi < len) {
    uint16_t cp = utf8Next(s, len, &bi);
    if (cp == 0) break;
    int w = (cp < 0x2E80) ? 8 : 16;        // ASCII / 全角
    if (cx + w > SCR_W) break;
    fontDraw(cp, cx, y, color);
    cx += w + 1;
  }
}

/* 把当前要调的那个点换算成 g_px 和两个补偿量。
   注意：这一步跟"视线在哪个方位"完全无关 —— 补偿量只由目标像素决定，
   所以哪怕眼睛正看着 7 点方向，缩过来也落在这个点上。 */
static void eyePosApply(void) {
  g_gazeDamp = 0.0f;              // 调位置时视线必须完全不动，否则量不准
  if (g_adjPage == 1) {
    g_px = ZOOM_PX_SMALL;
    g_eyeOxG = g_smallCX / (float)ZOOM_PX_SMALL - 20.0f - g_eyeSX;
    g_eyeOyG = g_smallCY / (float)ZOOM_PX_SMALL - 14.5f - g_eyeSY;
  } else {
    g_px = ZOOM_PX_BIG;
    g_eyeOxG = g_bigCX / (float)ZOOM_PX_BIG - 20.0f - g_eyeSX;
    g_eyeOyG = g_bigCY / (float)ZOOM_PX_BIG - 14.5f - g_eyeSY;
  }
}

static void drawAdjustPage(void) {
  eyePosApply();

  /* 锁视线在正中：不锁的话眼睛在 12 个方位自己乱走，±19px 到处飘，
     人根本没法判断"这个点到底在哪"。锁死之后只剩当前位置在动。 */
  g_dirTgt[0] = 0.0f;
  g_dirTgt[1] = 0.0f;

  faceRender();                            // 会先把整屏刷黑

  /* 参考：屏幕正中心两条暗灰线（160,120）。小眼对齐它就知道偏没偏。 */
  uint16_t cRef = spr.color565(46, 46, 46);
  spr.drawFastVLine(SCR_W / 2, 0, SCR_H, cRef);
  spr.drawFastHLine(0, SCR_H / 2, SCR_W, cRef);

  /* 当前锚点：一个小十字，紫色（跟聊天气泡同一个紫） */
  int mx = (int)lroundf(g_adjPage == 1 ? g_smallCX : g_bigCX);
  int my = (int)lroundf(g_adjPage == 1 ? g_smallCY : g_bigCY);
  uint16_t cMark = spr.color565(190, 90, 255);
  spr.drawFastVLine(mx, my - 5, 11, cMark);
  spr.drawFastHLine(mx - 5, my, 11, cMark);

  /* 底部三行说明。放大眼时眼睛占 y60~180，放小眼时占 y25~71，
     两页都是"下半屏底部"最空，所以字统一放底下，不会压到眼睛。 */
  char buf[48];
  uint16_t cHi = TFT_WHITE, cLo = spr.color565(150, 150, 150);

  snprintf(buf, sizeof(buf), "P%d %s  %d,%d", g_adjPage,
           (g_adjPage == 1) ? "小眼" : "大眼",
           (int)lroundf(g_adjPage == 1 ? g_smallCX : g_bigCX),
           (int)lroundf(g_adjPage == 1 ? g_smallCY : g_bigCY));
  drawZh(buf, 6, 182, cHi);

  snprintf(buf, sizeof(buf), "短按挪 长按换向 %s", ADJ_NAME[g_adjAxis]);
  drawZh(buf, 6, 202, cLo);

  drawZh("双击换页 按住3秒退出", 6, 220, cLo);
}

/* 进调整页：记住原来的自动状态，出去时按原样还回去 */
static void eyePosEnter(int page) {
  if (!g_adjMode) {
    g_adjMode = true;
    g_auto    = false;                     // 冻结换表情 / 巡视，位置才稳
    g_zoomT = 0.0f; g_zoomTarget = 0.0f; g_zoomIdleAt = 0;
    g_typeOn = false;
    g_neckTgt = (float)g_panHome;
    g_tiltTgt = tiltLook();
    g_dirTgt[0] = 0.0f; g_dirTgt[1] = 0.0f; g_dirIdx = 0;
    faceSetMood(M_NORMAL, 200.0f);
    tft.fillScreen(TFT_BLACK);
  }
  g_adjPage = (uint8_t)(page ? 1 : 0);
  Serial.printf("adj ON  P%d  big=%.0f,%.0f  small=%.0f,%.0f  (轴 %s)\n",
                g_adjPage, (double)g_bigCX, (double)g_bigCY,
                (double)g_smallCX, (double)g_smallCY, ADJ_NAME[g_adjAxis]);
}

static void eyePosExit(void) {
  if (g_adjDirty) eyePosSave();
  g_adjMode = false;
  g_px = ZOOM_PX_BIG;
  g_eyeOxG = 0; g_eyeOyG = 0;
  g_gazeDamp = 1.0f;
  g_auto    = true;
  g_nextMood = millis() + 800;
  g_nextDir  = millis() + 600;
  g_lastPet  = millis();
  faceSetMood(M_NORMAL, 300.0f);
  Serial.printf("adj OFF  big=%.0f,%.0f  small=%.0f,%.0f\n",
                (double)g_bigCX, (double)g_bigCY, (double)g_smallCX, (double)g_smallCY);
}

// ---------------- BOOT 键微调位置（用户自己按，不等我） ----------------
/* 2026-11-27 晚：改成"只在调整页里生效"。
   旧版的问题：正常模式短按 BOOT 就挪眼睛（一步 4px，方向靠长按轮换），
   客户按 BOOT 测关机的时候其实一路在把眼睛往左挪，而且只有重启才复位 ——
   这就是"默认表情又偏左了"的真正原因。现在正常模式按它不动眼睛。

   现在的操作（屏上也会写出来）：
     短按      往当前方向挪一格（大眼 2px / 小眼 3px = 1 格）
     按住 0.7s 换方向：右 → 下 → 左 → 上
     连按两下  切换页面：大眼中心 ⇄ 左上角小眼
     按住 20s  关机（保留原来的关机入口）
   停手 0.9 秒自动写 NVS，断电重启还在。 */
#define ADJ_STEP_BIG    2      // 大眼一步 2px（8px 一格太粗，2px 好对中线）
#define ADJ_STEP_SMALL  3      // 小眼一步 3px = PX 3 时正好一格，像素不会糊
#define ADJ_LONG_MS     700    // 按住多久算"换方向"
#define ADJ_DBL_MS      380    // 两下之间小于这个时间算双击

/* 方向状态 g_adjAxis / ADJ_NAME 在上面全局区声明（调整页要显示它） */

/* 挪一格。只动当前页那一个点，另一个点一个像素都不碰。 */
static void adjNudge(int dir) {
  float* px = (g_adjPage == 1) ? &g_smallCX : &g_bigCX;
  float* py = (g_adjPage == 1) ? &g_smallCY : &g_bigCY;
  float  st = (g_adjPage == 1) ? (float)ADJ_STEP_SMALL : (float)ADJ_STEP_BIG;

  if      (dir == 0) *px += st;
  else if (dir == 1) *py += st;
  else if (dir == 2) *px -= st;
  else               *py -= st;

  *px = constrain(*px, 0.0f, (float)SCR_W);
  *py = constrain(*py, 0.0f, (float)SCR_H);

  g_adjDirty  = true;
  g_adjSaveAt = millis() + 900;      // 停手 0.9 秒再落盘
  Serial.printf("adj P%d %.0f,%.0f\n", g_adjPage, (double)*px, (double)*py);
}

static void handleAdjust(uint32_t now) {
  static bool     last      = true;
  static uint32_t downAt    = 0;
  static bool     longFired = false;
  static bool     long20    = false;
  static uint32_t lastTap   = 0;

  bool v = digitalRead(PIN_BOOT);

  if (!v && last) { downAt = now; longFired = false; long20 = false; }   // 刚按下

  if (v && !last) {                                             // 刚松开
    if (downAt && !longFired && !long20 && (now - downAt) < ADJ_LONG_MS) {
      bool dbl = (lastTap && (uint32_t)(now - lastTap) < ADJ_DBL_MS);
      if (g_adjMode) {
        if (dbl) {
          g_adjPage ^= 1;                    // 双击 = 换页
          lastTap = 0;
          Serial.printf("adj page -> P%d (%s)\n", g_adjPage, g_adjPage ? "corner" : "big");
        } else {
          adjNudge(g_adjAxis);               // 短按 = 挪一格
          lastTap = now;
        }
      } else {
#if ADJ_BOOT_TAP_ENTER
        eyePosEnter(1);                      // 正常模式点一下 = 进调整页（调试用）
#else
        /* 2026-11-27 23:2x：正常模式短按 BOOT = 当场演示"飘到左上角小眼"。
           为什么要这个：客户要看的是"现在眼睛随机看某个方位 → 一下缩到左上角"，
           光靠串口 y 不好掐时机（手按下那一刻眼睛在哪，就从哪飘过去）。
           长按 20 秒关机照旧，不受影响。 */
        g_powerOff = false;
        zoomEnterChat(now);
        Serial.println("boot tap -> zoom to corner");
#endif
        lastTap = 0;
      }
    }
    downAt = 0;
  }

  // 按住超过 700ms：换方向（右→下→左→上）
  if (!v && downAt && !longFired && (now - downAt) > ADJ_LONG_MS) {
    longFired = true;
    g_adjAxis = (g_adjAxis + 1) & 3;
    Serial.printf("axis -> %s\n", ADJ_NAME[g_adjAxis]);
  }

  /* 按住 3 秒 = 退出调整页（不用插电脑发串口命令）。
     再继续按到 20 秒还是会关机，两个不冲突。 */
  if (!v && downAt && g_adjMode && (now - downAt) > 3000 && (now - downAt) < 3200) {
    eyePosExit();
  }

  /* 2026-11-26 16:4x：按住 20 秒 = 关机（播 Bye-bye 动画，演完黑屏）。
     客户那边的真实入口是"长按触摸板 20 秒"。
     注意：0.7 秒那个换方向会先触发，那没关系，换一次方向不影响关机。 */
  if (!v && downAt && !long20 && (now - downAt) > 20000) {
    long20 = true;
    g_powerOff = false;
    g_auto     = false;
    g_adjMode  = false;
    g_anim     = 2;
    g_animT0   = now;
    Serial.println("shutdown (BOOT hold 20s)");
  }

  last = v;
}

// ---------------- loop ----------------
void loop() {
  handleSerial();
  handleBle();          // 蓝牙来的命令也在主线程执行，跟串口完全同一条路

  /* 关机动画演完：屏幕保持黑，什么都不刷。串口/按键还能把它叫醒（测试用）；
     真机上客户拨开关断电，看到的就是黑屏。 */
  if (g_powerOff) { delay(15); return; }

  uint32_t now = millis();
  handleAdjust(now);    // BOOT 键微调眼睛位置（用户自己按，不用等串口命令）
  handleTouch(now);     // 摸头：看你→抬头→笑；摸下巴：缩→歪头→眯眼。两个都摸时头顶优先
  handleSideTouch(now); // 摸左脸看左、摸右脸看右，松开回正

  /* 2026-11-26 16:4x：触摸长按 20 秒 = 关机。
     这是客户真正会用的入口（摸住电视头不放），BOOT 键那条只是我自测用的。
     TTP223 是点动输出：按住一直是高，松开变低。所以只认"按住超过 3 秒"。 */
  {
    static uint32_t tDown  = 0;
    static bool     tFired = false;
    bool tv = digitalRead(PIN_TOUCH);
    if (tv && !tDown) { tDown = now; tFired = false; }
    if (!tv) { tDown = 0; tFired = false; }
    if (tDown && !tFired && !g_anim && (now - tDown) > 20000) {
      tFired = true;
      g_powerOff = false;
      g_auto     = false;
      g_anim     = 2;
      g_animT0   = now;
      Serial.println("shutdown (touch hold 20s)");
    }
  }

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

  batteryUpdate(now);   // 电量 + 充电星星判定（每 5 秒一次，所有页面都跑）
  clockTick(now);       // 时间屏：连 WiFi / 对时（不阻塞）

  /* 时间屏唤醒：摸一下头（下巴、左右脸也算）就醒，回正常表情。
     为什么四个都认：客户手往电视头上摸，不一定正好按到头顶那块。
     60ms 的延时是防抖 —— TTP223 松开瞬间会抖一下，不滤的话会"醒了又睡"。 */
  if (g_clockMode) {
    static uint32_t wakeAt = 0;
    bool anyT = digitalRead(PIN_TOUCH) || digitalRead(PIN_TOUCH2)
             || digitalRead(PIN_TOUCH_L) || digitalRead(PIN_TOUCH_R);
    if (anyT) {
      if (!wakeAt) wakeAt = now;
      else if (now - wakeAt > 60) {
        wakeAt = 0;
        clockExit();
        g_touchAt = now;                 // 顺手当成摸头，眼睛会对上你
        Serial.println("clock wake by touch");
      }
    } else {
      wakeAt = 0;
    }
  }

  autoBehavior(now);

  /* 开机后自动弹调整页：欢迎动画 2.8 秒 + 正常眼睛再露 3 秒，
     客户先看清"大眼确实回到正中了"，再切进调整页。ADJ_AUTO_ENTER 改 0 就没有这一步。 */
#if ADJ_AUTO_ENTER
  {
    static uint32_t autoAdjAt = 0;
    if (!autoAdjAt && !g_adjMode) autoAdjAt = now + 6000;
    if (autoAdjAt && (int32_t)(now - autoAdjAt) >= 0) {
      autoAdjAt = 0;
      if (!g_adjMode && !g_anim && !g_powerOff) eyePosEnter(1);   // 默认先调小眼
    }
  }
#endif

  /* 调整页里改了位置：停手 0.9 秒再写一次 NVS（每按一下都写太耗 flash） */
  if (g_adjDirty && g_adjSaveAt && (int32_t)(now - g_adjSaveAt) >= 0) {
    g_adjSaveAt = 0;
    eyePosSave();
    Serial.printf("saved big=%.0f,%.0f small=%.0f,%.0f\n",
                  (double)g_bigCX, (double)g_bigCY, (double)g_smallCX, (double)g_smallCY);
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

  /* 调整页要自己算 g_px 和补偿量，所以不能让它插一脚去动 g_zoomT。 */
  if (!g_adjMode) animZoomTick(now);   // 眼睛缩放/飘回（聊天模式）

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

  /* 2026-11-26 15:4x：开机/关机动画优先接管画面。 */
  bool animating = (g_anim != 0);
  if (g_anim == 1) {
    uint32_t el = now - g_animT0;
    drawWelcome(el);
    spr.setTextSize(1);
    if (el > 2800) {                       // 演完交还正常表情，先给一个缓缓睁眼
      g_anim = 0;
      faceSetMood(M_NORMAL, 500.0f);
      g_nextMood = now + 2500;
      g_nextDir  = now + 900;
    }
  } else if (g_anim == 2) {
    uint32_t el = now - g_animT0;
    if (el < 1400) {
      /* 前半段还是眼睛：先原样 0.6 秒（让人看见"我要走了"），
         再用 0.8 秒按格子溶掉 —— 客户要的"从眼睛过渡到汉字"。 */
      faceRender();
      if (el > 600) dissolveMask((float)(el - 600) / 800.0f);
    } else {
      spr.fillSprite(TFT_BLACK);
      drawBye(el);
    }
    spr.setTextSize(1);
    if (el > 7450) { g_anim = 0; g_powerOff = true; tft.fillScreen(TFT_BLACK); }
  } else if (g_ruler) drawRuler();      // 标尺模式：接管整个画面（q 0 关掉）
  else if (g_adjMode) drawAdjustPage(); // 位置调整页：右上角等外面，BOOT 键一格一格挪
  else if (g_clockMode) drawClockScreen(now);  // 时间屏（方案 C）：只有日期 + 大字时间
  else if (g_page == 1) drawBondPage();
  else if (g_page == 2) drawRightPage();
  else {
    faceRender();
    /* 正常页右上角电量圆环。聊天时眼睛飘左上角、声波占右上角，
       所以电量环只在没进聊天（g_zoomT 小）时画，避免撞声波。 */
#if HAS_VBAT_SENSE
    if (g_zoomT < 0.55f && g_batPct <= 100) {
      batteryRingColors();
      drawBatteryRing(296, 22, (int)g_batPct,
                      12, 2, false, BAT_GREEN, BAT_GRAY);  // 状态栏小环，绿，无%
    }
#endif
    /* 聊天模式：眼睛缩小飘到左上角后，下面那块空出来的地方显示文字。
       用 0.55 当门槛，是因为缩到一半以下文字会跟眼睛挤在一起。 */
    if (g_zoomT > 0.55f) {
      drawChatText(now);
      /* 声波状态：打字还没完 = 待机小椭圆；打完 0.8 秒 = 展开聆听。
         10 秒没新消息会随缩放一起飘回，那时 g_typeOn 被清掉，声波自然消失。 */
      bool typing = g_typeOn && (g_typeN > 0) &&
                    (now - g_typeT0) < (uint32_t)g_typeAt[g_typeN - 1] + 800;
      bool listen = g_typeOn && !typing;
      if (listen && !g_waveListening) { g_waveListening = true; g_waveListenAt = now; }
      if (!listen && g_waveListening) g_waveListening = false;
      if (g_typeOn) drawWave(now, g_waveListening);
    }
    if (g_measure) drawMeasure();   // q 2：叠理论框，用来看眼睛有没有偏
  }

  /* 左上角帧率字样：开发期留着看得见性能，正式摆桌上用 f 0 关掉。
     关掉时连 setCursor/printf 都不走，省一点是一点。 */
  if (g_showFps && !g_ruler && !g_measure && !animating) {
    /* 2026-11-16 19:35：回退成只有帧率一行。
       舵机角度 / 芯片温度 / 剩余堆那三行是调试用的，展示时挡眼睛，撤掉。 */
    spr.setTextColor(TFT_WHITE, TFT_BLACK);
    spr.setCursor(2, 2);
    spr.printf("%2lufps", (unsigned long)fpsShown);
  }

  /* 2026-11-25 23:36：局部推送全部撤掉，回到整屏推。
     走过的弯路记在这儿，别再走第二次：
       27MHz 全屏  18fps（能看但卡）
       40MHz 全屏  24fps（撕裂明显）
       80MHz 全屏  38fps（撕裂极轻）← 现在这里
       80MHz 中间176行 47~50fps（最快，但四个尾巴）
     为什么放弃 47 帧：局部推送省下的 9 帧，代价是
       ① 上下黑边一直看得见
       ② 爱心/Zzz 飘到区外留残影，清不干净（怎么改都漏）
       ③ 眼睛往上下瞟到边缘像被"冻住"
       ④ 各种装饰被切
     用户的判断是对的：宁可 38 帧画面完整，不要 47 帧到处缺角。
     全屏每帧都整块覆盖，因此不可能有残留。 */
  /* 2026-11-26 15:0x：pushSprite 回到 (0,0) —— 整幅画面永远不动。
     位置调整只走 g_eyeSX/g_eyeSY（只动眼睛），这样屏幕上其它东西是"墙"，
     眼睛相对它往哪挪一眼就看得出来，也不会有画面被推到屏外裁掉一条边的事。 */
  spr.pushSprite(0, 0);

  /* 测量模式的两条参考线，故意画在 push 之后：
     它们代表"屏幕自己的正中心"，钉死不动。
     眼睛在屏幕上往哪偏，一眼就对得出来。 */
  if (g_measure) {
    tft.drawFastVLine(SCR_W / 2, 0, SCR_H, TFT_RED);
    tft.drawFastHLine(0, SCR_H / 2, SCR_W, tft.color565(255, 200, 0));

    /* 当前数值 + 当前按键方向，画在屏上（每帧重画，因为 sprite 会整屏覆盖）。
       用户按 BOOT 键调位置时看这个数，调好了报给我，我写死。 */
    tft.setTextColor(TFT_WHITE, TFT_BLACK);
    tft.setTextSize(2);
    tft.setCursor(6, 6);
    tft.printf("%d,%d %s", g_offX, g_offY, ADJ_NAME[g_adjAxis]);
    tft.setTextSize(1);
  }

  fpsCount++;
  if (now - fpsLast >= 1000) {
    fpsLast = now;
    fpsShown = fpsCount;
    fpsCount = 0;
    /* 每秒往串口报一次帧率，方便测性能时不用盯着屏看。
       正式交付前可以删掉，开销是一条 printf / 秒，可忽略。 */
    Serial.printf("fps=%lu heap=%u\n", (unsigned long)fpsShown,
                  (unsigned)ESP.getFreeHeap());
  }
}
