# ScriptHookV：安装与剧情模式 AI 同伴移植经验

## 2026-11-05：自定义米浴同伴模型

- 模型制作正本在 `E:\code\mod-making\gatamodmake`。米浴 PMX 经 MMD Tools / Sollumz 导出 Legacy 附加人物 `rice_buddy`，使用 RageOpenV 的 newmods 设备加载；不覆盖基础游戏 RPF，不替换街头 NPC。
- ASI 从游戏目录 `GameBuddyStory.ini` 的 `[Companion] Model` 读取模型名；缺失/非法配置使用原 `a_f_y_hipster_02`，自定义模型未注册时记录日志并回退原人物。配置修改须重启游戏。
- ASI build、原生策略与 WinHTTP 自测通过，覆盖自定义模型选择与未注册回退。模型包通过二进制回读并已安装，备份在 `E:\my_data\gta5-mod-backups\ricebuddy-20261105-100149`；尚未游戏内验收，不保证当前版本加载器、组件、动画与穿模效果。

记录日期：2026-11-04。源码正本：`gta5-story/`，AI 大脑：独立 game-buddy 仓库。

## 1. 先分清运行环境

FiveM 本地服务器不会加载原版主线任务。保留剧情应从 Steam/Rockstar 启动 GTA5 Legacy，进入故事模式读取存档。
ScriptHookV 是单机原生函数调用与 ASI 插件运行环境，不会自动执行 FiveM Lua。
这次采用 C++ ASI 直接调用 ScriptHookV SDK，不依赖 ScriptHookVDotNet，也不需要安装 .NET 脚本层。
SDK 的 `ScriptHookV.lib` 是编译用导入库，游戏目录的 `ScriptHookV.dll` 才是运行库，二者不能混用。

## 2. 游戏版本与运行库必须匹配

读取实际 `GTA5.exe` 的 FileVersion/ProductVersion，不能把 FiveM 缓存的游戏构建号当成单机 exe 版本。
本机路径：`G:\SteamLibrary\steamapps\common\Grand Theft Auto V`。
本次实际游戏版本 `1.0.3889.0`，官方 ScriptHookV 为 `v3889.0 / 1158.13`，官网列出的两个版本分别对应两种游戏版本，不能仅按数字大小选。

官方下载页：<https://www.dev-c.com/gtav/scripthookv/>。
本次运行包：`ScriptHookV_3889.0_1158.13.zip`。
SHA-256：`b64c97c3353906f14621e7e9511e4aec2a7d436ecc21ed124d3816585e2e6188`。
游戏更新后重新核对官方支持列表，旧构建通过不代表能兼容更新后的 exe。

## 3. 下载成功不等于拿到了压缩包

本次 `www.dev-c.com` 的 HTTPS 文件链接曾返回 HTML 页面，HTTP 状态/下载退出码并不足以判定有效。
改用官方裸域名 `https://dev-c.com/files/...` 并带官网 Referer 后拿到有效 ZIP；另一官方入口下载的有效包 SHA-256 一致。
必须检查 ZIP 格式、目录内容和哈希，遇到 HTML 不能直接改扩展名后安装。
`setup-deps.ps1` 对 SDK 和 JSON 头文件固定哈希校验，版本变化需要主动核对后更新哈希。

## 4. 安装与备份

按本次官方包说明安装 `bin/` 中运行所需文件到 `GTA5.exe` 同目录：

| 文件 | 用途 |
| --- | --- |
| `ScriptHookV.dll` | 运行库 |
| `dinput8.dll`、`xinput1_4.dll` | 本次官方包内的加载器组件 |
| `args.txt` | 本次官方包内启动参数 |
| `NativeTrainer.asi` | 可选示例修改器，本次未安装 |
| `GameBuddyStory.asi` | 自己编译的 AI 同伴插件 |

