# 毒液共生体 · Venom Symbiote（ESP-Mosaico 移植版）

![License](https://img.shields.io/badge/license-MIT-green)
![Platform](https://img.shields.io/badge/platform-ESP32--S31-blue)
![Framework](https://img.shields.io/badge/ESP--IDF-6.2-orange)
![Hardware](https://img.shields.io/badge/tested%20on-hardware-brightgreen)
![AI](https://img.shields.io/badge/generated%20by-AI-purple)

> **本项目是一个移植作品。**
>
> 原作：[`nongxl/venom_esp32`](https://github.com/nongxl/venom_esp32)（MIT License）
> —— 一个跑在 M5StickS3 上、用 metaball 标量场实时渲染的"毒液共生体"电子宠物。
>
> 引擎逻辑、美术表现、行为设计与文案风格**全部来自原作者**。本移植只替换运行平台与硬件适配层。
>
> **本项目由 AI 编程助手（DeepSeek Harness / deepseek 智能体）生成**，人类作者负责需求、硬件实测与发布决定。
> **本项目已在真实硬件上验证**：ESP-Mosaico（ESP32-S31 + 480×480 CO5300 AMOLED）实机跑通渲染、
> IMU 姿态与倒挂、触摸戳反应、三种捕食、大模型心声、网页控制台。
> 本移植的源码在 <https://github.com/HighmoLee/venom-symbiote-esp-mosaico>。
>
> 喜欢它请先给原项目点 Star：<https://github.com/nongxl/venom_esp32>

---

## 1.1.0 更新（2026-12-24）

同步上游 `nongxl/venom_esp32` `126445d` 的全部改动，并补全网页调试台：

- **端侧小模型大脑 `VenomStudentNet`**：40 维输入 → 本地推理（<1 ms）→ 7 种情绪 / 8 种欲望 /
  11 种行为 / 7 维运动参数；断网也能自己拿主意、自言自语。
- **玻璃可以被撞碎**：撞击 → 裂纹 → 花屏 → 破洞 → 触手穿屏（`ImpactPhysics` / `CrackSystem` /
  `DisplayGlitch` / `GlassBreach` / `TendrilBreakthrough` / `BreachBehavior` 六个新模块）。
- **NVS 养成记忆**：每 90 秒保存体力、依恋、信任等状态，断电重启后恢复。
- **大模型改为「母星低频共鸣」**：醒 30 分钟 / 睡 45 分钟一次，只回 `notes` 等 4 个字段。
- **网页调试台**：13 种「吐符号」全部可用；新增「大脑 / 屏幕」状态；新增
  「撞击玻璃 / 裂纹测试 / 修复玻璃」按钮；RPC 新增 `student` / `screen` / `impact` / `crack` / `repair`。
- **观感对齐原版**：默认宝蓝底（可切换），眼睛按身体同比例放大（半径 18.65 / 瞳孔 8.1）。

---

## 目录

- [这是什么](#这是什么)
- [与原作的关系](#与原作的关系)
- [硬件要求](#硬件要求)
- [安装](#安装)
- [使用](#使用)
- [从源码构建](#从源码构建)
- [已知限制](#已知限制)
- [免责声明](#免责声明)
- [许可与致谢](#许可与致谢)

## 这是什么

一团养在 480×480 圆角 AMOLED 玻璃后面的外星共生体：

- **流体身体**：metaball 标量场实时计算，会呼吸、拉伸、被甩飞后拍扁在屏幕边缘；
- **触手**：骨架系统驱动的会伸缩、会抓墙、会甩出去的触手；
- **眼睛**：会跟着注视目标转，戳屏幕会看向你的手指；
- **生态**：爬虫、飞虫（原版）＋ **萤火虫、跳蛛（本移植新增）**，用长舌 / 触手 / 粘液球三种方式捕食；
- **感知**：IMU 检测甩动与敲击、麦克风做 5 频段分析、震动马达反馈；
- **端侧小模型大脑**：40 维特征 → 本地小模型推理（<1 ms）→ 情绪 / 欲望 / 行为 / 连续运动参数，
  断网也能自己拿主意、自言自语；
- **会碎的玻璃**：撞击 → 裂纹 → 花屏 → 破洞 → 触手穿屏（1.1.0 新增）；
- **养成记忆**：每 90 秒写入 NVS，断电重启还记得你；
- **意识**：接入大模型后，会以「母星低频共鸣」的方式写出中文"心声"，显示在屏幕上。

| 心声 HUD（大模型实时生成） | 网页控制台（同一 Wi-Fi 打开） |
|---|---|
| <img src="assets/screens/hud-echo.png" width="300"> | <img src="assets/screens/web-console.png" width="300"> |

| 荡摆 SWING | 吐爱心符号 |
|---|---|
| <img src="assets/screens/swing.png" width="300"> | <img src="assets/screens/heart.png" width="300"> |

## 与原作的关系

| | 原作 | 本移植 |
|---|---|---|
| 硬件 | M5Stack M5StickS3（240×135） | ESP-Mosaico（ESP32-S31 + 480×480 CO5300 AMOLED + 32MB PSRAM） |
| 框架 | Arduino + M5Unified + M5GFX | ESP-IDF 6.2（无 Arduino 运行时） |
| 画布 | M5GFX | 自研 PSRAM 画布 + 12×12 中文点阵字库 |
| 输入 | 按键 A/B | 单 AI 键 + 触摸屏（位置感知的"戳"） |
| 小虫 | 爬虫、飞虫（2 种） | **新增萤火虫、跳蛛**，共 4 种（权重 40/30/15/15） |
| 配网 | 设备内置配网门户 | 工作区 Vibe Mode 共享信息 |
| 控制台 | 串口 CLI | Iris RPC + 手机网页 |

引擎的 16 个系统模块（骨架、标量场、生理、关系、符号、神经核、AI、表情、节奏、
触手、虫子、捕食者、眼睛、Voronoi、渲染、LLM）按原作逐行移植，算法未改动。
1.1.0 起同步上游 `126445d`，另新增 7 个模块：`VenomStudentNet` 与 6 个屏幕撞击/裂纹/穿屏模块。

## 硬件要求

- ESP-Mosaico 开发板（ESP32-S31，16 MB Flash + 32 MB Octal PSRAM）
- 480×480 CO5300 QSPI AMOLED，CST9217 触摸，BMI270 IMU
- 震动马达、麦克风

## 安装

**普通用户**：设备开机进 **Vibe Mode** → **Download Ideas** → 输入本应用的应用编号 →
确认名称/图标/兼容版本 → 下载到设备 → 设为开机应用。（应用编号在本页面或设备上显示。）

**开发者**（要改代码或自行构建）：见源码仓库的 `docs/开发者.md`。

## 使用

**按键与触摸**

| 操作 | 作用 |
|---|---|
| 单击 AI 键 | 切换 HUD（关 / 神经 / 生化） |
| 双击 AI 键 | 切换亮度 |
| 长按 1.2–2.5 秒 | 锁屏 / 解锁 |
| 触摸单击 / 双击 / 三连击 | 戳它：看向手指 / 吐爱心 / 激惹 |
| 敲击机身 | 同上的单击、双击、三连击手势（IMU） |
| 晃动设备 | 甩飞 / 晕眩 / 受惊 |
| 对麦克风出声 | 巨响会被吓到，音乐会让它点头 |

**网页控制台**

手机与设备连同一个 Wi-Fi，浏览器打开 `http://<设备IP>/`：
只读状态（状态/帧率/锁屏/亮度/IP/模型/当前心声/大脑/屏幕）+ 35 个动作/调试按钮（含 13 种吐符号、
撞击玻璃 / 裂纹测试 / 修复玻璃）。
网页不写密钥、不传输画面。

**设备地址去哪儿看**（三种方式，任选一种）

1. **屏幕上看**：单击 AI 键切到第一个 HUD（神经面板），面板最后一行就是地址：
   `WEB http://<设备IP>/`
2. **命令行看**（设备用 USB 接着电脑时）：

   ```bash
   python mosaico.py iris rpc 8208 1 --payload "status" --project projects/pet
   # → ... wifi=on ip=<设备IP> llm=on model=deepseek-chat
   ```

3. **路由器上看**：路由器后台的"已连接设备 / 客户端列表"里，设备名通常以 `mosaico-` 开头，
   旁边的 IP 就是。

> 打不开页面时先确认手机和设备在同一网段。有些路由器的「AP 隔离」或访客网络会让同一 Wi-Fi
> 下的设备也互相访问不到，关掉隔离即可。

**接入大模型（可选）**

密钥不写进固件，而是放在设备 **Vibe Mode 的「共享信息」** 里，由应用启动时读取。
不配置也能玩：端侧小模型照常工作，另有本地的 12 句心声。

1. **进入 Vibe Mode**：拔掉电源 → 按住 **AI 键不放** → 上电 → 等屏幕上出现 Vibe Mode
   界面后再松开。
2. 在设备屏幕的菜单里进入 **Settings → Shared information**（设置 → 共享信息）。
3. 按屏幕提示新建记录，填入下面三项（键名 + 值，值当普通文本填即可）：

   | 键名 | 值示例 | 是否必填 |
   |---|---|---|
   | `llm_api_key` | `sk-xxxxxxxxxxxxxxxx` | **必填** |
   | `llm_url` | `https://api.deepseek.com/chat/completions` | 可选，默认 DeepSeek |
   | `llm_model` | `deepseek-chat` | 可选 |

   键名只能用小写字母、数字和下划线，长度 1–15；单个值最长 256 字节。
4. **保存后正常重启**：拔电再上电（这次不要按 AI 键），设备就会带着新配置启动并联网。
5. **验证**：单击 AI 键切到第一个 HUD，最后一行出现 `WEB http://<设备IP>/`；打开网页控制台，
   状态条显示 `LLM ON`；点「问模型一次」，几秒后「心声」会变成模型写的内容。

> 密钥只保存在设备本地的共享信息里，不写入固件、日志或网页。换密钥重复第 2–4 步即可；
> 恢复出厂设置会清空共享信息，需要重新填写。

> 行为注入、虫子状态、模型探测等调试命令，见源码仓库的 `docs/开发者.md`。

> **两条容易被误认为 bug 的设计行为**：锁屏后第一次触摸只负责唤醒（不上报戳反应）；
> 倒挂（`BAT_HANG`）需要它自己想休息且靠近顶边才进入，不是"头朝下就自动挂"——与原作一致。

## 从源码构建

本仓库是 **ESP-Mosaico 工作区里的一个应用**，不能单独 `idf.py build`——它依赖工作区的
`mosaico.py`、`submodule/esp-mosaico-utils`（含 ESP-Iris 与公开 ABI）和 ESP-Mosaico BSP。

```bash
git clone https://github.com/HighmoLee/venom-symbiote-esp-mosaico.git esp-mosaico-vibe/projects/pet   # 放进工作区的 projects/ 下
cd esp-mosaico-vibe
python mosaico.py iris system-update --project projects/pet
```

- 目标板：ESP-Mosaico（ESP32-S31，IDF target `esp32s31`），ESP-IDF 6.2。
- 只改代码时用 `python mosaico.py iris app-update --project projects/pet` 更快。
- 分区布局固定，请勿用 `idf.py flash` / `esptool` 直接写。
- 调试命令（行为注入、虫子状态、模型探测）与打包发布说明：见 [`docs/开发者.md`](docs/开发者.md)。

## 已知限制

- 中文点阵覆盖 GB2312 一级（3758 字），生僻字显示为空白；
- CRAWL 是渲染最重的状态（17–19 fps），受显示带宽限制。

## 免责声明

- 本项目是**个人自用项目**，仅供个人学习与娱乐使用，作者不提供商业用途的支持或保证。
- 软件按「现状」提供。作者不对使用过程中可能出现的设备损坏、数据丢失、系统不稳定或其他任何后果承担责任。
- 接入大模型产生的 API 费用，以及使用第三方服务需遵守的服务条款与当地法规，均由使用者自行承担。
- 本项目与原作者 [nongxl](https://github.com/nongxl/venom_esp32)、M5Stack、Espressif 均无隶属或背书关系；
  相关名称、商标与作品版权归各自所有者。
- 本项目以 **MIT 许可**发布，该许可**依然完整有效**：以上免责声明是使用提醒，不构成对许可条款的额外限制。

## 许可与致谢

- 原作：[`nongxl/venom_esp32`](https://github.com/nongxl/venom_esp32)，MIT License
- 本移植同样以 **MIT License** 发布，保留原作者版权声明
- 感谢 M5Stack、Espressif（ESP-IDF / ESP-Mosaico BSP / ESP-Iris）
