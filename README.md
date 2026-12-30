# PlexShell

纯 C 实现的仿 **Xshell 5** 风格 Windows SSH / Telnet / 串口终端（第一阶段：会话管理、多标签、分屏分组、复制粘贴、日志记录）。

- 语言：C17（MSYS2 UCRT64 / MinGW-w64）
- 界面：Win32 原生窗口 + 局部自绘（工具栏、标签栏、会话管理器、状态栏、分隔条），经典浅色桌面风格
- 终端：libvterm 0.3.3 内核 + Direct2D/DirectWrite 渲染（自研滚动缓冲、选区、IME、日志）
- SSH：libssh2 1.11.1 + OpenSSL 4（非阻塞收发、密码/公钥/键盘交互认证、主机密钥校验）
- Telnet：内置 Telnet 选项协商（NAWS 终端尺寸、TTYPE 终端类型 `xterm-256color`、ECHO/SGA/BINARY），无额外第三方依赖
- 串口：Win32 原生串口（`COMx`，也支持 `\\.\pipe\...` 命名管道），可配置波特率、数据位、停止位、校验与流控

完整设计说明见 [`docs/design.md`](docs/design.md)。

## 界面截图

主界面（左本地 Shell、右侧上下分屏，右下分组含两个标签，底部为快速命令栏与状态栏）：

![主界面](docs/screenshots/main.png)

会话管理器：

![会话管理器](docs/screenshots/sessions.png)

选项（常规页）：

![选项](docs/screenshots/options.png)

## 功能特性

- **连接管理**
  - 会话：工具栏 **会话** 按钮（或 `查看 → 会话 (Alt+O)`）弹出独立的“会话”窗口，按当前目录层级显示（只列出当前目录的直接子文件夹与其中的会话，文件夹行以 `..` 开头可回到上一级），支持双击进入文件夹 / 连接会话、把会话行拖到文件夹行或 `..` 上移动会话、右键菜单（连接/编辑/复制/移动到文件夹/删除），底部“启动时显示此对话框”复选框持久化到 `settings.ini` 的 `[General] ShowSessionsDialog=1`；窗口顶部工具栏从左到右为：“新建”（自绘文档加号图标）、“剪切”、“复制”、“粘贴”、“删除”、“属性”（自绘窗口加齿轮图标 + “属性”文字）、“打开会话文件夹”、“回到上一级目录”、“刷新目录”；均为自绘抗锯齿图标（不使用系统记事本图标）。剪切/复制把选中会话放入窗口内剪贴板，粘贴到当前目录（剪切为移动会话，复制为创建“名称 - 副本”新会话），删除带确认对话框，属性修改选中会话；未选中会话时剪切/复制/删除/属性禁用，剪贴板为空时粘贴禁用；不再在窗口左侧停靠显示面板。工具栏“会话”按钮右侧的小三角按钮可弹出目录树菜单（文件夹默认不展开，鼠标悬停展开子菜单；根目录会话直接列出，顶部另有“打开...”与“本地Shell”）
  - 会话属性对话框采用 Xshell 5 风格的紧凑左右双栏布局：左侧类别树（连接 → 用户身份验证 → 登录脚本、串口、SSH → 隧道 / 代理，以及终端 / 外观 / 日志记录），右侧为对应分组设置页；“连接”页包含“常规”分组（名称、协议（SSH / Telnet / 串口 (Serial)，默认 SSH）、主机、端口号带微调按钮、说明），不在对话框中填写文件夹（新建会话默认放入根目录，从文件夹右键“新建会话...”进入时放入该文件夹）；新建会话时“记住密码”默认勾选；新建时标题为“新建会话属性”并自动填入唯一默认名称
  - 按 `Alt+P`（或 `文件 → 会话属性`、右键链接栏中的会话）打开当前会话属性；`外观` 页的配色方案、字体、字号（可直接输入或从预设列表选择）与光标形状修改会立即应用到已打开的同一会话窗格，点击“确定”保存，取消则恢复原外观
  - Telnet 会话：在“连接”页把协议选为 `Telnet`（默认端口 `23`），无需用户名与认证配置，连接后状态栏显示 `TELNET host:port`
  - 串口会话：在“连接”页把协议选为 `串口 (Serial)`，无需主机、端口与用户名；在左侧“串口”页选择或直接输入端口（下拉框只列出系统当前可用的串口，如 `COM9`，来自注册表 `HARDWARE\DEVICEMAP\SERIALCOMM`；也可直接输入 `\\.\pipe\...` 命名管道路径），并设置波特率（默认 9600）、数据位（默认 8）、停止位（默认 1）、校验（默认无）与流控（默认无）；连接后状态栏显示 `SERIAL COM3 115200 8N1 状态`。`.xsh` 中的 `Protocol=SERIAL` 与 `[CONNECTION:SERIAL]` 字段（`BaudRate`/`DataBits`/`StopBits`/`Parity`/`FlowCtrl`/`ComPort`）与 Xshell 兼容
  - 快速连接：主机、端口、用户名、密码/键盘交互认证，可同时保存为会话
  - 三种认证方式：密码、公钥（`libssh2_userauth_publickey_frommemory`，支持 `.pub` 与口令）、键盘交互
  - 主机密钥校验：`known_hosts`（`SHA256:<base64>` 指纹），未知主机弹窗确认，密钥不匹配直接拒绝
  - **X11 转发（X DISPLAY）**：会话属性 → `连接 → SSH → 隧道` 勾选“转发X11连接到(X):”，在 `X DISPLAY(D):` 填写本机 X 服务器地址（默认 `localhost:0.0`，例如 Xming）。连接时向远端发送 x11-req（MIT-MAGIC-COOKIE-1），远端 X11 客户端（如 `xeyes`、`xclock`）的图形通过本地 TCP 端口（6000+显示号，`localhost` 优先连接 `127.0.0.1`）显示在本机 X 服务器；支持多个 X11 通道同时转发并在远端程序退出后自动关闭。`.xsh` 写入 `[CONNECTION:SSH] ForwardX11` / `Display`（`ForwardToXmanager=0`）
  - **TCP/IP 转移（SSH 端口转发）**：会话属性 → `连接 → SSH → 隧道` 页上半部为仿 Xshell 的“TCP/IP转移”列表（类型 / 侦听端口 / 目标 / 说明），下方 `添加(A)...`、`编辑(E)...`、`删除(R)` 按钮（双击条目或选中后点编辑修改规则）。「转移规则」对话框支持三种类型：**本地(把远程目标映射到本地)**（本机侦听 → 经远端连接目标主机）、**远程(把本地目标映射到远程)**（远端侦听 → 连接本机目标主机）、**动态(SOCKS5)**（本机 SOCKS4/4a/5 代理，目标主机/端口自动置灰；新建规则侦听端口默认 `1080`）；可设置源主机、侦听端口、仅接受本地连接、目标主机、目标端口与说明。规则在 SSH 连接建立后自动生效，多条规则与复制出的共享 SSH Channel 不会重复绑定；同一连接上的所有转发通道与终端共享底层 SSH 连接（非阻塞事件驱动中继）。`.xsh` 以 Xshell 兼容字段保存：`[CONNECTION:SSH]` 的 `FwdReqCount` 与 `FwdReq_<n>_{Incoming,Source,Port,LocalOnly,Host,HostPort,Description}`（`Incoming`：0=本地、1=远程、2=动态；动态规则按 Xshell 约定不保存目标主机/端口）。绑定失败（如端口被占用）或规则无效时在状态栏提示，不影响会话连接。已在真实 SSH 服务器验证本地/远程转发与 SOCKS4/4a/5（IPv4 与域名目标）
  - **SSH 通过代理连接**：会话属性 → `连接 → SSH → 代理` 页勾选“连接到代理服务器(C)”，选择代理类型（`SOCKS5`（含用户名/密码认证）、`SOCKS4`、`SOCKS4A`、`HTTP 1.1`），填写代理主机、端口、用户名与密码。连接 SSH/Telnet 时先连接代理并完成 SOCKS5（无认证或 RFC 1929 用户名/密码）、SOCKS4/4A 或 HTTP CONNECT 握手（支持 Basic 代理认证），再在隧道上建立 SSH 连接；支持取消与 15 秒握手超时，失败时给出具体阶段错误并包含代理与目标地址：区分“无法连接代理服务器/代理服务器拒绝连接”、“代理无响应/关闭”和“经由代理服务器连接目标超时/失败（rep=…/HTTP 状态码）”，便于判断是代理不通还是目标不通。`.xsh` 以 `[CONNECTION:PROXY]` 的 `StartUp=1/0` 与 `Proxy=host:port` 兼容标记，并在 `[PlexShell]` 保存 `ProxyType` / `ProxyHost` / `ProxyPort` / `ProxyUser` / `ProxyPass`（密码使用与 Xshell 兼容的加密，不落明文）；仅读取到 `StartUp=1` 与 `Proxy=host:port` 时按 SOCKS5 回退。代理配置仅对 SSH/Telnet 生效，串口会话忽略
  - **登录脚本（等待并发送 / 连接时运行脚本）**：会话属性 → `连接 → 用户身份验证 → 登录脚本`。勾选“执行以下等待并发送规则(X)”后，可用 `添加(A)...` / `编辑(E)...` / `删除(R)` / `上移(U)` / `下移(D)` 维护 Expect/Send 规则（最多 32 条，双击条目编辑；Expect 与 Send 均不能为空）；终端输出中出现 Expect 文本（大小写不敏感、可跨数据块）后自动向远端发送 Send 文本并回车，规则按顺序各触发一次，SSH / Telnet / 串口及复制出的共享 SSH Channel 均生效。勾选“连接会话时运行脚本(S)。”并选择脚本文件（UTF-8 或 UTF-16 LE BOM 文本；每行一条命令，空行与 `#` 开头行忽略，按约 150 ms 间隔逐条发送并回车），连接建立后自动执行；脚本读取失败时在状态栏提示。`.xsh` 以 Xshell 兼容字段保存：`[CONNECTION:AUTHENTICATION]` 的 `UseExpectSend`、`ExpectSend_Count`、`ExpectSend_Expect_<n>`、`ExpectSend_Send_<n>`、`UseInitScript`、`ScriptPath`（读取兼容 `ExpectSend_<n>_Expect` / `ExpectSend_<n>_Send` 旧写法，写回时删除超出当前条数的旧规则键）
  - 密码与私钥口令写入 `.xsh` 会话文件的 `Password=` / `Passphrase=` 字段，采用与 Xshell 5.1/5.2 兼容的加密（RC4 + SHA-256 完整性校验，密钥由当前 Windows 用户 SID 派生），不落明文；可读取 Xshell 5.1–7.0 加密的会话文件，并尽量保持原文件其他字段与未知节不变