这里是本次包的实测内容，不应假设未来所有版本都需要相同文件。
已有文件先备份再覆盖，原 `commandline.txt` 参数保留并追加单机所需的 `-nobattleye`。
本机备份目录：`E:\my_data\gta5-mod-backups\scripthookv-*`。
只用于单机故事模式，不使用 GTA Online；不删除反作弊程序、不修改游戏 exe，不碰剧情存档。
`install.ps1` 检查游戏目录、运行库与 GTA5 是否运行，复制 ASI 后比较源/目标哈希。
替换插件前退出 GTA5，避免文件锁和旧模块仍在内存中；回退时恢复备份插件，或在退出游戏后移走本插件 ASI。

## 5. 编译环境与实际踩坑

本机有 VS2022 C++ Build Tools，但 `cl.exe` 不在普通 PowerShell PATH，需先调用 `vcvars64.bat` 建立 x64 编译环境。
运行 `gta5-story/build.cmd`：C++17、x64 DLL、链接 `ScriptHookV.lib` 与 `winhttp.lib`，输出扩展名为 `.asi`。
不需要安装新的编译器或整个 Visual Studio IDE。

- Windows 头文件把 `near` 定义为宏，用它做变量名会出现看似无关的 `auto` 语法错误；本次改名为 `nearby`。
- 使用 `WIN32_LEAN_AND_MEAN`、`NOMINMAX`，减少 Windows 宏干扰，尤其是 `std::clamp`/标准库代码。
- Python 把含引号的整段命令作为 `subprocess.run(['cmd','/c', command])` 参数传入时，曾因转义导致 vcvars 路径失效。测试改成写入 build 目录下临时 `.cmd` 后执行，避免多层引号。
- SDK 原生声明较旧，不能直接照搬 FiveM 的函数名、参数数目和命名空间，逐项核对 `natives.h`。
- SDK 的 Vector3 带有填充布局，不要替换成普通紧密排列的三个 float，否则可能破坏原生返回值 ABI。

## 6. 线程与实体生命周期

ScriptHookV 原生调用只能在 ScriptMain 的游戏脚本 fiber 上执行。
HTTP/LLM 最多可能等待两分钟，绝不能在游戏循环同步请求，也不能把原生调用搬到 Windows 后台线程。
当前结构：游戏线程采状态 → 互斥锁发布 JSON → 后台 WinHTTP 请求 → 响应动作入队 → 游戏线程执行。
锁内不调用 WAIT、不做网络请求；每次只有一个 HTTP 请求在途，HTTP 失败不冻结游戏。

模型加载和动作字典加载都设超时，等待使用 SDK `WAIT` 让出游戏脚本执行权。
过场、切主角、死亡或关闭人物时，仅删除自己创建的同伴，并递增 epoch：旧请求回来时丢弃其动作，避免误控新人物。
后台工作线程只启动一次，模块固定到进程生命周期，避免脚本重新初始化重复启动线程或模块卸载后线程访问已释放代码。
这意味着更新插件应完整退出并重启游戏，不能把热重载当作已支持功能。

## 7. 保留剧情，不接管剧情

只生成人物、采集状态和执行自有同伴动作，不改玩家出生点、金钱、装备、主角模型或任务脚本。
FiveM 配发枪/车/现金属于自由服便利功能，不照搬到剧情模式。
过场/切主角/死亡时暂停人物，恢复正常游戏后再生成；任务中 recall/teleport 允许瞬移，跟随模式仍不自动远距离传送。
这是一组防干扰措施，不代表已验证所有任务兼容。个别任务异常时按 F11 暂停同伴。

上车优先玩家当前车辆，空副驾驶（座位 0）优先，其次后座；不使用 -1（驾驶位）或 -2（任意座位）。
满座不抢座，配置 flag 184 防止自动挪驾驶位；原生动作模拟测试覆盖了副驾驶、后座和满座分支。

## 8. AI 链路继续共用

单机同样 POST game-buddy `127.0.0.1:8809/aiped/state`，`context.source=gta5-story` 标识来源。
Ctrl+Alt+G 使用桌面中文输入窗，避免游戏内 CEF/输入法候选框问题；F10 生成人物/归队，F11 开关人物。
字幕和津风语音只由 game-buddy 显示/播放，不重复画角色头顶文字。
主动对话默认新截图；自主发言距上次回复超过 180 秒时附图。
每次回复的 `等：秒数` 决定下一次唤醒，任务栏读同一个真实 next_at。

