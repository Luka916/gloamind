# Gloamind 展示主页 — 调研与设计参考规格（DESIGN.md）

> 本文档只做调研、整理与规格建议，不产出 HTML / CSS / JS 成品代码。后续构建者据此实现单文件 `index.html`：原生 JS、暗色背景、绿色眼睛主色、毛玻璃面板、滚动进入动效、眼球跟随鼠标、全站无 Emoji、无 AI 味文案。
>
> 对齐规格见同目录 `SPEC.md`；项目仓库：https://github.com/Luka916/gloamind 。

---

## 1. 典型开源项目主页的板块顺序与可借鉴站点

### 1.1 通用板块顺序（单页 OSS 项目主页）

成熟开源项目的落地页通常按"先让人看懂是什么 → 再证明做得好 → 最后给出上手路径"的顺序排列。下表为通用骨架，括号内是 Gloamind 的对应板块（与 `SPEC.md` 第 5 节一致）。

| 顺序 | 板块 | 职责 | Gloamind 对应 |
|---|---|---|---|
| 1 | Top navigation（sticky，非 fixed） | 项目名、锚点导航、源码 / Live Demo 外链；滚动时保持可访问 | 顶部导航：Gloamind + 特性 / 表情 / 实现细节 / 硬件 / 源码 |
| 2 | Hero | 一句话定位（不是口号）、主视觉（canvas 眼睛 / 演示图）、主行动按钮（看表情、看源码）；首屏内说清"这是什么" | Hero：标题 + 平实定位 + 跟随鼠标的眼睛 canvas + CTA |
| 3 | Features / 特性网格 | 3–4 张卡片，每张讲一个**具体机制**，不堆形容词；卡片标题 + 短说明 | 特性卡片：状态驱动、子像素平滑、真实帧间隔、25 表情 + 视线跟随 |
| 4 | Demo / Gallery（截图、GIF、表情全览） | 用画面代替文字证明；GIF / 截图配简短 caption；可交互切换优先于静态贴图 | 表情画廊 + 演示区（`moods-25.png`、`demo.gif`、`expressions.gif`、`talking.gif`） |
| 5 | How it works / Implementation details | 关键原理：小代码片段、对比图、测量数字；回答"为什么不像机器人" | 实现细节：`smooth-curve.png`、`gaze-directions.png` + 三条机制说明 |
| 6 | Docs / API overview / Quick start | 安装或运行命令、最小可用示例、文档链接；命令可复制 | Quick start：打开 `web/eyes.html`，无构建步骤、无依赖、`file://` 可用；外链仓库 docs |
| 7 | Hardware / Secondary target（可选） | 第二硬件目标：BOM 表、接线概念、固件目录链接；简版即可 | 硬件章节（可选）：ESP32-S3 + 1.8" ST7735S + 双舵机 + 触摸 |
| 8 | Footer | 源码仓库链接、License（仓库实际协议，本项目为 MIT）、署名；不放营销信息 | 页脚：GitHub、License、简短署名 |

**可省略的板块**（个人 OSS 项目不需要照搬 SaaS 模板）：Testimonials、Pricing、FAQ、客户 Logo 墙、CTA 大横幅。Gloamind 没有用户规模与商业背书，不编造这类内容。

### 1.2 六类可借鉴的真实站点类型与各自长处

以下基于公开站点与检索到的页面归纳，未逐个抓取全文；链接见文末"来源"。

1. **前端构建工具主页（Vite，https://vite.dev/ ）**
   - 长处：Hero 直接放代码片段；特性按能力分组（启动速度、HMR、插件体系、构建优化），每条配一句可验证的机制描述；代码视觉本身就是产品展示。
   - 借鉴点：Gloamind 的"实现细节"板块可放一小段真实引擎代码（如 `x = Math.round((cell + dx) * P)`），代码块承担说服力，不靠装饰图形。

2. **一体化运行时主页（Bun，https://bun.com/ ）**
   - 长处：安装命令与常用命令紧贴 Hero；示例代码按场景分组（服务、依赖、框架）；上手路径在首屏之后立刻出现，文档链接清晰。
   - 借鉴点：Quick start 板块优先给"怎么跑起来"（打开 HTML / 命令行参数），再讲细节；命令用等宽字体面板呈现。