- **多标签页**：标签栏切换、关闭、`+` 新建本地 Shell 终端、溢出滚动、双击空白新建；右键标签页提供“复制”（用当前会话配置重新建立连接）与“复制 SSH Channel”（复用当前 SSH 连接直接打开新通道，无需重新认证），双击标签页复制当前终端（SSH 已连接时优先复制 SSH Channel，否则回退为重新连接），复制出的新标签页紧挨原标签右侧插入；每个标签编号前显示连接状态圆点（绿色已连接、橙色连接中、蓝色认证/打开中、红色未连接或失败）；非当前标签有远端输出时状态变为蓝底白色叹号提醒，切换到该标签后恢复为连接状态圆点；标签标题始终按“序号 会话名”显示（不随远端 shell 标题变化）
- **窗口状态与会话恢复**：主窗口上次关闭时是否为最大化会保存到 `settings.ini` 的 `WindowMaximized`，下次启动按该状态最大化或还原；若关闭时仍有处于连接状态的 SSH/Telnet 会话，会记录到 `[RestoreSession.N]`，下次启动弹出“恢复会话”确认框列出这些会话，选择“是”逐个重新连接（首个恢复会话直接复用启动时的默认空标签，其余新开标签页；优先按会话 ID 匹配当前配置，找不到则按名称或快照字段建立临时会话），选择“否”则清空快照不再提示
- **工具 → 选项**：仿 Xshell 的“选项”对话框，含“常规”与“键盘和鼠标”两页。常规页可设置**会话文件夹路径**（存放 `.xsh` 会话文件的目录，修改后立即重载该目录中的会话；点“重置”恢复为默认数据目录）与**启动时打开的会话**（从已保存会话中选择，启动时自动按列表顺序打开，已打开的会话会跳过，首个会话复用默认空标签），以及 **ZMODEM 文件传输** 分组（启用/关闭自动识别 `rz`/`sz`、设置默认下载目录，留空或重置为 `文档\PlexShell\Downloads`）；键盘和鼠标页可打开“自定义按键对应”编辑器（组合键 + 菜单功能/发送字符串，支持查找、新建、编辑、删除、重置为默认），并设置鼠标中间按钮/右按钮点击行为（不执行任何操作 / 打开弹出菜单 / 粘贴剪贴板内容）、选中文本后自动复制到剪贴板、双击选词使用的分隔符
- **链接栏（Links）**：工具栏下方的链接栏显示 `Links` 文件夹中的会话（Xshell 的 Links 目录）；最左侧 Xshell 风格“小窗口+右箭头”按钮把当前会话加入链接栏（鼠标悬停显示“添加到链接栏”），会话窗口右键菜单也有“添加到链接栏”。添加到链接栏会把会话的 `.xsh` 文件**移动**到 `Links\` 目录（原目录不再保留该会话；同名冲突时自动追加序号）。链接项带书签图标，单击链接项连接会话，右键链接项弹出菜单（在新选项卡中打开 / 在新窗口中打开 / 删除 / 属性...），其中“删除”会删除 `Links\` 中的该 `.xsh` 文件；链接项可拖动排序，顺序会保存到 `settings.ini`（`[LinksBar.N]`），重启程序后保持；链接项超出链接栏宽度时，右侧显示一个小三角按钮，点击弹出菜单列出未能显示的其余会话，选择后在新标签页中打开
- **快速命令栏**：状态栏上方显示快速命令栏，可在 `查看 → 快速命令栏` 勾选显示或隐藏（默认显示）；双击空白处弹出“添加快速命令”对话框（名称可选、命令文本、发送时是否追加回车），每个按钮名称前显示序号（如 `1. 名称`，对应 `Ctrl+F1`），单击按钮或按 `Ctrl+F1`、`Ctrl+F2`… 依次触发第 1、2… 条命令并发送到当前活动终端（已连接会话或本地 Shell）；鼠标悬停按钮时提示命令内容与快捷键（如 `ifconfig(Ctrl+F1)`）；右键按钮可编辑/删除，命令与显示状态保存到 `settings.ini` 的 `[QuickCommand.N]`（最多 12 条）
- **本地 Shell**：新建的空标签、断开连接或远端退出后自动进入本地命令行（提示符 `[c:\~]$`），支持 `list` 查看保存的会话、`ssh <host> [port]` / `telnet <host> [port]` 直接连接（如 `ssh 192.168.23.6 61555`、`telnet 192.168.1.1 2323`，此时标签标题为 `IP:port`）、`ping [-n 次数] <host>` 测试主机是否可达（ICMP，默认 4 次，可加 `-w 超时毫秒`，Ctrl+C 取消）、`open`、`clear`、`help`、`exit` 等命令（`Ctrl+D` 也可退出本地 Shell）；命令行支持行内编辑、历史记录与粘贴。存在多个终端标签/分组时，`exit`/`quit`/`Ctrl+D` 只关闭当前终端所在的标签页，分组内最后一个终端退出时关闭该分组，仅当最后一个终端退出时才关闭窗口
- **命令行启动（Xshell 5 兼容）**：支持 `-url telnet://host:port` / `-url ssh://[user@]host:port` 与 `-newtab <标题>`，可直接作为 **GNS3** 设备 Console 命令使用（如 `"D:\apps\PlexShell\PlexShell.exe" -url telnet://%h:%p -newtab %d`）；若已有 PlexShell 窗口在运行，会在该窗口中新开一个标签页连接并激活窗口，而不是再开一个新窗口
- **外观配置**：配色方案（默认深色、XTerm、Campbell、Solarized Dark/Light、One Dark、Dracula、亮色）、终端字体、字体大小、光标形状与终端字符编码（UTF-8、GB18030、GBK、Big5、Shift_JIS、EUC-KR、ISO-8859-1、Windows-1252/1251、KOI8-R）按**每个会话**独立配置，保存在各 `.xsh` 会话文件中（会话属性对话框 → `外观` 页；纯 Xshell 文件未写外观时继承全局默认，编码读取/写入 `[TERMINAL] CodePage`）；同一窗口内的不同会话/分屏窗格可各自使用不同配色、字体与字号。工具栏的 **配色方案 / 编码 / 字体大小** 下拉按钮可直接为当前会话切换（配色/编码为带勾选菜单；字体大小按钮在按钮下方弹出仿 Xshell 的“更改字体”下拉小窗口（无标题栏，仅并排两个下拉框：左侧等宽字体名、右侧可编辑字号；可直接输入 6–200，预设字号为 `6–12` 逐个递增、`14–28` 逐个 +2、`36/48/72` 成倍增大；选择或输入即生效，点击窗口外其他位置或按 Esc 关闭）；修改立即生效并写回会话文件，本地 Shell 的配色/字体/字号写回 `settings.ini`，编码按钮在无会话的本地 Shell 上禁用）。新建会话的默认字号固定为 9；`settings.ini` 的 `[General]` 中配色/字体/光标作为新建会话的初始值、`FontSize` 供本地 Shell 使用（不再提供“工具 → 外观”菜单）
- **分屏分组**：工具栏/菜单的左右/上下分屏把工作区拆分为多个分组（最多 16 个分组，分组间由可拖动的分隔条分隔，双击居中）；每个分组拥有自己的标签栏，一个分组内可以有多个终端标签页（每个标签一个终端窗格，`+` 在当前分组新建标签）；每个标签有自己的编号、连接状态圆点和未读提醒；标签可拖动：在同一标签栏内拖动调整顺序，拖到另一分组的标签栏或终端区域则移入该分组，拖到分组终端区中线另一侧（左/右/上/下）则在该侧新建一个只包含该终端的分屏分组（拖动时始终显示半透明蓝色预览块，标示新分组将占据的目标半区）；快捷命令栏全局共用一个，始终发送到当前活动终端；关闭/退出一个终端只影响该终端，分组内最后一个终端关闭时移除该分组
- **复制粘贴**：鼠标选区（单击清除、拖动、双击选词、三击选行、边缘自动滚动）、`Ctrl+Insert` / `Ctrl+Shift+C` 复制、`Shift+Insert` / `Ctrl+V` 粘贴、`Ctrl+C` 发送中断、`Ctrl+Shift+A` 全选、右键菜单
- **终端查找**：`编辑 → 查找...`、工具栏 **查找** 按钮或 `Ctrl+F` 打开仿 Xshell 5 的紧凑非模态“查找”窗口（打开后可继续点击、输入操作后面的终端，窗口保持置顶可用；再次按 `Ctrl+F` 回到输入框并全选）：可编辑下拉框保留最近 16 条查询历史，方向单选“向上 / 向下”，选项“区分大小写 / 正则表达式”（正则支持 `.` `*` `+` `?` `[]` `[^]` `^` `$` `\d` `\w` `\s` 与 `|`），“查找下一个”在输入为空时禁用、回车即查找；搜索范围覆盖回滚缓冲与跨软换行文本；所有匹配以黄色高亮、当前匹配以橙色高亮并自动滚动到可见位置；`F3` / `Shift+F3` 使用上次查询继续向下 / 向上查找（窗口内 `F3` 同样生效）；菜单 **清除查找标记** 清除当前窗格高亮
- **命令执行完成提醒**：在终端里执行长任务前或执行中，通过工具栏 **提醒** 按钮、**工具 → 命令执行完成后提醒**（或标签页/终端右键菜单勾选）为当前终端一次性启用提醒（每个终端独立，可同时为多个终端启用；状态栏显示“命令执行中，完成后提醒”/“已启用命令完成提醒，等待命令执行”）。默认使用 **提示符匹配** 检测命令完成（内置常见提示符正则并支持自定义多条正则；匹配到提示符后默认延迟 2 秒，期间无新输出即判定完成，可在 **工具 → 选项 → 通知** 调整）；也可在会话属性 → 终端页改为 **注入 Shell Integration 脚本（OSC 133）** 方式。命令完成时在屏幕右下角弹出置顶提醒（显示终端标题、退出码与耗时；8 秒自动关闭，鼠标悬停暂停计时，点击弹窗切换到对应终端并恢复主窗口，点击右上角关闭按钮仅关闭弹窗）；连接断开时自动清除该终端的提醒
- **日志记录**：TXT 与 HTML（带 SGR 颜色、时间戳）两种格式；点击工具栏/菜单 **日志** 按钮弹出保存对话框（默认路径为程序目录下的 `logs`，默认文件名按会话中配置的模板展开，如 `%n_%Y-%m-%d_%t.log`），可直接确定或改选目录/文件名；会话属性中可设置自动记录、文件模板、覆盖、时间戳、终端代码与启动时选择路径；日志按钮在记录中会高亮为绿色并带红色记录点
- **ZMODEM 文件传输（rz / sz）**：SSH/Telnet/串口会话自动识别远端 `sz <文件>`（下载到本地）与 `rz`（从本地上传）发起的 ZMODEM 传输；下载时弹出目录选择框（默认目录可在 **工具 → 选项 → 常规** 设置，默认为 `文档\PlexShell\Downloads`），上传时弹出文件多选对话框，也可以把文件从资源管理器直接拖到终端窗口（主窗口任意位置均可），PlexShell 会自动向远端 shell 发送 `rz` 并用拖入的文件开始上传，不再弹出文件选择对话框（拖入的文件夹会被忽略；未连接、正在传输或禁用 ZMODEM 时给出提示）；传输期间不污染终端与日志，状态栏第四段实时显示文件名、百分比与进度，完成后显示“ZMODEM 接收完成：N 个文件 / ZMODEM 上传完成：N 个文件”（绿色），取消/失败显示橙色提示；按 `Ctrl+C` 或在选择对话框点击取消会发送 ZMODEM 取消序列并中止传输，传输期间普通键盘输入被抑制
- **外部 Xftp 集成（SFTP）**：仅对 SSH 会话提供，通过已安装的 **Xftp 5+** 一键打开当前会话的 SFTP 文件传输窗口，无需再次输入用户名密码；密码不会出现在命令行，而是使用与 Xshell 兼容的加密写入临时 `.xfp` 会话文件后以文件参数启动 Xftp，临时文件约 12 秒后自动删除
- **终端体验**：256 色与真彩色、CJK 宽字符、回滚缓冲（默认 2000 行，滚轮/滚动条拖动翻阅，备用屏下滚轮转发为上下方向键）、备用屏、软换行复制、光标、选区高亮、滚动条
- **输入与交互**：中文 IME 内联组合预览与候选窗跟随、鼠标上报（SGR 1006 等，按住 `Shift` 可强制本地选择）、字号缩放（`Ctrl+加号/减号/0`、`Ctrl+滚轮`）；工具栏按钮悬停时显示功能名称与快捷键提示
- **DPI**：Per-Monitor V2，多显示器缩放变化时自动重建字体与重排