单请求 HTTP 在等待 LLM 时不会每三秒再发心跳，因此不能机械地把“超过 10 秒没心跳”判为桥离线。
game-buddy 已在对话锁占用期间保持桥在线，Ctrl+Alt+G 继续入人物队列，避免同一次游戏对话突然掉回普通陪聊。
F11 关闭的是游戏人物；任务栏 AI陪玩总开关控制自主发言，手动对话仍可使用。

## 9. 分层验收与当前证据

| 层次 | 检查方式 | 本次状态 |
| --- | --- | --- |
| 版本/安装 | exe 版本匹配、运行包校验、安装 ASI 哈希比较 | 通过 |
| 编译 | `build.cmd` | 通过 |
| 原生策略模拟 | `python tests/run.py`：空副驾/后座/满座、动作、删除 epoch | 通过 |
| 网络集成 | 测试程序真实 WinHTTP → 临时本地 HTTP 服务 → 返回动作 | 通过 |
| AI 服务回归 | game-buddy `app/selftest.py` | 通过 |
| 实际 ASI 加载/人物动作/主线兼容 | 故事模式读档后检查日志并游玩 | 尚未验收 |

模拟 native dispatcher 只证明指令和参数选择，不证明游戏内寻路、动画效果或当前版本 native ABI 全部正确。
这次通过 Steam 发起启动后未出现 GTA5 单机进程和插件日志，因此不能宣称“已进游戏验证”。

读档后按顺序检查游戏目录日志：

1. `asiloader.log`：ASI 加载器是否发现/加载插件。
2. `ScriptHookV.log`：版本支持、脚本注册、原生调用错误。
3. `GameBuddyStory.log`：Loaded、Companion spawned、HTTP 异常、动作拒绝。

没有任何加载日志时先查是否实际启动了 Legacy 单机、目录是否正确，不先改 AI 服务。
有 Loaded 没人物则查模型/暂停状态；人物正常但不回复才查 8809、game-buddy 日志与模型请求。
最后做副驾上车、F11/F10、切主角、过场、死亡恢复和网络断线测试。

## 2026-11-06：Rice 陪玩 DLC 注册排查（进行中）

- GameBuddyStory.log 时间戳是 `GetTickCount64`（开机毫秒），不是进程内秒数；按 uptime 换算可确认末尾记录属于本次运行。`ScriptHookV.log` 的 `Launching main()` 与 log 的 `Configured/Loaded` 对应，插件与日志链路正常。
- AddonPeds 式 DLC（dlcpacks:/ricebuddy/dlc.rpf + setup2/appdata + `user:/UserMods/ap_m.xml`）在 RageOpenV newmods 下：dlclist 生效、dlc.rpf 被打开并读完 TOC（约 144 字节后关闭），但没有任何 `o_ricebuddy:/peds.rpf` 或 `user:` 访问，`IS_MODEL_IN_CDIMAGE/IS_MODEL_VALID` 双 false——注册在 setup2/appdata 阶段中断。
- 怀疑点：打包 XML 缺 UTF-8 BOM（零售/参考包均有）；setup2 缺现代字段。已补 BOM 与 `startupScript/scriptCallstackSize/isLevelPack/dependencyPackHash/requiredVersion/subPackCount`，order 改 1。
- 诊断探针：ASI 启动时对 rice_buddy/superman/vito_mafia/a_f_y_hipster_02 打一行 in_cdimage/valid；另把 AddonPeds 参考 dlc.rpf 原样装为 `dlcpacks:/addonpeds/`（superman/vito_mafia 已写入 ap_m.xml），用于区分「DLC 机制失效」与「自打包 RPF 被拒」。探针清单见备份目录 `ricebuddy-20261106-092411/probe-additions.txt`。
- 结论待游戏内运行验证；编译/原生/HTTP 自测通过不等于注册成功。

