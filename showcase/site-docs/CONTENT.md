# Gloamind 展示网站 — 事实素材文档

本文档只整理仓库中写明的事实，供网站"硬件"与"实现细节"章节取用。所有数字、型号、命令均来自仓库原文，每条标注来源文件路径；仓库未写明的型号与参数不做补充。技术型号与命令保留英文原样。

仓库根目录：`/home/user/.doubao/agent_mode/workspace/gloamind_task/repo`

---

## 1. 硬件清单（pet_eye 目标板）

### 1.1 MCU
- 型号：ESP32-S3-WROOM-1 **N16R8**（16MB flash + 8MB octal PSRAM）。来源：`docs/pinout.md` 第 3 行；`docs/build-guide.md` "What you need" 表。
- 编译构建标志：`esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,CDCOnBoot=cdc,PartitionScheme=app3M_fat9M_16MB`。`PSRAM=opi` 对应 N16R8 的 octal PSRAM；选 quad 选项会使板上报告 0MB。来源：`docs/pinout.md` "Build flags"；`docs/build-guide.md` "What `flash` does"。
- 内存：一帧 160×128×2 = 40KB，全部放内部 RAM。来源：`firmware/pet_eye/pet_eye.ino` 文件头注释。

### 1.2 显示屏
- 面板：1.8" **ST7735S**，8-pin SPI。来源：`README.md` "On hardware (optional)" 表；`docs/bom.md` "Minimum — eyes only" 表。
- 分辨率标注：`README.md` 表写 128×160；`firmware/pet_eye/pet_face.h` 文件头写 "ST7735S 128x160，横屏 160x128"；`firmware/pet_eye/pet_eye.ino` 文件头写 "160x128"。即面板物理标注 128×160，固件按横屏 160×128 渲染。
- TFT_eSPI 关键设置：`ST7735_DRIVER`，`TFT_WIDTH 128`，`TFT_HEIGHT 160`，`ST7735_REDTAB`，`USE_HSPI_PORT`；`SPI_FREQUENCY 40000000`，`SPI_READ_FREQUENCY 20000000`。来源：`docs/pinout.md` "TFT_eSPI setup"。
- 背光：GPIO7（`PIN_BLK`），由固件驱动，可调光与关闭；接 3V3 也能工作，但失去调光与关闭能力。来源：`docs/pinout.md` "TFT_eSPI setup" 末段。

### 1.3 舵机
- 数量与类型：2 × SG90-class，分别负责 pan（水平）与 tilt（竖直），使用独立 5V 供电轨。来源：`README.md` "On hardware (optional)" 表；`docs/bom.md` "If you are building a body" 表（SG90 pan/tilt set：2 servos + 2-axis bracket）。
- 引脚：PAN = GPIO14（50Hz，30°–150°，90° = straight ahead）；TILT = GPIO8（50Hz，23° / 62° / 118°；62° 为水平，数值越大越向下）。来源：`docs/pinout.md` "Adding the neck" 表。
- 舵机脉冲：500–2500µs，50Hz；行程 pan 30°–150°，tilt 23°/62°/118°。来源：`docs/servo-tuning.md` 末段；`shared/servo_drv.h` 文件头注释。
- 驱动步进：50Hz tick，每 tick 走 1°；`ledcAttach` 位宽必须 ≤ 14 bit（ESP32-S3 `SOC_LEDC_TIMER_BIT_WIDTH = 14`）。来源：`docs/servo-tuning.md` "What the firmware does"；`shared/servo_drv.h` 文件头注释。

### 1.4 触摸方案
- 传感器：**TTP223** 电容触摸。来源：`README.md` "On hardware (optional)" 表；`docs/bom.md`。
- `README.md` 硬件表写 "one pad, on top of the head"；`docs/pinout.md` 记录两块触摸板：头顶 GPIO13（`PIN_TOUCH`，3.3V 供电，数字输入，高有效），下巴 GPIO17（`PIN_TOUCH2`，第二块 pad；抬头 vs 眯眼，用于判断触摸位置）。来源：`README.md` 硬件表；`docs/pinout.md` "Adding the neck" 表。
- 触摸引脚必须内部下拉（`INPUT_PULLDOWN`），两块 pad 都需要；悬空引脚会随机读高，导致机器人无人触摸时自行微笑。来源：`docs/pinout.md` "Give every touch pin an internal pull-down"；`docs/faq.md` "It moves on its own"。