3. **Rust 库注册表 + API 文档（tokio，crates.io 与 docs.rs）**
   - 长处：描述克制——一句话说明用途（event-driven, non-blocking I/O），安装命令、License、最低版本等元数据结构化陈列；营销形容词极少，API 文档单独成站。
   - 借鉴点：页脚与元信息（License、仓库、文档链接）保持结构化、平实；主页不承担完整 API 手册职责，细节链接到仓库 `docs/`。

4. **OSS SaaS / 组件落地页模板（shadcn Astra、freeCodeCamp ChatDeck、Shadcn Space 指南）**
   - 长处：提供稳定的板块骨架（Hero → Features → Code preview → Testimonials → Pricing → FAQ → CTA → Footer），卡片网格与 bento 布局成熟；可裁剪出 OSS 需要的子集。
   - 借鉴点：卡片间距、标题层级、CTA 按钮主次关系可参考；但 Testimonials / Pricing / FAQ 全部裁掉，避免为凑板块制造空洞文案。

5. **嵌入式表情 / 机器人面部 OSS（ESP `robot_face`、Sesame Robot）**
   - 长处：Live Demo 链接与演示 GIF 居中；表情 / 状态用清单或表格列出；硬件部分给 BOM、固件仓库、License；强调内存占用、依赖数量等硬指标（如"无 malloc、无全局状态"）。
   - 借鉴点：Gloamind 的表情表（idle / triggered 两级）、视线方向、硬件 BOM 表沿用 README 的真实条目；卖点写成可核对的事实（25 表情、12 视线方向、560×448 画布、真实 dt）。

6. **数据类 OSS 产品模板（Ruixen Folio）**
   - 长处：Bento 特性网格 + How-it-Works 分步讲解；动画交给组件库，页面文案聚焦流程。
   - 借鉴点：若特性卡片数量不均，可用大小不一的网格（bento）排布；分步讲解对应 Gloamind "三条不像机器人的细节"。

### 1.3 Gloamind 板块映射注意事项

- Hero 的主视觉是**可交互 canvas**（眼球跟随鼠标），不是静态图片；首屏只需标题、定位句、眼睛、两个 CTA（看表情 / 源码）。
- 演示素材全部来自 `assets/images/`（`demo.gif`、`expressions.gif`、`talking.gif`、`moods-25.png`、`gaze-directions.png`、`smooth-curve.png`、`servo-smoothness.png`、`hero.png`、`talk-still.png`），不引入外部图片。
- 硬件章节为可选简版：只列 MCU、面板、舵机、触摸四项与目录链接，不展开接线与调参文档。

---

## 2. 深色主页上的毛玻璃（Glassmorphism）实用要点

### 2.1 核心属性与参数建议（规格参数，不写入成品页面）

毛玻璃面板由三件套构成：`backdrop-filter` 模糊层 + 半透明底色 + 细边框；圆角与阴影负责层级感。以下数值区间供构建者按面板类型取用。

| 参数 | 卡片 / 特性面板 | 顶部导航 / Hero 浮层 | 备注 |
|---|---|---|---|
| `backdrop-filter: blur(...)` | 12–16px | 16–20px | 可叠加 `saturate(1.2–1.4)` 让透过的颜色更通透；同时写 `-webkit-backdrop-filter` 兼容 Safari |
| 背景底色（深底） | `rgba(16, 22, 19, 0.55–0.70)` | `rgba(12, 17, 15, 0.60–0.72)` | 承载正文的面板取偏高值（0.72–0.80）保证可读；深色页面不要用白色半透明玻璃 |
| 边框 | `1px solid rgba(255, 255, 255, 0.08–0.12)`；或点缀色 `rgba(61, 255, 122, 0.12–0.18)` | 同左，边框更弱（0.06–0.10） | 边框是区分面板与背景的主要手段；不要用粗描边 |
| 圆角 | 12–16px | 10–12px | 全站圆角量级统一，避免卡片各有各的弧度 |
| 阴影 | 低 alpha 柔和投影，如 `rgba(0, 0, 0, 0.25–0.35)`，偏移小、模糊大 | 同左，更轻 | 暗色背景上阴影对比弱，边框往往比阴影更重要 |

### 2.2 层级与结构注意事项

