Config = {}

-- 大脑地址：game-buddy 的 AI 陪玩人物口（app/aiped.py，聊天/字幕/朗读全在 game-buddy）
Config.BrainUrl = 'http://127.0.0.1:8809/aiped/state'

-- 默认 ped 模型（可用 /aiped model xxx 临时换）
Config.PedModel = 'a_f_y_hipster_02'

Config.HeartbeatMs = 3000     -- 常规状态上报间隔（自主说话节奏由 game-buddy 控制）
Config.TriggerWaitMs = 200    -- 有事件（你说话/受伤）时的快速上报间隔
Config.AutoSpawn = true       -- 进游戏自动在身边生成（剧情模式/进服都生效）
Config.AutoSpawnDelayMs = 5000 -- 加载完成后再等这么久生成
Config.ShowHeadText = false   -- 字幕统一由 game-buddy 显示，不在人物头顶重复显示
Config.SayDuration = 8000     -- 头顶文字显示时长
Config.SayHeight = 1.05       -- 头顶文字高度偏移
Config.SpawnDistance = 1.5    -- 生成点离玩家距离
Config.TeleportIfFar = true   -- 跟丢超过 60 米直接传送归队
Config.PedInvincible = true   -- AI 人物不死不掉血

-- 事件阈值
Config.DamageMinAmount = 3    -- 少于这个扣血量不当作事件上报
