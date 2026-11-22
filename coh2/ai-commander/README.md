# AI Commander（英雄连2 AI 控制 mod）

CoH2 **wincondition pack**：自定义胜利条件「AI Commander」= 原版 VP+歼灭规则 + **ping 指挥 AI 队友打仗** + 强化 AI 大脑。

## 玩法

自定义对局 → Win Condition 选 **AI Commander** → **己方放一个 AI 队友**（你 + AI 打电脑）。你照常玩或只指挥：

- **地图 ping（信号弹）** → AI 队友的「突击队」attack-move 打过去
- ping 落在战略点附近 → 该点 capture 权重 +10，盟友其余部队也朝那儿推
- 突击队：从盟友部队里抽 ≤6 支非工兵小队，`AI_LockSquad` 锁出引擎 AI 归脚本直管；工兵留给引擎继续建家

## 原理

CoH2 没有注入式 mod API，官方途径是 wincondition pack（`mods\gamemode\*.sga`）。包内 DATA TOCEntry 可以携带 `ai\personality\*.ai` 覆盖 AI 人格脚本、`scar\winconditions\*.scar` 跑自定义胜利条件。

本 mod 三层：

1. **AI 人格层**（`src/ai/personality/default.ai`、`default_skirmish.ai`）
   - 覆盖原版人格文件（包内生效，不碰原版文件），引擎遭遇战 AI 的大脑换成我们的。
   - 分阶段调 `aisettings_*`：前期 `max_num_capture_tasks=4` 快速铺点 + VP 权重 0.6；中期（4min）`max_num_attack_objectives=2` 双目标进攻；后期（10min）`attack_objectives=3` 并解除 capture ratio 上限全图抢点。
   - 可改的旋钮见 `_vanilla/data/ai/` 原版脚本和 `basic_personality_template.ai` 注释；`AI_EnableEconomyOverride` 可接 `attrib/ai_economy` 里的建造顺序覆盖。

2. **SCAR 指挥层**（`src/scar/winconditions/ai_commander.scar`）
   - `import("WinConditions/VictoryPointPlusAnnihilate.scar")` 直接复用原版胜利逻辑（VP 点数 250/500/1000 与原版一致）。
   - `Rule_AddGlobalEvent(..., GE_Ping)` 拦玩家 ping → `Cmd_AttackMove` 突击队；`scartype` 逐个解析参数（引擎没文档，按 ST_SCARPOS/ST_PLAYER 过滤）。
   - 每 15s 扫 `World_GetStrategyPoints`，按类型给每个 AI 玩家打分：VP=4、油料=3、弹药=2.5、普通=1；敌占/中立点 → `AI_SetCaptureImportanceBonus`（引导 AI 抢）；己方点 → `AI_SetMilitaryPointImportance`（引导防守）。敌我双方 AI 都吃。

## 构建 / 部署

```powershell
cd E:\code\game-dev\coh2\ai-commander
powershell -File build.ps1           # 打包 + 部署
powershell -File build.ps1 -NoDeploy # 只打包
```

用游戏根目录 `Archive.exe` 打包（`build\ai_commander.txt` 是 archive 定义文件），输出 `AICommander.sga` 并复制到 `Documents\My Games\Company of Heroes 2\mods\gamemode\`。

## 验收

1. 胜利条件下拉里出现 "AI Commander"。
2. 开局后 AI 照常出兵（人格层没有破坏 `InitializeSkirmishAI`）。
3. **自己队里放 AI 队友 → 地图 ping，突击队向 ping 点进攻**。
4. 前期 AI 占点更凶，中后期进攻波次更密；抢点明显偏油料/VP。
5. 看回放：AI 行为阶段切换时间点约 4min/10min。

## 参考

- 原版脚本已解到 `../_vanilla/`（Data.sga + AttribArchive.sga，不进 git）。
- SCAR API 全表：`<游戏>\Tools\WSciteAPI\BIA_ScarFunctions.api`（`Cmd_*` 指令、`AI_*` 控制、`World_*` 查询）。
- AI attrib：`attrib/ai_settings`、`ai_economy`（建造顺序覆盖）、`ai_personality`（人格→.ai 映射）、`ai_squad`（小队战术 plan）。
- 小队级战术可用 `squadai/*.squadai`（ACTION_/PHASE_ builder）进一步魔改，包内也能覆盖。
- Essence wiki：https://modding.companyofheroes.com