### 1.5 供电注意
- 舵机必须使用自己的 5V 供电轨，禁止从 3V3 取电；两者 GND 必须相连。堵转微型舵机电流约 700mA，板上 3V3 稳压器供电约 200mA。来源：`docs/pinout.md` "Servo power must come from its own 5V rail"；`docs/build-guide.md` "Adding the neck"。
- 舵机供电端跨接 100µF 电解电容（在舵机一端，不是板端）；`docs/radio-survival.md` Layer 1 另列 0.1µF 陶瓷电容、SS34 肖特基串联、SMAJ5.0A TVS。来源：`docs/pinout.md`；`docs/radio-survival.md` Layer 1 表。
- 电池方案：IP5306 充电宝模块 + 锂电 + 输出端 1000µF 电解电容，用于充电器与电池切换时不掉电；IP5306 在电流低于 45mA 持续 32 秒后切断输出，因此固件不得进入 deep sleep。来源：`docs/bom.md` "Power"。
- 需避开的 GPIO：26–37（octal PSRAM 与 flash 占用）；19/20（USB D−/D+）；48（板载 RGB LED）；0（BOOT）；45（VDD_SPI select）；46（ROM boot strapping）。来源：`docs/pinout.md` "Pins to avoid" 表。

### 1.6 可选车体部件（BOM 列出，非眼睛最小系统）
- WS2812 ring（8 pixels）；TB6612FNG 双 H-bridge；TT motor pair（1:120 gearbox, dual shaft, with wheels）；Caster。来源：`docs/bom.md` "If you are building a body" 表。

---

## 2. 两套固件目标

### 2.1 pet_eye（1.8" 竖屏目标）
- 定位：`firmware/pet_eye/` 是浏览器引擎到 C++ 的逐行移植，跑在 ESP32-S3 + ST7735S 面板 + 双舵机上；数学、形状、时序与浏览器版一致。来源：`README.md` "On hardware (optional)" 段。
- 面板：ST7735 1.8"，160×128；像素尺寸 4 px per cell；表情 25 个；触摸一块 pad；视线 12 方向，自动。来源：`firmware/pet_tv/README.md` "What is different from `pet_eye`" 表。
- 注：同表 Motion 行 pet_eye 记为 "none"；而 `README.md` "On hardware (optional)" 与 `docs/pinout.md` 记录 pet_eye 带 pan + tilt 两轴舵机。两处表述并存，网站引用时应以所引文件为准。
- 中文显示：16×16 Unifont 点阵（`firmware/pet_eye/font_bin.h`，6,883 字形，约 220KB flash）；16px 每字形，160px 一行放 9 个字。来源：`README.md` "When it talks" 段；`README.md` Layout。

### 2.2 pet_tv（2.0" 横屏 TV head 目标）
- 定位：第二套硬件目标，ST7789 2.0" 横屏 320×240，带四块触摸 pad、双轴颈部与街机风格开机动画 / 关机动画；同样逐帧由状态绘制，无精灵图或 GIF。来源：`firmware/pet_tv/README.md` 首段。
- 与 pet_eye 的关键差异（来源：`firmware/pet_tv/README.md` 差异表）：

| 项目 | pet_eye | pet_tv |
|---|---|---|
| Panel | ST7735 1.8"，160×128 | ST7789 2.0"，320×240 landscape |
| Pixel size | 4 px per cell | 8 px per cell（40×30 cells） |
| Expressions | 25 | 28 |
| Touch | one pad | four pads: top / bottom / left cheek / right cheek |
| Motion | none（该表记录） | two-axis neck（pan + tilt servo） |
| Gaze | 12 directions, auto | 12 directions, auto + follow the touched cheek |
| Animation | blinking, mood blends | 以上全部 + dissolve, typewriter, CRT collapse |

