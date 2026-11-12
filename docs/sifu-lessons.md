# Sifu AI 同伴：原生 DLL 移植与战斗管线经验

仓库：<https://gitee.com/feudal_1/game-dev>（代码正本 [`sifu/`](https://gitee.com/feudal_1/game-dev/tree/master/sifu)，原生层 [`sifu/native/src/`](https://gitee.com/feudal_1/game-dev/tree/master/sifu/native/src)）
参考实现：SifuCoop（本机 `E:\code\refs\sifu\SifuCoop-main`，其 `docs/` 里的 HANDOFF / BUGS 文档是最值钱的先验知识，动手前先读）。

记录日期：2026-11-12。架构一句话：UE4.26 游戏进程里 `dsound.dll` 代理 DLL 跑 MinHook 钩子 + 文件桥 ↔ `bridge/sifu_bridge.py` ↔ game-buddy 8809 大脑（`context.source=sifu`）。所有 UObject 访问必须在游戏线程（`ExecuteInGameThread`）。

## 1. delayed-action 结构：身份字段 ≠ 招式内容

- 出招 payload 是 192 字节结构：连招树指针 `+0x48`、招式 index `+0x50`、深度 `+0x40`——这三个只是**索引**，真正的动画数据（蒙太奇等指针）藏在 blob 其他字段里。
- 只改三元组 → 出招动画沿用订单自带的载荷（"打出来还是同一招/怪招"）。要原样复刻某一招必须整段 192B 照搬**那一招自己的** blob（commit `ab8972b`）。
- blob 含活 UObject 指针，**不能跨进程持久化**——存档只能存身份三元组，本局招池只能装玩家本局实际打过的招。
- 深层连招段（depth≥2）单独 prepare 会被拒（依赖链上前序状态），冷起不来 → 拒 2 次拉黑，选择器收敛到可独立起招的招（commit `e5f9682`）。

## 2. 招式多样性：三条路，两条半是死路

- **注入路径**（`PrepareToLaunchAttack` 钩子外直接喂 blob）：走不到连招选择器 `GeNextAttackID`——SifuCoop HANDOFF 原话 "fires zero times on that path"，招式在更下层已选定。注入池上限 = 本局 blob 数。
- **导演订单变异**：在 prepare 钩里改同伴订单的动作。两种改法天壤之别——
  - 整段 blob 覆盖（`f5fb924`）：所有订单压成唯一能冷启动的那一份 blob → "只会一招"。
  - 只改身份三元组（17:29 版本，`7f18fe5`）：订单保留原生动画 → 导演按 AI 节奏发原生招（偶尔怪招），+ 注入路径放玩家 blob = 用户认可的"多招"形态。**保底形态就是这个**。
- **换根**：把同伴攻击组件 `DefaultCombo` 成员写成玩家的 `MainChar_ComboTree`（`5546cb1`）——订单若原生带玩家树直接放行，白捡真玩家招；实测到达的订单仍多带敌方树，收益有限但无副作用，保留。
- **活脑**（`08e9299`）：让 UBrainComponent 活着走自然行为树是唯一能让选择器真跑的路线（SifuCoop 同结论），实测比导演派单更差，已回滚。

## 3. 命中判定：三层指针，每层各管一件事

- `BPF_GetEnemy`（AI 组件）只是**仇恨指针**——翻它同伴不会被判定；怪脑每 ~0.6s 重评估翻回玩家，要每帧/每 200ms 盯着重翻（`EngageTargetFor`）。
- 真正的攻击 victim 在**敌人攻击组件 `+0x6B4` 的 TWeakObjectPtr**（`UAttackComponent::SetTarget` + `BPF_UpdateLockMoveTarget`）——钉住后怪的攻击判定**真的到同伴身上**了，日志出现 `order: companion VICTIM type=5`。
- 但判定结果恒为 `Avoided`（闪过）非 `Hitted`：订单 payload 里**既没玩家裸指针也没 internal index**（512B 探针全空）——victim 不在订单结构里，最后一环空间命中检测不认同伴。SifuCoop 联机木偶同一问题没解（他们靠主机权威造假）。**用户已接受搁置**。
- 视觉补救：收到 `Avoided` 订单时 `BPF_LaunchImpact(float,bool,float)` 补受击表现（三个标量参数，安全）。
- targetable 组件注册（`b82f225`）是上面一切的前置，别删。