- **背景必须有可被模糊的内容**：毛玻璃的模糊只有在面板背后存在渐变光斑、网格线、图片或 canvas 时才可见；纯黑平铺背景上加大 blur 也看不到效果。Hero 背景用径向渐变光斑 + 弱网格 + 眼睛 canvas 作为透过层。
- **`backdrop-filter` 会创建新的 stacking context**：面板内部定位、z-index 关系需在面板内部处理；不要在嵌套玻璃上再叠一层玻璃——两层半透明叠加会压暗底色并削弱模糊，层级一多反而脏。
- **面板之间留间隙**：相邻玻璃面板贴着排列时边框互相干扰；用背景色间隙（gap）分隔。
- **文字对比度优先于质感**：正文、表格、代码说明放在透明度偏高的面板上；模糊半径再大也不能替代底色保证文字与背景的对比度。
- **浏览器降级**：不支持 `backdrop-filter` 的环境回退为纯色半透明底（即上表底色直接作为 `background`），页面不应依赖模糊才能读。

### 2.3 什么时候不该用毛玻璃

1. **文字压在动态、高对比背景上**：移动的 canvas、快速切换的 GIF、明暗跳动区域上方不放玻璃正文面板，否则透过模糊的文字边缘不稳定，可读性下降。
2. **大量堆叠面板**：每个 `backdrop-filter` 元素都需要 GPU 额外绘制背景层；多层玻璃会带来内存与带宽开销（CSS Filter Effects 规范指出 backdrop 相关绘制可能被执行两次）。特性卡片数量控制在 3–4 张，不铺满整屏玻璃。
3. **性能敏感或低端设备目标**：本项目虽以桌面为主，但应避免对大面积固定全屏层反复施加模糊；不在滚动过程中动态改变 `blur()` 数值（模糊半径变化会持续触发重绘）。
4. **强调层级本可用纯色块解决时**：导航条、分隔条等小面积区域用纯色半透明底即可，不必上模糊。
5. **不要把 `backdrop-filter` 做成进入动画的一部分**：过渡只走 `opacity` 和 `transform`（见第 3 节）。

---

## 3. 滚动进入动效与 hover 过渡

### 3.1 IntersectionObserver 触发的淡入上移

**触发配置建议：**

- `root: null`（相对视口）；`threshold: 0.1–0.2`；`rootMargin` 底部给 `-10%` 左右，让元素进入视口一段距离后再显现，避免刚露头就动画。
- 元素进入视口后**只触发一次**：回调里移除 observer（`unobserve()`），滚动回去不再重播。
- 动画属性限定为 `opacity` 与 `transform`：二者走合成层，不触发 layout / paint；不要对 `width`、`height`、`box-shadow`、`background-color` 做进入过渡。

**时长与缓动区间：**

| 项目 | 建议区间 | 说明 |
|---|---|---|
| 过渡时长 | 250–450ms；常见落点 300–400ms | 短于 200ms 察觉不到，长于 500ms 页面显得拖沓；滚动是为了读内容，不是看动画表演 |
| 缓动 | `ease-out`；或 `cubic-bezier(0.16, 1, 0.3, 1)`（快起、减速落位） | 进入动效用 ease-out，模拟物理物体减速停下；避免 `ease-in`、`linear`，匀速入场显得机械 |
| 入场位移 | `translateY(12–24px)` → `0` | 不超过 32px；配合 `opacity: 0` 初始态 |
| 兄弟元素交错 | 50–120ms 递增延迟 | 卡片组依次浮现；延迟写在元素级，不写死总时长 |

**可访问性约束：**

- 提供 `@media (prefers-reduced-motion: reduce)` 分支：关闭位移过渡，保留或简化淡入；系统开启减少动态的用户不观看上移动画。
- 不做或只做极弱的视差（parallax）：背景光斑最多跟随滚动小幅平移，禁止整层背景随滚动大幅错位；视差是前庭敏感用户的常见不适来源，静态 OSS 主页通常直接不用。

### 3.2 hover 卡片与按钮的克制做法

- **卡片 hover**：位移 `translateY(-2px ~ -4px)`；边框或点缀色高亮（边框 alpha 提高 / 绿色边框显现）；过渡 150–250ms、`ease-out`。不放大超过 `scale(1.02)`，不做翻转、不做大面积光晕。
- **按钮 hover**：底色或边框变化 + 极轻位移；主按钮（绿色）与次按钮（描边）主次区分靠颜色与边框，不靠尺寸弹跳。
- **过渡属性明确指定**：例如只过渡 `opacity, transform, border-color`，避免简写 `transition: all` 把无关属性也带上。
- **链接 hover**：颜色过渡即可，不加下划线跳动等附加效果。
- 所有 hover 效果在 `prefers-reduced-motion: reduce` 下可退化为颜色变化。

