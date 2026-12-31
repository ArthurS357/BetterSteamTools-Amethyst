<div align="center">
  <img src="docs/bst.png" width="100%" alt="AmethystTool logo">

  <h1>AmethystTool - a fork of OpenSteamTools!</h1>

  <p>
    <strong>开源 Steam 解锁工具</strong>
  </p>

  <p>
    <img src="https://img.shields.io/badge/C%2B%2B-20%2B-2ea44f?logo=cplusplus&logoColor=white" alt="C++ 20+">
    <img src="https://img.shields.io/badge/CMake-3.20%2B-2ea44f?logo=cmake&logoColor=white" alt="CMake 3.20+">
    <img src="https://img.shields.io/badge/Windows-only-d73a49?logo=windows&logoColor=white" alt="仅 Windows">
    <a href="https://deepwiki.com/OpenSteam001/OpenSteamTool">
      <img src="https://deepwiki.com/badge.svg" alt="Ask DeepWiki">
    </a>
  </p>

  <p>
    <a href="README.md">
      <img src="https://flagcdn.com/w40/us.png" width="22" alt="United States flag">
      English
    </a>
    &nbsp;|&nbsp;
    <a href="README_ES.md">
      <img src="https://flagcdn.com/w40/es.png" width="22" alt="Spain flag">
      Español
    </a>
    &nbsp;|&nbsp;
    <a href="README_ZH.md">
      <img src="https://flagcdn.com/w40/cn.png" width="22" alt="China flag">
      中文
    </a>
  </p>
</div>

> **翻译待更新。** 本中文 README 可能未涵盖 v1.5.0 的新内容（清单提供方故障转移、`version_pin`、指纹记录器、`pattern_migrate`）。当前以[英文 README.md](README.md)为准；变更详情见 [CHANGELOG](CHANGELOG.md)。

## 关于本分支 Amethyst

AmethystTool 是 OpenSteamTools 的一个注重隐私的分支。与上游的行为差异：