## 2026-11-07：DLC 注册失败根因确认——newmods dlcpacks 设备不能注册新 DLC

- 现象：`newmods/dlcpacks/<pack>/dlc.rpf` + `dlclist.xml` 条目下，RageOpenV.log 显示 dlc.rpf 被打开、读完 TOC 后关闭，但从不出现 `dlc<pack>:` 内容设备访问——DLC 永不注册。FIZEEK 麦克包（`dlcpacks:/newmike/`）复现完全相同的失败。
- 根因：RageOpenV 的 `dlcpacks:/` 自定义设备是 `fiDeviceLocal`（源码 `src/gtav/rage/fiDevice.cpp`），游戏 DLC 管理器对它返回的设备能力（`IsRpf()=false`、`GetPackfileIndex()=0` 等）不接受，setup2/content.xml 阶段直接丢弃。与打包 XML 的 BOM/字段无关——同一 dlc.rpf 换到真实路径立刻注册成功。
- 解法：把 `dlc.rpf` 放进真实目录 `update/x64/dlcpacks/<pack>/dlc.rpf`（与官方包同级的散文件目录，不动任何 RPF），`dlclist.xml` 条目仍走 `newmods/common/data/dlclist.xml` 覆盖即可。日志标志：出现 `Opening archive dlc_<pack>:/...` 内部归档即注册成功。
- 验证：FIZEEK `newmike` 装到 `update/x64/dlcpacks/newmike/` 后，`dlc_newmike:/x64/models/cdimages/newmike.rpf`（player_zero 468 项）正常挂载。注意 Steam 验证/更新会清掉该目录，重装即可。
- 推论：此前 ricebuddy/superman/vito_mafia/makima/mike/addonpeds 探针全部 `in_cdimage=false` 都是同一根因，不是自打包 RPF 的问题；以后自制 DLC 一律装 `update/x64/dlcpacks/`。

## 10. 仓库边界

源码、构建/安装脚本、测试和经验入 game-dev；游戏大脑保持 game-buddy 独立。
SDK、官方运行包、第三方头文件下载缓存放 ignored vendor，编译产物放 ignored build，不把游戏文件或密钥提交进开源仓库。
重新部署用依赖下载脚本与哈希恢复环境，避免提交二进制代替可重现的构建步骤。

## 2026-11-04：速度历史与翻越

- `you.speed_history` 保存最近 180 秒每秒一次的速度，带 seconds_ago、kmh、in_vehicle、跨度、均速和峰值；HTTP 等待期间游戏线程继续采样。均速/峰值包含步行，按样本标志区分，不能推断缺失时段。切主角、死亡、过场、F11 和超过 5 秒采样中断时清空，避免串接驾驶经历。
- 故事模式新增 `climb` 动作，调用 TASK_CLIMB 尝试翻越附近可攀爬障碍；乘车时拒绝，3 秒内不重复触发且跟随不打断。支持范围通过 context.climb_help 告知 AI，不保证任意墙体可攀爬。
- build.cmd、tests/run.py 通过（含窗口淘汰、采样节流、均速峰值、采样断档、climb 参数及冷却回归）。尚未游戏内验收；更新时 GTA5 正在运行，因此未替换已加载的 ASI。

## 2026-11-04：剧情字幕观察

- ASI 状态加入 `context.cutscene`；过场时移除同伴并暂停动作，但保留只读心跳，让故事模式 OCR 可以继续识别字幕。过场中的模型动作响应会被丢弃。
- game-buddy 每约 10 秒截取一次画面，经现有视觉模型只读对白字幕、任务目标和提示；去重后滚动保存最多 48 条/15 分钟，点评时把最近片段合入上下文。OCR 线程在人物对话占用期间跳过，避免拖慢正常回复。没有安装独立 OCR 引擎。
- OCR 本身不触发字幕/语音；角色仍按原聊天等待节奏偶尔评价。玩家主动问剧情时也附当前画面。无法辨认的文字不补写。模拟测试和编译通过；实际识字质量、请求延迟与游戏内节奏待验收。
- 同伴生成时创建绑定实体的蓝色地图标记（AI Companion），小地图/大地图跟随人物移动；删除同伴时一并移除，避免 F11、切主角后残留。编译及原生/HTTP 回归通过，游戏内显示待验收。