## 4. 两次崩溃的确切死因（别再犯）

- **`OrderAttack::NotifyAttackHit` 写 `0x17c`（两次！）**：把订单前 512B 整块复制喂回原函数/改写内部 victim 指针——真实订单结构没这么大，拷贝把无关内存喂进 delegate 字段，命中结算写空对象。**禁止**订单 payload 整体拷贝和 victim 指针改写（`e5f9682` 引入、`f5651d6` 回滚）。
- **`FSkeletalMeshSceneProxy::CreateBaseMeshBatch` 渲染崩**：克隆体带玩家覆盖材质/阴影 → `a001263` 修：mesh recreate 前清 overrides + 关阴影/反射。

## 5. 卡顿 = ProcessEvent 爆发，不是 tick 时长

`perf:` 遥测 avg=0ms 但每 2s 一个 16ms 尖峰——`GetComponentByClass`/`K2_GetActorLocation`/`BPF_GetEnemy` 全是 ProcessEvent（每个 ~0.2ms），几十上百个挤一帧就是掉帧（`b94014e`）：

- 全 actor 标记扫描（~86 个 `GetComponentByClass`）→ 分片每次 ~10 个，**staging 名单扫完原子换**（半名单会让同伴漏怪数秒）。
- 每 400ms 全怪 `GetActorLocation` → 位置缓存 + 游标轮刷 ~12/次，director 注册共用同一份。
- 每 tick 仇恨检查 → 节流 200ms（怪脑自己 0.6s 才翻，足够）。

## 6. 战斗边界：10m 半径 + 0.5m 楼层差

- 3D 距离会把上下层的怪注册进战斗 → 跨房吸怪、本房 encounter 不结算、门锁死（`46473fd`）。XY 圆 + Z 差门槛（`kDirectorRadius=1000`、`kDirectorDZ=50`）。
- 出过范围的旧注册要主动 `remove` 还给导演，否则原房间门永远锁着。
- `registered` 记表，30s 自愈清一次（游戏侧注册会掉）。

## 7. 其他散落经验

- 跟随别绕玩家 yaw 轨道转：锚定同伴自身相对玩家的方位角（"贴身不是这样贴的"）。
- 8809 大脑闲时会发 `follow`——别把 Fight 模式降级回去（`8748ad3`）。
- 克隆体无敌 = 每 0.5s 回血 + `SetInvincibility`，不是免疫伤害标记——保住"可被打"的视觉管线。
- 部署被占用的 `dsound.dll`：rename 旧文件成 `.bak` 再拷新的（锁文件的进程挡不住 rename）。
- 编译：`native/build.ps1 -ToolchainBin "E:\code\refs\toolchain\ucrt64\bin"`；日志 `C:\Users\Administrator\AppData\Local\Sifu\Saved\Logs\SifuCoop.log`。
- 遥测计数器别用"前 10 条"全局上限混多个事件——旧会话用光后新事件全静默，按事件打日志。

## 8. 当前形态与未解项（`7f18fe5`）

保底基线：导演节奏 + 订单身份补丁（多招含怪招）+ 注入路径玩家 blob + victim 钉住 + targetable 注册 + 10m/0.5m 泡 + 分片扫描。

未解（用户已知悉接受）：

- 敌方挥拳对同伴最终判定恒 `Avoided`——空间命中检测不认克隆体，payload 里无 victim 可改，SifuCoop 同样未解。
- 玩家招依赖本局 blob 捕获——招式想多就自己多换着出招打一轮。
- 远程推送被本机代理挡着（`gitee.com:443` 不通），commit 全在本地积压。
