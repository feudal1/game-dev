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
powershell -File install.ps1 -GameDir G:\Sifu   # Sifu 根目录，-InstallUE4SS 首次必加
python bridge\sifu_bridge.py                    # 游戏运行时保持挂着
```

mod 写到 `%TEMP%\GameBuddySifu\`（state.json / commands.lua），不进游戏目录。
卸载：删 Win64 目录里 dwmapi.dll 和 `Mods\GameBuddySifu`。

## 类名/枚举全在运行时发现，不用手挖

- **玩家**：`ForEachUObject` 里第一个 `IsPlayerControlled()` 的 pawn。
- **同伴**：复制一个在场敌人的 `GetClass()`，塞进自己 Spawn 出来的
  `/Script/Sifu.AISpawner`（`m_SpawningClass` + 友方 `m_eFaction`），
  `BPF_WantsSpawn()` 走游戏原生 AI 生成管线（带正确的控制器初始化）；
  `BPF_GetSpawnedAI()` 接到人物后调 `UAIFightingComponent:BPF_SwitchToFriendly`
  翻成友军——它自带战斗脑，会自己打敌人。没有在场 spawner 时退回
  deferred spawn + `SpawnDefaultController`。
- **血量**：`UStatsComponent:BPF_GetStat(ECharacterStat)`。枚举值用
  UEnum `GetNameByValue` 按名字（Health/Life）解；解不到时启动探针，
  哪个索引的值受伤下降就锁哪个——受伤自动标定，无需查表。
- **移动**：`Controller:MoveToActor/MoveToLocation` 每 ~1.5s 补发；
  战斗走位交给原 AI 脑，我们只控站位。`stop` 调 `StopMovement`。
- **攻击**：`BPF_ForceEnemy(最近敌对, Combat)` 指向最近的非玩家 FightingCharacter。

## 自定义规格（2026-11-11）

- **同伴无敌**：每拍 `BPF_SetStat(healthIdx, 100000)` 回满，打不死。
- **同伴零伤害**：生成后把名字含 Damage/Attack/Strength/Power 的
  ECharacterStat 全 `BPF_SetStat(0)`（枚举名表进 mod.log，可核对）。
- **挽昼皮**：`companion:BPF_SetMesh(LoadAsset("/Game/Characters/MainChar/W/Meshes/SK_W_MainChar_01"), true)`——
  就是 `pakchunk99-XXX-P.pak` 里那个网格（玩家同款 mod 皮）；pak 不在时
  LoadAsset 失败、同伴保持敌人外观，不报错。
- **玩家打枪**：**G** = hitscan。屏幕中央的点是 `DrawDebugSphere`
  画在 `LineTraceSingle` 准星落点上（无目标时挂在 15m 处）；
  命中敌人走 `GameplayStatics::ApplyDamage`（50），失败退
  `BPF_AddStat(healthIdx, -50)`。
- **枪模型**：Megascans `Historic Medieval Weapon Gun Generic`（H 盘库里
  唯一的枪，~78cm 长管枪）→ Blender glb→fbx → UE 4.26 项目导入
  `/Game/Characters/MainChar/W/Props/SM_Gun` → Cook → 随挽昼 pak 一起进
  `~mods`（pakchunk99-XXX-P.pak，现在含全部 mod 资产）。游戏端
  `ensureGunProp()` 生成 StaticMeshActor 挂玩家右手 socket
  （weapon_r/hand_r/… 逐个试，命中记 mod.log），纯装饰，伤害来自 hitscan。
  复现脚本：`assets/import_gun.py`（需 UE 编辑器开 8070）。

## 排错

`%TEMP%\GameBuddySifu\mod.log` 记录每一步（player/enemy template/spawner/
SwitchToFriendly/SetMesh/trace returns/zeroed stats），「没出来」先看它再
看 UE4SS 控制台。state.json 的 `context.debug` 也带发现状态。

踩过的坑：**`LoopAsync` 回调返回 true = 停止循环**（不是"继续"）。
两个泵必须 `return false`，否则 mod 加载后跑一拍即死——症状就是
「loaded 有、之后全没」：没人、没枪、没状态文件。

开火键：**G** / **鼠标侧键 XButton1** / **手柄 RT**（按住连发，600ms 间隔）。
RT 走 `PlayerController:IsInputKeyDown`/`GetInputAnalogKeyState` 轮询
（RegisterKeyBind 绑不了手柄）；生效的调用形态记 mod.log
（`gamepad poll method N` + `RT press detected`）。

## 游戏内按键

- 同伴**自动出现**：玩家 pawn 就绪 ~5 秒后自动召唤；被打死后 ~8 秒自动重生。
- **F10**：立即召唤/瞬移到身边（顺手把 `enabled` 打开）。
- **F11**：总开关——关 = 删除同伴并停止自动重生，开 = 恢复自动出现。
- **F9**：调试 dump（敌人/spawner 全名 → UE4SS 日志），正常游玩不需要。
- `despawn`/`dismiss` 指令同样关闭自动出现；`spawn`/`recall` 重新打开。

## 线程边界（与 ScriptHookV 同理）

- UObject 访问只能在 `ExecuteInGameThread` 回调或 UFunction hook 里；
  `LoopAsync` 线程只做文件 I/O 和纯 Lua table。
- 命令文件由异步泵读进 `pendingCommands`，下一拍游戏线程统一执行——
  等价于 GTA 版的「下一帧执行 responseCommands」。

## 指令集

`follow` / `goto{x,y,z}` / `stop` / `recall|teleport`（缺失时 spawn）/
`despawn` / `attack{max_dist?}` / `heal{amount?}`；`anim` 留了桩
（需要 montage/sequence 资产名）。可用能力经 `context.sifu_help` 声明，
AI 不得声称字段之外的能力（与 architecture.md 同约）。

## 验收

- 自验：`python tests\test_bridge.py`（桩 brain + 临时目录，不需要游戏）。
- 游戏内：UE4SS 日志见 `loaded; runtime dir:` 与 `player pawn:` /
  `enemy template:`/`healthIdx=` 发现行；F10 后出 `AISpawner queued` →
  `companion picked from spawner` + `BPF_SwitchToFriendly ok=true`；
  state.json 每秒刷新且 `context.source=="sifu"`；8809 在线时说话有字幕+语音。
- Sifu 已知坑：UE4SS `LoadMap` hook 时机可能错过 mod 自动加载，按 **INS**
  手动触发；菜单/过场早期帧 PlayerController 不存在，`findPlayer()`
  一直重试属正常。

## 参考

- 类与函数名来自 github.com/sifu-modding/sifu-modding-project 的 UE4SS
  生成头文件（`AAISpawner`/`UAIFightingComponent`/`UStatsComponent`）。
- Sifu modding wiki：sifu-modding.gitbook.io（AES key / UE 4.26.2）。