## 界面布局

```
┌ 标题栏（会话标题 - PlexShell）────────────────────────────────────────┐
│ 文件  编辑  查看  工具  标签页  帮助                                   │ 菜单栏
├ [新建] | [会话 ▾][左右分屏][上下分屏] | [复制][粘贴][查找] | [配色 ▾][编码 ▾][字号 ▾] | [日志][提醒][Xftp][断开] ┤ 工具栏
├ [ 1 新会话 × ][ 2 新会话 × ][ + ]   │ [ 1 新会话 × ][ + ]            ┤ 分组标签栏（每组独立）
├────────────────────────────────────┼─────────────────────────────────┤
│ 分组 1（可包含多个终端标签）        │ 分组 2（可包含多个终端标签）     │
│  PlexPane + Direct2D                │  PlexPane                       │
│  ← PlexSplitter 拖动调整  →         │                                 │
│                                                                      │
├──────────────────────────────────────────────────────────────────────┤
│ [快速命令 1][快速命令 2] ...（全局共用，双击空白处添加，Ctrl+F1 起触发）│ 快速命令栏
│ ● SSH2 user@host:port 状态   尺寸: 列x行   日志: 关闭   PlexShell 0.1  │ 状态栏
└──────────────────────────────────────────────────────────────────────┘
```