- 缩放机制：单元格尺寸 `PX` 在 pet_tv 中是运行时变量（`g_px`），不再是编译期常量；眼睛可缩小滑入角落，同时保持眨眼与视线追踪，而不是缩放一张静态图。来源：`README.md` "A second size: the 320×240 TV head" 段；`firmware/pet_tv/pet_face.h` 第 18–28 行注释。
- Chat zoom：眼睛从 8 px per cell 缩到 3 px，滑向左上角，期间仍眨眼并追踪视线；画面在较小尺度下重绘，不是截图缩小；文字填入腾出的空间；10 秒无输入后眼睛滑回并放大。来源：`firmware/pet_tv/README.md` "Chat zoom (preview)"。
- 触摸交互：Touch top → look at you → lift head → smile；Touch bottom → flinch → tilt → squint；Touch left cheek → eyes look left（9 o'clock）；Touch right cheek → eyes look right（3 o'clock）；Release cheek → eyes return to centre，自动视线恢复；Hold top（或 BOOT）20 s → 播放关机动画。来源：`firmware/pet_tv/README.md` "Interaction" 表。
- 动画时序：Boot 为黑底逐字打出 `WELCOME`，红/青 RGB 分离边缘，闪烁 `PRESS START`，加载条；Shutdown 为眼睛溶解成网格 → 中文 "不再聊一会儿了吗？" 打字机式出现（停顿不均匀，光标闪烁）→ 保持 → 溶解 → `BYE` → 黑屏。打字机节奏：普通字符 55ms；逗号后停顿 220ms；句号 / 问号 / 感叹号后停顿 340ms；输入时光标常亮，仅停顿期间闪烁。来源：`firmware/pet_tv/README.md` "The animations"。
- 硬件注记：该变体无背光控制引脚，关机动画期间背光仍耗电；要真正断电需在充电器模块与板子之间的 5V 线上加开关。来源：`firmware/pet_tv/README.md` "Hardware note"。

### 2.3 对话模式（两套固件共有机制，来源 `README.md` "When it talks" 段）
- 160×128 无法同时放下一对眼睛与四行同等大小文字；回复开始时眼睛缩到左上角，文字占用腾出的空间。
- 网格从 4px 每 cell 降到 2px（尺寸减半）； fractional scale 会使像素图模糊，候选为 4→3 与 4→2，最终取 4→2。
- 文字在眼睛走到一半时才开始输出第一个字形。
- 眼睛缩小期间视线振幅降到 15%；全振幅下小眼睛会抽动，15% 下仍可看向四周。
- 回复来自 DeepSeek over HTTPS；`u wifi <ssid>|<password>` 将凭据存入 NVS，`u <question>` 提问；无 WiFi 时同一绘制路径可由串口 `y <text>` 与 BOOT 按钮触发。

---

## 3. 表情分级

分级依据：`docs/expression-tiers.md`；触发表象另参 `README.md` "25 expressions" 表。共 25 个表情（pet_tv 为 28 个，见 §2.2）。

### 3.1 Tier I — idle（9 个，无人在场时自行轮换）
来源：`docs/expression-tiers.md` "Tier I — idle (9)" 表。

| Mood | Index | Weight / 备注 |
|---|---|---|
| `normal` | 0 | high（约占 idle 的 1/3）；默认表情 |
| `happy` | 1 | ×2；content，非兴奋；是休息脸，不是奖励 |
| `blink` | 4 | ×2；闭眼保持约一秒，不是 100ms 的眨眼 |
| `smug` | 2 | ×1；pleased with itself |
| `despise` | 3 | ×1；与 `angry` 同族，右眼翻转使两眼同向倾斜 |
| `wink` | 5 | ×1；一只眼，少见 |
| `peek` | 6 | ×1；向侧面扫视 |
| `think` | 13 | ×1；望向远处 |
| `surprise` | 7 | ×1；大圆眼；只是睁大眼睛，不读取为事件 |

补充事实：`despise` 与 `angry` 共用形状族；`angry` 把两眼镜像成 V，`despise` 翻转右眼使两眼同向倾斜，因此前者可进入 idle 池，后者不能。来源：`docs/expression-tiers.md` Tier I 末段。

### 3.2 Tier I½ — semi-idle（2 个）
既非常驻，也无需事件触发；约占 idle 切换的 12%，agent 也可直接调用。来源：`docs/expression-tiers.md` "Tier I½ — semi-idle (2)" 表。

