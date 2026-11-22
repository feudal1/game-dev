# AI Commander — Company of Heroes 2 mod

你旁观，AI 替你打。配 game-buddy 陪玩解说战况。

## 组成

`build.ps1` 产出并部署两个 sga：

| sga | 部署位置 | 作用 |
|---|---|---|
| `AICommander.sga` | `Documents\My Games\Company of Heroes 2\mods\gamemode\` | 自定义对局 Win Condition 下拉里的「AI Commander」条目（VP+歼灭沿用原版逻辑） |
| `AICommanderTuning.sga` | `<游戏目录>\mods\tuning\` | 全局注入：覆盖 `scar/scarutil.scar`，所有会 import ScarUtil 的模式（含**战役/故事任务**、Theater of War、任意胜利条件）都会加载同一套 AI 大脑 |

## 行为

- **观察席**：开局对所有人类玩家执行 `Player_SetAllCommandAvailabilityInternal(ITEM_REMOVED)`，不能对单位下任何命令，纯旁观（镜头自由）。
- **observe_transfer**（非战役 + 有同队 AI）：人类全部单位/建筑移交给第一个盟军 AI 玩家，引擎 AI 连你的基地一起运营。
- **observe_auto**（战役，或没有盟军 AI）：脚本直接驾驶人类部队——战斗小队 `Cmd_AttackMoveThenCapture` 打最近的非我方战略点，工兵 `Cmd_MoveToThenCapture` 占点；点占完后转向敌军最大集结点。不组建突击队，不干扰战役剧本盟军。
- **Ping 指挥**：地图上发信号弹 → 突击队（≤6 支战斗小队，`AI_LockSquad` 锁住不被引擎抢回）attack-move 过去；observe_auto 模式下改为直接给己方全体战斗小队下令。
- **强化层**：每 15s 全图战略点按 VP=4/油料=3/弹药=2.5/普通=1 重新打分，对所有 AI（含敌方）设占点/守点权重；`ai/personality/default*.ai` 覆盖阶段式强化大脑。
- **战报**：`print("[AIC] {json}")` 输出 hello/state/point_gained/point_lost/order/match_end 事件。

## 陪玩对话（game-buddy）

复用 8809 协议。SCAR 无文件/网络 I/O，唯一出口是 print → `warnings.log`：

```
SCAR print → warnings.log → coh2/bridge/coh2_bridge.py tail
          → POST 127.0.0.1:8809 /aiped/state (context.source="coh2")
          → game-buddy LLM 解说 + 字幕 + TTS
```

- 需要 `-dev` 启动参数（或已部署的 warnings.ini）才会写 `warnings.log`。
- 桥：`python E:\code\game-dev\coh2\bridge\coh2_bridge.py`
- aiped 侧支持 `game_event` 事件类型（15s 限频触发解说）+ `source=coh2` 人设说明；**指令进不了游戏**（SCAR 没有输入通道），陪玩是纯解说人格，回应里的 commands 会被桥丢弃。

## 使用

1. `powershell -File build.ps1`（构建+部署两件+建 warnings.ini）。
2. Steam 启动选项加 `-dev`（否则 warnings.log 可能不写）。
3. 自定义对局：Win Condition 任选（AI Commander 或原版均可，tuning 包全局生效），对面放 AI 敌人。
4. 战役：直接进任务，mod 自动接管（observe_auto）。
5. **注意**：装了 tuning 包后对局里你不能操作单位——打人/联机前先删掉 `<游戏>\mods\tuning\AICommanderTuning.sga`。

## 已知不确定点（需游戏内验证）

- `GE_Ping` 回调参数布局官方无文档，按 scartype 防御式解析；不灵就 print 参数类型调。
- `mods\tuning` sga 是否稳定 shadow `scar/scarutil.scar`：若战役里 `[AIC] hello` 没进 warnings.log，说明没挂上，要另找注入路径。
- `Player_SetAllCommandAvailabilityInternal` 的 reason 参数是 LocString，传普通 string 若不生效换 `Loc()`。
- 移交全部实体给 AI 队友后，AI 能否使用接管来的建筑生产——引擎行为，待实测。