## 依赖

需要 **MSYS2 UCRT64** 环境（Windows 10/11 x64）：

```bash
pacman -S --needed \
  mingw-w64-ucrt-x86_64-gcc \
  mingw-w64-ucrt-x86_64-cmake \
  mingw-w64-ucrt-x86_64-ninja \
  mingw-w64-ucrt-x86_64-libssh2 \
  mingw-w64-ucrt-x86_64-openssl \
  mingw-w64-ucrt-x86_64-libvterm
```

运行期需要对应的 MinGW DLL（`libvterm-0.dll`、`libssh2-1.dll`、`libcrypto-4-x64.dll`、`libgnutls-30.dll` 等），构建脚本会在配置 `PLEX_MINGW_BIN` 后自动复制到可执行文件同目录。

## 构建与运行

在 MSYS2 UCRT64 终端（或已把 `/ucrt64/bin` 加入 `PATH` 的 shell）中执行：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_RC_COMPILER=windres \
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 \
  -DPLEX_MINGW_BIN=C:/msys64/ucrt64/bin

cmake --build build
```

生成物位于 `build/`：

- `build/PlexShell.exe` —— 主程序（直接双击或运行）
- `build/plex_tests.exe` —— 单元测试

> `CMAKE_PREFIX_PATH` 与 `PLEX_MINGW_BIN` 请替换为本机 MSYS2 UCRT64 的实际路径。

运行单元测试：

```bash
./build/plex_tests.exe
# 期望输出：plex_tests: 985 checks, 0 failures
```

## 发布版本

推送 `v*` 标签（如 `git tag v0.1.1 && git push origin v0.1.1`）后，GitHub Actions（`.github/workflows/release.yml`）会在 `windows-latest` 上通过 MSYS2 UCRT64 编译并运行单元测试，然后自动创建 GitHub Release，附带 `PlexShell-<标签>-win64.zip`（含 `PlexShell.exe`、运行期 DLL 与 `README.md`）及 SHA256 校验文件；含 `-` 的标签（如 `v0.2.0-beta1`）会标记为预发布。分支推送与 PR 只编译、测试和上传 Actions 构建产物，不会发布 Release。

## 使用说明

### 快速开始

1. 启动 `PlexShell.exe`，窗口不显示左侧面板，终端区域占满整个窗口；新标签页默认显示本地 Shell（提示符 `[c:\~]$`）。
2. 点击工具栏/查看菜单的 **会话** 弹出会话窗口并双击已有会话连接（选中会话后按 `Delete` 键可删除，与点击删除按钮相同需确认；选中文件夹或 `..` 行时忽略），或点击“会话”右侧的小三角按钮直接从目录树菜单连接会话（文件夹悬停展开），或在本地 Shell 输入 `list` 查看会话、`ssh <host> [port]` 直接连接；也可点击工具栏 **新建** 创建会话（快速连接在 `文件 → 快速连接`，`Alt+Q`）。若当前终端正处于本地 Shell（未连接或已断开），打开会话会直接复用当前终端，不会新开标签页。
3. 首次连接未知主机会弹出指纹确认框，确认后写入 `known_hosts`；密码/口令/键盘交互按提示在弹窗中输入。

### 命令行参数（GNS3 / Xshell 兼容）

兼容 Xshell 5 风格的常用启动参数，可直接配置为 GNS3 设备 Console 命令：

```text
"D:\apps\PlexShell\PlexShell.exe" -url telnet://%h:%p -newtab %d
```

- `-url <地址>`：要连接的目标。支持 `telnet://host[:port]`（默认端口 23，协议 Telnet）与 `ssh://[user@]host[:port]`（默认端口 22，协议 SSH，SSH 时未指定的用户名/认证等沿用名为 `default` 的会话，否则使用当前 Windows 用户名与密码认证）；协议名不区分大小写，IPv6 写作 `telnet://[::1]:5000`，也可以不写 `-url` 直接传入 `telnet://...` / `ssh://...`。
- `-newtab <标题>`：把启动后首个标签页的会话名设为指定标题（如 GNS3 的 `%d` 设备名），标签栏和窗口标题显示该名称；未指定时使用 `host:port`。
- `-profile <会话ID>`：直接连接会话目录中 `[PlexShell] Id` 为该 `id` 的已保存 `.xsh` 会话（链接栏“在新窗口中打开”使用该参数启动新窗口）；不影响带 `-url` 的转发规则。
- 也支持 `-url=<地址>`、`-newtab=<标题>`、`-new-tab` 写法以及 `/url`、`/newtab`、`/profile` 前缀；未知参数忽略。参数顺序任意。
- **复用已有窗口**：如果已有 PlexShell 窗口在运行，带 `-url` 的启动（包括 GNS3 连续打开多台设备 Console）会把连接请求转发给已有窗口，在其标签栏中新开一个标签页并切换过去，同时激活/还原已有窗口，启动进程随即退出；没有已有窗口时在首个标签页中连接（标签名为 `-newtab` 标题或 `host:port`）。不带任何参数的启动仍保持原行为（打开新窗口）。
- 以命令行方式打开的会话是临时会话，不会写入会话目录；若地址无效会弹出提示并正常进入本地 Shell（不会转发给已有窗口）。

### 本地 Shell

断开连接、远端 shell 退出（如输入 `exit`）或连接失败后，窗格会自动退回本地 Shell，可继续输入命令；新建的空标签页也直接进入本地 Shell。

| 命令 | 说明 |
| --- | --- |
| `list`（`ls`） | 按文件夹/名称/主机/协议/用户名列出已保存的会话 |
| `ssh [user@]host [port]` | 直接 SSH 连接主机。不遍历已保存会话：命令行指定的端口/用户名优先，未指定的参数沿用名为 `default` 的会话中的设置（端口、用户名、密码/密钥、认证方式、外观、日志等）；未配置 `default` 会话时使用默认端口 22、当前 Windows 用户名与密码认证（认证时弹窗提示）。例如 `ssh 192.168.23.6`、`ssh user@192.168.23.6 61555`。此方式连接的标签页标题为 `IP:port` |
| `telnet <host> [port]` | 直接 Telnet 连接主机（`protocol=telnet`），未指定端口时默认 `23`。例如 `telnet 192.168.1.1 2323`。此方式连接的标签页标题为 `IP:port`，状态栏显示 `TELNET host:port` |
| `ping [-n 次数] [-w 超时毫秒] <host>` | 使用 ICMP 测试主机是否可达（仅 IPv4），默认发送 4 次、每次超时 1000 ms；支持 `-n`（或 `-c`）1–50 次、`-w` 100–10000 ms，输出类似 Windows `ping` 的回复时间、TTL 与统计信息；ping 期间按 `Ctrl+C` 可取消，完成后自动返回提示符 |
| `open <名称\|序号>` | 连接已保存的会话（名称不区分大小写） |
| `new` | 打开“新建会话属性”对话框 |
| `reconnect` | 重新连接当前窗格最近一次连接的会话 |
| `clear`（`cls`） | 清除本地 Shell 屏幕 |
| `quit` / `exit` | 关闭当前标签页（仅剩一个标签时退出 PlexShell） |
| `help` / `?` | 显示命令帮助 |