### 3.3 页面级滚动体验

- 锚点导航用平滑滚动（CSS `scroll-behavior: smooth`，JS 内做降级判断）；导航为 sticky，不遮挡锚点目标（留滚动上边距）。
- 页面不加载滚动监听驱动的大型动画；滚动进度条类装饰如使用，保持纯视觉、低开销。

---

## 4. 深色像素 / 硬件类主页的排版与配色思路

### 4.1 字体角色（系统字体栈，不依赖网络字体）

| 角色 | 字体类型 | 用途 |
|---|---|---|
| 正文 / 标题 | 系统无衬线栈：`-apple-system, system-ui, "Segoe UI", Roboto, "Helvetica Neue", Arial, sans-serif` | 段落、卡片说明、导航文字 |
| 等宽（monospace） | 系统等宽栈：`ui-monospace, "SF Mono", "Cascadia Code", Consolas, "Fira Code", monospace` | 代码片段、命令、表情名（如 `normal`、`think`）、数值与状态标签、小节 kicker、版权元信息 |

- 等宽字体是这类工程感页面的点缀，不是正文：少量、克制地用于"代码味"信息；正文不用 monospace（可读性差、行宽浪费）。
- 层级靠字重区分：Hero 标题最粗，H2 / 卡片标题次之，正文常规；不使用全大写 + 宽字距的"大喊式"标签排版。
- 字号节奏建议（桌面端，相对值即可）：Hero 标题最大；H2 约为标题的 55–65%；卡片标题 600–700 字重；正文常规；等宽元信息 11–12px。

### 4.2 配色（暗色 + 绿色眼睛主色）

- **背景层**：近黑、偏绿的暗色，如 `#0a0e0c` / `#0d1210`；不使用纯黑 `#000` 铺满整页，避免与绿色眼睛对比过硬。
- **主点缀色**：眼睛绿（仓库调色板 `#3dff7a` 一族）；只用于：标题局部强调、链接、激活状态、canvas 光晕、边框高亮、少量状态标记。绿色面积要小，大面积正文仍用中性灰。
- **文字层级**：正文浅灰白（如 `#e6ece9`）；次要说明 / 标注中灰（如 `#9aa8a2`）；禁用低对比暗灰小字。
- **中性灰承担大部分界面**：卡片边框、分隔线、次要文字都走灰阶；绿色是信号色，不是填充色。
- **对比检查**：暗色背景上正文与背景对比度保持可读；绿色文字用于短标签与链接，不用于长段落。

### 4.3 背景纹理与像素处理

- **网格背景**：低透明度细线网格（1px，白线 alpha 0.04–0.07，或绿色 alpha 更低），铺满 Hero 或整页底层；密度均匀，不抢内容。
- **径向光斑**：1–2 个柔和绿色径向渐变漂浮在 Hero 背景，作为玻璃面板的透过层与眼睛光晕来源；位置固定，不随动画大幅移动。
- **像素图渲染**：所有像素素材与 canvas 使用 `image-rendering: pixelated`，保持硬边像素，不做平滑插值。
- **留白**：板块之间纵向留白充足；正文行宽控制在约 60–75 字符；卡片内边距统一；页面左右栏宽在桌面端居中约束，不拉满超宽屏。

### 4.4 硬件 / 数据呈现

- 硬件 BOM、表情表、命令清单用表格或等宽标签排列；数字（像素尺寸、毫秒延迟、角度、表情数量）直接写出，不模糊化。
- 示意图 / GIF 下方配一句平实 caption，说明图里在对比什么。

---

## 5. 反 AI 味：文案清单与代码注释风格

### 5.1 必须避免的中文套话与句式

以下词 / 句式在全站文案（标题、卡片、说明、按钮、页脚）中不得出现：

- 空泛营销词：赋能、打造、沉浸式、全方位、一站式、极致、顺滑流畅体验、强大的功能矩阵、引领未来、顶尖、革命性、智能高效、极简美学、闭环生态。
- 堆形容词而不交代机制："强大的""丰富的""灵活的""优雅的"修饰后跟空名词。
- 排比凑三项、无实际信息；同义反复（同一段里换三个词指同一事物）。
- 假跨度表达："从 X 到 Y"，而 X、Y 不在同一度量上；"不仅是 X，更是 Y"式转折。
- 自问自答式修辞（"结果如何？——惊艳。"）；连续三段以上相同句首；结尾强行总结升华。
- 未经验证的数据：用户数、下载量、获奖、排名、"广受好评"；本项目只写 README 中有依据的事实。

