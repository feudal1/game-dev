# game-dev · 游戏二次开发

自有游戏插件、桥接代码和部署经验集中在此；AI 大脑继续由独立的 `game-buddy` 仓库维护。

| 路径 | 用途 |
| --- | --- |
| `gta5-story/` | GTA5 传承版剧情模式 AI 同伴，ScriptHookV C++ ASI 插件 |
| `fivem/aiped/` | FiveM AI 同伴资源，含服务端 HTTP 中继 |
| `fivem/aiped-map/` | FiveM 本地自由服出生点、配发车/武器 |
| `coh2/` | 英雄连2 mod：wincondition 包 + 自定义 AI 人格/指挥层；`ai-commander/` 正本 |
| `docs/fivem-lessons.md` | FiveM 连接、出生、输入法、动作、部署经验 |
| `docs/scripthookv-lessons.md` | ScriptHookV 版本匹配、安装、单机移植、线程与验收经验 |
| `docs/architecture.md` | 共用协议、线程约束和验收方法 |

2026-11-04 将 fivem-ai-ped 工作区中的资源汇入本仓库，原仓库保留历史与回退。
以后这两套游戏人物控制代码以这里为正本，避免两边重复开发。
不提交原游戏、ScriptHookV 运行库/SDK、密钥、日志或本机许可证配置。

## 剧情模式快速开始

1. GTA5 传承版安装匹配的 ScriptHookV（本机 `1.0.3889.0`），仅故事模式。
2. `cd gta5-story`，`powershell -ExecutionPolicy Bypass -File setup-deps.ps1`。
3. 安装 VS2022 C++ Build Tools，执行 `build.cmd`。
4. `powershell -ExecutionPolicy Bypass -File install.ps1 -GameDir 'G:\SteamLibrary\steamapps\common\Grand Theft Auto V'`。
5. 启动 game-buddy，再从 Steam/Rockstar 启动 **GTA5 Legacy → 故事模式 → 读存档**。

进入正常游戏后自动生成人物；**Ctrl+Alt+G** 使用 game-buddy 的中文输入窗和截图对话。
**F10** 生成/归队跟随；**F11** 开关人物（关闭时删除插件自己生成的人物）。
对 AI 说“上车”时优先使用玩家当前车辆的空副驾驶，其次空后座，绝不选驾驶位。
同伴不画头顶字幕，回复和津风语音统一走 game-buddy；AI 回复自行决定下次唤醒时间。
AI 可读取玩家/同伴 XYZ 世界坐标、当前街道和区域，以及地图紫色导航点的坐标、目标区域和平面直线距离（非道路里程）。取消标点后 waypoint 为 null；地图标点高度未验证，不直接作为同伴步行落点。

过场动画、主角切换和玩家死亡期间删除同伴并暂停上报，恢复正常游戏后再生成。
同伴瞬移只允许两种：玩家在行驶的车里→recall 直接坐进空座（车满她自己开车追）；玩家徒步且相距≥60米→落在身边。车停着或<60米都不能瞬移，只能开车或步行过来；玩家在行驶车辆里把徒步同伴甩开>10m 时，游戏端自动瞬移进空座，满座则她找车追。drive{x,y,z} 或 drive{to:"player"} 让她开车去指定坐标或追玩家；人物缺失时在玩家身边重新生成。个别任务对额外 NPC 敏感，可按 F11 暂时关闭。
不修改原版存档、任务脚本、玩家钱/装备或出生点，也不把 FiveM 的配发车搬到故事模式。
不使用 GTA Online。

## 验证边界

构建验证：`build.cmd`；原生动作/异步 HTTP 自测：`python tests/run.py`；AI 协议自测：`E:\code\game-buddy\app\selftest.py`。
加载日志位于游戏目录 `asiloader.log`、`ScriptHookV.log`、`GameBuddyStory.log`。
编译/安装成功不等于完成游戏内验收；需确认生成人物、对话、乘客上车、过场/切主角恢复。
