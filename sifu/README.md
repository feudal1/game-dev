# sifu/ — Sifu AI 陪玩同伴（UE4SS Lua + 文件桥）

Sifu 是 UE 4.26.2 单机游戏、无反作弊。ScriptHookV 的对等物是 **UE4SS**（RE-UE4SS
v3.0.1）：dwmapi.dll 代理注入，Lua mod 直接跑 UObject 反射 + UFunction 调用。
8809 大脑契约与 gta5-story 完全一致（见 `../docs/architecture.md`），区别只在
游戏端怎么进进程：

```
Sifu (UE4SS Lua mod)                        外部进程                 game-buddy
Mods\GameBuddySifu\main.lua                 bridge/sifu_bridge.py    aiped.py :8809
  写 %TEMP%\GameBuddySifu\state.json   -->   读文件 -> POST /aiped/state
  读 %TEMP%\GameBuddySifu\commands.lua <--   写 'return {...}'  <- {commands:[...]}
```

为什么不是 C++ mod：zDEV 包只含运行时+Lua 文档，C++ mod 需要 clone 整个
RE-UE4SS 源码树并自行编译（ABI 必须对齐）。Lua mod 零编译、改完重启游戏即生效，
文件桥延迟（秒级）对 3 秒心跳无感。要内嵌 WinHTTP 直连 8809 时再上 C++，
协议层不变，只换掉桥。

## 安装

```powershell
powershell -File setup-deps.ps1                 # 下载 vendor\ue4ss（已钉 hash）
powershell -File install.ps1 -GameDir <Sifu根目录> -InstallUE4SS
python bridge\sifu_bridge.py                    # 游戏运行时保持挂着
```

mod 写到 `%TEMP%\GameBuddySifu\`（state.json / commands.lua），不进游戏目录。
卸载：删 Win64 目录里 dwmapi.dll 和 `Mods\GameBuddySifu`。

## 游戏内按键

- **F9**：把全场 Pawn/Character/Controller 的 `GetFullName()` 打进 UE4SS 日志——
  这就是挖类名的工具，挖到后回填 main.lua 顶部 TODO 常量。
- **F10**：生成同伴（未配置资产时先记 last_action 失败）；已生成 = recall 到身边。
- **F11**：删除同伴。

## 线程边界（与 ScriptHookV 同理）

- UObject 访问只能在 `ExecuteInGameThread` 回调或 UFunction hook 里；
  `LoopAsync` 线程只做文件 I/O 和纯 Lua table。
- 命令文件由异步泵读进 `pendingCommands`，下一拍游戏线程统一执行——
  等价于 GTA 版的「下一帧执行 responseCommands」。

## TODO 挖掘清单（进游戏按 F9 对照填）

| main.lua 常量 | 要找什么 |
|---|---|
| `PLAYER_CLASS` | 玩家 pawn 类名（候选：`IsPlayerControlled()` 为真的 Character） |
| `COMPANION_ASSET` | 一个敌人 AI 角色蓝图类资产路径（`/Game/...`）；LiveView 里看敌人 GetFullName |
| `AI_BEHAVIOR_TAG` | 阵营/仇恨翻转：AIController 上的 team 属性或函数，否则同伴会打玩家 |
| `HEALTH_PROP` | 真实血量属性/组件名（可能是 HealthComponent） |
| attack/anim | 敌人 AI 的攻击目标接口 + montage 播放接口 |

Sifu 专用坑（社区已知）：UE4SS `LoadMap` hook 时机可能错过 mod 自动加载，
按 **INS** 手动触发；早期帧 PlayerController 不存在，`findPlayer()` 会一直重试
属于正常。Sifu-Modding-Project 仓库的生成头文件可直接查类名：
github.com/sifu-modding/sifu-modding-project

## 指令集

`follow` / `goto{x,y,z}` / `stop` / `recall`（缺失时 spawn）/ `despawn` /
`attack`、`anim`（骨架未接线，按 TODO 挖到接口后补）。可用能力经
`context.sifu_help` 声明，AI 不得声称字段之外的能力（与 architecture.md 同约）。

## 验收

- 自验：`python tests\test_bridge.py`（桩 brain + 临时目录，不需要游戏）。
- 游戏内：UE4SS 日志见 `loaded; runtime dir:`；F9 有 pawn dump；
  state.json 每秒刷新且 `context.source=="sifu"`；8809 在线时说话有字幕+语音。
