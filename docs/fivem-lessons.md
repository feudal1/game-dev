# FiveM / GTA5 传承版实机经验（2026-11-04）

## FiveM 自由服不是原版剧情

`connect 127.0.0.1:30120` 进入的是本地多人服务器，原版主线任务不会随服务器资源加载。
要保留剧情存档和任务，应从 GTA5 Legacy 单机进入故事模式，用 ScriptHookV 插件接管自有同伴。
FiveM Lua 与单机 ScriptHookV 的 API、加载方式不同，不能直接把资源复制进游戏目录。
旧 README 中“复制到 FiveM.app/plugins 就能在任意服务器运行 Lua 资源”的说法不可靠：
这次实测采用的是服务端 `ensure aiped` 向客户端下发资源。

## Awaiting scripts：连接成功不等于出生成功

实测客户端已经收到 connectOK，并创建了脚本环境，但仍卡加载画面。
`basic-gamemode` 等待 `onClientMapStart` 才启用 spawnmanager 的自动出生。
仅启动 mapmanager、spawnmanager、basic-gamemode 还不够，需要包含有效出生点的 map 资源。

```cfg
endpoint_add_tcp "127.0.0.1:30120"
endpoint_add_udp "127.0.0.1:30120"
# 许可证只放本机配置，不提交
ensure mapmanager
ensure spawnmanager
ensure basic-gamemode
ensure aiped-map
ensure aiped
```

确认 FXServer 的工作目录和 `+exec` 指向实际 server.cfg，避免改错第二份配置。
用 `http://127.0.0.1:30120/info.json` 检查运行资源；日志要同时看服务端与
`%LOCALAPPDATA%\FiveM\FiveM.app\logs\CitizenFX_log_*.log`。
`info.json` 可能含许可证相关信息，不要整份公开贴出。

## 许可证网络错误

`OpenSSL SSL_read ... errno 10054 / CURL 56` 是验证连接被重置，不能直接认定 key 无效。
本次重启重试后出现 `Server license key authentication succeeded`，无需替换 key。
公网服务器列表连不进来的警告，与本机 127.0.0.1 直连/出生失败不是一回事。

## 客户端原生与单机 SDK 的差异

- FiveM 客户端没有服务端专用的 `PerformHttpRequest`：使用 client event → server.lua → HTTP → client response。
- game-buddy 固定用 8809 `/aiped/state`，8796 是裸 TCP 控制口，不是可替换的 HTTP 接口。
- 使用有效原生名称：如 `SetPedRandomComponentVariation`、`EndTextCommandDisplayText`；不存在的调用会中止脚本。
- 同伴在 FiveM 中只需本地实体，不要随意追加网络注册。曾有重复玩家日志，但应结合上下文核验，不能把所有卡出生都归因于网络实体。

## 中文对话入口统一

主入口是 game-buddy 全局 **Ctrl+Alt+G**：FiveM/剧情模式桥在线时转给人物，同一人设、记忆、语音和动作。
FiveM F9 NUI 可保留作为备用。CEF 的输入法候选框可能受全屏模式影响，先试无边框窗口。
NUI 必须处理 compositionstart/compositionend，并在 `isComposing` 或 keyCode 229 时忽略 Enter/Escape，防止选词变发送。
没有候选框时，记事本输入后 Ctrl+V 是临时绕法，不代表已修复系统输入法显示。

## 乘客座位必须明确

上车指令优先使用玩家当前车辆，找不到再找附近车辆。
座位 `-1` 是驾驶位，`-2` 是任意座位，不能用“任意”实现 AI 陪坐，否则可能把玩家拉下车。
从 `0`（副驾驶）开始枚举空乘客位，满座不上；设置 ped config flag 184 避免自动挪驾驶位。

## 出生配发车

房屋内或墙边的玩家偏移坐标不适合刷车。本地自由服改用 Legion Square 室外停车场，固定车辆坐标。
车辆先请求模型和碰撞，超时退出；小地图加车辆 blip。重生删除旧配发车，避免堆积。
这些是自由服辅助功能，不应强加到原版主线出生或存档中。
本地 `$10,000` 是简易现金显示，尚无商店/银行/消费系统，不应声称是完整经济系统。

## 发言调度、截图和任务栏必须同源

AI 回复包含独立的 `等：秒数`，范围 30～3600 秒，缺失/无效回落 180 秒；标记不进字幕/语音。
用户主动对话立即处理并截图；自主发言距上次回复超过 180 秒时附新截图。
多个 3 秒心跳可能在同一条 LLM 请求期间同时进入，需串行处理并在锁内重判是否到期，避免连说几句。
总开关关闭时禁止人物自主发言，但保留手动对话。
任务栏“AI下次唤醒”必须读人物的真实 next_at，不能继续显示旧摄像头巡视的倒计时；人物在线时旧巡视不应再重复说话。
人物头顶字幕已关闭，统一桌面字幕与津风语音。

## 发布与验收

先检查代码/语法、game-buddy selftest，再部署到实际运行的资源目录。重启资源或服务器后重新连接验证。
服务器 `Started resource` 仅说明服务端启动成功，不代表客户端原生调用、车辆、动作都已游戏内验收。
保存源码与经验，忽略许可证、密钥、游戏文件、缓存、日志与第三方二进制。