| Mood | Index | When |
|---|---|---|
| `speechless` | 12 | 一段时间无人交互、无事可做 |
| `confused` | 16 | 同样的沉默，外加一条无法解析的命令 |

### 3.3 Tier II — states（10 个，仅由事件触发）
触发途径：触摸、串口 / BLE 命令、agent 的情绪、长时间沉默。来源：`docs/expression-tiers.md` "Tier II — states (10)" 表。

| Mood | Index | Cause（expression-tiers.md） | README.md "Fires on" 列 |
|---|---|---|---|
| `happy` | 1 | 头部被摸（第 1–3 次） | gentle rise（idle 表登记） |
| `shy` | 15 | 下巴被摸（第 1–3 次） | being stared at |
| `despise` | 3 | 一个会话内第 4–7 次触摸 | both slanted（idle 表登记） |
| `angry` | 8 | 第 8–11 次触摸 | repeated pokes |
| `angry2` | 19 | 第 12 次及以后 | repeated pokes |
| `startle` | 18 | 睡醒后第一次触摸 | a louder one（sudden noise 之上） |
| `love` | 11 | 数分钟内被反复抚摸，或被注视一段时间 | head pat |
| `dizzy` | 10 | 命令洪流，或后期低电量 | fast shaking |
| `nod` | 23 | 被确认——收到命令，或 agent 同意 | agreement |
| `nono` / `nonoBlink` | 20 / 21 | 被拒绝——agent 不同意，或不知道 | being told off |

另：`cry`（9）只交给 agent 触发；硬件层面没有可令人信服的哭泣理由。来源：`docs/expression-tiers.md` Tier II 末段。

`README.md` 表中其余触发原因登记：`surprise` sudden noise；`speechless` a question it cannot answer；`think` received a command；`sleep` idle for 5 minutes；`confused` did not understand；`dead` battery critical；`glitch` / `rainbow` easter egg。

### 3.4 Tier III — easter eggs（3 个）
来源：`docs/expression-tiers.md` "Tier III — easter eggs (3)" 表。

| Mood | Index |
|---|---|
| `rainbow` | 17 |
| `dead` | 22 |
| `glitch` | 24 |

- 不在任何表情池中；需要特定手势，全部为触摸触发；确切触发条件刻意不写在文档、帮助文本或 README 中。判定代码位于 `handleTouch()` 末尾。来源：`docs/expression-tiers.md` Tier III 段。

### 3.5 睡眠阶梯（补充事实，来源 `docs/expression-tiers.md` "The sleep ladder"）
- 0–90s：清醒，使用正常 idle 池。
- 90s：第 1 次眨眼，闭眼 1.2s、睁眼 1.6s；第 2 次眨眼，闭眼 2.1s、睁眼 1.2s；第 3 次眨眼，闭眼 3.0s，不再睁开。
- 入睡：头部下垂 9°，视线冻结，保持入睡时朝向；任意触摸 → `startle`（不是 happy）→ 约 2s 后回到 `normal`。
- 入睡时视线冻结；唤醒时不微笑，先被惊到。

### 3.6 触摸次数阈值（来源 `docs/expression-tiers.md` "Why 4 / 8 / 12"）
- 第 4 次：首次不耐烦，进入 `despise` 并看向一旁，尚未升级。来源：Oregon Humane Society 猫行为指南。
- 第 8 次：真正被惹恼，进入 `angry`。来源：University of Lincoln，34 只猫、8 个身体部位、每个部位 15 次 1 秒抚摸；主人抚摸下负面行为中位数 8.5。
- 第 12 次：超过猫会自行离开的点，进入 `angry2`（带抖动）。来源：Lincoln 研究上限。
- 计数窗口 45 秒（一次连续会话）；25 秒无接触后计数复位。

---

## 4. 视线引擎要点

来源：`docs/gaze-engine.md`；数字与规则逐条对应。

### 4.1 总体事实
- 竖直轴原先冻结在 62°，上下都不看；改造后在 43°–76° 之间移动，约四分之一时间处于水平之上。来源：`docs/gaze-engine.md` 首段；`README.md` "The neck: why it looks *at* things"。
- 视线方向共 13 个离散方向（12 方向 + 中心），由 `web/eyes.html` 经 `tests/gen_sheets.py` 生成。来源：`docs/gaze-engine.md` "The interest map"。