### 5.2 必须避免的英文套话（代码注释、英文说明、按钮文案同样适用）

| AI 套话 | 应换成的平实说法 |
|---|---|
| leverage | use |
| utilize | use |
| delve (into) | explore / look at / examine |
| robust / seamless | 直接写具体哪里稳、哪里连续；说不出来就删掉 |
| cutting-edge / revolutionary / game-changing / innovative | 描述实际功能；没有新点就不写 |
| streamline / optimize | speed up / reduce / improve，带数字 |
| foster / cultivate | 直接写动作动词 |
| unlock the potential | 写出具体结果 |
| at its core | fundamentally（少用）或删除 |
| serves as / stands as / boasts / features（花哨的"是"） | is / has |
| additionally / furthermore / numerous / in the event that | also / many / if |

其他反 AI 特征：强行三段式罗列；同义词轮换；把工程术语当散文比喻（gating factor、flywheel、north star 之类出现在面向人的介绍里）。

### 5.3 自然技术文案应具备的特征

1. **具体**：写清对象、机制、数值。例：位置先乘像素再取整，运动解析到 1 像素而非 1 单元格；切换表情时把相位烘焙进过渡起点；动画按帧间真实时间 `dt` 推进，120Hz 屏幕速度一致。
2. **短句为主**：句子长短交错，5–20 词居多；一句讲一件事；能删的修饰词删掉。
3. **讲机制与数字**：用 README 的可核对事实——25 个表情、12 个视线方向、560×448 画布、眼先动头后跟 100–160ms、闲置呼吸 1.2° / 4s 周期等；数字出处以仓库 README 与 `docs/` 为准。
4. **第一手、直接的语气**：像在对另一个开发者讲这个项目怎么运作；不端着、不捧场；不使用感叹号堆砌情绪。
5. **有源可查**：性能表现、硬件参数、表情触发条件均对应仓库代码 / 文档；查不到的不写。
6. **结尾不做口号总结**：板块收在事实或下一步链接上（查看表情、阅读源码），不写"未来可期"式收尾。

### 5.4 代码注释风格建议（页面内联 JS 与后续仓库改动一致）

- 注释解释**为什么这么做**，不复述代码在做什么（代码自明的一行不加注释）。
- 平实英文，短句；不生成模板化文件头注释块（"Author / Created / Description"大段表头）。
- 不保留被注释掉的旧代码；不在每行代码末尾加解释性尾注。
- 与仓库现有注释风格保持一致；变量命名直接表意，不靠注释补救命名。
- 页面文案不出现 `Lorem ipsum`、"Sample text"等占位文本；无素材位置宁可留结构，不写假文案。

### 5.5 符号与图标约束

- 全站禁止 Emoji（含表情符号、颜文字）；状态、分类、图标用 CSS 图形、文字标签或 canvas 眼睛本身表达。
- 表情名、命令、参数一律用文本 / 等宽字体呈现；不使用图标字体 CDN 替代。

---

## 6. 落地自检清单（供构建完成后核对）

- [ ] 板块顺序与 1.1 节一致；Hero 为可交互眼睛 canvas，CTA 指向表情区与源码仓库。
- [ ] 毛玻璃参数落在第 2 节区间；正文面板底色足够高保证可读；无嵌套叠层玻璃；降级为纯色半透明时仍可读。
- [ ] 进入动效只过渡 `opacity` / `transform`；时长 250–450ms、ease-out；元素只触发一次；`prefers-reduced-motion` 下关闭位移。
- [ ] hover 位移 ≤ 4px、过渡 150–250ms；无缩放弹跳、无大面积阴影动画。
- [ ] 字体分无衬线正文与等宽元信息；绿色只作点缀；网格与光斑低透明度；像素素材 `pixelated`。
- [ ] 文案无第 5.1 / 5.2 节列词；每条卖点对应 README 事实；无占位文本；全站无 Emoji。
- [ ] 页脚含仓库链接与 MIT License 署名；未编造用户规模、奖项或外部背书。

---

## 来源

> 以下为本调研实际检索到的页面；未检索到可靠来源的判断未附链接，也不在正文中引用。

### 开源项目主页与板块结构