## 2026-11-04：离线时车内生成

- 同伴生成由游戏脚本本地完成，不等待 AI/HTTP 回复。玩家在车内时使用 CREATE_PED_INSIDE_VEHICLE，优先空副驾再后座；满座时延后生成，按现有循环重试，不抢驾驶位或乘客座位。玩家步行时仍在身旁生成。
- build.cmd、tests/run.py 通过，新增无 AI 工作线程时的副驾、后座、满座延后和步行生成模拟回归。尚未游戏内验收。

## 2026-11-04：远距离等待接回

- 跟随模式超过 60 米时原地等待，不再自动瞬移；玩家回到 60 米内后恢复正常跟随。F10 主动召回仍保留。
- 编译和原生/HTTP 自测通过；尚未游戏内验收。

## 2026-11-07：召回瞬移上车，任务中放开

- recall/teleport（别名等价）现在把同伴瞬移到玩家身边：玩家在车内时优先 SET_PED_INTO_VEHICLE 坐进空副驾驶/后座，车满回退到玩家旁边地面，玩家徒步时落在身边；同伴已在该车内则不重复操作。人物缺失仍走 spawnCompanion。
- 移除了 recall 的任务中禁传送分支（GET_MISSION_FLAG 早退），任务里也能瞬移；跟随模式 >60 米原地等待的策略不变。
- snapshot context 新增 recall_help 字段，aiped 提示词扩充「瞬移/传送/跟我来/到我身边或车上」等触发说法，并以 recall_help 存在为插件支持依据。
- build.cmd、tests/run.py 通过（新增上车落座、已在车内不重复、满座回退地面、徒步地面瞬移、任务中放行、teleport 别名回归）；尚未游戏内验收。

## 2026-11-07：同伴开车（drive 动作）

- `drive{x,y,z}`：同伴找玩家 45 米内、驾驶位空闲、普通车型（0-7/9-12，排除摩托/船/飞机/急救/军用/商业）的车，TASK_ENTER_VEHICLE 坐驾驶位 -1，上车后每 3 秒重发 TASK_VEHICLE_DRIVE_TO_COORD（15m/s、drivingMode 786603、stopRange 8m），距目的地 12m 内或约 5 分钟超时即手刹+下车恢复跟随。
- 选车排除玩家当前乘坐的车；同伴若在别人车里是乘客会先 TASK_LEAVE_VEHICLE 再找车；目标车被锁/消失会重选。follow/goto/wander 下车跟随，stop 只拉手刹不下车（haltDriving 区分 bail）。
- context 新增 drive_help，aiped 提示词同步。build.cmd、tests/run.py 通过（选车/上驾驶位/防抖/开车任务/到达下车/乘客逃逸/无车拒绝/超时回归）；尚未游戏内验收。

## 2026-11-04：同伴开火

- shoot 动作在 ScriptMain 线程筛选60米内可见、正在与玩家或同伴交战的最近人物；排除玩家、同伴和死亡实体，无目标拒绝。徒步时给自有同伴手枪并射击3秒，随后恢复跟随；stop停止，follow取消射击并跟随。ped.shooting回传实际开火状态，不代表命中或击杀。
- build.cmd、tests/run.py通过（无敌人/遮挡拒绝、目标选择和射击参数）；game-buddy selftest通过。GTA5正在运行，未替换ASI，尚未游戏内验收。

## 2026-11-07：首次 DLC 整模型替换成功（Karen 换 Michael）