### 4.2 六条规则与关键数字

**规则 1：眼先动，头约 100–160ms 后跟。**
- 生物量级为 20–40ms； hobby 舵机有惯性，20ms 会看起来同步移动；100–160ms 呈现眼睛先 flicks、头部后 arrives 的次序。来源：`docs/gaze-engine.md` Rule 1；`README.md` 视线表第 1 行（100–160ms，biology 20–40ms，padded for servo inertia；来源 Bizzi 1971）。

**规则 2：小目标只动眼；大目标才动头。**
- 动物眼睛覆盖约 ±30°，超出后头部接管；屏幕上小偏移只移动瞳孔，不动舵机。头部在约 7° 以上才加入。来源：`docs/gaze-engine.md` Rule 2；`README.md` 视线表第 2 行（head joins above ~7°；animal oculomotor range）。

**规则 3：持续时间随振幅缩放。**
- 公式：`duration_ms = 70 + 11 × amplitude_in_cells`。小扫视 81ms，大幅摆动 136ms；此前所有动作固定 260ms，大小动作手感相同。来源：`docs/gaze-engine.md` Rule 3。
- `README.md` 视线表第 3 行：`70 + 11 × cells` ms；来源 saccadic main sequence。

**规则 4：半数节拍不动作（静止占比）。**
- 定时器触发时先抛硬币：50% 的情况正确动作就是不动作，定时器直接延长。来源：`docs/gaze-engine.md` Rule 4。
- 驻留时间偏斜而非均匀：0.7–2.4s，三个随机数之和；来源 Henderson 1998, Dorr 2010。来源：`README.md` 视线表第 4 行。

**规则 5：沿钟面行走，不瞬移。**
- 旧方案在 9 个兴趣点中选择并偏向邻近点；实测每次移动 3.27 个钟面步。改为视线沿环每次走一个 30° 步，每步按目的地价值概率选顺时针或逆时针。来源：`docs/gaze-engine.md` Rule 5。
- 权重（钟面位置）：12 o'clock 6；1, 11 o'clock 5；2, 10 o'clock 4；3, 9 o'clock 3；9 o'clock 3；4, 8 o'clock 2；5, 7 o'clock 1；6 o'clock 1。中心权重在 `README.md` 视线表第 5 行记为 straight ahead 权重 8，其余 1–4，另对最近 3 个位置去权重 ×3。来源：`docs/gaze-engine.md` Rule 5 权重行；`README.md` 视线表第 5 行（central bias + habituation）。
- 约 8% 的移动回到正中心；环走本身永远到不了位置 0，缺少这一步眼睛会永久偏 30°。连续 60 秒无交互后，回中动作完全抑制。来源：`docs/gaze-engine.md` Rule 5。
- 改造后实测：每次移动 1.56 步，多数为单步；视线变化 3–4 次/分钟。来源：`docs/gaze-engine.md` "Measured result" 表。

**规则 6：闲置时呼吸。**
- 1.2° 正弦，4 秒周期；静止舵机显而易见是舵机，该幅度下头部不是石头。来源：`docs/gaze-engine.md` Rule 6；`README.md` 视线表第 6 行（1.2° sine, 4s period）。

### 4.3 兴趣映射权重与偏置（来源 `docs/gaze-engine.md` "The interest map" 表）

| Direction | Weight | Pan / tilt offset |
|---|---|---|
| centre (you) | 6 | 0 / 0 |
| 12 o'clock (straight up) | 6 | 0 / −24° |
| 1, 11 o'clock | 5 | ±13 / −10 |
| 2, 10 o'clock | 4 | ±22 / −6 |
| 3, 9 o'clock | 3 | ±26 / 0 |
| 4, 8 o'clock | 2 | ±22 / +6 |
| 5, 7 o'clock | 1 | ±13 / +10 |
| 6 o'clock (the desk) | 1 | 0 / +12 |

- 头部偏置由方向向量推导：`pan = x·26`，`tilt = y·12`；正上方额外加推 −24°。来源：`docs/gaze-engine.md` 表后段。

