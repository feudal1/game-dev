# 共用人物桥接协议与验收

游戏端每约 3 秒 POST `http://127.0.0.1:8809/aiped/state`：

```json
{"you":{"health":100,"pos":{"x":0,"y":0,"z":0}},"ped":{"health":100,"mode":"follow"},"context":{"source":"gta5-story"},"events":[]}
```

响应 `{"say":"...","commands":[{"action":"follow"}]}`。
支持 follow、goto{x,y,z}、wander、stop、enter_vehicle、exit_vehicle、anim{dict,name,duration}。
FiveM 另支持 give_weapon（白名单枪械并立即手持，重复下发=补弹，车内可用）、shoot（持续射击模式，只打玩家/同伴交战敌对 ped，车内外都行）、shoot_ped（持续模式打 60m 内行人，玩家瞄准目标优先，不打玩家/动物/尸体，可能触发通缉）。开火中弹药耗尽自动补充；shoot 系列锁定最多 4 个目标一个个击杀，3 秒重扫补队列，可带 weapon 参数一步拿枪开枪。
故事模式另支持 recall（叫同伴来找玩家；瞬移只允许两种：玩家在行驶的车里→坐进空座，车满则她自己找车开过来追；玩家徒步且相距≥60米→落在身边。车停着或<60米不瞬移——停车≥60米她自己开车来、<60米走过来；已同车不动作）、drive{x,y,z} 或 drive{to:"player"}（她找自己 45 米内空驾驶位的普通车开车，to=player 实时跟随玩家位置，接近 15 米后下车转跟随）、shoot、shoot_ped、give_weapon、heal、climb。玩家在行驶车辆里把徒步同伴甩开 >10m 时，游戏端自动瞬移进空座，满座且 >30m 时改为自动开车追赶（仅 follow 模式，20 秒去抖）。shoot 系列为持续模式：锁定多个目标轮流击杀，车内用 TASK_VEHICLE_SHOOT_AT_PED 扫射，stop/follow/goto 等移动指令退出。
context.last_action 回报最近一批动作的数组 [{action,ok,detail}]（spawn 没座位、武器不在白名单、无目标等失败原因），供 AI 如实回复。
状态含 ped.weapon/ped.shooting/ped.kills（同伴击杀计数）、you.vehicle/ped.vehicle{name,plate,seat} 与 context.same_vehicle（是否同车）。
生成/重生同伴一律落在玩家身边地面，不自动上车（占剧情车辆座位可能卡死任务）；上车只走 enter_vehicle 指令。同伴瞬移严格受限：仅玩家行驶中的车辆空座、或玩家徒步≥60米两种情况。
各端武器/射击等扩展能力以 context 里对应 *_help 字段为准，字段缺失时 AI 不得声称可用。
事件包含 user_text{text}、damage{who,amount}、ped_down、board_vehicle{who,vehicle}（玩家上车/换车，游戏端 30 秒去抖）、exit_vehicle{who,vehicle}（下车，30 秒去抖）、too_close{who,meters}（玩家贴脸 <2m，15 秒去抖）、vehicle_close{who,meters,speed_kmh}（玩家车辆 <6m 且 >10km/h，15 秒去抖）。传感器以约 10Hz 轮询、只在同伴徒步时生效；玩家车辆 <3.5m 且 >15km/h 时游戏端自动 TASK_SMART_FLEE_PED 闪避 3 秒窗口（期间暂停 follow/shoot/drive 任务），事件仍正常上报给 AI。手动输入由 game-buddy 汇入下一次心跳。
截图、模型调用、字幕、日语 TTS、动态唤醒调度均由 game-buddy 处理。

## ScriptHookV 线程边界

游戏 native 调用只能在 ScriptMain fiber 上执行，HTTP 只传 JSON，不从后台线程读写实体。
HTTP 单请求串行，超时 120 秒；主线程持续更新快照，收到指令后在下一帧执行。
删除同伴、过场或切主角时递增 epoch，丢弃旧请求的动作，避免迟到命令作用到新人物。
仅删除本插件创建的人物，绝不清世界 NPC、改主角模型或修改任务存档。
插件记录日志而不在头顶显示中文，输入法继续使用桌面原生输入窗。

## 游戏内检查表

1. 从 Steam/Rockstar 启动 Legacy，故事模式读取存档；日志确认 ASI 和 ScriptHookV 加载。
2. 正常游戏数秒后出现女同伴；F11 删除/关闭，再按 F10 生成跟随。
3. Ctrl+Alt+G 输入中文：有新截图、桌面字幕、日语语音；任务栏更新下一次唤醒。
4. 玩家坐驾驶位说“上车”：AI 进入副驾驶，满座不抢座；“下车”后继续跟随。
5. “停下”“跟我走”“附近逛逛”分别对应动作；坏 JSON/未知动作不崩游戏。
6. 进入过场、切主角、死亡复活后不遗留重复人物，旧请求的动作不影响新人物。
7. 断开 8809 时游戏不冻结，服务恢复后重新通信。

目前构建和安装可自动核验；剧情任务兼容性仍需实际游玩检查，任务异常时 F11 暂停人物。
