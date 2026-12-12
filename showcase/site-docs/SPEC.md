# Gloamind 展示网站 — 移植与构建规格（内部）

## 1. 项目背景
- 仓库：https://github.com/Luka916/gloamind （本地已克隆：/home/user/.doubao/agent_mode/workspace/gloamind_task/repo）
- 本质：一对像素眼睛，25 个表情，逐帧由状态计算（眼睑开合、瞳孔偏移、呼吸亮度、表情插值），不是播放精灵图或 GIF。
- 浏览器原始实现：`repo/web/eyes.html`（单文件，560×448 canvas，原生 JS，无依赖）。本次网站把这套眼睛引擎移植进一个项目展示主页。

## 2. 交付形态（硬约束）
- 单个 `index.html`，CSS 写在 `<style>`、JS 写在 `<script>` 内联块；**不拆出** `.css`/`.js` 外部文件。
- 原生 JS，不使用 React/Vue/任何构建工具/打包框架。
- 图片只允许放在 `<img src>` 或 CSS `url()` 里；相对路径引用 `assets/images/` 下素材。禁止 Base64 内嵌图片，禁止在 JS 数组里写图片路径。
- 页面需在浏览器直接打开可用（file:// 亦可，不依赖 fetch 本地数据）。
- 响应式：桌面为主，移动端不崩（卡片纵向堆叠，画布按宽度自适应缩放）。

## 3. 必须移植的眼睛引擎（来自 eyes.html，逐项核对）
### 3.1 常量与调色板（eyes.html 245–267）
- `P=14, W=40*P, H=32*P, COLS=12`；内部画布 560×448，`image-rendering: pixelated`。
- `THEME`：eye(h146,s100,l56)、glow(h146,s100,l92)、heart 六色、blush/tear/tearHi/exclaim/burst/dead/base；默认绿色系 `#3dff7a` 风格。网站可保留暗色背景 + 绿色眼睛主色。
- 渲染时间用真实帧间隔 `dt`（不要写死 `1000/60`），120Hz 屏幕速度不变。

### 3.2 形状构造函数（289–346）
- `mk / solid / cap / wedge / slant / droop / pair / sym / CAP_EYE / EMPTY_EYE`，原样保留数值与公式。

### 3.3 表情表 MOODS（348–385）
- 25 个：normal, blink, happy, surprise, rainbow, shy, smug, confused, wink, peek, angry, despise, cry, love, speechless, think, dizzy, sleep, startle, angry2, nono, nonoBlink, dead, nod, glitch。
- 网站表情切换至少覆盖常用集合：normal, happy, smug, wink, surprise, think, shy, love, angry, sleepy( sleep ), cry, confused, dizzy, peek, despise, nod, nono, dead, glitch, rainbow；缺失装饰粒子（heart/Zzz/sweat/qmark/dots/exclam/deadX/glitch slice）可做精简，但眼球本体形状与眨眼必须正确。

### 3.4 状态与插值（462–500, 553–599）
- `cloneMOOD / lerpArr / lerpMOOD / ease`；`curMood/tgtMood/moodT` 表情过渡；`curDir/tgtDir/dirT` 视线单位向量；`curAmp/tgtAmp` 振幅按表情分层（dirAmp：普通 6.5、装饰表情 4.0、peek 6.0、surprise/startle 2.8）。
- `setMood(name)`：进入时把当前 liveMood 作为过渡起点，避免瞬移；nono/nonoBlink 进入时视线回中。

### 3.5 绘制（618–669 drawEye）
- 列宽 `cw=ceil(P*kw)`；子像素定位：先乘 P 再 `Math.round`（不要先 round 单元格再乘 P，否则跳动）；顶部一行高光；边缘列系数 0.58；rainbow 分支可选。
- 颜色字符串缓存 `_colCache/col/clearColCache` 可保留。

### 3.6 动画循环 render(ts)（1028–1170, 1450–1470）
- dt 节流高刷屏；表情过渡、方向过渡、振幅平滑；自动眨眼（blinkCurve/blinkShape，24 帧约 400ms，偶发双眨，间隔 2.5–6s）；peek 横向游走；头部摆动 headSwing、点头 headNod（网站可简化保留 nod/nono 的垂直/水平摆动）。

### 3.7 鼠标视线跟随（本次新接入，核心交互）
- 原始代码用方向按钮 `setDir(name)`。网站改为：监听 `pointermove`/`mousemove`，取鼠标相对画布（或眼睛组件）中心的 `(dx, dy)`，距离小于阈值则视线回中；否则归一化为单位向量 `(ux, uy)` 写入 `tgtDir`，沿用原有 `dirT` 平滑与 `curAmp` 振幅。
- 效果：鼠标滑到哪个方向，两个瞳孔就朝那个方向转；离开页面静止时自然回中并保留眨眼/呼吸待机。
- 画布内可再叠加一个小尺寸"角落眼睛"做待机展示（参考 eyes.html 角落缩小眼睛思路），主英雄区眼睛跟随鼠标。

