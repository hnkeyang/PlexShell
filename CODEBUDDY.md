# PlexShell 项目上下文（供 CodeBuddy 使用）

本文件随 git 仓库共享。在任意电脑 clone 本仓库后，用 CodeBuddy 打开仓库根目录并**新建对话**，即可自动加载本上下文继续开发。修改本文件后需要新建对话才会生效。

## 项目定位

- **PlexShell**：纯 C 实现的仿 **Xshell 5** 风格 Windows SSH 终端，分阶段实现。
- **第一阶段范围（当前）**：连接管理、多标签、分屏、复制粘贴、日志记录。
- **界面基线**：Xshell 5 经典浅色桌面风格。UI 采用 Win32 原生控件打底 + 局部自绘，不引入 GTK / ImGui / Qt / Electron 等框架。
- **平台**：Windows 10/11 x64，MSYS2 UCRT64（GCC，C17）工具链。

## 技术栈与硬性约束

- 语言：**C17**，尽量保持纯 C（Win32 / COM 风格接口通过 `lpVtbl->` 调用，不要改成 C++）。
- 构建：CMake + Ninja + windres；资源脚本需 `-c 65001`（UTF-8）。
- 依赖：libssh2 1.11.1、OpenSSL 4（`libcrypto-4-x64.dll`）、libvterm 0.3.3。
- 终端内核：libvterm，自研滚动缓冲、选区、输入编码、IME、日志、Direct2D/DirectWrite 渲染。
- 运行时 DLL 由 CMake 变量 `PLEX_MINGW_BIN` 指向的目录复制到构建输出目录（可执行文件同目录）。
- 不引入新的重量级第三方依赖；新增功能先对照 `docs/design.md` 的架构约定。

## 构建、运行与测试

在 MSYS2 UCRT64 终端（或 PATH 已包含 `ucrt64/bin` 的 shell）中执行；下面的 `C:/msys64/ucrt64` 是示例路径，按本机实际安装路径替换：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_RC_COMPILER=windres \
  -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64 \
  -DPLEX_MINGW_BIN=C:/msys64/ucrt64/bin

cmake --build build
./build/plex_tests.exe
```

- 期望测试输出：`plex_tests: 1052 checks, 0 failures`。
- 构建产物：`build/PlexShell.exe`（主程序）、`build/plex_tests.exe`（单元测试）。
- **每次编译完成后都要安装到 `D:\apps\PlexShell\PlexShell.exe`**：先结束正在运行的 `PlexShell` 进程，再复制 `build\PlexShell.exe` 覆盖该文件（单测通过后执行）。
- 首次配置前需安装 MSYS2 包：`mingw-w64-ucrt-x86_64-{gcc,cmake,ninja,libssh2,openssl,libvterm}`。
- Windows 下重建报 `cannot open output file PlexShell.exe: Permission denied` 时，先结束正在运行的 `PlexShell.exe` 再构建。
- 调试/测试请用环境变量隔离数据，避免污染用户真实配置：
  - `PLEXSHELL_DATA_DIR`：覆盖配置数据目录（默认 `%APPDATA%\PlexShell`）。
  - `PLEXSHELL_KNOWN_HOSTS`：覆盖 known_hosts（默认 `%LOCALAPPDATA%\PlexShell\known_hosts`）。
- 单元测试已通过上述环境变量指向临时目录。

## 代码地图

```
src/
  main.c            入口 wWinMain、菜单命令分发、主窗口消息、Per-Monitor V2 DPI
  core/
    util.c/.h        堆分配 xcalloc、UTF-8/宽字符转换、原子写文件等
    config.c/.h      settings.ini 读写、.xsh 会话目录扫描/迁移、Profile/文件夹/链接栏（Links）文件操作
    ini.c/.h         行级 INI 文档模型（保留未知节/键/注释、值转义、UTF-8/ANSI）
    xsh.c/.h         Xshell .xsh 读写（字段映射、模板、编码识别、未知键保留、Xshell 兼容密码加解密、名称/文件夹校验）
    keymap.c/.h      按键组合解析/格式化/匹配、默认快捷键与菜单动作表
    known_hosts.c/.h 主机密钥指纹记录与校验
    logger.c/.h      TXT / HTML(ANSI 颜色+时间戳) 日志状态机
    zmodem.c/.h      ZMODEM 协议：ZLIB 无关的 CRC16/CRC32、HEX/ZBIN/ZBIN32、子包、rz/sz 收发与取消
    x11.c/.h         X DISPLAY 解析（主机/显示号/屏幕号 → 本地 TCP 端口）
    login_script.c/.h 登录脚本：Expect/Send 流式匹配器、脚本文件读取与命令行切分
    shell_integration.c/.h 自动注入 Shell Integration：引导命令文本（bash/zsh Hook OSC 133）与回显过滤 ShellIntroFilter
    xftp.c/.h        外部 Xftp 集成：查找 Xftp.exe、生成加密 .xfp 临时会话并启动 Xftp、临时目录清理
    ping.c/.h        本地 Shell ICMP ping：参数解析、IPv4 回显与中文统计输出、取消事件
    sftp_util.c/.h   纯函数：远端路径规范化/拼接/父目录/基名、权限/大小/时间格式化、本地文件名词清洗、外部编辑器查找、编辑工作副本路径
    style.h          经典浅色主题颜色、尺寸常量
    encoding.c/.h    终端字符编码表与增量 UTF-8 互转（远程字节 ↔ UTF-8；GBK/GB18030/Big5/Shift_JIS 等）
  term/
    term.c/.h        libvterm 封装、滚动缓冲、快照、输入/鼠标编码、复制与选词、粘贴标记
  ssh/
    session.c/.h     每会话 worker 线程：非阻塞 socket + 非阻塞 libssh2、认证、PTY、收发、日志、ZMODEM 检测/接管
    sftp.c/.h        共享 SSH 连接上的 SFTP：打开/列出/属性/上传/下载（临时文件+重命名）/新建/删除/重命名；session.c 导出锁/阻塞切换桥接
  ui/
    app.h/.c         全局 App 状态、分组与标签页（每组独立标签栏、每个标签一个终端窗格）、焦点/标题、DPI、字号缩放
    pane.c           PlexPane 终端窗格：键盘/IME/鼠标/剪贴板/右键菜单/会话事件
    chrome.c         自绘控件：工具栏、标签栏、会话管理器、状态栏、TabView、分隔条
    render.c         Direct2D / DirectWrite 终端渲染（Consolas + 微软雅黑 CJK 回退）
    dialogs.c        会话属性/快速连接/选项(常规/键盘和鼠标/ZMODEM)/按键对应编辑/启动会话选择/字体选择(更改字体)/密码提示/主机密钥确认/文件选择(含多选)/目录选择
    notify.c/.h      右下角“命令执行完成提醒”弹窗（置顶无边框自绘、8 秒自动关闭、悬停暂停、点击切换终端）
    filebrowser.c/.h 右侧停靠文件面板（自绘按钮/列表、传输进度与取消、外部编辑器编辑并自动回传、右键菜单、独立 SFTP worker 线程）
    resource.h、resources.rc、resources.manifest