### 4.4 触摸四拍级联（来源 `docs/gaze-engine.md` "The touch cascade"；`README.md` "The neck" 段）
1. 眼睛回中，90ms。
2. 头部抬起 12°。
3. 开心眯眼，220ms。
4. 1.3s 后头部返回，自动驾驶恢复。
- 触摸引脚只接受上升沿，冷却 1.4s。

### 4.5 实测结果（来源 `docs/gaze-engine.md` "Measured result" 表）

| 指标 | 初版（邻近偏向点） | 环走改造后 | 静止规则加入后 |
|---|---|---|---|
| gaze changes per minute | 9.4 | 7.2 | 3–4 |
| clock steps per change | 3.27 | 1.56 | 1–3，多数 1 |
| pan span | 44° | 31° | 16–22° |
| mood changes per minute | 15.4 | 15.2 | 5–11 |

改造前版本：约每 1.5s 选一次目标，9 点均匀分布，每次头部都动，约 40 次/分钟、平均 3+ 步。

### 4.6 代码位置（来源 `docs/gaze-engine.md` "Where it lives in the code"）
- `firmware/pet_eye/pet_eye.ino`：`DIR_W[]`、`dirToNeck()`、`gazePick()`、`handleTouch()`；延迟头部动作（`g_neckPend` / `g_neckLag`）；呼吸项。
- `PIN_TOUCH 13`：抚摸传感器。

---

## 5. 串口 / BLE 命令

### 5.1 链路事实
- 串口：115200，USB CDC。来源：`README.md` "Serial commands (115200, USB CDC)"。
- BLE：Nordic UART Service（`6e400001-…`）；任意 BLE 串口终端可用；仓库使用 Android app *Serial Bluetooth Terminal*。NUS UUID：service `6e400001-b5a3-f393-e0a9-e50e24dcca9e`，RX `6e400002-…`，TX `6e400003-…`。来源：`README.md` 命令表后段；`firmware/pet_eye/pet_eye.ino` BLE 定义段。

### 5.2 pet_eye 常用命令（来源 `README.md` "Serial commands" 表；`firmware/pet_eye/pet_eye.ino` 文件头注释）

| Command | Effect |
|---|---|
| `m <name\|index>` | 切换表情 |
| `d <0-12>` | 视线方向，钟面（0 = 中心，1 = 12 o'clock，4 = 3 o'clock …） |
| `b <0\|1>` | 自动眨眼开关 |
| `a <0\|1>` | 自动驾驶 on/off |
| `i` | 状态：mood、gaze vector、pan、tilt、fps、heap、BLE state |
| `p <30-150>` | 颈部 pan |
| `t <23-118>` | 颈部 tilt（62 = level，lower is up） |
| `p +1` / `t -1` | 单度微调，忽略软限位；用于寻找机械止点 |
| `h <0-360>` | 色相（默认 146，青绿） |
| `l <0.4-1.3>` | 亮度 |
| `z` | 释放两个舵机，可手动转动头部 |
| `c` / `c p\|t lo home hi` / `c s` | 显示限位 / 修改限位 / 保存 |
| `f <0\|1>` | 帧计数器叠加层开关 |
| `y <text>` | 在面板上输出一行文字；无需 WiFi，焊接阶段可用 |
| `u` / `u <question>` / `u wifi <ssid>\|<password>` / `u clear` | AI：状态 / 提问 / 存储 WiFi / 清除历史 |
| `x [n]` | 模拟头部被抚摸 n 次（1..30），用于检查亲密度曲线 |
| `s` | 以小眼睛角落尺寸循环全部 25 个表情，每个 2s |
| `w` | RF 检查：扫描 WiFi AP |
| `K` | 清除启动计数器，重启后重试蓝牙 |

### 5.3 pet_tv 命令（来源 `firmware/pet_tv/README.md` "Building" 段）
- `m <n>` mood；`r 1/0` sequence on/off；`s` shutdown 动画；`v` 眼睛缩到角落 zoom；`v 0` zoom 回；`y` 打字机预览；`f 0` 隐藏 FPS 叠加层。串口速率 115200。

### 5.4 BOOT 按钮行为（来源 `README.md` "The BOOT button does double duty" 表）
- Short：输出五句演示文字之一——眼睛缩小、文字运行、眼睛浮回。
- Hold 1s：以小眼睛角落尺寸循环全部 25 个表情，每个 2s。
- 循环中再次 Short：停止。
- 抚摸计数存于 NVS（`bond`），重启不重置；循环全程保持眼睛缩小，以便按对话中实际尺寸评判每个表情。