## 4. 素材清单（assets/images/，已就位）
| 文件 | 用途 |
|---|---|
| talking.gif | 对话演示：眼睛缩到角落 + 文字 + 波形 |
| expressions.gif | 表情循环演示 |
| demo.gif | 主演示 |
| moods-25.png | 25 表情全览图 |
| gaze-directions.png | 13 个视线方向 |
| smooth-curve.png | 步进 vs 连续运动对比 |
| servo-smoothness.png | 舵机平滑度对比（硬件章节可选） |
| hero.png / talk-still.png | 静态示意 |

## 5. 网站内容板块（借鉴成熟开源项目主页）
1. 顶部导航（sticky，不要 fixed）：项目名 Gloamind、锚点链接（特性 / 表情 / 实现细节 / 硬件 / 源码）。
2. Hero：大标题 + 一句平实定位 + 跟随鼠标的眼睛 canvas + 主行动按钮（查看表情 / 看源码，外链 GitHub）。背景暗色 + 柔和光晕。
3. 特性卡片（3–4 张，毛玻璃面板）：状态驱动而非时间线；子像素平滑移动；真实帧间隔；25 表情 + 视线跟随。每张配简短说明，用仓库 README 的真实卖点（见下）。
4. 表情画廊：网格展示 moods-25.png 或可点击切换 canvas 表情；点击表情名切换引擎 mood。
5. 实现细节：smooth-curve.png、gaze-directions.png，配文字讲清 README 里三个"不像机器人"的细节（1 像素定位、切换表情不瞬移、按真实时间驱动）。
6. 演示区：talking.gif / expressions.gif / demo.gif 轮播或并排卡片。
7. 硬件章节（可选，简版）：ESP32-S3 + 1.8" ST7735S + 双舵机 + 触摸；引用 BOM/接线概念，不展开。
8. 页脚：GitHub 链接、License（仓库 LICENSE）、简短署名。

## 6. 视觉与动效要求
- 毛玻璃：面板 `backdrop-filter: blur(...)` + 半透明底色 + 细边框；背景用径向渐变/弱网格/漂浮光斑。
- 滚动动效：IntersectionObserver 做区块进入时淡入上移；滚动进度或卡片 hover 平移/阴影过渡；平滑锚点滚动。
- 鼠标 hover：按钮、卡片有克制的位移与高亮；不要花哨的全屏特效堆砌。
- 配色：深色底（近黑绿），主色眼睛绿；中性灰文字；保证对比度可读。
- 字体：系统等宽或无衬线 fallback 栈，不要依赖不可用的网络字体。

## 7. 反 AI 味 / 反 Emoji 硬约束
- **全站禁止使用任何 Emoji 字符**（含表情符号、颜文字图标）；状态/图标用 CSS 图形、文字标签或 canvas 眼睛本身表达。
- 文案禁止 AI 套话：不出现"赋能、打造、沉浸式、全方位、一站式、极致、顺滑流畅体验、强大的功能矩阵、引领未来"这类空话；不堆形容词；句子短，讲具体机制与数字。
- 代码注释用平实英文，说明"为什么"而不是复述代码；不要生成模板化大段注释头。
- 文案以仓库 README 事实为准，不编造性能数据、用户规模、技术奖项。
- 不使用占位 lorem ipsum；不出现 "Lorem"、"Sample text"。

## 8. 仓库真实卖点（文案依据，可直接化用）
- 两条绿杠在黑底上；一切由少量状态计算：眼睑开合、瞳孔偏移、呼吸亮度、表情插值；是状态而非时间线，可在任意时刻打断。
- 位置先乘像素再取整，运动解析到 1 像素而非 1 单元格。
- 切换表情时把相位烘焙进过渡起点，新表情从眼睛当前位置接续，不先弹回中心。
- 动画按帧间真实时间推进，高刷屏速度一致。
- 25 表情分两级：待机表情自行轮换；触发表情只在真实事件下出现，不随机播放。
- 视线引擎：眼先动、头约 100–160ms 后跟；小目标只动眼；时长随幅度变化；大半时间保持静止；闲置有呼吸。

## 9. 验收标准（自检逐项核对，详见任务 #4）
- [ ] index.html 单文件，本地打开无控制台报错、无白屏。
- [ ] 眼睛 canvas 正常渲染，鼠标移动时瞳孔朝鼠标方向转动，移开后回中；眨眼持续。
- [ ] 表情可切换，形状与仓库一致；切换不瞬移。
- [ ] 毛玻璃面板、滚动渐显、hover 过渡均生效。
- [ ] 全站无 Emoji；无 AI 套话；无占位文本；图片全部来自 assets/images 且正常显示。
- [ ] 响应式不破版；无外部 CDN 必需依赖（除非字体/库确有备用 fallback）。
