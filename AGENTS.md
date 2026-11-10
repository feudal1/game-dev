# game-dev

游戏二次开发代码与经验。新游戏按目录隔离。

- `gta5-story/`：GTA5 传承版 ScriptHookV C++ 单机插件；游戏原生调用只能在 ScriptMain 线程执行，HTTP 在后台线程。
- `sifu/`：Sifu（UE4.26）UE4SS Lua mod + 文件桥 `bridge/sifu_bridge.py`，复用 8809 协议（`context.source=sifu`）；UObject 访问只能走 `ExecuteInGameThread`。细节见 `sifu/README.md`。
- `fivem/`：从 fivem-ai-ped 迁入的资源快照；大脑仍归 game-buddy。
- `docs/`：安装、排错与验收经验。
- 处理 ScriptHookV 安装/单机插件问题先读 `docs/scripthookv-lessons.md`；FiveM 问题读 `docs/fivem-lessons.md`。编译/模拟测试通过不能写成游戏内验收通过。
- 不提交游戏文件、密钥、日志、编译产物或 ScriptHookV SDK；vendor 用下载脚本准备。
- 改完先 build、自测；只暂存本次相关改动，commit 后 push，不 force-push。