tests/test_main.c    单元测试（当前 1168 项检查）
docs/design.md       第一阶段详细设计文档（13 章）
README.md            使用说明、快捷键、配置路径与路线图
```

## 架构要点（改动前先读 `docs/design.md` 对应章节）

- **数据模型**：`Window → GroupNode 分割树 → Group → Tab[] → Pane`。每个分组有自己的 `PlexTabBar`，分组内每个标签只承载一个终端窗格；每个 Pane 对应一个 `PlexPane` 子窗口和一个 `Session` worker 线程。旧“标签内分屏”改为分屏即新建分组，分组内多终端用标签；标签可拖动排序/跨分组移动/拖到目标分组终端区中线另一侧即在该分组对应半区新建分屏分组（拖动期间始终显示半透明预览块）；快捷命令栏全局共用；本地 Shell `exit`/`quit`/`Ctrl+D` 只关闭当前终端，分组最后终端关闭时移除分组，仅最后一个终端退出才关闭窗口。
- **线程规则**：UI 线程绝不阻塞；worker 使用非阻塞 socket + 非阻塞 libssh2，通过 `PostMessageW(hwnd, PLEX_WM_SESSION_EVENT, 0, SessionEvent*)` 将事件投递到 UI 线程。UI 处理完须 `session_ack_update`；`SEV_TERM` 通过 `InterlockedExchange(&update_pending)` 合并；认证/主机密钥提示通过 `prompt_event` / `cancel_event` 与 UI 弹窗同步。
- **会话状态机**：`SS_IDLE → SS_CONNECTING → SS_HANDSHAKING → SS_HOSTKEY → SS_AUTHENTICATING → SS_OPENING → SS_CONNECTED → SS_DISCONNECTED / SS_FAILED`。
- **共享 SSH 连接与复制通道**：已连接的 SSH 会话持有引用计数的 `SshShared`（ssh/socket/cs/dead），同一连接上的多个通道共用底层会话，所有 libssh2 调用持 `SshShared.cs` 串行执行；`session_create_shared` 跳过连接与认证直接打开新通道。标签栏右键菜单提供“复制”（重新连接）与“复制 SSH Channel”（共享连接开新通道），双击标签页复制当前终端（SSH 已连接时优先共享通道，否则回退为重新连接）；命令 ID 为 `IDM_TAB_DUPLICATE` / `IDM_TAB_DUPLICATE_CHANNEL`。
- **X11 转发（X DISPLAY）**：会话属性 `连接 → SSH → 隧道` 页设置 `Profile.forward_x11` / `Profile.x11_display`（默认 `localhost:0.0`），`.xsh` 对应 `[CONNECTION:SSH] ForwardX11` / `Display`（`ForwardToXmanager=0`）。连接并分配 PTY 后调用 `libssh2_channel_x11_req_ex` 请求转发；`LIBSSH2_CALLBACK_X11` 回调（`SshShared` 作为 abstract，回调与转发均受 `sh->cs` 保护）连接本地 X 服务器（`localhost` 优先解析 `127.0.0.1`，59535 以内的显示号 → 6000+N）并加入 `SshShared.x11_relays`；worker 每轮主循环调用 `x11_pump_shared` 做非阻塞双向中继（`OutBuf` 处理 EAGAIN/窗口满与部分写），本地/远端 EOF 后关闭通道，最后一个共享引用释放前 `x11_free_all_locked` 清理所有 X11 通道与 socket。已在本机 Xming 上验证 `xeyes` 显示。
- **TCP/IP 转移（SSH 端口转发）**：`Profile.fwd_rules[32]` / `fwd_count`（`ForwardRule{type,source,port,local_only,host,target_port,description}`，`PLEX_FWD_LOCAL=0` 本地拨出、`PLEX_FWD_REMOTE=1` 远程传入、`PLEX_FWD_DYNAMIC=2` 动态 SOCKS4/4a/5），`.xsh` 兼容 `[CONNECTION:SSH]` 的 `FwdReqCount` 与 `FwdReq_<n>_{Incoming,Source,Port,LocalOnly,Host,HostPort,Description}`（动态规则按 Xshell 约定写空 Host 与 HostPort=0，写回时清除多余的旧规则键）。隧道页 `IDD_PAGE_SSH_TUNNEL` 提供 TCP/IP转移 列表（类型/侦听端口/目标/说明）与添加/编辑/删除按钮，`IDD_FWD_RULE` 规则对话框在动态类型时置灰目标主机/端口。`session.c` 在 `connected:` 调用 `fwd_apply_profile_rules` 绑定规则（去重、无效/绑定失败发 `SEV_NOTICE` 事件在状态栏提示）；`SshShared.fwd_rules` 保存本地监听 socket/事件与远端 `LIBSSH2_LISTENER`，`SshShared.fwd_conns` 保存每条转发连接（`FwdConn{rule,state,sock,ev,channel,to_remote,to_local,target_host,target_port,...}`，阶段 `FC_SOCKS/FC_NEED_OPEN/FC_OPENING/FC_LOCAL_CONNECT/FC_RELAY/FC_CLOSING`，最多 128 条）；`fwd_pump_shared` 在 worker 主循环每轮持 `sh->cs` 执行，本地 `accept` → `libssh2_channel_direct_tcpip_ex` 单向串行打开通道（非阻塞 EAGAIN 重试），远程 `libssh2_channel_forward_accept` → 非阻塞连接本机目标，动态模式在本地完成 SOCKS4/4a/5 协商并解析目标后复用同一通道；等待句柄集合包含监听与连接事件，存在 fwd 连接时等待超时 5ms。`shared_release` 在释放会话前调用 `fwd_free_all_locked` 关闭全部连接、监听 socket 与远端 listener。
- **SSH 通过代理连接**：`Profile` 增加 `proxy_enabled` / `proxy_type`（`PLEX_PROXY_SOCKS5=0`、`SOCKS4=1`、`SOCKS4A=2`、`HTTP=3`）/ `proxy_host` / `proxy_port`（默认 1080）/ `proxy_user` / `remember_proxy_pass` / `proxy_pass_enc`（内存 DPAPI，`.xsh` 用 `xsh_password_encrypt` 加密）；`.xsh` 写 `[CONNECTION:PROXY] StartUp/Proxy=host:port` 兼容标记与 `[PlexShell] ProxyType/ProxyHost/ProxyPort/ProxyUser/ProxyPass`，读取优先私有字段，纯 `StartUp=1` + `Proxy=host:port` 回退为 SOCKS5。会话属性 `连接 → SSH → 代理` 页（`IDD_PAGE_SSH_PROXY`）：`IDC_PROXY_ENABLE` 复选框联动禁用类型/主机/端口/用户名/密码（`session_update_proxy_controls`）。`session.c` 的 `tcp_connect` 在代理启用且非串口协议时先用非阻塞 `tcp_open_host` 连接代理，再经 `proxy_handshake` 完成 SOCKS5（无认证/RFC 1929 用户名密码，IPv4/IPv6/域名目标）、SOCKS4（本地解析 IPv4）/SOCKS4A（远端解析域名）、HTTP CONNECT（Basic 认证，逐字节读取响应头避免吞掉 SSH banner），15 秒握手超时并可取消，失败错误带具体阶段；成功后恢复阻塞超时设置返回隧道 socket 继续 libssh2 握手。
- **登录脚本**：`Profile` 增加 `use_expect_send` / `expect_send[32]`（`ExpectSendRule{expect[128], send[256]}`）/ `expect_send_count` / `use_init_script` / `script_path[512]`，`.xsh` `[CONNECTION:AUTHENTICATION]` 兼容 `UseExpectSend` / `ExpectSend_Count` / `ExpectSend_Expect_<n>` / `ExpectSend_Send_<n>` / `UseInitScript` / `ScriptPath`（读取回退 `ExpectSend_<n>_Expect` / `ExpectSend_<n>_Send`；写回删除多余旧规则键）。`src/core/login_script.c` 提供 `LoginMatcher`（保留后缀缓冲区、大小写不敏感匹配、规则顺序各触发一次、命中后发送文本并补 `\r`）、`login_script_read_file`（≤256 KB，UTF-16 LE BOM/UTF-8 BOM/UTF-8）与 `login_script_next_command`（逐行去空白、跳过空行与 `#` 注释）。`session.c` 在 `ssh_emit_term` 入口喂终端输出（ZMODEM 帧不喂），连接成功后 4 条路径（SSH 主连接、共享 SSH Channel、Telnet、串口）调用 `login_script_begin` 启动匹配与脚本；worker 主循环调用 `login_script_tick` 以约 150 ms 间隔发送脚本命令（脚本读取失败投递 `SEV_NOTICE`），SSH 等待超时在脚本活动期间缩短为 20 ms。会话属性 `连接 → 用户身份验证 → 登录脚本` 页（`IDD_PAGE_LOGIN_SCRIPT`，`IDC_ES_*`）与规则编辑对话框（`IDD_EXPECT_RULE`，`IDC_ER_EXPECT` / `IDC_ER_SEND`）支持添加/编辑/删除/上移/下移与脚本路径浏览/校验。
- **命令执行完成提醒（OSC 133）**：被动识别 Shell Integration + 自动注入。`term.c` 的 `term_scan_osc` 在 `term_feed` 写入 libvterm 前扫描 OSC 序列（`ESC ]` 或 0x9D 起始，BEL/0x9C/`ESC \` 终止，缓冲上限 96 字节），识别 `133;C`（命令开始）与 `133;D[;退出码]`（命令结束，可带负号），经 16 项环形队列 `Term.cmd_events` 由 `term_take_cmd_event` 取出（`TermCmdEvent{kind,exit_code,duration_ms}`）；`term_osc_finish` 用 `cmd_running`/`cmd_start_ms` 计算耗时，`A`/`B` 与其他 OSC 忽略。`Session` 在 `tel_emit` 与 `ssh_emit_term` 中经 `post_term_cmd_events` 将事件作为 `SEV_CMD`（`code` = `PLEX_CMD_EV_START`/`PLEX_CMD_EV_DONE`，`state` = 退出码，`cmd_ms` = 耗时）投递 UI 线程。`Pane.cmd_notify_armed`（一次性开关，按终端独立，连接建立/断开时复位）与 `Pane.cmd_running` 由 `pane_handle_event` 的 `SEV_CMD` 维护，DONE 且已启用时清除开关并调用 `notify_command_done`。`src/ui/notify.c` 维护无边框置顶 `PlexToast` 窗口链表（最多 8 个，右下角按主窗口所在显示器工作区堆叠，`WM_TIMER` 8 秒自动关闭、悬停暂停并 `TrackMouseEvent`、点击调用 `App_ActivatePane` 切换 group/tab/pane 并激活主窗口、右上角关闭按钮仅销毁弹窗）；`pane_destroy` 调 `notify_pane_destroyed`，主窗口 `WM_DESTROY` 调 `notify_shutdown`。入口：工具菜单、标签栏右键、终端右键或自定义快捷键（命令 ID `IDM_TOOLS_NOTIFY_DONE`），状态栏显示启用/执行中提示。**自动注入**：连接成功后（`connected:` 置 `sii_allowed`）在用户尚未输入且远端无输出约 180 ms（无输出时连接后 1500 ms）时向远端发送一行引导命令（前置空格避免进历史）`PLEX_SHELL_INTEGRATION_CMD`（`src/core/shell_integration.c`）：bash 在 `PROMPT_COMMAND` 前挂 `__plex_pc` 输出 `133;D;$?` 并设置 `PS0='\e]133;C\a'`，zsh 注册 `precmd_functions`/`preexec_functions`，末尾 `printf '\r\033[K'` 清回显；`ShellIntroFilter` 状态机（`sii_filter`，`sii_clean` 缓冲）在 `ssh_emit_term` 入口隐藏远端 TTY 对引导命令的回显（含折行 `\r`/`\n` 与末尾换行），部分匹配停滞 80 ms 或超时 5 s 由 `sii_pump_timeout` 刷出；用户先输入（`session_send` 置 `sii_user_input`）、登录脚本激活或 ZMODEM 传输中则放弃注入；等待循环在待注入或过滤激活时缩短为 20 ms。`tests/test_main.c` 的 `test_term_osc133` 覆盖 START/DONE、退出码、分块 ST、无 C 的 D、运行中重复 C、窗口标题 OSC 等；`test_shell_integration` 覆盖引导命令内容、分块/逐字节回显隐藏、不匹配前缀透传、超时/手动 flush、折行回显与匹配后字节透传。
- **安全**：`.xsh` 的 `Password=` / `Passphrase=` 字段使用与 Xshell 5.1/5.2 兼容的加密（RC4 密钥 = `SHA256(当前 Windows 用户 SID)`，密文 = RC4(明文) ‖ SHA256(明文)，Base64）保存，不落明文；读取兼容 Xshell 5.3–7.0（`SHA256(用户名+SID)`）、5.1/5.2、7.1 反转变体及更早固定密钥版本；内存中的 `Profile.password_enc` / `passphrase_enc` 仍为 DPAPI+Base64 瞬态值（仅用于对话框/会话传递，不写入磁盘）。`known_hosts` 使用 BCrypt SHA-256 指纹 `SHA256:<base64无填充>`，未知主机弹窗确认，密钥不匹配直接拒绝。
- **持久化与会话目录**：默认数据目录 `%APPDATA%\PlexShell`（`PLEXSHELL_DATA_DIR` 可覆盖）；全局设置存 `settings.ini`；会话存 `<会话目录>/<文件夹>/<名称>.xsh`（子目录即文件夹，`Links` 目录即链接栏，`folder.ini` 标记文件夹，最大会话数 `PLEX_MAX_PROFILES=1024`）。`profile_add/update/delete` 直接落盘/移动/删除 `.xsh`；不再读取或迁移旧 `settings.json`、`sessions.json`。`.xsh` 保留未知节/键与顺序，`[SessionInfo]` 写 PlexShell 自己的 `Version=0.1.0` / `Description=PlexShell session file`，`[PlexShell]` 仅存少量专有字段（`Id`、`KeyPath`、`ColorScheme`、`CursorStyle`、`LogFormat`、`LogDir`、`LogRaw`、`LogPromptPath`、`ProxyType`、`ProxyHost`、`ProxyPort`、`ProxyUser`、`ProxyPass`）。写入使用原子写。`known_hosts` 位于 `%LOCALAPPDATA%\PlexShell\known_hosts`。
- **终端**：libvterm 0.3.3 负责解析与屏幕状态；自研滚动缓冲、选区、软换行复制、宽字符（尾格 `chars[0]==0xFFFFFFFF`）、鼠标上报（SGR 1006）、bracketed paste、IME 内联组合。
- **工具栏外观/编码/字体下拉**：工具栏在“查找”后提供 配色方案 / 编码 / 字体大小 三个带下拉箭头的按钮（`ToolbarItem.dropdown`，`IDM_VIEW_COLOR_SCHEME` / `IDM_VIEW_ENCODING` / `IDM_VIEW_FONT_SIZE`）；配色与编码弹出带勾选菜单，字体大小在按钮正下方弹出仿 Xshell 的无标题栏“更改字体”下拉小窗口（`IDD_FONT_CHOOSER`，`dialogs_show_font_popup`（`CreateDialogParamW` 模型化弹窗，`WM_ACTIVATE` 失焦 / Esc / 点击外部 `DestroyWindow`），仅并排两个下拉框：左等宽字体名、右可编辑字号，无标签与确定/取消按钮；`CBN_SELCHANGE`/`CBN_EDITCHANGE` 立即调用 `App_SetFontFamily` / `App_SetFontSize` 生效；字号预设由 `plex_font_size_presets` 提供：`6–12` 逐 1、`14–28` 逐 2、`36/48/72`，也可手动输入 6–200）。`App_SetFontSize` / `App_SetFontFamily` / `App_SetColorScheme` / `App_SetEncoding`（`src/ui/app.c`）作用于活动窗格：有会话时经 `profile_update` 写回 `.xsh` 并应用到同 id 窗格（无档案时字体/字号/配色写 `settings.ini`，编码在本地 Shell 禁用）。字号范围 `PLEX_FONT_SIZE_MIN/MAX`（6–200）。配色预设见 `core/theme.c`：`classic`、`xterm`（XTerm 标准色板，前景 `#E5E5E5` 黑底）、`campbell`、`solarized-dark`、`one-dark`、`dracula`、`solarized-light`、`light`；`.xsh` 读取 `[PlexShell] ColorScheme` 优先，缺失时回退 `[TERMINAL:WINDOW] ColorScheme`（如 Xshell 的 `ColorScheme=XTerm` 映射到 `xterm`，忽略大小写与空格/连字符）。`Profile.encoding` 默认 `UTF-8`，`.xsh` 兼容读写 `[TERMINAL] CodePage`（数值代码页）；`core/encoding.c` 提供 `PlexDecoder` 增量解码（跨块保留不完整多字节序列，非法字节替换 U+FFFD）与 `plex_encode_utf8`。`session.c` 在 `ssh_emit_term` 入口把远端字节解码为 UTF-8（Shell Integration 过滤、登录脚本、日志与 libvterm 均使用 UTF-8；ZMODEM 二进制流除外），`session_send` 与登录脚本发送文本时转成远端编码；`session_set_encoding` 支持运行期切换并立即生效。
- **内置文件浏览（SFTP）**：`src/core/sftp_util.c/.h` 提供纯函数（`sftp_path_normalize/join/parent/basename`、`sftp_format_mode/size/time`、`sftp_sanitize_filename`、`sftp_editor_find`、`sftp_edit_local_path`）。`src/ssh/sftp.c/.h` 定义 `SftpConn{SshShared *sh; LIBSSH2_SFTP *sftp;}`，经 `session_sftp_ref` 共享会话引用（`SS_CONNECTED` 且 `!dead`），所有调用在 `sh->cs` 内通过 `shared_enter_blocking_locked`/`shared_leave_blocking_locked` 临时切到阻塞模式（15 秒超时），传输按 32KB 分块在块间释放锁并检查取消标志；`session.c` 导出 `shared_lock/unlock/dead_locked/mark_dead/enter_blocking_locked/leave_blocking_locked/ssh_locked` 与 `session_shared_unref` 桥接。上传先写 `<remote>.plex_tmp` 再 `libssh2_sftp_rename_ex(OVERWRITE|ATOMIC|NATIVE)`（失败回退删除目标后重命名），下载先写 `<local>.part` 再 `MoveFileExW` 替换；`sftp_upload(..., check_conflict, expect_mtime)` 在上传前 stat 远端，mtime 不一致返回“远端文件已被修改，未上传”（`expect_mtime==0` 跳过检查即强制覆盖）。`src/ui/filebrowser.c/.h` 为 `PlexFilePanel` 子窗口（路径 `EDIT` 4100、自绘 `LISTBOX` 4101、7 个自绘按钮、底部状态/进度/取消区、右键菜单），独立 worker 线程以 `FJob` 队列执行 `FJ_BIND/LIST/DOWNLOAD/UPLOAD/MKDIR/DELETE/RENAME/EDIT_DOWNLOAD/EDIT_UPLOAD`，结果以 `FMsg` 通过 `PLEX_WM_SFTP_EVENT`（`WM_APP + 14`）投递 UI 线程，`gen` 过期列表/错误丢弃；300ms 定时器执行 `fp_sync_binding`（仅面板可见时按 `App_ActivePane` 当前已连接 SSH 会话绑定/解绑）与 500ms `fp_poll_edits`。编辑副本存于 `%LOCALAPPDATA%\PlexShell\edit\<会话ID>\<路径哈希>\<清洗后文件名>`，`EditFile` 记录 `remote/local/remote_mtime/local_mtime/local_size/dirty/uploading/pending/owner(Session)`；本地保存后约 700ms 防抖自动上传（`Config.file_auto_upload`），成功后更新 `remote_mtime` 与列表项大小/时间，冲突时提示可用右键“上传修改”强制覆盖；会话销毁/重连时 `filebrowser_on_session_destroy` 清理该会话副本并重置面板（`pane_destroy`、`pane_reset_for_connect` 调用），`filebrowser_shutdown` 在主窗口 `WM_DESTROY` 停止 worker 并排空队列。入口：工具栏“文件”按钮、查看菜单 `IDM_VIEW_FILEPANEL=1053`；布局在 `chrome.c` 右侧为面板预留 `MulDiv(320,dpi,96)` 宽度；配置见 `settings.ini [Files]` 的 `ShowFilePanel/EditorPath/AutoUpload/DownloadDir`。外部 Xftp 功能保持不变。
- **外部 Xftp 集成（SFTP）**：`src/core/xftp.c/.h` 提供 `xftp_find_exe`（注册表 `App Paths\Xftp.exe`（HKLM/HKCU，含 WOW6432Node）、`NetSarang\Xftp\<版本>\Path`、ProgramFiles/ProgramFiles(x86)/ProgramW6432 下 `NetSarang\Xftp*`）、`xftp_session_text` / `xftp_write_temp_session`（在 `%TEMP%\PlexShell\xftp\<pid>_<tick>_<seq>\<清洗后的会话名>.xfp` 写 Xftp 5 `.xfp` 格式，`[Connection] Host/Protocol=1/Port/UserName/Password/...`，密码使用 `xsh_password_encrypt` 加密，明文/密文用 `SecureZeroMemory` 清除）、`xftp_open_session`（`ShellExecuteW` 以 `"<xfp 路径>"` 启动，命令行绝不出现密码）、`xftp_remove_temp_dir`、`xftp_cleanup_stale`（1 小时以上残留）。`App_OpenInXftp(Pane*)`（`src/ui/app.c`）仅对带主机的 SSH 会话生效，仅在 `auth_method == PLEX_AUTH_PASSWORD && remember_password` 时解密并传入已保存密码，否则传 `""` 由 Xftp 自行提示（公钥/键盘交互不支持）。入口：工具栏 `Xftp` 按钮（双向箭头图标 + 文本，`toolbar_enabled` 仅 SSH 有档案启用）、工具菜单 `用 Xftp 打开(&X)`（`IDM_TOOLS_XFTP=1052`）、标签栏与终端右键菜单（`pane_open_context_menu`）；菜单使能在 `chrome_update_menu_checks`。成功启动后 `main.c` 把临时目录加入队列并 `SetTimer(PLEX_TIMER_XFTP_CLEANUP, 12000ms)`，`WM_TIMER` 递归删除，`WM_DESTROY` 立即清理，`WM_CREATE` 调 `xftp_cleanup_stale`。错误用消息框提示（未检测到 Xftp / 无法写入临时文件 / 无法启动）。
- **本地 Shell ping**：`src/core/ping.c/.h` 提供 `ping_parse_args`（`ping [-n|-c 次数] [-w 超时毫秒] <host>`，次数 1–50 默认 4，超时 100–10000 ms 默认 1000，IPv4 only，支持 `/n`、`/4`）与 `ping_run`（`getaddrinfo(AF_INET)` + `IcmpSendEcho`，`iphlpapi`，输出类似 Windows 的中文回复/TTL/统计，支持取消事件，无回复/超时输出对应提示）。`pane.c` 的 `local_cmd_ping` 创建取消事件和工作线程运行 ping，结果逐行以 `LocalPingMsg{gen,done,text}` 通过 `PLEX_WM_LOCAL_PING`（`WM_APP + 13`）投递；`Pane.local_ping_running/local_ping_gen/local_ping_thread/local_ping_cancel` 管理状态，ping 期间输入被抑制（`Ctrl+C` 取消），完成消息到达后打印提示符；重连/断开/销毁调用 `local_ping_abort` 置位取消并递增代次，`pane_destroy` 排空并释放消息。
- **日志**：独立 ANSI-tap 状态机；TXT 使用 `\n` 行尾（`\r` 回退、`\n` 刷行）；HTML 使用 `<div class="line">` + `<span style>` + `.ts`；停止时刷行并闭合 `</body></html>`。
- **ZMODEM**：`src/core/zmodem.c` 实现协议（CRC16 XMODEM 无补零 / CRC32 IEEE，HEX/ZBIN/ZBIN32，ZDLE 转义，子包，ZRQINIT→ZRINIT→ZFILE→ZRPOS→ZDATA→ZEOF→ZFIN 流程）；失败/取消的接收端进入 draining 模式继续吞掉远端剩余 ZMODEM 流（ZFILE→ZSKIP、ZEOF→ZRINIT、ZFIN→ZFIN，收到非 `O` 字节/ZCAN/超时结束），避免二进制数据泄漏到终端/日志；正常完成时若对端（lrzsz `sz` 的 `tcflush`）丢失末尾 `OO`，收到首个非 `O` 字节（如 shell 提示符）或 500 ms 超时也按成功结束且不消耗该字节；`session.c` 的 `zm_process_stream` 在 SSH/Telnet 收包路径扫描 `*+ ZDLE 'B' "00"`（ZRQINIT，下载）与 `*+ ZDLE 'B' "01"`（ZRINIT，上传）帧，触发时经 `prompt_request`（`PROMPT_ZMODEM_DIR` / `PROMPT_ZMODEM_FILES`）询问用户，之后字节全部交给 `zmodem_feed`/`zmodem_pump`，不进入终端/日志；进度与结果用 `SEV_ZMODEM` 事件（含 `zm_done/zm_total/zm_speed/zm_name/zm_dir`）刷新状态栏并驱动 `dialogs.c` 的 `PlexZmodemDlg` 非模态进度窗口（进度条、百分比/字节数/速度、取消/关闭、下载“打开所在文件夹”、“传输完成后自动关闭此窗口”复选框）；配置项 `zmodem_enabled`、`zmodem_close_on_done`（默认 false，由传输窗口内复选框切换并记住，为真时传输完成后自动关闭进度窗口）、`zmodem_dir`（默认 `文档\PlexShell\Downloads`）、`zmodem_upload_dir`（空=系统默认），下载与上传目录在各自对话框选择后分别写回并记忆；终端窗格/主窗口通过 `DragAcceptFiles` 接受资源管理器拖入文件，`pane_handle_drop_files` 校验连接/ZMODEM/忙碌状态后经 `session_zmodem_upload_files` 排队路径并让 worker 向远端发送 `rz\r`，ZRINIT 到达时优先用挂起文件列表直接开始上传（跳过文件选择对话框，`Session.zm_upload_files`/`zm_upload_req`/`zm_busy`）。
- **渲染**：Direct2D / DirectWrite，Consolas + 微软雅黑 CJK 回退；注意 MinGW 下 C 调用 COM 的方式：`b->lpVtbl->Base.Base.Release((IUnknown *)b)`、`rt->lpVtbl->EndDraw(rt, NULL, NULL)`。
- **DPI**：Per-Monitor V2，运行时动态取 `SetProcessDpiAwarenessContext` 与 `GetDpiForWindow`；字体、尺寸按 DPI 缩放，`WM_DPICHANGED` 时重建并重排。
- **资源脚本**：`resources.rc` 使用 `LANGUAGE 4, 2`；`resource.h` 中手动定义 `IDOK` / `IDCANCEL`（若未定义），windres 需 UTF-8 代码页参数。