本地 Shell 支持 `Backspace`/`Delete`、左右方向键、`Home`/`End` 行内编辑，上下方向键浏览历史命令，`Ctrl+C` 取消当前行，`Ctrl+L` 清屏，以及标准粘贴快捷键。

密码认证失败时（无论是通过 `ssh` 命令连接，还是打开已保存会话），窗格不会直接结束，而是在本地 Shell 中显示类似 Linux `ssh` 的重试提示：`Permission denied, please try again.` 与 `user@host's password:`；输入密码时不回显，回车后使用该密码重新连接，再次失败会重新提示；按 `Ctrl+C` 或 `Esc` 取消并回到普通本地 Shell 提示符。

### 快捷键

快捷键默认绑定保存在 `settings.ini` 的 `[KeyBinding.N]` 中，可在 **工具 → 选项 → 键盘和鼠标 → 编辑** 中自定义（菜单功能或发送字符串）；下表为默认值。

| 快捷键 | 功能 |
| --- | --- |
| `Ctrl+Insert` / `Ctrl+Shift+C` | 复制选区 |
| `Ctrl+C` | 向远端发送 `^C`（本地 Shell 中取消当前行；可在按键对应中另行绑定为复制） |
| `Shift+Insert` / `Ctrl+V` / `Ctrl+Shift+V` | 粘贴（换行逐行发送执行，与 Xshell 行为一致） |
| `Ctrl+A` | 向远端发送 `^A`（本地 Shell 中移到行首） |
| `Ctrl+Shift+A` | 全选当前屏幕 |
| `Ctrl+F` | 打开查找窗口（非模态，可继续操作终端；已打开时聚焦输入框） |
| `F3` / `Shift+F3` | 查找下一个 / 向上查找（使用上次查找内容与选项） |
| `Ctrl+T` / `Ctrl+Shift+F4` | 新建 / 关闭标签页 |
| `Ctrl+Shift+R` | 重新连接当前终端 |
| `Ctrl+F1`…`Ctrl+F12` | 触发快速命令栏第 1…12 条命令 |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 下一个 / 上一个标签页 |
| `Alt+1`…`Alt+9` | 切换到指定编号的标签页（编号见标签标题前的数字） |
| `Alt+N` / `Alt+Q` / `Alt+P` | 新建会话 / 快速连接 / 当前会话属性 |
| `Alt+O` / `Alt+T` / `Alt+B` / `Alt+U` / `Alt+K` | 打开会话窗口 / 切换工具栏 / 标签栏 / 状态栏 / 快速命令栏 |
| `Alt+H` / `Alt+V` / `Alt+W` | 左右分屏（新建分组）/ 上下分屏（新建分组）/ 关闭当前终端标签页 |
| `Alt+L` / `Alt+D` / `Alt+R` | 日志记录 / 断开连接 / 重新连接 |
| `Alt+X` / `Alt+A` | 退出 / 关于 PlexShell |
| `Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` / `Ctrl+滚轮` | 放大 / 缩小 / 重置终端字号 |
| `Shift+PageUp` / `Shift+PageDown` | 回滚缓冲翻页 |
| `Alt+键`（未分配给菜单的键） | 发送 `ESC` + 字符；以上菜单快捷键优先，不拦截 `Alt+F4`、`Alt+Space`、`Alt+Tab` 等系统快捷键 |
| 其他 `Ctrl+字母` | 发送对应控制字符（`^A`…`^Z`） |
| 方向键、`F1`–`F12`、`Home/End/Ins/Del/PgUp/PgDn`、`Enter/Tab/Backspace/Esc` | 交由 libvterm 按远端终端模式编码 |

### 鼠标操作

- 左键拖动选择文本；双击按“分隔符”设置选词；三击选整行（长行折行时选中完整逻辑行）；可在选项中开启“选中文本后自动复制到剪贴板”
- 右键打开上下文菜单（复制/粘贴/全选/查找/清除查找标记/新建标签页/分屏/关闭窗格/日志/断开/重连/用 Xftp 打开/关闭标签页）；可在选项中改为粘贴剪贴板内容或不执行任何操作
- 标签栏：拖动标签可在同一分组内调整顺序、拖到另一分组即移入该分组、拖到目标分组终端区中线另一侧（左/右/上/下）即在该侧新建包含该终端的分屏分组（拖动全程显示半透明蓝色预览块，标示新分组将占据的目标半区；悬停在标签栏时预览整块终端区）；双击 `+` 以外空白处新建本地 Shell 标签
- 中键默认不执行任何操作，可在选项中设为打开上下文菜单或粘贴剪贴板内容（远端开启鼠标上报时中键仍转发给远端）
- 链接栏中右键单击会话项打开该会话属性对话框
- 滚轮滚动回滚缓冲（光标位于哪个窗格就滚动哪个窗格，不要求该窗格拥有键盘焦点）；拖动右侧滚动条滑块可快速定位，点击轨道上下翻页
- 远端处于备用屏（如 `less` / `vim` 等分页或全屏程序）时，滚轮会按 3 行/格发送上下方向键，便于上下翻阅
- 远端开启鼠标上报（如 vim / htop / tmux）时鼠标事件转发给远端，按住 `Shift` 可临时强制本地选择与滚轮滚动

### 登录脚本（等待并发送 / 连接时运行脚本）

- 会话属性 → **连接 → 用户身份验证 → 登录脚本**：勾选 **执行以下等待并发送规则(X)** 后启用 Expect/Send 列表；点击 **添加(A)...** 打开“等待并发送规则”对话框，填写等待文本与发送文本（均必填），列表中双击条目或点击 **编辑(E)...** 修改，**删除(R)** 移除，**上移(U)** / **下移(D)** 调整顺序
- 匹配规则：PlexShell 在 SSH / Telnet / 串口及共享 SSH Channel 的终端输出流中按顺序匹配每条规则的 Expect 文本（大小写不敏感、允许跨多次接收到达），命中后自动发送对应 Send 文本并追加回车（Send 本身以 `\r` 或 `\n` 结尾时不再重复追加）；每条规则只触发一次，全部触发后停止匹配
- 连接脚本：勾选 **连接会话时运行脚本(S)。** 并选择脚本文件（`...` 浏览），连接建立后逐行读取脚本并发送命令（每行末尾自动回车，间隔约 150 ms，空行与 `#` 开头注释行会被跳过）；脚本可按 UTF-8、UTF-8 BOM 或 UTF-16 LE BOM 保存；读取失败时状态栏显示提示但不影响连接
- 保存：规则与脚本开关/路径保存在会话的 `.xsh` 文件中（`UseExpectSend` / `ExpectSend_Count` / `ExpectSend_Expect_<n>` / `ExpectSend_Send_<n>` / `UseInitScript` / `ScriptPath`），可在 Xshell 兼容会话中读取旧写法 `ExpectSend_<n>_Expect` / `ExpectSend_<n>_Send`

### ZMODEM 文件传输（rz / sz）