- Vite 官方主页：https://vite.dev/
- Bun 官方主页：https://bun.com/
- tokio · crates.io 包页（License / Install / 元数据陈列）：https://crates.io/crates/tokio/1.51.0
- tokio · docs.rs API 文档：https://docs.rs/tokio/1.54.1/tokio/
- shadcn Astra 开源落地页模板：https://www.shadcn.io/template/shreyas-29-astra
- freeCodeCamp — 开源 SaaS 落地页模板（板块骨架说明）：https://www.freecodecamp.org/news/how-to-build-landing-page-nextjs-shadcn/
- Shadcn Space — Landing page sections 架构：https://shadcnspace.com/blog/build-shadcn-landing-page
- Ruixen Folio — 数据类 OSS 模板（Bento 网格 / How-it-Works）：https://ruixen.com/docs/templates/folio
- ESP Component Registry · robot_face（嵌入式表情 OSS：Demo / 表情状态 / 依赖指标）：https://components.espressif.com/components/davemaks/robot_face/versions/0.2.3/readme?language=en
- Sesame Robot Project（ESP32 四足机器人：BOM / 固件仓库 / License）：https://www.doriantodd.com/sesame/
- Gloamind 仓库（本项目，文案与事实依据来源）：https://github.com/Luka916/gloamind

### 毛玻璃与 CSS 性能

- MDN — `backdrop-filter` 属性参考：https://developer.mozilla.org/en-US/docs/Web/CSS/Reference/Properties/backdrop-filter
- web.dev — OS 风格背景与 backdrop-filter（性能注意、动态背景下的文字对比）：https://web.developers.google.cn/articles/backdrop-filter?hl=ar
- CSS Filter Effects Module Level 2（backdrop root 与绘制开销说明）：https://drafts.csswg.org/filter-effects-2/

### 滚动动效与可访问性

- ObserverViewport — IntersectionObserver 进入动画配置（rootMargin / threshold / 只合成层过渡 / reduced-motion）：https://www.observerviewport.com/implementation-patterns-for-viewport-resize-tracking/scroll-triggered-reveal-animations/
- Spell UI — Scroll-triggered animations（时长、ease-out、避免过长）：https://spell.sh/blog/css-animation-on-scroll
- Effect.Labs — Reveal on Scroll（时长与缓动曲线实测说明）：https://effect-labs.com/en/effects/scroll/reveal-on-scroll.html
- LobeHub — Scroll animation 参数表（触发点 / 时长 / easing）：https://lobehub.com/skills/dylantarre-animation-principles-scroll-animations
- MDN — `prefers-reduced-motion`：https://developer.mozilla.org/en-US/docs/Web/CSS/@media/prefers-reduced-motion
- MDN — Using media queries for accessibility（减少动态与前庭敏感）：https://developer.mozilla.org/en-US/docs/Web/CSS/Guides/Media_queries/Using_for_accessibility

### 排版、配色与硬件暗色风格

- Material Design — Understanding typography（字族角色与层级）：https://m2.material.io/design/typography/understanding-typography.html
- shadcn Earthly DESIGN.md（暗色工程工具：字重层级、mono 代码栈、无大写喊叫标签）：https://www.shadcn.io/design/earthly
- SheCodes Line Out — 暗色硬件目录风格（纯黑表面、单一信号色、细线图标）：https://www.shecodes.io/design-gallery/line-out
- Ant Design — 暗黑模式规范（暗色下对比与信息层级一致性）：https://ant-design.antgroup.com/docs/spec/dark-cn

### 反 AI 文案与技术写作

- unslop SKILL（AI 词汇、花哨"是"、三段式、同义反复、假跨度等清单）：http://raw.githubusercontent.com/heyimcarlos/agent-skills/main/skills/misc/unslop/SKILL.md
- LobeHub — Writing for a technical audience（AI 短语替换表）：https://lobehub.com/skills/ed3dai-ed3d-plugins-writing-for-a-technical-audience
- Grammarly — Common Words and Phrases in AI-Generated Text：https://www.grammarly.com/blog/ai/common-ai-words/
- Unslop promptbox（副词、平实用词、工程比喻入散文等规则）：https://cskwork.github.io/promptbox/skills/unslop/
- Alex Reynolds — AI writing: avoid the slop（否定平行句、自问自答、句首重复、风险夸大）：https://alexreynolds.com/tools/guides/anti-slop