## 开发约定

- 改动保持与周围代码一致的风格；新增模块同步更新 `CMakeLists.txt`、`docs/design.md`（如有架构变化）和 `README.md`（如有用户可见变化）。
- 遵循各文件职责，不把 UI 逻辑塞进 `session.c`/`term.c`，也不在 UI 线程做阻塞网络/文件操作。
- 新增或修改数据结构字段时，检查 `pane_drain_events`、会话销毁顺序与 worker 退出路径，避免竞态或悬垂指针。
- 配置/敏感数据不要提交；`build/`、`out/` 等已在 `.gitignore` 中忽略。
- 当前版本仅维护 Windows 路径与 MSYS2 工具链，不假设 Linux 可构建。
- 用户提供的中文环境：界面文案与文档均使用简体中文。

## 当前进度与验证状态

- 第一阶段功能已实现并提交；单元测试 **1168/1168 通过**。
- SSH X11 转发（X DISPLAY）与 TCP/IP 转移（本地/远程/动态 SOCKS4/4a/5）已验证：本机 Xming 显示 `xeyes`；真实 SSH 服务器（192.168.23.6:61555）端到端测试本地转发取远端 SSH banner、远程转发访问本机 HTTP 服务、动态 SOCKS5（IPv4/域名）、SOCKS4/4a 访问远端 HTTP 服务及失败回码；隧道页与转移规则对话框在隔离数据目录下截图检查（动态类型置灰目标字段）。
- SSH 通过代理连接已验证：`test_proxy_xsh` 覆盖 `.xsh` 代理字段/密码加密/兼容回退与 DPAPI；端到端使用本地临时测试代理（SOCKS5 无认证与用户名密码认证、SOCKS4、SOCKS4A、HTTP、HTTP Basic 认证）连接真实 SSH 服务器（192.168.23.6:61555）认证成功并执行远端命令，同时验证认证缺失/错误、目标拒绝、代理拒绝的错误提示；代理页在隔离数据目录下截图检查（Xshell 风格布局、树节点“连接 → SSH → 代理”、控件联动）。
- 登录脚本已验证：`test_login_script` 单元测试（默认值、分块/单块多规则匹配、大小写不敏感、规则仅触发一次、Send 末尾回车处理、禁用状态、长 Expect 有界缓冲、脚本命令行 trim/注释跳过、UTF-8 BOM 读取、`.xsh` 读写与旧键命名兼容、缩减规则删除旧键）；模拟 Telnet 服务器端到端验证 Expect/Send 自动登录与连接后运行脚本命令；会话属性“连接 → 用户身份验证 → 登录脚本”页、规则对话框与添加规则写回 `.xsh` 经 GUI 截图/自动化验证。
- 会话目录改为 `.xsh` 单文件布局；用真实 Xshell 会话目录副本验证过 84 个会话加载、密码全部解密成功、回写仅新增/更新预期字段并保留未知键与 CP936/UTF-8 编码。GUI 中会话文件夹右键（新建会话/子文件夹/重命名/删除）、会话右键（添加到链接栏/移动到文件夹）及 `settings.ini` 迁移的实机界面操作待补测。
- 已做 GUI 冒烟（窗口/菜单/工具栏/标签栏/会话管理器/状态栏、会话属性与快速连接对话框、左右与上下分屏、关闭窗格、多标签、面板显隐、状态栏列行变化、连接失败错误提示、干净退出）。
- ZMODEM 已验证：`test_zmodem` 单元测试（CRC 向量/HEX 头/取消序列/内存回环双文件/失败后残留流排空/ZCAN 结束排空/对端丢失 `OO` 时由提示符或超时完成）、与真实 `lrzsz` 0.12.21 双向互操作、模拟 SSH 会话 GUI 端到端（`sz` 下载双文件、`rz` 上传、取消对话框发送 CAN 序列、进度窗口含百分比/速度/进度条、下载“打开所在文件夹”、上传/下载分别记住上次目录、传输窗口内“传输完成后自动关闭此窗口”复选框即时保存并生效，SHA-256 一致）；并在真实 SSH 服务器（Ubuntu 18.04，lrzsz 0.12.21rc）下载 100 MB 文件多次验证成功/自动关闭/取消排空/完成后 shell 可用。
- 命令执行完成提醒已验证：`test_term_osc133` 单元测试（覆盖 OSC 133 的 `133;C`/`133;D[;退出码]` 扫描、拆分终止符 ST、忽略 `A`/`B` 与窗口标题 OSC、运行中重复 C 与无 C 的 D 等）与 `test_shell_integration`（引导命令内容、分块回显隐藏、前缀透传、超时 flush、折行回显与匹配后字节透传）通过；模拟 SSH 服务器（paramiko）端到端验证自动注入与弹窗；真实 SSH 端到端与远端非 bash/zsh 场景待补测。
- 工具栏配色/编码/字号与“更改字体”下拉小窗口已验证：`test_font_size_presets` 覆盖预设列表与边界；GUI 自动化点击工具栏“字体大小”按钮在按钮下方弹出无标题栏小窗口（296×47，仅并排字体名与字号两个下拉框，字体名下拉枚举 253 个等宽字体、字号下拉 18 个预设），输入 `100` 后立即写入 `settings.ini` 的 `FontSize=100`、选择字体后立即写入 `FontFamily`，弹窗保持打开，失焦后自动关闭；会话属性外观页字号下拉改为可编辑并即时预览。`test_theme_presets` 验证新增 `xterm` 配色（标准 XTerm ANSI 0–15 色值与前景/背景），`test_xsh_profile_roundtrip` 验证纯 Xshell 会话 `ColorScheme=XTerm` 读取映射为 `xterm` 且 `[PlexShell] ColorScheme` 优先。
- 标签拖动分屏预览已验证：`App_TabDropTarget` 按光标相对目标分组终端区中心的归一化偏移判定左/右/上/下分屏半区；GUI 自动化确认光标刚越过终端区中心即显示对应半区半透明蓝色预览（左侧/右侧/上方/下方各自矩形正确）、悬停标签栏时预览整块终端区、光标移出窗口时按工作区边界夹取仍显示预览，松开后在目标半区完成分屏（目标分组 `PlexSplitter` 分割，原分组保留其余标签）。
- 外部 Xftp 集成已验证：`test_xftp_session` 覆盖 `.xfp` 文本字段、密码加密（密文解密等于原密码且无明文）、空/保存密码回退、非 SSH/无主机拒绝、会话名清洗（非法字符/空白/保留设备名/80 字符截断）、临时 `.xfp` 写入与递归清理、`xftp_find_exe` 以及 `xftp_open_session` 对非 SSH 的报错；GUI 端到端使用隔离数据目录与保存密码的 SSH 会话（192.168.23.6:61555，root）连接后发送 `WM_COMMAND IDM_TOOLS_XFTP`：进程命令行仅为 `"C:\Program Files (x86)\NetSarang\Xftp 5\Xftp.exe" "...\PlexShell\xftp\...\Real23.xfp"`（无密码），Xftp 5 自动连上并显示 `/root`（标题“Real23 - Xftp 5”、状态栏“已连接 192.168.23.6:61555”），无登录弹窗；临时目录在约 12 秒后自动删除；PlexShell 工具栏显示 `Xftp` 按钮（图标为双向箭头）。未保存密码/公钥会话由 Xftp 自身弹登录框（未做 GUI 自动化）、无 Xftp 安装时的错误提示未在实机验证。
- 本地 Shell ping 已验证：`test_ping_args` 覆盖参数解析（默认值、`-n`/`-c`/`-w`、`/n`、`/4`、次数/超时越界、未知参数、`-6` 拒绝）、本机回环 `ping_run`（输出含“正在 Ping 127.0.0.1 [127.0.0.1]”、已发送/已接收/丢失统计）与预置取消事件（发送 0 次）；GUI 启动 PlexShell 在本地 Shell 输入 `ping -n 2 127.0.0.1` 后通过全选复制验证终端输出包含两条回环回复、TTL、统计信息并恢复提示符。
- 内置文件浏览（SFTP）已验证：`test_sftp_util` 覆盖路径规范化/拼接/父目录/基名、权限/大小/时间格式化、文件名清洗、编辑器查找与工作副本路径；GUI 端到端（隔离数据目录、真实 SSH 服务器 192.168.23.6:61555）验证打开面板与 `/root` 列表、路径跳转、双击用 Notepad++ 编辑并中继两次本地修改（远端内容与大小/时间同步更新）、远端同时被修改时拒绝上传并提示、右键“上传修改”强制覆盖、右键上传（文件对话框）、右键下载（目录选择）、新建/删除/重命名、大文件上传取消并清理临时文件、隐藏/再次显示面板保持编辑状态；外部 Xftp 按钮与功能保留。
- **尚未验证，接手后优先补测**：
  - 真实 SSH 服务器的端到端登录（密码/公钥/键盘交互）、PTY 交互与断开重连。
  - Direct2D 终端画布在真实桌面的视觉效果及与 Xshell 5 的对照。
  - 中文 IME 实机输入与候选窗跟随。
  - 鼠标上报在 vim / htop / tmux 等实际程序中的表现。
- 开发机测试数据位于 `%APPDATA%\PlexShell`（如“测试服务器”→ 127.0.0.1:1），新机器无需也不会同步这些数据。

## 后续路线图（第二阶段候选，见 README）

- 设置界面与主题（配色/字体/滚动缓冲可视化配置）
- 内置 SFTP 文件传输面板（当前可通过外部 Xftp 5+ 实现一键 SFTP）
- 自定义键盘映射、Xshell 会话导入
- 标签拖拽重排/分离、查找、自动重连、同步输入
- 本地 SSH 测试服务与端到端自动化验证

## 参考文档

- 详细设计（第一阶段，含模块清单/数据结构/线程模型/接口细节）：`docs/design.md`
- 使用说明、快捷键、配置与路线图：`README.md`

以下为自动导入的详细设计文档，便于直接回答实现细节问题：

@docs/design.md