- **下载（远端 `sz`）**：在远端 shell 执行 `sz file1 file2 ...`，PlexShell 检测到 ZMODEM 初始化帧后弹出“选择 ZMODEM 下载目录”（初始为上次选择的下载目录，未选择过时为选项里的默认目录 `文档\PlexShell\Downloads`；再次选择其他目录后会被记住为下次默认下载目录，与上传目录分别记忆），点击确定即开始接收；收到文件保存在所选目录，重名时自动追加 ` (1)`、` (2)` 等序号
- **上传（远端 `rz`）**：在远端 shell 执行 `rz`，PlexShell 弹出多选文件对话框（初始为上次上传文件所在的目录，未选择过时为系统默认位置；选择其他目录后会被记住为下次默认上传目录），选择一个或多个本地文件后开始上传
- **进度与速度**：传输时弹出非模态进度窗口，显示当前文件名、进度条、已传输/总字节数、百分比与实时速度（B/s、KB/s、MB/s），状态栏右侧同步显示进度文本；完成后显示完成信息与文件数。窗口内提供“传输完成后自动关闭此窗口(C)”复选框，勾选后立即保存到配置（`settings.ini` 的 `[Zmodem] CloseOnDone`，默认不勾选），传输结束后自动关闭该窗口；下次打开传输窗口时回显上次的勾选状态。上传/下载均可在窗口中点击“取消”（等同 `Ctrl+C`）中止传输。下载时窗口提供“打开所在文件夹”按钮，可随时在资源管理器中打开目标目录，完成后仍可点击
- **取消**：在目录/文件选择对话框点击取消，或传输过程中按 `Ctrl+C`/点击进度窗口“取消”，PlexShell 会向远端发送标准 ZMODEM 取消序列并恢复终端；断线时自动中止传输
- **失败/取消后的残留数据**：下载写盘失败或传输被取消后，远端 `sz` 可能忽略取消继续发送剩余数据；PlexShell 会在后台排空剩余的 ZMODEM 数据（不再转发到终端和日志），直到对端结束或超时，因此不会出现满屏二进制乱码；完成阶段即使对端丢失末尾 `OO` 握手字节，也会在收到首个普通输出（如 shell 提示符）或短超时后正常结束并保留该输出
- **开关与默认目录**：**工具 → 选项 → 常规 → ZMODEM 文件传输** 可关闭自动识别（关闭后 `rz`/`sz` 的控制帧会按普通输出显示）并可修改默认下载目录；`settings.ini` 的 `[Zmodem]` 对应 `Enabled`、`Dir`（下载上次目录，空=默认下载目录）、`UploadDir`（上传上次目录，空=系统默认）；`CloseOnDone` 由传输窗口内的复选框控制并记住
- 传输期间终端与日志不会混入 ZMODEM 二进制数据，键盘输入被抑制（仅响应 `Ctrl+C` 取消）；需要远端已安装 `lrzsz`（提供 `sz`/`rz` 命令）

### 用 Xftp 打开（SFTP 文件传输）

- 入口：工具栏 **Xftp** 按钮（双向箭头图标，仅当前窗格为 SSH 会话时启用）、**工具 → 用 Xftp 打开**、标签页右键菜单或终端右键菜单的“用 Xftp 打开(&X)”；Telnet、串口与本地 Shell 不可用（菜单置灰并提示）
- 需要本机已安装 **Xftp 5 或更高版本**（自动从注册表 `App Paths\Xftp.exe`、`NetSarang\Xftp\<版本>` 与 Program Files 查找 `Xftp.exe`），无需在 PlexShell 中再次输入用户名密码（使用会话中已保存的密码）
- 不会把密码放到命令行：PlexShell 将连接参数写入 `%TEMP%\PlexShell\xftp\<唯一目录>\<会话名>.xfp` 临时会话文件（`Password=` 使用与 Xshell 兼容的加密），再以 `Xftp.exe "<临时文件>"` 启动 Xftp；Xftp 读取后约 12 秒自动删除该临时文件（程序退出时立即清理，启动时清理超过 1 小时的残留）；失败时弹出提示说明原因
- 限制：仅支持密码认证（使用已保存的密码）；未保存密码、公钥认证或键盘交互认证的会话不传密码，由 Xftp 自行弹出登录提示（Xftp 5 对 `.xfp` 的公钥认证支持有限，本功能不写入密钥）

### 命令执行完成提醒（提示符匹配 / OSC 133）

- 启用方式：工具栏 **提醒** 按钮、**工具 → 命令执行完成后提醒** 菜单项、标签页右键菜单或终端右键菜单的“命令执行完成后提醒(&N)”（也可在 **工具 → 选项 → 键盘和鼠标 → 自定义按键对应** 中为其绑定快捷键）；再点一次取消。每个终端独立，可为多个正在运行长任务的终端同时启用；连接断开后自动复位。启用时工具栏按钮显示为暖色高亮并带红点（菜单项带勾选、状态栏显示提示）
- 检测方式（**会话属性 → 终端 → 命令执行完成检测**，按会话保存于 `.xsh` 的 `[PlexShell]` 节 `CmdDetectMode`；默认“提示符匹配”，旧会话/未设置时也使用提示符匹配）：
  - **提示符匹配（默认）**：在终端中按回车发送非空命令时记为命令开始；每次终端输出后，用内置常见提示符规则与自定义正则匹配当前光标所在行的整行文本（忽略行尾空白与 ANSI 颜色）。匹配到提示符后进入延迟确认（默认 2 秒），延迟期间只要收到新的输出就重置计时；延迟结束仍无新输出则判定命令完成并弹出提醒（退出码未知，耗时从回车到最近一次匹配到提示符）。适用于任意 Shell 或提示符，无需修改远端配置；缺点是输出中恰好出现疑似提示符且随后长时间无输出时可能误判。命令完成或在提示符处继续输入新命令时，待确认的上一命令会立即结束
  - **内置提示符规则**：`user@host:~#` / `user@host:~$` / `user@host:~%` / `user@host ~>`、`[user@host dir]#` 或 `[user@host dir] $`、`host:~$`、`C:\Users\name>`、`PS C:\Users\name>`、带 `(venv)` 等括号前缀的提示符、以及单独的 `#` / `$` / `%` / `>` 提示符
  - **自定义正则**：在 **工具 → 选项 → 通知 → 提示符匹配** 中每行填写一个正则（与内置规则同时启用），匹配整行提示符；支持 `^ $ . * + ? [...] [^...] \s \d \w` 与顶层 `|`（不支持括号分组和 `{}` 重复次数）。延迟确认秒数（0–30，默认 2）也在此设置，对应 `settings.ini` 的 `[Notify]` 节 `PromptDelaySec`、`PromptRegexes`（多行以 `\n` 转义保存）
  - **注入 Shell Integration 脚本（OSC 133）**：在会话属性中选择此方式（保存为 `CmdDetectMode=osc133`）后，连接成功时会自动向 bash/zsh 注入一行引导命令（前置空格避免进入命令历史；bash 在 `PROMPT_COMMAND` 前挂勾子输出 `133;D;$?` 并设置 `PS0` 输出 `133;C`，zsh 注册 `precmd_functions`/`preexec_functions`）；引导命令在远端 TTY 的回显由 PlexShell 在渲染前过滤掉（包括 readline 折行重复字符，以及命令在提示符就绪前排队时由 TTY 与行编辑器产生的重复回显），终端画面不出现这行命令。同时被动扫描 `ESC ] 133;C`（命令开始）、`ESC ] 133;D[;退出码]`（命令结束），可提供准确退出码与耗时；若远端 Shell 不是 bash/zsh、或启动脚本覆盖 `PS0`/`PROMPT_COMMAND`（如只读系统配置），则可能不生效
  - 手动配置：选择 OSC 133 方式时，远端 Shell 也可自行配置输出 OSC 133 序列（例如主流发行版的 bash/zsh/fish Shell Integration 配置，或在 `PROMPT_COMMAND` / `precmd`、`preexec` 中按约定输出 `133;A`、`133;B`、`133;C`、`133;D;$?`）