- 目标：把故事模式 Michael 整个换成 Karen 女子模型（替换式 mod，非衣柜微调）。来源 `E:\edge下载\karen_mod`，按 DLC 方式重打包。
- **pymateria 打包被游戏拒绝**：`export_rpf` 产出的 RPF 能被 pymateria/GTAUtil 读回，但游戏只打开 `dlcpacks:/<pack>/dlc.rpf` 读 TOC 后丢弃，内容设备（`dlc_<pack>:`/`o_<pack>:`）从不挂载。对照实验：AddonPeds 参考包原样安装能挂载 `o_addonpeds:/peds.rpf`，同内容用 pymateria 重打的包被拒——**之前 ricebuddy 等自制包失败的第二个根因**（第一个是 newmods dlcpacks 设备不被 DLC 管理器接受）。
- **可用打包器**：`vendor/gtautil/GTAUtil.exe createarchive -i <目录> -o <输出目录> -n dlc`（RageLib）产出正规 RPF7 NG 加密归档（magic `RPF7`、encryption `0x0FEFFF`），嵌套 `.rpf` 自动作为 archive 条目。输出目录必须先存在，否则 DirectoryNotFound。pymateria 仍可用于解析/导出单文件，但不能用于最终打包。
- **整模型替换 DLC 配方**（与 AddonPeds 式 ped 包不同，用 `EXTRACONTENT_LEVEL_PACK`）：
  - 外层 `dlc.rpf` 含 `setup2.xml` + `content.xml` + `x64/models/cdimages/<pack>.rpf`；内层 rpf 放 `player_zero.yft/.ymt` 和 `player_zero/` 下全部 `.ydd/.ytd`。
  - `setup2.xml`：`deviceName=dlc_<pack>`、`datFile=content.xml`、`nameHash=<pack>`、`type=EXTRACONTENT_LEVEL_PACK`、`isLevelPack=true`、order 取未占用值（本次 527）、`contentChangeSetGroups` 挂 `GROUP_EARLY_ON`/`GROUP_UPDATE_STREAMING` 两组。
  - `content.xml`：`dataFiles` 一项 `filename=dlc_<pack>:/%PLATFORM%/models/cdimages/<pack>.rpf`、`fileType=RPF_FILE`、`overlay/persistent=true`、`disabled=true`；`contentChangeSets` 里 `CCS_<pack>_STREAMING` 的 `filesToEnable` 指回该路径。
  - 两个 XML 都要 UTF-8 BOM。
  - 安装到真实目录 `update/x64/dlcpacks/<pack>/dlc.rpf`（不能放 `newmods/dlcpacks/`），`newmods/common/data/dlclist.xml` 追加 `<Item>dlcpacks:/<pack>/</Item>`。
- **验收**：游戏内故事模式 Michael 整体变为 Karen 模型，2026-11-07 用户确认成功——本项目首个经 DLC 覆盖生效的主角模型替换。日志标志与 FIZEEK 相同：`Opening archive dlc_karen:/x64/models/cdimages/karen.rpf`。
- 注意：dlclist 里注册了但 `update/x64/dlcpacks/` 下不存在的包名（如改名后的 `newmike`）可能参与启动崩溃，测试前保持注册项与目录一一对应；pymateria 残次包 `karen/dlc.rpf.pymateria-bak` 已确认无效，勿复用。

## 2026-11-07：AI 同伴首次成功换模（Ambient Female Ped → a_f_y_hipster_02）