- **没有自动更新。** 上游会在启动时下载替换用的 DLL 并原地覆盖自身，且仅根据同一渠道提供的哈希校验完整性——因此谁控制了镜像，谁就控制了在你机器上运行的代码（一个远程代码执行风险），并使该分支绑死在上游基础设施上。Amethyst 构建已在 v1.8.3 中删除这部分代码；`amethysttool.toml` 中的 `[update]` 表会被忽略。
- **遥测默认关闭。** 统计 API（`https://stats.opensteamtool.com/{appid}`，会暴露你启动了哪些应用）为可选项：除非你主动开启，否则 `[stats] enable_api = false`。
- **具备韧性的本地缓存。** [模式查找](#steam-版本兼容性)优先读取位于 `<Steam>\amethysttool\` 的本地缓存，仅在缓存未命中时（通常是 Steam 更新后）才查询 steam-monitor 跟踪器。
- **重命名的接口。** DLL 为 `AmethystTool.dll`，配置文件为 `amethysttool.toml`。重命名之前的 `opensteamtool.toml` 中的设置会在首次启动时自动迁移——参见[配置迁移](#配置迁移)。

> **在用于主账户之前，请先在隔离环境中测试。** 注入 Steam 带来的账户风险完全由你自己承担——参见 [TESTING.md](TESTING.md)。

## 功能特性

### 核心解锁
- 解锁任意数量未拥有的游戏
- 解锁未拥有游戏的所有 DLC
- 支持从 Lua 配置自动加载仓库（depot）解密密钥
- 支持通过 `opensteamtool` / `steamrun` / `wudrm` 上游 API 自动下载 manifest（默认为 `opensteamtool`），或通过自定义 Lua 端点（参见 [通过 Lua 获取 Manifest](#通过-lua-获取-manifest)）
- 支持下载需要访问令牌的保护游戏或 DLC
- 支持绑定 manifest 以防止特定游戏被更新

### 热重载
- 在任何监视目录中添加、修改、删除或覆盖 `.lua` 文件会自动触发重载。无需重启，无需切换离线/在线模式

### 注入
> **默认构建不包含（v1.8.0）。** 需使用 `-DOST_ENABLE_INJECT=ON` 重新构建。CloudRedirect（`[cloud]`）需要 `-DOST_ENABLE_CLOUD_REDIRECT=ON`。此外，`.lua` 在沙箱中运行（无 `os`、`io`、`package`、`debug`、`load`、`dofile`、`loadfile`）。
- 通过 `amethysttool.toml` 中的一个或多个 `[[inject]]` 条目添加可选的游戏进程 DLL 注入
- 每个条目设置 `path`（裸文件名相对于 `steam.exe` 解析，绝对路径按原样使用）和可选条件——`when_cmdline`（启动命令中必须包含的子字符串）、`when_appids`（限定特定 appid）和 `all_games`（`true` = 所有游戏，`false` = 仅 Lua 添加的游戏）。当某个 DLL 设置的*所有*条件都匹配时才注入；多个条目可以指向同一游戏，每个 DLL 最多注入一次

### 家庭共享和远程同乐
- **不再绕过家庭共享（v1.3.6 中移除）。** Steam 在服务器端校验家庭共享，在客户端丢弃其控制消息可能导致账号被登出。AmethystTool 不再处理这部分流量，家庭共享将按 Steam 的设计运行（例如，库的所有者正在游玩时，被共享的库会被锁定）。通过 Lua 中 `addappid` 添加的游戏不受影响

### 兼容 Denuvo 和 SteamStub 保护的游戏
- 仅 SteamStub 保护的游戏不需要配置 `AppTicket`。AmethystTool 可以重用 Steam 本地 ConfigStore 令牌，通过 SteamDRMP 令牌解析漏洞伪造请求的 AppId，无需注入游戏进程
- Denuvo 保护的游戏仍需要显式令牌数据。AmethystTool 通过平台凭据存储保存 `AppTicket` 和 `ETicket`
- 在 Lua 配置中使用 `setAppTicket(appid, "hex")` 和 `setETicket(appid, "hex")` 自动将这些值写入平台凭据存储
- Denuvo 验证有 30 分钟有效窗口。过期后授权可能失败，显示 Denuvo 错误代码 `88500005`；重试前请刷新令牌数据
- AppTicket 优先级：显式令牌优先级最高，包括通过 `setAppTicket` 配置的令牌和已缓存的 `AppTicket` 凭据值。若无可用显式 AppTicket，AmethystTool 回退到伪造的本地 ConfigStore 令牌路径
- SteamID 优先级：优先读取缓存的 `SteamID`；若缺失，则从显式 `AppTicket` 解析。在 Windows 上，凭据存储后端当前使用 `HKCU\Software\Valve\Steam\Apps\<AppId>`。Linux 后端尚未实现

#### 使用 `extract_tickets` 提取令牌

`extract_tickets` 工具会转储你需要的 `AppTicket` 和 `ETicket` 十六进制字符串，用于 `setAppTicket` / `setETicket`。在 Steam 运行并登录到**拥有**目标游戏的账户的机器上运行它。

1. 构建工具（参见 [构建](#构建)）；二进制文件位于 `build/tools/Release/extract_tickets.exe`
2. 使用目标 AppId 运行它（或不带参数运行，在提示时输入 AppId）：
   ```powershell
   extract_tickets.exe 1361510
   ```
3. 它从注册表读取 Steam 安装路径，加载 `steamclient64.dll`，并将所有内容写入可执行文件旁边的 `<appid>/` 文件夹：
   - `appticket.bin` — 原始应用所有权令牌（二进制）
   - `eticket.bin` — 原始加密应用令牌（二进制）
   - `tickets.txt` — 包含十六进制字符串的纯文本摘要：
     ```
     appid:1361510
     appticket(184 bytes):14000000...
     eticket(143 bytes):...
     ```
   无法获取的令牌报告为 `appticket:null` / `eticket:null`
4. 将 `tickets.txt` 中的十六进制字符串粘贴到你的 Lua 配置中：
   ```lua
   setAppTicket(1361510, "14000000...")
   setETicket(1361510, "...")
   ```

> **注意：** 令牌仅当从**真正拥有**游戏的账户提取时才有效

### 统计和成就
- 为未拥有的游戏启用统计和成就
- 使用 `setStat(appid, "steamid")` 配置拉取哪个 SteamID 的成就数据
- 如果某个应用未配置 `setStat`，当 `[stats] enable_api = true` 时，AmethystTool 查询 `https://stats.opensteamtool.com/{appid}`。**本分支默认关闭**（需主动开启——参见[关于本分支](#关于本分支-amethyst)）
- 优先级：`setStat` > stats API（启用且有效时）> 硬编码预设 SteamID `76561198028121353`

### 在线修复
- 在 Steam 启动参数中添加 `-onlinefix` 以在需要使用大厅匹配的游戏里启用基于 480 的在线游戏。当前限制是同一时间只能运行一个这样的游戏。要撤销，只需从启动参数中移除 `-onlinefix` — 下次启动时在线游戏恢复正常

## 未来计划
- Steam 云同步支持。（这是个超级大工程）

## 使用方法

1. 在项目根目录运行 `build.bat` 构建项目
2. 将生成的 `dwmapi.dll`、`xinput1_4.dll` 和 `AmethystTool.dll` 复制到 Steam 根目录
3. 创建 Lua 目录（例如 `C:\steam\config\lua`）并将 Lua 脚本放在那里。DLL 会自动加载并执行它们
4. Lua 示例：
```lua
addappid(1361510) -- 解锁 appid 为 1361510 的游戏

addappid(1361511, 0,"5954562e7f5260400040a818bc29b60b335bb690066ff767e20d145a3b6b4af0") -- 解锁 appid 为 1361511 的游戏，depotKey 为 "5954562e7f5260400040a818bc29b60b335bb690066ff767e20d145a3b6b4af0" 

addtoken(1361510,"2764735786934684318") -- 为 appid 为 1361510 的游戏添加访问令牌 ("2764735786934684318") 

setManifestid(1361511,"5656605350306673283") -- 固定 depotid:1361511 manifest_gid:5656605350306673283，大小默认为 0
setManifestid(1361511,"5656605350306673283", 12345678) -- 同上，但指定明确大小

setAppTicket(1361510,"0100000000000000...") -- 将 AppTicket 写入凭据存储；在 Windows 上：HKCU\Software\Valve\Steam\Apps\1361510\AppTicket

setETicket(1361510,"0100000000000000...") -- 将 ETicket 写入凭据存储；在 Windows 上：HKCU\Software\Valve\Steam\Apps\1361510\ETicket

setStat(1361510, "76561197960287930") -- 使用指定 SteamID 的成就数据用于 appid 1361510
-- 若未配置，启用时使用 stats API；否则使用默认 SteamID 76561198028121353
```

所有函数名**不区分大小写**。`setAppTicket`、`setappticket`、`SetAppticket`、`SETAPPTICKET` 等都是等价的。每个注册的函数都适用（`addAppId`、`AddToken`、`SETManifestid` 等）。

### 配置（可选）

将 `amethysttool.example.toml` 重命名为 `amethysttool.toml` 并放在 Steam 根目录（与 `steam.exe` 同级）。
若找不到配置文件，则使用内置默认值——不会自动创建。
文件在 Steam 运行时被监视；有效更改会热重载，无需重启 Steam。

```toml
[log]
# 仅调试构建。级别：trace、debug、info、warn、error
level = "info"

[manifest]
# 仓库 manifest 请求码的上游 API。选项："opensteamtool"、"steamrun"、"wudrm"
url = "opensteamtool"

# manifest 请求的 HTTP 超时（毫秒）
timeout_resolve_ms = 5000
timeout_connect_ms = 5000
timeout_send_ms    = 10000
timeout_recv_ms    = 10000

[stats]
# 当没有 Lua setStat 覆盖时查询 https://stats.opensteamtool.com/{appid}
# 优先级：setStat > stats API > 硬编码预设 SteamID
# 本分支默认关闭（开启后会暴露你启动了哪些应用）。
enable_api = false

# 额外的 Lua 配置目录（可选）
# 文件在默认 <Steam>/config/stplug-in 文件夹之后加载
# 默认文件夹总是最后加载，因此用户文件优先级更高
[lua]
paths = []

# 需使用 -DOST_ENABLE_INJECT=ON 构建，否则忽略。
# 可选的游戏进程 DLL 注入。当某个 [[inject]] 条目设置的所有条件都匹配时加载该 DLL。
# [[inject]]
# path = "AmethystToolHook.dll"       # 裸文件名相对于 steam.exe 解析；绝对路径按原样使用
# when_cmdline = "-my_special_hook"   # 可选：要求启动命令中包含此子字符串（默认：任意）
# when_appids = [1361510]             # 可选：仅限这些 appid（默认：任意）
# all_games = false                   # 可选：true 注入到所有游戏，false 仅注入到 Lua 添加的游戏（默认：false）

# 可选元数据镜像。参见下面的"Steam 版本兼容性"
[remote]
# url_template = "https://your.server/{channel}/{component}/{sha256}.toml"
```

Denuvo 兼容模式（默认关闭）。参见下面的"Denuvo 兼容模式"。
```toml
[compatibility]
denuvo_aliases = false
```

### 配置迁移

如果你从上游 OpenSteamTools（读取 `opensteamtool.toml`）升级而来，你的设置会被自动沿用。首次启动时，如果 `steam.exe` 旁**没有** `amethysttool.toml`，但存在 `opensteamtool.toml`，AmethystTool 会将其复制为 `amethysttool.toml`，并记录 `Migrated config from opensteamtool.toml to amethysttool.toml`。

- 复制至多执行一次，且**绝不覆盖**已存在的 `amethysttool.toml`——你已用新名称创建的配置始终优先。
- 旧的 `opensteamtool.toml` 会**原样保留**（复制而非移动），因此回退到旧版构建仍能找到其配置。
- 仅文件名改变；TOML 的键和值保持不变。

如果两个文件都不存在，则使用内置默认值（不会创建任何文件）。

### Denuvo 兼容模式

官方 Denuvo 激活流程（TokeerDRM + **LuaTools Validator**）只通过 `steam.exe` 旁的文件名识别上游引擎。由于本分支使用 `AmethystTool.dll` / `amethysttool.toml`，验证器会提示 *"Set up your activation engine first"*。`[compatibility]` 在不改变本分支身份的前提下解决此问题：

```toml
[compatibility]
denuvo_aliases = true
```

Steam 启动时，AmethystTool 会在 `steam.exe` 旁创建两个**别名**：

| 别名 | 内容 |
|---|---|
| `OpenSteamTool.dll` | `AmethystTool.dll` 的逐字节副本 |
| `opensteamtool.toml` | `amethysttool.toml` 的副本，带 3 行标记头 |

- **何时开启：** 仅当你通过 LuaTools Validator 生成 Denuvo 令牌时。其他情况请保持 `false`（默认值）。
- **隐私和运行行为不变。** AmethystTool 仍以 `AmethystTool.dll` 加载并读取 `amethysttool.toml`；AmethystTool 不会读取这些别名。该功能不访问网络或注册表——只是两次本地文件复制。我们的 `dwmapi.dll` / `xinput1_4.dll` 代理从不加载 `OpenSteamTool.dll`；即使有其他程序加载它，该副本也保持惰性（每个 Steam 进程只运行一个 AmethystTool 映像）。
- **绝不覆盖真正的 OpenSteamTool 安装。** 已存在且并非由 AmethystTool 创建的 `OpenSteamTool.dll` / `opensteamtool.toml` 会保持不变，并记录一条警告。由 AmethystTool 创建的别名会在更新后自动刷新。
- **故障安全。** 如果别名无法写入（权限、磁盘已满），会记录错误，AmethystTool 正常启动。
- **关闭：** `denuvo_aliases = false` 会停止维护别名，但不会删除它们——请手动删除或使用下面的脚本。该键在 Steam 启动时读取（不热重载）。

**不想编辑 TOML：** 发布 ZIP 中包含 `enable-denuvo-compat.ps1`。运行一次（Steam 路径从注册表读取；可用 `-SteamPath` 指定），然后运行验证器。`-Remove` 会再次删除别名（仅限 AmethystTool 创建的）。

```powershell
powershell -ExecutionPolicy Bypass -File .\enable-denuvo-compat.ps1
powershell -ExecutionPolicy Bypass -File .\enable-denuvo-compat.ps1 -Remove
```

### 通过 Lua 获取 Manifest

支持两个 manifest 码函数：

#### `fetch_manifest_code(gid)`

基础函数，只接收 manifest GID

#### `fetch_manifest_code_ex(app_id, depot_id, gid)` *（推荐）*

扩展函数，接收 `app_id`、`depot_id` 和 `gid`。允许构造需要应用识别的 API 端点

C++ 运行时提供两个 Lua 辅助函数，**仅在 `manifest.lua` 内可用**（v1.8.1）。其他 `.lua` 文件中它们为 `nil`，在 `manifest.lua` 之外定义的 `fetch_manifest_code*` 会被忽略。`manifest.lua` 看到的标准库和引擎函数是任何脚本运行之前的版本，其他文件无法替换它们；其他文件的全局变量只能通过 `_G.name` 访问。切勿把 `http_get`/`http_post` 或 `manifest.lua` 中的函数传给通过 `_G` 读取的任何东西：它们由其他文件控制。在任何 `.lua` 中，添加到 `string` 的函数要用 `string.x(s)` 调用，而不是 `s:x()`：

| 函数 | 签名 | 返回值 |
|------|------|--------|
| `http_get`  | `http_get(url [, headers])`       | `body, status_code` |
| `http_post` | `http_post(url, body [, headers])` | `body, status_code` |

`headers` 是可选表：`{["Key"]="Value", ...}`

**限制（v1.8.3）。** 每次调用脚本最多使用 5 秒 CPU（在 `http_get`/`http_post` 中等待的时间不计）、128 MB Lua 内存，且单个文件最多暂存 16 MB 配置（其字符串加上每次操作 64 字节，且不超过 1 048 576 次操作）；永不结束的循环（即使在 `pcall` 内）会被报错中止，超出预算的文件会被直接丢弃。`collectgarbage` 与 `xpcall` 已移除（`pcall` 保留），`setmetatable` 会拒绝包含 `__gc` 或 `__close` 的元表，`coroutine.close`/`coroutine.wrap` 也不会运行因错误而终止的协程中尚未执行的 `__close` 处理函数（这些都曾让循环绕过 CPU 预算）。响应超过 256 KB 或读取超过 30 秒时会被截断，调用随之失败。`manifest.lua` 每次重新加载都从干净的环境开始：上一版本定义的函数或全局变量不会保留，而重新加载时若出现错误，则保留上一版本。`addappid` 只有在密钥恰好是 64 位十六进制数字时才会保存它。

### Steam 版本兼容性

AmethystTool 不再在 DLL 中内置字节模式签名。相反，每次启动时它计算磁盘上 `steamclient64.dll` 和 `steamui.dll` 的 SHA-256，并从 steam-monitor 跟踪器（`pattern` 分支）查找匹配的模式文件

查找顺序：

1. **本地缓存** — `<Steam>\amethysttool\pattern\<subdir>\<sha256>.toml`。文件以 DLL 的精确 SHA-256 命名，因此缓存条目直接使用，不发出任何请求。仅在缓存未命中时（通常是 Steam 更新后的首次启动）才访问网络
2. **镜像链**（仅缓存未命中时），按顺序尝试，直到某个返回 HTTP 200：
   1. [`madoiscool/steam-monitor`](https://github.com/madoiscool/steam-monitor) — 先 jsDelivr，再 `git.lua.tools/luatools/steam-monitor`，最后 GitHub raw。排在首位，因为它是仍在积极维护的跟踪器
   2. [`OpenSteam001/steam-monitor`](https://github.com/OpenSteam001/steam-monitor) — 先 jsDelivr，再 GitHub raw。作为备用保留；其 `pattern` 分支自 2026-09-06 起没有新提交

   jsDelivr 排在 GitHub raw 之前，因为部分网络（如中国大陆）无法访问 `raw.githubusercontent.com`，而缓存未命中时的下载发生在钩子安装之前。每个镜像的解析和连接各有 2.5 秒超时。成功获取的内容会写入缓存

IPC 规格弹窗（`ipc` 通道）指向仍在积极维护的镜像：<https://github.com/madoiscool/steam-monitor/tree/ipc/steamclient>。

> **`amethysttool://` URI 方案 — 默认休眠。** `amethysttool://redeem` 与 `amethysttool://refreshachievements[/<appid|all>]` 处理程序已实现，但仅当构建时设置 `-DOST_TOKEER_URL=...` 才会在 Windows 注册表中注册该方案。默认构建不注册，因为已注册的协议处理程序会让任意网页通过 `rundll32` 启动该 DLL。

各镜像是覆盖范围不同的独立仓库，因此某个镜像返回 **404** 不会终止循环——会继续尝试下一个镜像。如果所有镜像都失败，出现一次性弹窗，显示不匹配的 DLL 名称、其 SHA-256、预期缓存路径和上游 URL。仅禁用与该 DLL 相关的钩子——AmethystTool 的其余部分继续工作

如果你知道给定版本的布局，也可以手动将模式 TOML 放入缓存目录；文件名必须为 `<sha256>.toml`。下次启动时会在访问任何镜像之前使用它

> 仅在缓存未命中时执行简短的出站 HTTPS 请求（每个 DLL 一个：`steamclient64.dll`、`steamui.dll`）。下载的内容很小（每个约 10 KB），工作在线程上运行，因此永远不会阻塞 Steam 加载器

**自修复缓存（v1.3.4）。** 如果缓存的 TOML 中某个*必需*函数无法解析（会看到 "Missing Signatures" 弹窗），AmethystTool 会在后台线程中以较短的超时重新查询镜像链，每个文件每 24 小时最多一次。只有当下载内容能够解析、在已加载的 Steam 模块内至少解析出一个缺失函数、并且所有已正常工作的条目逐字节保持不变时，才会替换缓存文件。已有的特征码永远不会被修改，只会添加或修复缺失的部分。刷新只使用 `https://` 镜像。之后会提示重启 Steam。无法解析的缓存文件会像缓存未命中一样重新下载。健康的缓存永远不会触发请求，且该请求与缓存未命中时的请求完全相同（`GET …/pattern/<component>/<sha256>.toml`，无请求体，不含账户或设备数据）。`[remote] revalidate = false` 会同时关闭这两种行为

#### 使用不同的镜像

对大多数用户来说，内置的 **GitHub -> jsDelivr** 回退已经足够。要使用私有镜像或内网服务器，配置完整的 URL 模板。自定义镜像替换内置远程源；本地缓存回退仍然可用

模板必须包含 `{channel}`、`{component}` 和 `{sha256}`。当前使用的通道是 `pattern` 和 `ipc`

```toml
[remote]
url_template = "https://your.server/{channel}/{component}/{sha256}.toml"
# url_template = "https://fast.jsdelivr.net/gh/OpenSteam001/steam-monitor@{channel}/{component}/{sha256}.toml"
```

### 调试日志

调试构建在 `<Steam>/amethysttool/` 下写入每个模块的日志文件：

| 文件 | 来源 | 内容 |
|------|------|------|
| `main.log` | 通用 | 初始化、配置加载、Lua 解析、工具 |
| `ipc.log` | `LOG_IPC_*` | IPC 命令、InterfaceCall 分发、欺骗 |
| `netpacket.log` | `LOG_NETPACKET_*` | 网络包发送/接收、eMsg 分发 |
| `manifest.log` | `LOG_MANIFEST_*` | Manifest 下载、`fetch_manifest_code`、manifest 绑定 |
| `decryptionkey.log` | `LOG_DECRYPTIONKEY_*` | 仓库解密密钥注入 |
| `keyvalue.log` | `LOG_KEYVALUE_*` | KeyValues 补丁（manifest 绑定） |
| `misc.log` | `LOG_MISC_*` | 引擎指针捕获、AppId 提示 |
| `achievement.log` | `LOG_ACHIEVEMENT_*` | UserStats 请求/响应、steamid 欺骗 |
| `pics.log` | `LOG_PICS_*` | PICS 访问令牌注入 |
| `package.log` | `LOG_PACKAGE_*` | 包注入、FileWatcher 事件 |
| `onlinefix.log` | `LOG_ONLINEFIX_*` | 在线修复（480 AppId 欺骗） |
| `richpresence.log` | `LOG_RICHPRESENCE_*` | 丰富状态包构造和注入 |
| `steamui.log` | `LOG_STEAMUI_*` | SteamUI 钩子诊断 |
| `pipe.log` | `LOG_PIPE_*` | 管道握手、进程检查、Denuvo 授权、库注入 |
| `platform.log` | `LOG_PLATFORM_*` | 平台助手诊断，包括远程进程操作 |

日志级别由 `amethysttool.toml` 中的 `[log] level` 控制

### 安装通过 Lua 添加的游戏时出现"内容配置无效"

每次安装或更新前，Steam 都会生成该游戏的 depot 列表。如果某个通过 Lua 添加的游戏得到的列表为空，AmethystTool 会有意让这次调用失败，Steam 随即显示 **内容配置无效**（`<Steam>\logs\content_log.txt` 中为 `Failed building depot dependency`）。放行空列表会更糟：Steam 会把游戏标记为已安装，却什么也没下载（"0 mounted depots"）

空列表来自 Steam 的本地状态，而不是 `.lua`。在已追踪的案例中（Undertale，391540，2026 年 11 月），列表在整个 Steam 会话期间一直为空；Steam 对该游戏及其 depot 报告的所有权与能正常安装的游戏相同。删除 Steam 的应用信息缓存后，第一次尝试就解决了

这个缓存的位置取决于 Steam 版本：

- 较新的 Steam（见于 11.36.18.21，2026 年 12 月）：文件夹 `appcache\appinfo\`，拆分为 256 个文件 `appinfo_00.vdf` … `appinfo_ff.vdf`（magic `0x0756442A`）
- 较旧的 Steam：单个文件 `appcache\appinfo.vdf`。上述案例是在这种布局下追踪的

1. 完全退出 Steam（托盘图标 → 退出）
2. 把应用信息缓存移到一旁（即备份），并删除该游戏的 app manifest：
   ```powershell
   $cache = 'C:\Program Files (x86)\Steam\appcache'
   if (Test-Path "$cache\appinfo") { Move-Item "$cache\appinfo" "$cache\appinfo.bak" }
   if (Test-Path "$cache\appinfo.vdf") { Move-Item "$cache\appinfo.vdf" "$cache\appinfo.vdf.bak" -Force }
   Remove-Item 'C:\Program Files (x86)\Steam\steamapps\appmanifest_<appid>.acf' -ErrorAction SilentlyContinue
   ```
3. 启动 Steam。第一次启动会慢一些，因为 Steam 要重新下载应用信息
4. 安装游戏
5. 如果仍然失败，退出 Steam、重新启动后再试。单纯重启也成功过，但六次里只有一次

之后不要把旧的缓存放回去：那会把过期状态带回来。Steam 会自行重建它。在 Debug 版本中，每次被拒绝的调用都会在 `manifest.log` 中显示 `BuildDepotDependency: app <appid> returned 0 depots`

## 杀毒软件与 SmartScreen

AmethystTool 的工作方式是加载进 Steam 并在进程内安装 hook（通过 Microsoft Detours）。这正是杀毒软件启发式所查找的技术，因此**未签名的构建很可能被标记或隔离**——这是该技术固有的误报，而非恶意软件的证据。已观察到 Kaspersky、Defender 等会隔离刚构建出的 DLL。

### 如果你的杀毒软件删除或拦截了这些 DLL

排除这三个具体文件，而不是整个 Steam 文件夹——这样 Valve 放在那里的其他内容仍受实时扫描保护：

- `<Steam>\AmethystTool.dll`
- `<Steam>\dwmapi.dll`
- `<Steam>\xinput1_4.dll`

大多数杀毒软件的排除列表支持单个文件路径（不只是文件夹）；如果你的产品支持，优先使用文件路径的形式。如果某个构建已被隔离，先从隔离区恢复再添加排除项，或在排除这三个路径后重新构建。排除整个 Steam 根目录同样有效，且在多次重新构建之间更易维护，但它授予的信任比工具实际需要的更宽——如果杀毒软件支持，优先选择文件级排除。

Windows SmartScreen 可能在首次运行时发出警告，因为这些二进制文件未签名——对于自行构建、未签名的工具，这是预期行为（真正能消除该警告的方法见下方"代码签名"）。

### 代码签名

签名 DLL 并不会改变杀毒软件启发式所检测的内容（进程内 hook 看起来仍然一样），但可以让二进制文件可追溯到你本人，并且在使用合适证书类型的情况下，能随时间降低 SmartScreen 的阻力。

- **自签名证书（仅限个人使用）**——证明 DLL 在*你自己构建之后*未被篡改，但除非对方导入你的证书，否则不会被其他机器信任。主要用于检测本地构建是否损坏或被替换。
  ```powershell
  New-SelfSignedCertificate -Type CodeSigning -Subject "CN=YourName" -CertStoreLocation Cert:\CurrentUser\My
  signtool sign /sha1 <thumbprint> /fd SHA256 /t http://timestamp.digicert.com AmethystTool.dll dwmapi.dll xinput1_4.dll
  ```
  `signtool` 随 Windows SDK 一起提供；证书指纹由上面的 `New-SelfSignedCertificate` 命令输出。
- **公共代码签名证书**——由 DigiCert、Sectigo、SSL.com 等 CA 签发，默认即被其他机器信任。需要每年付费并通过身份验证；这是向他人分发构建版本的人需要做的决定，本项目无法替你完成。**标准（OV）证书*不会*立即消除 SmartScreen 警告**——微软 SmartScreen 的信誉是随时间/下载量累积的，与是否签名无关；只有 **EV（扩展验证）**证书才能获得即时信誉，而 EV 证书是更昂贵的等级，要求将密钥存储在硬件令牌/HSM 中。
- 无论哪种方式，为注入/hook 工具签名都**不能保证**杀毒软件停止标记它——启发式引擎针对的是*行为*（对其他进程执行 WriteProcessMemory、IAT/inline hook），有效签名只是众多信号之一，不能覆盖其他信号。

### 报告误报

如果你想让特定厂商停止标记你的构建，可以直接提交——提交清单和链接（Microsoft Defender、Kaspersky 等）见 [AV_WHITELIST.md](AV_WHITELIST.md)。

### 如果你不想添加任何排除项

只排除你自己构建或信任的文件。如果你不愿削弱防护，请改在隔离环境中运行本工具——参见 [TESTING.md](TESTING.md)。你可以在 [Steam 版本兼容性](#steam-版本兼容性)和[关于本分支](#关于本分支-amethyst)章节中审查本工具通过网络发送的确切内容。

## 构建

### 要求
- Windows 10/11
- CMake 3.20+
- 带有 MSVC（x64 工具链）的 Visual Studio 2022

### 运行时要求
- Steam 更新后首次启动需要访问 `cdn.jsdelivr.net`（或镜像链中的其他镜像）的出站 HTTPS（参见 [Steam 版本兼容性](#steam-版本兼容性)）。之后会缓存

### 快速构建
```powershell
build.bat
```

### 输出
- Debug：`build/Debug/AmethystTool.dll`、`build/Debug/dwmapi.dll`、`build/Debug/xinput1_4.dll`
- Release：`build/Release/AmethystTool.dll`、`build/Release/dwmapi.dll`、`build/Release/xinput1_4.dll`

## 免责声明
本项目仅供研究和教育目的使用。你负责遵守当地法律、平台服务条款和软件许可证。