- 提醒弹窗固定在主窗口所在显示器工作区的右下角（多个终端同时完成时自下而上堆叠，最多同时显示 8 个）：显示终端标题、退出码与命令耗时；默认 8 秒无操作自动关闭（鼠标悬停时暂停计时并显示“点击切换到该终端”），点击弹窗切换到对应终端并激活主窗口，点击右上角 × 仅关闭弹窗；退出码为 0 时左侧色条为绿色，非 0 为红色。可在 **工具 → 选项 → 通知** 中切换为手动关闭（保持显示直到点击关闭按钮）并设置自动关闭时间（1–300 秒），对应 `settings.ini` 的 `[Notify]` 节 `AutoClose`、`TimeoutSec`

### 日志记录

- 工具栏 **日志** 按钮或菜单 **工具 → 日志记录**：未记录时点击弹出“选择日志文件”保存对话框，默认目录为程序目录下的 `logs`（如 `D:\apps\PlexShell\logs`），默认文件名按会话属性中配置的模板展开；直接点击“保存”即按该路径开始记录，也可改选其他目录/文件名。再次点击按钮停止记录
- 日志按钮启用时显示为绿色高亮并带红色记录点（菜单项带勾选、状态栏显示“日志: 记录中”），未启用时为普通外观
- 会话属性 → **日志记录** 页（仿 Xshell）：文件路径模板（`%n` 会话名称、`%Y` 年、`%m` 月、`%d` 日、`%t` 时间，可按 `...` 选择路径）、文件已存在时覆盖、连接时开始日志记录、开始记录时选择文件路径、添加时间戳、包括终端代码；模板以 `.html` 结尾时记录为带颜色的 HTML，否则为 TXT
- 默认目录 `[程序目录]\logs`；模板中填写完整路径（含盘符或反斜杠）时按该路径保存

### 终端查找

- `Ctrl+F`、工具栏 **查找** 或 `编辑 → 查找...` 打开仿 Xshell 5 的“查找”窗口（非模态，保持打开时仍可正常点击/输入后面的终端；再次按 `Ctrl+F` 会回到输入框并全选内容）
- 输入查找内容后点击 **查找下一个**（或回车），在活动窗格的回滚缓冲与屏幕中搜索；方向单选 **向上**（默认）/ **向下**；可勾选 **区分大小写** 或 **正则表达式**；输入为空时“查找下一个”禁用
- 所有匹配以黄色高亮，当前匹配以橙色高亮并自动滚动到可见位置；按 `F3` / `Shift+F3` 或编辑菜单“查找下一个 / 向上查找”使用上次查询继续查找，菜单“清除查找标记”清除高亮
- 查找内容（合并软换行的逻辑行）、大小写与正则匹配由终端内核 `term_find` 完成；升级旧版 `settings.ini` 时会自动补上 `Ctrl+F` / `F3` / `Shift+F3` 默认绑定（不覆盖已有自定义绑定）

## 配置文件与数据路径

会话采用“一个主机一个 `.xsh` 文件、子目录即文件夹”的布局，可直接指向复制出来的 Xshell 会话目录（例如 `D:\kanbox\D.B\PlexShell_office_thx`）。默认会话目录为 `%APPDATA%\PlexShell\`（可用 `PLEXSHELL_DATA_DIR` 覆盖整个数据目录），也可在 **工具 → 选项 → 常规 → 会话文件夹路径** 中指定其他目录。

| 文件 | 路径 | 说明 |
| --- | --- | --- |
| `<名称>.xsh` / `<文件夹>/<名称>.xsh` | `<会话目录>`（默认 `%APPDATA%\PlexShell\`） | 每个会话一个文件，文件名为会话名称；子目录即会话管理器中的文件夹（支持多级，如 `qn/other`）；`Links\` 子目录为链接栏；`folder.ini` 仅用于标记文件夹（`[State] Expanded=1`），不会作为会话加载 |
| `folder.ini` | 各会话文件夹内 | 文件夹标记；新建文件夹时写入，删除空文件夹时一并删除 |
| `settings.ini` | `<会话目录>`（默认 `%APPDATA%\PlexShell\`，指定会话文件夹后随会话目录走） | 全局设置（UTF-8、CRLF），节包括 `[General]`、`[Zmodem]`、`[KeyBinding.N]`、`[QuickCommand.N]`、`[StartupSession.N]`、`[RestoreSession.N]` |
| `session_dir.txt` | `%APPDATA%\PlexShell\session_dir.txt`（默认数据目录） | 记录当前生效的会话目录绝对路径（UTF-8）；使用默认会话目录时不存在。用于让 `settings.ini` 跟随会话目录 |
| `known_hosts` | `%LOCALAPPDATA%\PlexShell\known_hosts` | 主机密钥记录，格式 `host[:port] algo base64key` |

`.xsh` 文件说明：

- 编码：读取时自动识别 UTF-8（带 BOM 或合法 UTF-8 高位字节）与系统 ANSI（中文 Windows 为 CP936）；保存时沿用原文件编码，纯 ASCII/可表示字符优先写 ANSI，否则回退 UTF-8。
- 受管字段沿用 Xshell 键名：`[CONNECTION]` 的 `Host` / `Port` / `Protocol` / `Description`，`[CONNECTION:AUTHENTICATION]` 的 `UserName` / `Method`（0=密码、1=公钥、2=键盘交互）/ `Password` / `Passphrase` / `UseExpectSend` / `ExpectSend_Count` / `ExpectSend_Expect_<n>` / `ExpectSend_Send_<n>` / `UseInitScript` / `ScriptPath`（登录脚本；读取兼容 `ExpectSend_<n>_Expect` / `ExpectSend_<n>_Send` 旧写法），`[CONNECTION:SERIAL]` 的 `ComPort`（数字表示 COM 编号，非数字如 `\\.\pipe\...` 原样保存）/ `BaudRate`（Xshell 索引：0..14 对应 110/300/600/1200/2400/4800/9600/14400/19200/38400/56000/57600/115200/128000/256000，其它值按实际波特率）/ `DataBits`（0..3 对应 5..8）/ `StopBits`（0=1、1=1.5、2=2）/ `Parity`（0=None、1=Odd、2=Even、3=Mark、4=Space）/ `FlowCtrl`（0=None、1=RTS/CTS、2=XON/XOFF），`[TERMINAL]` 的 `Cols` / `Rows` / `CodePage`（终端字符编码，Xshell 数值代码页，如 65001=UTF-8、936=GBK、950=Big5、932=Shift_JIS、54936=GB18030、949=EUC-KR），`[TERMINAL:WINDOW]` 的 `FontFace` / `FontSize`，`[CONNECTION:SSH]` 的 `ForwardX11` / `Display`（`ForwardToXmanager` 固定写 `0`，即 X DISPLAY 模式）与 TCP/IP 转移字段 `FwdReqCount` / `FwdReq_<n>_{Incoming,Source,Port,LocalOnly,Host,HostPort,Description}`（`Incoming`：0=本地、1=远程、2=动态），`[LOGGING]` 的 `AutoStart` / `FilePath` / `Overwrite` / `Timestamp`，`[CONNECTION:PROXY]` 的 `StartUp` / `Proxy`（代理开关与 `host:port` 兼容值；完整代理配置在 `[PlexShell]` 的 `ProxyType`（0=SOCKS5、1=SOCKS4、2=SOCKS4A、3=HTTP 1.1）/ `ProxyHost` / `ProxyPort` / `ProxyUser` / `ProxyPass`（Xshell 兼容加密））。
- `[SessionInfo]` 写入 PlexShell 自己的 `Version=0.1.0` 与 `Description=PlexShell session file`（不再保留 `Version=5.2` / `Xshell session file`）。
- `Password` / `Passphrase` 使用与 Xshell 5.1/5.2 兼容的加密（RC4 密钥 = `SHA256(当前 Windows 用户 SID)`，密文 = RC4(明文) ‖ SHA256(明文)，Base64 编码）；读取时兼容 Xshell 5.3–7.0（`SHA256(用户名+SID)`）、5.1/5.2（`SHA256(SID)`）、7.1 反转变体以及更早的固定密钥版本。
- `[PlexShell]` 节只保存 Xshell 没有对应项的少量字段：`Id`（GUID，供 `-profile`、启动会话、恢复会话等引用；从纯 Xshell 文件加载且缺失时自动生成并回写）、`KeyPath`、`ColorScheme`、`CursorStyle`、`LogFormat=html`、`LogDir`、`LogRaw`、`LogPromptPath`、`ProxyType`、`ProxyHost`、`ProxyPort`、`ProxyUser`、`ProxyPass`。
- 读取纯 Xshell 文件时保留所有未知节/键/注释与行顺序；写回时只更新受管字段与 `[SessionInfo]`，并尽量少写 `[PlexShell]` 字段。支持 `Protocol` 为 `SSH` / `TELNET` / `SERIAL` 的 `.xsh`，其它协议（如 `RLOGIN`）的 `.xsh` 会被跳过，不显示也不修改。

`settings.ini` 说明（值中的 `\` 写成 `\\`、换行写成 `\n`、回车写成 `\r`；布尔值为 `1`/`0`；`ColorScheme` / `FontFamily` / `CursorStyle` 作为新会话初始外观，`FontSize` 供无会话的本地 Shell 使用，新建会话字号固定默认 9；`SessionDir` 为空表示默认数据目录；`ScrollbackLines`、`CopyOnSelect` 等字段含义见下方示例）：

```ini
[General]
Version=2
LastProfile=
ScrollbackLines=2000
CopyOnSelect=0
FontSize=9
FontFamily=Consolas
ColorScheme=classic
CursorStyle=0
LogDir=D:\\apps\\PlexShell\\logs
SessionDir=
MouseMiddle=0
MouseRight=1
ShowStatusBar=1
ShowQuickCmd=1
WindowMaximized=0
WordDelimiters=\\:;~`!@#$%^&*()-=+|[]{}'",.<>/?

[Zmodem]
Enabled=1
CloseOnDone=0
Dir=
UploadDir=

[KeyBinding.0]
Combo=Ctrl+Shift+C
Type=0
Action=1010
Param=

[QuickCommand.0]
Name=列出目录
Text=ls -l
Enter=1

[StartupSession.0]
Id=<会话 Id>

[RestoreSession.0]
Id=
Name=
Host=
Port=22
Protocol=ssh
Username=
```