- 目标：把 GameBuddyStory 同伴默认女 ped 换成现成 mod 外观。选用 LeetSombrero 的 **Ambient Female Ped [Enhanced/Legacy]**（gta5-mods，drop-in replacement 设计：改文件名即可替换任意 ambient ped，自带完整面部/手部骨骼、3 级 LOD、血液贴图）。下载走镜像 gta5mod.net（gta5-mods.com 下载要 JS/Paloma 会话，Invoke-WebRequest 拿不到直链）。
- **GameBuddyStory.ini 的 UTF-8 BOM 坑（重要）**：`loadCompanionModel` 用 `GetPrivateProfileStringA` 读 `[Companion] Model`。文件带 BOM 时首行节名变成 `\xEF\xBB\xBF[Companion]`，节匹配失败 → 静默回退默认 `a_f_y_hipster_02`。之前所有自定义 model（rice_buddy/makima/mike）很可能都因此没生效过。修复：用 .NET `UTF8Encoding($false)` 或 Python `utf-8`（无 BOM）写 ini。日志标志：`Configured companion model:` 必须显示目标名而非 hipster。
- **mod 文件名不是真实 ped**：包内文件叫 `a_f_y_socialite_01`，但该名字在本版 componentpeds_a_f_y.rpf 里不存在（真实可选：beach/hipster/vinewood 等 41 个 a_f_y_*）。直接用原名 → `REQUEST_MODEL`+`HAS_MODEL_LOADED` 超时 → `Companion model unavailable ... in_cdimage=false valid=false; falling back`。**必须把 .ydd/.yft/.ytd 改名成真实存在且可生成的 ped**（本次用同伴默认 `a_f_y_hipster_02`，已验证 in_cdimage=true valid=true）。
- **.ymt 仍不能进普通 cdimage 覆盖档**：和米浴同一个坑——ped 元数据放进 cdimage overlay 会让 ped 解析器崩（启动闪退）。去掉 .ymt、保留基础 ped 原版 .ymt 后游戏正常。drop-in mod 的 .ydd 组件结构兼容任意 ambient ped，故沿用目标 ped 自带 .ymt 即可。
- **最终配方**（复用 karen 克隆的 EXTRACONTENT_LEVEL_PACK cdimage 覆盖结构）：
  - 内层 `<pack>.rpf`：根目录放改名后的 `a_f_y_hipster_02.ydd/.yft/.ytd`（**不含 .ymt**）。
  - 外层 `dlc.rpf`：`setup2.xml`(EXTRACONTENT_LEVEL_PACK, GROUP_EARLY_ON+GROUP_UPDATE_STREAMING, order 530) + `content.xml`(`RPF_FILE` overlay 挂 `dlc_<pack>:/%PLATFORM%/models/cdimages/<pack>.rpf`) + 内层 rpf。
  - gtautil `fixarchive --recursive` 加密（内外两层都加密）→ `align_ng_key` 对齐外层 NG 密钥 → 装 `update/x64/dlcpacks/<pack>/dlc.rpf` + dlclist 注册。
  - 构建脚本存档：`E:\edge下载\ricebuddy_repack\build_socialite.py`（pymateria 只用于建 plaintext RPF，最终加密靠 gtautil）。
- **验收**：2026-11-07 用户确认 F10 生成的同伴外观已换成 Ambient Female Ped 模型——AI 同伴首次成功整模替换。游戏能进、同伴正常生成跟随。
- 遗留：mod 的 props（`a_f_y_socialite_01_p.ydd/.ytd`，眼镜等配件）未装；如需配件再单独处理。socialite 这个包名只是容器名，实际覆盖的是 hipster_02。

## 2026-11-15：瞬移收紧为两种，其余只能开车/步行

- recall/teleport（别名等价）不再无条件瞬移：玩家在行驶的车里（速度≥1m/s）→ SET_PED_INTO_VEHICLE 坐进空副驾/后座，车满则她自己找 45 米内空驾驶位的车开过来追；玩家徒步且相距≥60米→落在身边；玩家车停着或相距<60米→不能瞬移（停车且≥60米她自己开车来、<60米走过来跟随）。已坐在玩家车内→already aboard；人物缺失仍 spawnCompanion 生成。
- 掉队追赶 warpIntoMovingVehicle → catchUpToPlayerVehicle：玩家车动着且她被甩在徒步 >10m 外→瞬移进空座（原有行为）；新增满座且 >30m → 她自己找车开追（仅 follow 模式、20 秒去抖）。
- drivableVehicleFor 搜索中心从玩家改为同伴（她要能够得着那辆车），半径仍 45 米。
- aiped 提示词、recall_help、README、architecture 同步新规则；测试覆盖行驶中上车/停车开车/徒步远瞬移近跟随/满座开车追/去抖回归；尚未游戏内验收。
