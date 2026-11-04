# game-dev

游戏二次开发代码与经验。新游戏按目录隔离。

- `gta5-story/`：GTA5 传承版 ScriptHookV C++ 单机插件；游戏原生调用只能在 ScriptMain 线程执行，HTTP 在后台线程。
- `fivem/`：从 fivem-ai-ped 迁入的资源快照；大脑仍归 game-buddy。
- `docs/`：安装、排错与验收经验。
- 不提交游戏文件、密钥、日志、编译产物或 ScriptHookV SDK；vendor 用下载脚本准备。
- 改完先 build、自测；只暂存本次相关改动，commit 后 push，不 force-push。