迁移：`settings.ini` 会跟随会话目录（在 **工具 → 选项 → 常规 → 会话文件夹路径** 指定其他目录后，配置保存到该目录下的 `settings.ini`，并在默认数据目录写入 `session_dir.txt` 指针；会话目录已有 `settings.ini` 时以会话目录为准）。旧版 `settings.json` / `sessions.json` 不再读取也不再迁移，新版本仅使用 `settings.ini` 与 `.xsh` 会话文件；旧版本留在默认数据目录的 `settings.ini` 若 `SessionDir` 指向其他目录，会在加载时自动搬移到该会话目录并删除旧副本。

测试或便携运行时可用环境变量隔离数据：

| 环境变量 | 作用 |
| --- | --- |
| `PLEXSHELL_DATA_DIR` | 覆盖配置数据目录（默认数据目录同时作为默认会话目录） |
| `PLEXSHELL_KNOWN_HOSTS` | 覆盖 known_hosts 文件路径 |

## 项目结构

```
src/
  main.c            入口、菜单、主窗口消息分发、DPI
  core/             util / config(settings.ini + .xsh 会话目录) / ini / xsh / keymap / theme / known_hosts / logger / zmodem / x11 / shell_integration / prompt_detect / prompt_match / xftp / ping / style
  term/             term.c：libvterm 封装、滚动缓冲、快照、输入/鼠标编码、复制与选词
  ssh/              session.c：每会话 worker 线程、连接/握手/认证/PTY、非阻塞收发、日志
  ui/
    app.h/.c        App 全局状态、分组与标签页（每个标签一个终端）、焦点与标题、DPI 与缩放
    pane.c          终端窗格：本地 Shell 与行编辑、键盘/IME/鼠标/剪贴板/右键菜单/会话事件
    chrome.c        工具栏、链接栏、分组标签栏（含拖动）、会话管理器、状态栏、快速命令栏、TabView、分隔条
    render.c        Direct2D/DirectWrite 终端渲染
    dialogs.c       会话属性/快速连接/快速命令/提示框/文件选择对话框
    notify.c/.h     命令执行完成提醒弹窗（置顶无边框自绘、可配置自动/手动关闭、悬停暂停、点击切换终端）
    resources.rc    对话框资源、应用图标与清单
    plexshell.ico   应用图标（资源内嵌副本，16–256 px 多尺寸 ICO）
assets/icons/       图标资源集：plexshell.ico（多尺寸）、plexshell.svg（矢量源）、
                    plexshell-{16,24,32,48,64,128,256,512,1024}.png
tests/test_main.c   单元测试（1138 项检查）
docs/design.md      详细设计文档
```

## 当前状态与路线图

第一阶段功能已实现，单元测试全部通过（1138/1138）。会话目录改为类似 Xshell 的 `.xsh` 布局，并支持读取/回写 Xshell 5.1–7.0 会话文件（密码使用兼容加密）。真实 SSH 服务器的端到端登录与终端画面视觉效果仍需在桌面环境实测确认。ZMODEM 文件传输已与真实 `lrzsz` 0.12.21 双向互操作并在模拟 SSH 会话中完成端到端验证（`sz` 下载、`rz` 上传、取消、进度窗口与速度显示、下载打开所在文件夹、上传/下载分别记忆上次目录、传输窗口内“传输完成后自动关闭此窗口”复选框及配置记忆），并在真实 SSH 服务器上验证大文件下载、失败/取消后不泄漏二进制数据以及完成阶段容忍对端丢失 `OO`。SSH 端口转发（TCP/IP 转移）已实现本地(把远程目标映射到本地)、远程(把本地目标映射到远程)与动态 SOCKS4/4a/5，并在真实 SSH 服务器上完成端到端验证。SSH 通过代理连接支持 SOCKS5（含认证）、SOCKS4/4A 与 HTTP CONNECT，已通过本地测试代理对真实 SSH 服务器完成端到端验证。登录脚本（Expect/Send 等待并发送规则与连接时运行脚本文件）已通过单元测试与模拟 Telnet 服务器端到端验证，会话属性“登录脚本”页与规则编辑对话框已完成 GUI 验证。外部 Xftp 集成已通过单元测试（`test_xftp_session`）并连接真实 SSH 服务器验证：从 PlexShell 启动已安装的 Xftp 5 后自动打开 `/root` 的 SFTP 窗口，命令行仅含临时 `.xfp` 路径、无密码，临时文件按定时器自动删除。本地 Shell 的 `ping` 命令已通过 `test_ping_args`（参数解析、本机回环 ICMP 与取消事件）并在 GUI 中验证输出与提示符恢复。

后续阶段候选：

- 选项对话框补充更多页面（滚动缓冲、粘贴行为、日志默认目录等；会话外观在会话属性中配置）
- 内置 SFTP 文件传输面板（当前可通过外部 Xftp 5+ 实现一键 SFTP）
- Xshell 会话导入
- 标签拖拽重排/分离、查找、自动重连、同步输入
- 本地 SSH 测试服务与端到端自动化验证

## 依赖与致谢

- [libvterm](https://github.com/neovim/libvterm)（MIT）—— 终端解析与屏幕状态机
- [libssh2](https://www.libssh2.org/) —— SSH2 协议实现
- [OpenSSL](https://www.openssl.org/) —— 加密库

## 许可证

当前仓库尚未添加许可证文件。