---

## 6. 已知坑与限制（README "Things that broke" 表，选 8 条代表性条目）

来源：`README.md` "Things that broke" 表；每条含现象、原因、修复一句话。

1. **动作看起来步进（Motion looks steppy）**
   - 原因：位置取整到整格。修复：先乘 P 再取整，不要先取整单元格。来源：`README.md` 表第 1 行；`README.md` "1. Positions resolve to 1 pixel"。

2. **切换表情时眼睛跳动（Eyes jump when switching mood）**
   - 原因：插值被冻结，摆动相位丢失。修复：把相位烘焙进过渡起点，新表情从眼睛当前位置接续。来源：`README.md` 表第 2 行；`README.md` "2. Switching expressions never teleports"。

3. **120Hz 屏幕上动画加速（Animation speeds up on 120Hz）**
   - 原因：`dt` 硬编码为 16.67ms。修复：读取帧间真实间隔。来源：`README.md` 表第 4 行；`README.md` "3. Animation runs on elapsed time"。

4. **面板图像撕裂（Torn image on the panel）**
   - 原因：SPI 运行在 40MHz。修复：降到 27MHz；稳定后再提高。来源：`README.md` 表第 6 行；`docs/pinout.md` "SPI at 40MHz"；`docs/faq.md` "The image tears or flickers"。

5. **颜色反转（Colours inverted）**
   - 原因：此前归因于地址窗口。修复：改为检查 `TFT_INVERSION_ON` 与 `TFT_BGR`。来源：`README.md` 表第 7 行；`docs/pinout.md` "Wrong colours"。

6. **舵机不动、代码看起来正确（Servo does not move, code looks right）**
   - 原因：`ledcAttach` 使用 16-bit 分辨率。修复：S3 位宽上限为 14 bit；更宽的位宽会静默失败。来源：`README.md` 表第 8 行；`docs/servo-tuning.md` "What the firmware does"；`shared/servo_drv.h` 文件头注释。

7. **机器人无人接触时微笑（Robot smiles at nothing）**
   - 原因：触摸引脚悬空随机读高。修复：配置 `INPUT_PULLDOWN`。来源：`README.md` 表第 9 行；`docs/pinout.md` 下拉段；`docs/faq.md` "It moves on its own"。

8. **头部只做水平移动（Head only ever moved sideways）**
   - 原因：竖直轴原本完全没有驱动。修复：见 `docs/gaze-engine.md`（竖直轴改造为 43°–76°）。来源：`README.md` 表第 10 行。

表中其余条目（网站如需补充可引用，来源同为 `README.md` "Things that broke"）：
- Hearts and Zzz shrank：尺寸以原始像素写死；修复：所有硬编码尺寸乘以缩放系数。
- A phantom blink at boot：首帧 `dt` 覆盖了 setup 时间；修复：在 `setup()` 末尾重置 `lastFrameMs`。
- Bluetooth dies, board reboots every 1.5s：2.4GHz RF 模块失效；`init` 返回 OK，`enable` 复位；见 `docs/rf-module-failure.md`。
- Filesystem becomes read-only after crash loops：LittleFS 脏标志，修复流程不清除它；修复：小型持久标志存 NVS，不存文件系统。

### 6.1 舵机平滑度实测事实（来源 `docs/servo-tuning.md`）
- 输入采样率：每 20ms（50Hz）一次；死区 8–12µs ≈ 0.7–1.1°（SG90-class 数据手册）；从静止 slew 约 0.12s 每 60°；塑料齿轮回程间隙 1–2°。
- 四条指令轨迹：A = 5° every 50ms（20Hz），阶梯可见；B = 单次 `write()` 跳变，瞬移；C = 1° every 20ms（50Hz），50Hz 舵机可达到的最平滑；D = 0.3° every 20ms，低于死区，先停顿再弹跳。
- 结论：1° @ 50Hz 是甜点；低于该分辨率只换来延迟与一次顿挫。

---

## 7. 诚实限制（gaze-engine.md "Honest limitations" 表）

来源：`docs/gaze-engine.md` "Honest limitations" 表。

| Limit | Consequence | Fixable? |
|---|---|---|
| No roll axis | cannot do a real head tilt | needs a third servo |
| No camera | "what it is looking at" is a hard-coded table, not vision | an OV2640 would make it real |
| 12 discrete gaze directions | 眼睛只指向 30° 的倍数，不连续；这也是视线必须分步行走的原因 | needs vector-based rendering |
| Fixed servo speed | large turns have no "throw" | needs amplitude-scaled PWM stepping |

表后原文要点：本项目看起来有意图，但并不具备意图；它显得在关注，是因为节奏、次序、习惯化与中心偏向正确，而不是因为能看见。

---

## 8. 素材对应（assets/images/，与 SPEC.md §4 对齐）

素材目录：`/home/user/Doubao/chats/38455563606028546/gloamind-site/assets/images/`。下表章节命名对齐 `SPEC.md` §5 网站内容板块。

| 文件 | 仓库原图来源 | 建议放置章节 | 对应事实内容（来源） |
|---|---|---|---|
| `hero.png` | `docs/images/hero.png` | Hero 区（§5.2） | 静态主视觉示意；无附带数据表 |
| `demo.gif` | `docs/images/demo.gif` | 演示区（§5.6） | 主演示动画 |
| `expressions.gif` | `docs/images/expressions.gif` | 表情画廊（§5.4）或演示区 | 角落尺寸下循环的表情演示；`README.md` "25 expressions" 段说明为十个表情循环 |
| `moods-25.png` | `docs/images/moods-25.png` | 表情画廊（§5.4） | 全部 25 个表情全览图；由 `tests/gen_sheets.py` 从 `web/eyes.html` 生成，不脱离代码；`nono`、`nonoBlink`、`nod` 以动作为主，静态截图与 `normal` 接近（`README.md` "25 expressions" 段） |
| `gaze-directions.png` | `docs/images/gaze-directions.png` | 实现细节 / 视线引擎（§5.5） | 13 个视线方向；对应 §4.3 兴趣映射表；`docs/gaze-engine.md` "The interest map" |
| `smooth-curve.png` | `docs/images/smooth-curve.png` | 实现细节（§5.5） | 步进 vs 连续运动对比；对应 §6 第 1 条（先乘 P 再取整）；`README.md` "1. Positions resolve to 1 pixel"；网格 14px per cell，canvas 从 160×128 缩放到 560×448；平移中 32 个采样点，改造前 3/32 有位移，改造后 32/32 有位移 |
| `servo-smoothness.png` | `docs/images/servo-smoothness.png` | 硬件章节（§5.7） | 同一 60° 转动的四种舵机指令策略对比；对应 §6.1；`docs/servo-tuning.md` |
| `talking.gif` | `docs/images/talking.gif` | 演示区 / 对话模式小节（§5.6、§2.3） | 回复时眼睛缩入角落、文字与波形同屏；`README.md` 首段与 "When it talks" 段 |
| `talk-still.png` | `docs/images/talk-still.png` | 对话模式小节（§2.3）静态示意 | 小眼睛在角落、下方英文文字、底部波形；`README.md` "When it talks: the eyes step aside" 段 |

### 8.1 图面事实备注（供网页图注取用，避免误读）
- `gaze-directions.png`：看向下方（6 o'clock）会把眼睛推到 160×128 面板底边并裁剪；这是面板行为，不是截图缺陷；硬件上固件把 tilt 偏置保持在校准舵机行程内，裁剪仅出现在浏览器。来源：`docs/gaze-engine.md` "The interest map" 段。
- `moods-25.png`：表情表由 `tests/gen_sheets.py` 渲染自 HTML，不会与代码漂移。来源：`README.md` "25 expressions" 段。
- 演示帧为固件渲染器的直接移植，不是独立美术素材：`drawEye()` 与 `pet_face.h` 的 tone 函数、`moods.h` 的 `MOOD_TABLE` 数组、`pet_eye.ino` 的 `fontDraw()` / `drawChatText()` / `drawWave()`、`font_bin.h` 的字形位；重新生成工具为 `python tools/make_showcase.py`。来源：`README.md` "When it talks" 段末。
