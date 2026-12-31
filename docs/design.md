# PlexShell 设计文档（第一阶段）

> 版本：0.1.0
> 适用代码：`src/`、`tests/`、`CMakeLists.txt`
> 文档状态：与当前实现同步

---

## 1. 概述

PlexShell 是一个使用纯 C17 实现、面向 Windows 10/11 x64 的 SSH / Telnet / 串口终端，界面基线为 **Xshell 5 经典浅色桌面风格**（标题栏 + 菜单栏 + 经典工具栏 + 标签栏 + 会话管理器 + 状态栏）。

主窗口布局：

```
┌ 标题栏（会话标题 - PlexShell）────────────────────────────────────────┐
│ 文件  编辑  查看  工具  标签页  帮助                                   │ 菜单栏
├ [新建][快速连接] | [会话管理器][左右分屏][上下分屏] | [复制][粘贴] | [日志][提醒][Xftp][断开] ┤ 工具栏
├ [ 1 新会话 × ][ 2 新会话 × ][ + ]   │ [ 1 新会话 × ][ + ]            ┤ 分组标签栏（每组独立）
├────────────────────────────────────┼─────────────────────────────────┤
│ 分组 1（多终端标签）                │ 分组 2（多终端标签）            │
├──────────────┬──────────────────────────┬───────────────────────────┤
│ 会话管理器    │ 窗格 1（活动窗格边框）     │ 窗格 2                    │
│  文件夹      │  PlexPane + Direct2D      │  PlexPane                 │
│   └ 会话     │                          │                           │
│ [新建][编辑] │  ← PlexSplitter 拖动调整  → │                           │
│ [复制][删除] │                          │                           │
├──────────────┴──────────────────────────┴───────────────────────────┤
│ ● SSH2 user@host:port 状态   尺寸: 列x行   日志: 关闭   PlexShell 0.1  │ 状态栏
└──────────────────────────────────────────────────────────────────────┘
```

第一阶段交付范围：

| 能力 | 说明 |
| --- | --- |
| 连接管理 | 会话管理器（文件夹分组、新建/编辑/复制/删除）、快速连接、主机密钥校验、密码/公钥/键盘交互认证 |
| 多标签与分组 | 分组独立标签栏（每组可含多个终端标签）、标签切换/关闭/新建/溢出滚动、标签拖动排序/跨组移动、拖动到目标分组终端区中线另一侧即新建分屏分组（拖动全程显示半透明预览块） |
| 复制粘贴 | 鼠标选区（单击/拖动/双击选词/三击选行）、复制/粘贴、全选 |
| 日志记录 | TXT / HTML 两种格式，自动或手动启停，可选时间戳 |
| SSH 转发与隧道 | X11 转发（X DISPLAY）、TCP/IP 转移（本地/远程/动态 SOCKS4/4a/5，仿 Xshell 隧道页与转移规则对话框）、通过代理连接（SOCKS5/SOCKS4/4A/HTTP CONNECT，仿 Xshell 代理页） |
| 登录脚本 | 会话属性 `连接 → 用户身份验证 → 登录脚本`：Expect/Send 等待并发送规则（最多 32 条，自动响应远端提示）与连接时运行脚本文件 |

不在第一阶段范围内（详见 §12）：SFTP / 密钥管理 UI / 多语言 / 主题系统等。

---

## 2. 技术选型

| 维度 | 选型 | 理由 |
| --- | --- | --- |
| 语言 | C17（MSYS2 UCRT64 GCC，MinGW-w64） | 用户要求“最好用 C”；直接调用 Win32 / COM ABI |
| 构建 | CMake ≥ 3.20 + Ninja | 单命令构建应用与测试 |
| 窗口与控件 | Win32 原生窗口，自绘工具栏/标签栏/会话管理器/状态栏/分隔条/终端画布 | 不引入 GTK/Qt/ImGui 等大型依赖；保持 Xshell 5 经典外观且体积小 |
| 终端画布渲染 | Direct2D + DirectWrite | 硬件加速、亚像素文本、CJK 回退字体、DPI 缩放方便 |
| 终端内核 | libvterm 0.3.3（MIT） | 解析器/屏幕状态机成熟；外层自研滚动缓冲、选区、输入编码、IME、日志与渲染 |
| SSH | libssh2 1.11.1 + OpenSSL 4 | Windows 上成熟、支持密码/公钥/键盘交互、非阻塞模式 |
| Telnet | 内置 RFC 854 实现（`src/ssh/session.c`） | 协议简单，直接复用非阻塞 socket、终端与日志管线，不引入额外依赖 |
| 串口 | Win32 原生串口/命名管道（`src/ssh/session.c` `run_serial`） | `CreateFileW` + `DCB` + overlapped I/O，复用终端、日志与 ZMODEM 管线，不引入额外依赖 |
| INI | 自研 `src/core/ini.c` + `src/core/xsh.c` | 行级保留未知节/键/注释的 `.xsh`/`settings.ini` 读写，兼容 Xshell 会话目录 |
| 加密 | Windows DPAPI（`CryptProtectData`，内存态凭据）、BCrypt SHA-256、Xshell 兼容 RC4+校验（`.xsh` 密码） | 不引入额外运行时即可安全保存密码/口令与主机指纹，并读写 Xshell `.xsh` 会话目录 |

UI 采用 **Win32 打底 + 局部自绘**：对话框、消息框使用系统对话框/控件；主窗口的标题栏与菜单栏使用系统非客户区与 `HMENU`；工具栏、标签栏、会话管理器、状态栏、分隔条、终端画布自绘。

---

## 3. 总体架构

```
┌──────────────────────────────── UI 层（src/main.c, src/ui/）────────────────────────────────┐
│ main.c     入口 / 菜单 / WM_COMMAND 分发 / 关闭确认 / DPI                          │
│ app.c      App 全局逻辑：分组/标签、焦点、会话路由、标题、字体与缩放            │
│ chrome.c   经典控件：工具栏、分组标签栏（拖动）、会话管理器、状态栏、TabView、分隔条│
│ pane.c     终端窗格：键盘/IME/鼠标输入、选区、剪贴板、右键菜单、会话事件处理        │
│ render.c   Direct2D/DirectWrite 终端渲染（背景、文本、光标、选区、IME 预览、滚动条）│
│ dialogs.c  会话属性 / 快速连接 / 提示框 / 文件与目录选择                            │
└──────────────────────────────────────────┬──────────────────────────────────────────────────┘
               │ App_* / pane_* / chrome_*  │ term_*（UI 线程直接调用，内部加锁）   │ session_* + PostMessage 事件
┌────────────────────── term/ 终端适配层 ──┴────────────┐   ┌──────────── ssh/ 会话层 ─────────────────┐
│ term.c  libvterm 实例、滚动缓冲、PlexFrame 快照、       │   │ session.c  每会话一个 worker 线程：      │
│         键盘/粘贴/鼠标编码、拷贝范围、选词             │   │  TCP → 握手 → 主机密钥 → 认证 → PTY+shel │
└──────────────────────────┬────────────────────────────┘   └──────────────────┬──────────────────────┘
┌──────────────────────────┴──────────── core/ 基础层 ────────────────────────┴──────────────────────┐
│ util.c        xmalloc、StrBuf、UTF-8/宽字符、时间、目录、原子写入                                   │
│ config.c      Profile/Config、settings.ini、.xsh 会话目录、迁移、增删改查                          │
│ ini.c / xsh.c 行级 INI 文档、Xshell .xsh 读写与兼容密码加解密                                      │
│ theme.c       运行时配色方案预设与切换                                                             │
│ known_hosts.c 主机密钥指纹、known_hosts 读写                                                        │
│ logger.c      ANSI-tap 状态机驱动的 TXT/HTML 日志                                                   │
│ zmodem.c      ZMODEM 协议实现（rz/sz 收发、校验、转义、文件管理）                                   │
│ style.h       主题色、调色板、属性位、xterm-256 色表                                                │
└──────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

依赖方向自上而下；`term/` 不依赖 `ssh/` 与 `ui/`，`ssh/session.c` 依赖 `core/` 与 `term/`（用于 PTY 尺寸、终端喂数据与编码回复），`ui/` 依赖全部。

### 3.1 模块文件清单

| 文件 | 职责 | 关键接口 / 符号 |
| --- | --- | --- |
| `src/main.c` | 入口 `wWinMain`、命令行参数解析（`-url`/`-newtab`/`-profile`）、DPI 感知、菜单构建、菜单 `Alt` 快捷键拦截、主窗口过程、`WM_COMMAND` 分发、Xftp 临时会话目录定时清理（`WM_TIMER`/`WM_CREATE`）、删除/复制会话、窗口状态与待恢复会话快照、启动时打开指定会话、退出清理 | `main_proc`、`build_menu`、`menu_alt_command`、`cli_parse_args`、`cli_connect_target`、`cli_connect_saved_profile`、`collect_restore_session`、`maybe_restore_sessions`、`open_startup_sessions` |
| `src/ui/app.h` | UI 公共数据结构与函数声明 | `App`、`Tab`、`SplitNode`、`Pane`、`App_*` |
| `src/ui/app.c` | 全局 `g_app`、分组/标签与分组分割树操作、标签拖放目标计算、焦点与标题、面板分组重建、字体/DPI/缩放、会话外观即时预览、删除会话、日志、重连与外部 Xftp 打开命令 | `App_NewEmptyTab`、`App_NewEmptyTabInGroup`、`App_SetActiveTabInGroup`、`App_SplitActive`、`App_CloseTab`、`App_TabDropTarget`、`App_DropTabAt`、`App_LocalExit`、`App_CloseAllTabsForExit`、`App_ConnectPane`、`App_ApplyDpi`、`App_PreviewProfileAppearance`、`App_DeleteProfile` |
| `src/ui/pane.c` | 终端窗格窗口类 `PlexPane`、本地 Shell 与行编辑、输入/输出/事件处理 | `pane_create`、`pane_connect`、`pane_handle_event`、`pane_on_keydown`、`pane_display_term`、`pane_proc` |
| `src/ui/chrome.c` | 八个自绘控件窗口类（工具栏、链接栏、标签栏、会话管理器、状态栏、快速命令栏、TabView、分隔条）、主窗口布局（含右侧文件面板宽度）与菜单勾选同步 | `chrome_create`、`chrome_layout`、`chrome_refresh`、`chrome_register_classes` |
| `src/ui/filebrowser.c` / `filebrowser.h` | 右侧停靠文件面板 `PlexFilePanel`：路径栏/自绘列表与按钮/状态与进度条、右键菜单、独立 SFTP worker 线程（任务队列与 `PLEX_WM_SFTP_EVENT` 消息）、外部编辑器编辑与自动回传、编辑冲突处理、绑定/会话生命周期钩子 | `filebrowser_register_class`、`filebrowser_create`、`filebrowser_width`、`filebrowser_toggle`、`filebrowser_on_pane_destroy`、`filebrowser_on_session_destroy`、`filebrowser_apply_fonts`、`filebrowser_shutdown`、`PLEX_WM_SFTP_EVENT` |
| `src/ui/render.c` | Direct2D/DirectWrite 渲染器 | `renderer_create`、`renderer_paint`、`renderer_set_font` |
| `src/ui/dialogs.c` | 资源对话框逻辑与自绘非模态窗口 | `dialogs_show_session` / `dialogs_show_session_in_folder`（含 SSH 隧道页：TCP/IP 转移列表与转移规则对话框、X11 转发；SSH 代理页：连接代理服务器类型/主机/端口/用户名/密码；登录脚本页：Expect/Send 规则列表与规则编辑对话框、连接时运行脚本文件）、`dialogs_show_quick`、`dialogs_show_options`（常规/键盘和鼠标/通知选项卡：通知自动/手动关闭与时长、提示符匹配延迟与自定义正则、自定义按键对应编辑器、启动会话选择器、ZMODEM 开关与下载目录）、`dialogs_create_folder` / `dialogs_rename_folder` / `dialogs_delete_folder` / `dialogs_move_profile_to_folder`、`dialogs_ask_prompt` / `dialogs_ask_prompt_init`、`dialogs_ask_confirm`（主机密钥确认：隐藏输入框并收缩对话框）、`dialogs_browse_folder_initial`、`dialogs_browse_files_initial`（多选文件，可指定初始目录）、`dialogs_zmodem_start/update/done/close`（ZMODEM 传输进度窗口：`PlexZmodemDlg` + `msctls_progress32` 进度条、文件名/字节数/百分比/速度、取消/关闭、下载“打开所在文件夹”、“传输完成后自动关闭此窗口”复选框，勾选状态写回 `Config.zmodem_close_on_done`） |
| `src/ui/resources.rc` / `resource.h` / `resources.manifest` / `plexshell.ico` | 对话框资源、命令与控件 ID、应用图标（`IDI_APPICON`，16–256 px 多尺寸 ICO，窗口使用 `LoadImageW` 加载大/小图标）、清单（Common Controls v6、PerMonitorV2、longPathAware） | `IDD_*`、`IDC_*`、`IDM_*`、`IDI_APPICON` |
| `assets/icons/` | 对外发布用图标资源集：`plexshell.ico`（16/20/24/32/40/48/64/128/256 px）、`plexshell.svg`（矢量源文件）、`plexshell-{16,24,32,48,64,128,256,512,1024}.png` | — |
| `src/term/term.c` | libvterm 封装 | `Term`、`term_create`、`term_feed`、`term_snapshot`、`term_encode_*`、`term_mouse_*`、`term_copy_range` |
| `src/ssh/session.c` | SSH / Telnet / 串口会话 worker 线程与事件上报（含 Telnet 选项协商、串口 I/O、X11 转发、TCP/IP 端口转发中继与登录脚本执行），并导出共享传输锁/阻塞切换桥接供 SFTP 使用 | `Session`、`session_create`、`session_start`、`session_prompt_get/answer`、`run_telnet`、`run_serial`、`x11_open_callback`、`x11_pump_shared`、`fwd_apply_profile_rules`、`fwd_pump_shared`、`login_script_begin`、`login_script_feed`、`login_script_tick`、`shared_lock/unlock/dead_locked/mark_dead/enter_blocking_locked/leave_blocking_locked/ssh_locked`、`session_shared_unref`、`session_sftp_ref` |
| `src/ssh/sftp.c` / `sftp.h` | 共享 SSH 连接上的 SFTP 会话封装：打开/列出目录/属性查询、上传（临时文件+原子重命名、mtime 冲突检测）、下载（`.part`+替换）、新建文件夹、删除、重命名；每块 32KB、块间释放共享锁并响应取消 | `SftpConn`、`SftpEntry`、`session_sftp_ref`、`sftp_conn_open/close/free/is_dead`、`sftp_realpath`、`sftp_list`、`sftp_stat_path`、`sftp_download`、`sftp_upload`、`sftp_mkdir`、`sftp_remove`、`sftp_rename` |
| `src/core/util.c` | 基础工具 | `StrBuf`、`xmalloc`、`utf8_*`、`win_atomic_write` |
| `src/core/config.c` | 配置加载/保存（`settings.ini`）、`.xsh` 会话目录扫描/迁移、文件夹与 Links 文件操作、Profile 管理 | `config_load/save`、`config_load_sessions_from_dir`、`config_effective_session_dir`、`profile_add/update/delete`、`config_profile_path_utf8`、`sessions_create_folder/rename_folder/delete_folder/move_profile/add_to_links`、`secret_protect_b64`、`plex_font_size_presets` |
| `src/core/ini.c` / `ini.h` | 行级 INI 文档模型：解析/查询/修改/删除/序列化，保留未知节/键/注释/顺序，可选值转义（`\\`/`\n`/`\r`） | `ini_parse`、`ini_get`、`ini_set`、`ini_remove`、`ini_has_section`、`ini_serialize` |
| `src/core/xsh.c` / `xsh.h` | Xshell `.xsh` 读写：编码识别（UTF-8/CP_ACP）、模板、字段映射、未知键保留、Xshell 兼容密码加解密（RC4+SHA256，兼容 5.1–7.1/旧版）、名称与文件夹校验 | `xsh_profile_load`、`xsh_profile_write`、`xsh_password_encrypt/decrypt/decrypt_with`、`xsh_name_is_valid`、`xsh_folder_is_valid`、`xsh_normalize_folder` |
| `src/core/keymap.c` | 按键组合解析/格式化/匹配、默认绑定与菜单动作表 | `keymap_parse_combo`、`keymap_match`、`keymap_format_combo`、`keymap_set_defaults`、`keymap_actions`、`keymap_find_action` |
| `src/core/theme.c` | 运行时配色方案预设 | `plex_theme_presets`、`plex_theme_find/set`、`g_theme` |
| `src/core/encoding.c` / `encoding.h` | 终端字符编码表与增量 UTF-8 互转（远程字节 ↔ libvterm 使用的 UTF-8），支持多字节字符跨数据块 | `plex_encoding_list/find/find_codepage`、`plex_decoder_init/reset/decode`、`plex_encode_utf8` |
| `src/core/known_hosts.c` | known_hosts 校验与写入 | `known_hosts_check`、`known_hosts_add` |
| `src/core/logger.c` | 日志记录器 | `logger_start`、`logger_feed`、`logger_stop` |
| `src/core/zmodem.c` / `zmodem.h` | ZMODEM 协议（XMODEM-CRC16 / CRC32 校验、HEX/ZBIN/ZBIN32 帧、ZDLE 转义、子包、接收端 ZRINIT/ZRPOS/ZACK/ZEOF/ZFIN 流程、发送端 ZSINIT/ZFILE/ZDATA/ZEOF/ZFIN 流程、文件重名与取消、失败后残留流排空） | `zmodem_receiver_create`、`zmodem_sender_create`、`zmodem_feed`、`zmodem_pump`、`zmodem_abort/cancel`、`zmodem_draining`、`zmodem_stop_drain`、`zmodem_waiting_fin_oo`、`zmodem_finish_fin_oo`、`zmodem_crc16/32`、`zmodem_build_hex_header` |
| `src/core/login_script.c` / `login_script.h` | 登录脚本核心：Expect/Send 流式匹配器（带后缀缓冲、大小写不敏感、按顺序各触发一次）、脚本文件读取（UTF-16 LE BOM/UTF-8）与逐行命令切分 | `LoginMatcher`、`login_matcher_reset`、`login_matcher_feed`、`login_script_read_file`、`login_script_next_command` |
| `src/core/prompt_detect.c` / `prompt_detect.h` | 提示符匹配命令检测状态机：回车开始、匹配提示符后延迟确认、新输出重置计时、无新输出判定完成、用户继续输入时立即结束上一命令 | `PromptDetect`、`prompt_detect_input`、`prompt_detect_output`、`prompt_detect_tick`、`prompt_detect_wait_ms` |
| `src/core/prompt_match.c` / `prompt_match.h` | 内置常见提示符正则与用户自定义正则（每行一条，整行匹配）收集并编译为 `PlexPromptMatcher` | `prompt_matcher_for_config`、`term_prompt_matcher_create`、`term_prompt_line_match` |
| `src/core/xftp.c` / `xftp.h` | 外部 Xftp 集成：注册表/Program Files 查找 `Xftp.exe`、生成 `.xfp` 会话文本（密码用 Xshell 兼容加密，绝不出现在命令行）、写入 `%TEMP%\PlexShell\xftp\<唯一目录>\<会话名>.xfp` 并以文件参数启动 Xftp、临时目录清理（定时与启动时清理 1 小时以上残留） | `xftp_find_exe`、`xftp_session_text`、`xftp_write_temp_session`、`xftp_open_session`、`xftp_remove_temp_dir`、`xftp_cleanup_stale`、`xftp_sanitize_name` |
| `src/core/sftp_util.c` / `sftp_util.h` | SFTP 纯函数：远端路径规范化/拼接/父目录/基名、权限/大小/时间显示格式化、本地文件名清洗、外部编辑器查找（配置→注册表 App Paths→Notepad++）、编辑工作副本路径 | `sftp_path_normalize/join/parent/basename`、`sftp_format_mode/size/time`、`sftp_sanitize_filename`、`sftp_editor_find`、`sftp_edit_local_path` |
| `src/core/ping.c` / `ping.h` | 本地 Shell ICMP ping：参数解析与 ICMP 回显（`IcmpSendEcho`，IPv4；默认 4 次、超时 1000 ms；支持取消事件；Windows 风格中文输出与统计） | `ping_parse_args`、`ping_run`、`PingOptions`、`PingLineFn` |
| `src/core/x11.c` / `x11.h` | X DISPLAY 解析（主机、显示号→TCP 端口 6000+N、屏幕号，`localhost`/空主机/`unix` 映射本机，支持 IPv6 方括号） | `x11_parse_display` |
| `src/core/style.h` | 主题与调色板 | `PLEX_THEME_*`、`PLEX_PALETTE`、`plex_xterm256` |
| `tests/test_main.c` | 单元测试（1168 项断言） | `test_util`、`test_config_secret`、`test_known_hosts`、`test_logger`、`test_term`、`test_term_osc133`、`test_shell_integration`、`test_prompt_detect`、`test_prompt_match`、`test_keymap`、`test_config_options`、`test_ini`、`test_xsh_crypto_validation`、`test_xsh_profile_roundtrip`、`test_x11_display`、`test_fwd_rules_xsh`、`test_proxy_xsh`、`test_login_script`、`test_config_folders_links`、`test_settings_and_migration`、`test_zmodem`、`test_xftp_session`、`test_ping_args`、`test_sftp_util` |

---

## 4. 数据模型

### 4.1 窗口层级：Window → Group 分割树 → Group → Tab → Pane

```
g_app (App)
 ├─ group_root (GroupNode*)        分组分割树（二叉树，最多 16 个分组叶子）
 │   ├─ leaf=true  → group(Group*), rect(RECT)
 │   └─ leaf=false → dir(0=左右,1=上下), ratio(0.5), a, b, splitter(HWND), rect(RECT)
 ├─ groups[16]
 │   └─ Group { id, tabbar(HWND), tabs[32], tab_count, active_tab, tab_scroll, geom(TabBarGeom), rect(RECT), hover/tracking 状态 }
 │        └─ Tab { id, group(Group*), view(HWND), root(SplitNode*，单叶子), active(Pane*), title[256], title_from_remote, unread_output }
 │             └─ Pane { hwnd(HWND), session, profile, has_profile, local_term, local_line/history, frame, cols/rows, 选区, 状态, 日志, renderer ... }
 ├─ toolbar / linkbar / panel / status / quickbar (HWND)；quickbar 为全局共用
 └─ cfg (Config*), show_panel/toolbar/tabbar/statusbar/quickcmd, dpi, menu/menu_view/menu_tools ...
```

- 工作区（面板右侧、快速命令栏上方）由 `GroupNode` 分割树划分为若干分组；每个 `Group` 拥有独立的 `PlexTabBar` 窗口（`group->tabbar`）和自己的标签数组；每个 `Tab` 只承载一个 `Pane`（旧的“标签内嵌套分屏”改为“分屏即新建分组，分组内多终端用标签”）。
- 每个 `Tab` 拥有一个 `PlexTabView` 子窗口（`tab->view`），其子窗口为该标签的 `PlexPane`；非当前标签的视图隐藏。
- 每个 `Pane` 拥有一个 `PlexPane` 子窗口；`Session` 在连接时创建，断开后保留（终端内容与滚动缓冲仍可查看），重连时销毁重建。
- 每个 `Pane` 在创建时还会创建一个独立的本地终端 `local_term`（libvterm 实例）作为本地 Shell；当窗格未连接、断开或连接失败时，`pane_display_term()` 返回 `local_term`，渲染、选区、复制、滚动与鼠标操作均作用于当前显示的那个终端。
- 全局记录 `g_app.active_group`（活动分组下标）与各分组 `group->active_tab`。窗格获得焦点（`WM_SETFOCUS` / 鼠标点击）触发 `App_OnPaneFocused`，同步活动分组/标签/窗格、重排视觉边框、刷新菜单/工具栏/状态栏；`App_ActiveTab()`/`App_ActivePane()` 取活动分组当前标签的终端。
- 视觉状态：非活动窗格光标为空心方框，活动窗格光标为半透明亮块，活动窗格四周绘制 2px `#3A6EA5` 边框；仅活动分组（`active_group`）的当前标签窗格为活动窗格。

### 4.2 分组与标签操作（`src/ui/app.c`）

| 操作 | 算法 |
| --- | --- |
| 新建标签 `App_NewEmptyTabInGroup(g)` | 在指定分组创建 `Tab` + `tab->view` + `Pane`，加入 `g->tabs[]` 并设为该分组活动标签，激活该分组并聚焦窗格；`App_NewEmptyTab()` 作用于当前活动分组，若无分组则先创建根分组（最多 32 个标签/组）。 |
| 分屏新建分组 `App_SplitActive(dir)` | 找到当前活动分组在 `g_app.group_root` 中的叶子链接指针；创建新 `Group`（新标签栏）并在其中新建一个终端标签；新建内部节点 `nn = {leaf=false, dir, ratio=0.5, a=旧叶子, b=新叶子}`（dir=0 新分组在右侧，dir=1 在下方）并替换 `*link`，在 `g_app.main` 中创建 `PlexSplitter` 子窗口；若原窗格已配置过档案（`has_profile && session`），自动以同一档案在新窗格发起连接（即“克隆会话”）。分组数上限 16。 |
| 激活标签 `App_SetActiveTabInGroup(g, index)` / `App_SetActiveTab(index)` | 设置 `active_group` 与 `g->active_tab`，清除未读标记，重新布局、更新视觉与标题、聚焦该标签窗格；`App_SetActiveTab` 作用于当前活动分组。 |
| 关闭终端 `App_CloseTab(tab, confirm)` | 若所属终端会话处于活动状态（非 IDLE/DISCONNECTED/FAILED）则弹确认框；`node_destroy` 销毁窗格（含 `session_destroy` 停线程）并销毁 `tab->view`；从分组 `tabs[]` 移除并修正 `active_tab`；分组变空时：若不是唯一分组则从分组树移除并销毁该分组标签栏，若是唯一分组则保留空分组（标签栏保留 `+` 供新建）；随后重新布局并聚焦活动分组的新活动标签。 |
| 关闭窗格/本地退出 `App_ClosePane(p)` / `App_LocalExit(p)` | `App_ClosePane` 关闭该窗格所在标签（带确认）；本地 Shell 的 `exit`/`quit`/`Ctrl+D` 调用 `App_LocalExit`：当全局终端标签总数 > 1 时只关闭当前终端标签（分组内最后一个终端退出时移除该分组），仅当只剩最后一个终端时才发送 `WM_CLOSE` 关闭窗口。 |
| 拖动标签 `App_TabDropTarget` / `App_DropTabAt(tab, screen_pt)` | 标签栏 `WM_LBUTTONDOWN` 记录起始点并 `SetCapture`，移动超过拖拽阈值进入拖动并显示插入线/半透明预览块；`App_TabDropTarget(screen_pt, &t)` 把光标坐标（限制在工作区内）映射到所在分组的 `rect`：落在目标分组标签栏则 `edge=-1`、按标签中点计算插入索引 `index`；落在目标分组终端区则按光标相对终端区中心的归一化偏移比较 X/Y 主轴，决定在该分组左/右/上/下半区新建分屏（`edge` 0/1/2/3），同时给出预览矩形（目标分组的一半，间隔 6px）；松开时：`edge<0` 在目标标签栏插入或移动标签（同组调整顺序，异组移入，源分组变空时移除）；`edge>=0` 由 `drop_tab_to_edge` 把标签从源分组分离（源分组变空则移除）→ 新建分组并放入该标签 → 在 `group_leaf_link(&g_app.group_root, 目标分组)` 处用 `group_node_new_split(dir, old, nl)` 按对应方向分裂目标分组（左/上时新分组在前，右/下时新分组在后）。 |
| 布局 `chrome_layout → group_layout` | 先布置工具栏、链接栏、会话管理器、状态栏与全局快速命令栏；剩余区域为工作区。递归按 `ratio` 切分 `GroupNode->rect`，分隔条宽/高为 `MulDiv(6, dpi, 96)`；叶子分组顶部放置自己的 `PlexTabBar`（高 24px，可在查看菜单隐藏），下方放置该分组当前活动标签视图，其他标签视图隐藏但仍随区域调整尺寸。分隔条拖动换算 `ratio` 限制在 `[0.08, 0.92]`，双击重置为 0.5。 |
| 退出清理 `App_CloseAllTabsForExit()` | `WM_DESTROY` 先收集需要恢复的会话，再遍历所有分组销毁各标签的窗格/视图/标签对象与标签栏窗口，最后释放分组分割树并清空 `groups[]`。 |

### 4.3 配置模型（`src/core/config.h`）

```
Config
 ├─ profiles[1024]（Profile，PLEX_MAX_PROFILES）
 ├─ profile_count
 ├─ session_folders[128][128]   会话目录中已知文件夹相对路径（PLEX_MAX_SESSION_FOLDERS，供“移动到文件夹”/文件夹菜单使用）
 ├─ session_folder_count
 ├─ scrollback_lines        默认 2000（加载后限制 100..50000）
 ├─ copy_on_select          默认 false
 ├─ font_size               默认 9（加载后限制 8..28；运行期缩放在 6..32 之间）——无 profile 的本地 Shell 默认字号（新建会话字号固定默认 9，不从该字段复制）
 ├─ font_family             默认 "Consolas"（同上，全局默认）
 ├─ color_scheme            默认 "classic"（可选 xterm/campbell/solarized-dark/one-dark/dracula/solarized-light/light）
 ├─ cursor_style            0=块状 / 1=下划线 / 2=竖线
 ├─ log_dir                 旧字段，默认 [程序目录]\logs（保留兼容）
 ├─ session_dir             会话目录路径（空=默认数据目录；`.xsh` 会话文件与 `settings.ini` 读写的位置）
 ├─ startup_sessions[16]    启动时打开的会话 ID 列表
 ├─ startup_count
 ├─ mouse_middle            0=无操作 / 1=弹出菜单 / 2=粘贴（默认 0）
 ├─ mouse_right             0=无操作 / 1=弹出菜单 / 2=粘贴（默认 1）
 ├─ word_delimiters[128]    双击选词分隔符（默认 PLEX_WORD_DELIM_DEFAULT）
 ├─ keybinds[64]            KeyBinding { combo[64], type(0=菜单/1=字符串), action, param[256] }
 ├─ keybind_count
 ├─ last_profile
 ├─ show_statusbar          默认 true（状态栏显示，可在查看菜单切换并保存）
 ├─ show_quick_cmd          默认 true（快速命令栏显示，可在查看菜单切换）
 ├─ sessions_show_on_startup 默认 false（启动时是否自动弹出“会话”窗口，对应 settings.ini ShowSessionsDialog）
 ├─ window_maximized        默认 false（关闭主窗口时记录是否最大化，下次启动按此状态最大化/还原）
 ├─ restore_sessions[32]    RestoreSession { id, name, host, port, protocol, username } 上次退出时连接中的会话快照
 ├─ restore_count
 ├─ quick_cmds[12]          QuickCmd { name[64], text[512], enter } 快速命令
 └─ quick_cmd_count

Profile
 ├─ id（GUID 字符串） name folder description
 ├─ host port protocol(0=ssh, 1=telnet) username
 ├─ auth_method             0=password, 1=publickey, 2=keyboard-interactive
 ├─ remember_password password_enc（内存态 DPAPI+Base64；写入 `.xsh` 时转换成 Xshell 密文）
 ├─ key_path remember_passphrase passphrase_enc（同上）
 ├─ xsh_utf8                `.xsh` 文件编码是否为 UTF-8（否则按 ANSI/CP936 写出）
 ├─ log_auto log_format(0=txt,1=html) log_timestamps log_dir(旧) log_template log_overwrite log_prompt_path log_raw
 ├─ cols rows               默认 120×32（加载后 cols 限制 20..1000，rows 限制 5..300）
 ├─ forward_x11             是否启用 SSH X11 转发（`.xsh` `[CONNECTION:SSH] ForwardX11`）
 ├─ x11_display             本机 X 服务器地址，默认 `localhost:0.0`（`.xsh` `Display=`）
 ├─ fwd_rules[32] fwd_count TCP/IP 转移规则 ForwardRule { type, source, port, local_only, host, target_port, description }（`.xsh` `FwdReqCount` / `FwdReq_<n>_*`；type：0=本地(把远程目标映射到本地)、1=远程(把本地目标映射到远程)、2=动态 SOCKS5）
 ├─ use_expect_send expect_send[32] expect_send_count
 │                         Expect/Send 等待发送规则 ExpectSendRule { expect[128], send[256] }（`.xsh` `UseExpectSend` / `ExpectSend_Count` / `ExpectSend_Expect_<n>` / `ExpectSend_Send_<n>`）
 ├─ use_init_script script_path
 │                         连接会话时运行脚本文件（`.xsh` `UseInitScript` / `ScriptPath`，最大 512 字节）
 ├─ proxy_enabled proxy_type proxy_host proxy_port proxy_user remember_proxy_pass proxy_pass_enc
 │                         连接代理（`.xsh` `[CONNECTION:PROXY] StartUp/Proxy` + `[PlexShell] Proxy*`；类型 0=SOCKS5、1=SOCKS4、2=SOCKS4A、3=HTTP 1.1）
 └─ color_scheme font_family font_size cursor_style encoding   每个会话独立的外观与终端编码（默认 classic / Consolas / 9 / 0 / UTF-8；encoding 写入 `.xsh` 的 `[TERMINAL] CodePage`）
```

`Profile.folder` 为相对会话目录的文件夹路径（`/` 分隔，根目录为空串，如 `office`、`qn/other`）；文件真实路径为 `<会话目录>/<folder>/<name>.xsh`，由 `config_profile_path_utf8` 计算。同一文件夹内会话名唯一（不区分大小写），不同文件夹可以重名。

`Profile` / `Config` 体积较大（`Profile` 约 5 KB、`Config` 约 5 MB），因此 `g_app.cfg` 与对话框临时数据均使用堆分配（`xcalloc`），避免占用线程栈。

每个窗格的外观由 `pane_theme(p)` / `pane_cursor_style(p)` 与 `pane_font_family/pane_font_size` 决定：窗格有 `profile`（已连接或已选择会话）时使用该会话的配置，否则（空标签的本地 Shell）回退到 `g_app.cfg` 的全局默认值。`term_apply_theme_of(Term*, const PlexTheme*)` 按指定主题注入 libvterm 的 256 色调色板与默认前/背景色；`render.c` 的渲染使用 `pane_theme(p)` 解析颜色、选区色与光标色，不再直接依赖全局 `g_theme`。

### 4.4 终端快照模型（`src/term/term.h`）

```
PlexCell { ch(u32), fg, bg, flags, width /*0=宽字符尾格, 1, 2*/ }
PlexFrame {
  rows, cols, sb_count, total_lines, view_top, scroll_offset,
  cells[rows*cols], wrapped[rows],
  cursor_row, cursor_col, cursor_visible, cursor_shape,
  mouse_mode, alt_screen
}
```

- 坐标系统一为“**绝对行号**”：`view_top + row`，其中回滚缓冲行在前、实时屏幕行在后；`PlexFrame` 只包含当前可见窗口的单元格。
- 颜色：`PLEX_COLOR_DEFAULT = 0xFFFFFFFF` 表示跟随默认前景/背景色；`resolve_style` 依据反转属性互换后再解析为 RGB。
- `sb_count` 为当前可见的回滚行数（备用屏状态下恒为 0）。

---

## 5. 线程与事件模型

### 5.1 线程划分

- **UI 线程**：唯一的窗口消息循环（`main.c`），负责全部窗口、渲染、终端快照、输入编码、剪贴板、对话框、配置读写。所有 `Term` 操作通过内部 `CRITICAL_SECTION` 加锁，允许与 worker 线程并发安全访问。
- **每会话一个 worker 线程**（`_beginthreadex` → `worker_main`）：负责 TCP 连接，SSH 会话继续执行 SSH 握手、认证、打开通道、非阻塞收发循环与 Keepalive；Telnet 会话（`profile.protocol == PLEX_PROTO_TELNET`）跳过 libssh2，在 TCP 连接成功后直接进入 `run_telnet` 做 Telnet 协商与非阻塞收发（见 §6.7）；两者共用日志写入（`logger_feed`）。worker 不直接碰任何窗口或 UI 数据。

### 5.2 worker → UI 事件

worker 通过 `PostMessageW(s->notify, PLEX_WM_SESSION_EVENT, 0, (LPARAM)ev)` 向所属 **Pane 窗口** 投递堆分配的 `SessionEvent`；`pane_proc` 收到后调用 `pane_handle_event` 并 `free(ev)`。

| `type` | 含义 | 字段 | UI 处理 |
| --- | --- | --- | --- |
| `SEV_STATE` | 会话状态变化 | `state`、`text` | 更新窗格状态文本；连接成功重置滚动；断开/失败清理日志状态并将窗格退回本地 Shell（打印断开/失败原因与新提示符）；刷新工具栏/状态栏/菜单 |
| `SEV_PROMPT` | 需要用户交互（认证/主机密钥/ZMODEM 选择） | `code` = `PromptKind` | 读取 `SessionPrompt`，密码/口令/键盘交互调用 `dialogs_ask_prompt`，主机密钥确认调用 `dialogs_ask_confirm`，ZMODEM 下载目录调用 `dialogs_browse_folder_initial`（`aux` 为上次下载目录；选择后将新目录写回 `Config.zmodem_dir` 并保存，默认目录则清空），ZMODEM 上传文件调用 `dialogs_browse_files_initial`（`aux` 为上次上传目录；多选以 `\n` 拼接 UTF-8 路径回答，并把首个文件所在目录写回 `Config.zmodem_upload_dir` 并保存），再 `session_prompt_answer` |
| `SEV_ZMODEM` | ZMODEM 传输状态/进度/完成 | `code` = `PLEX_ZMODEM_EV_START/PROGRESS/DONE`；`state` 进度时为 1=上传/0=下载，完成时为 1=成功/0=失败/取消；`text` = 状态文本；`zm_done`/`zm_total`/`zm_speed` = 已传字节/总字节/瞬时速度（字节每秒）；`zm_name` = 当前文件基名；`zm_dir` = 下载目标目录 | 更新 `Pane.zmodem_active` 与 `Pane.zmodem_status`（状态栏第四段显示实时进度与速度；完成绿色、取消/失败橙色）；同时调用 `dialogs_zmodem_start/update/done` 刷新非模态进度窗口；若 `Config.zmodem_close_on_done` 为真且本次进度窗口处于活动状态，完成后自动关闭该窗口；传输不再投递 `SEV_TERM` 以避免终端抖动 |
| `SEV_TITLE` | 远端设置了窗口标题（OSC 0/2） | `text` | `App_SetPaneTitle` 更新标签页与主窗口标题 |
| `SEV_BELL` | BEL | — | `MessageBeep(MB_OK)` |
| `SEV_TERM` | 终端内容已更新（合并投递） | — | 调整滚动/选区锚点，`session_ack_update`，`InvalidateRect` |
| `SEV_LOG` | 自动日志已启动或失败 | `state=1` 时 `text`=路径；`state=0` 时 `text`=错误 | `App_OnSessionLog`：更新状态栏日志状态；失败弹提示 |

**合并与背压**：worker 每次 `mark_dirty` 用 `InterlockedExchange(&update_pending, 1)`，仅当从 0 变 1 时投递一次 `SEV_TERM`；UI 在处理完 `SEV_TERM` 后调用 `session_ack_update` 清零，保证大量输出时消息队列不膨胀。

### 5.3 交互提示（认证/主机密钥）同步

1. worker 在 `prompt_request()` 中填写 `s->prompt`，置 `prompt_waiting = true`，`ResetEvent(prompt_event)`，投递 `SEV_PROMPT`；
2. worker 等待 `{prompt_event, cancel_event}`；
3. UI 收到 `SEV_PROMPT` 后以模态对话框收集输入，调用 `session_prompt_answer(s, ok, trust, answer)`：写入 `prompt_answer`、`SetEvent(prompt_event)`；
4. worker 被唤醒，拷贝答案并在临界区内清零内部缓冲；若期间会话被断开（`cancel_event` 触发），`prompt_request` 立即返回 false。
5. 同一同步机制复用于 ZMODEM：`PROMPT_ZMODEM_DIR`（`aux` 为默认下载目录，答案为所选目录，取消则发送取消序列）与 `PROMPT_ZMODEM_FILES`（答案为 `\n` 分隔的多个 UTF-8 文件路径，取消/空选择则发送取消序列）。`prompt_answer` 扩至 16 KB 以容纳多选路径。

### 5.4 UI → worker 输入与唤醒

- 键盘/粘贴/鼠标上报编码后的字节由 UI 线程调用 `session_send()` 追加到 `s->input` 队列并 `SetEvent(wake_event)` 唤醒 worker。
- PTY 尺寸变化由 `session_resize()` 写入 `resize_pending/resize_cols/resize_rows/resize_gen` 并唤醒 worker。
- 断开：`session_disconnect()` 置位 `cancel_event`、`shutdown(sock)`，等待线程退出、`logger_stop`；`session_destroy()` 额外释放终端、日志器、事件与临界区。

### 5.5 销毁与竞态处理

- `pane_destroy` 先 `session_destroy`（等待 worker 结束、此后不会再产生新事件），随后排空该窗口队列中尚未处理的 `PLEX_WM_SESSION_EVENT` 并释放其 `SessionEvent`，最后销毁窗口、渲染器与快照。
- `pane_connect` / `pane_disconnect` 在销毁或停止旧会话后同样排空事件队列（`pane_drain_events`），避免旧会话的状态事件串入新会话（例如连接中点击“重新连接”）。
- worker 投递事件时若目标窗口已销毁，`PostMessageW` 失败，worker 立即 `free(ev)`。

---

## 6. SSH / Telnet 会话层（`src/ssh/session.c`）

### 6.1 状态机

```
SS_IDLE ──start──▶ SS_CONNECTING ──▶ SS_HANDSHAKING ──▶ SS_HOSTKEY ──▶ SS_AUTHENTICATING
                                                                           │
                    ┌──────────────────────────────────────────────────────┘
                    ▼
               SS_OPENING ──▶ SS_CONNECTED ──(EOF/错误/断开/Keepalive 超时)──▶ SS_DISCONNECTED | SS_FAILED
任何阶段被取消 ──▶ SS_DISCONNECTED；任何阶段失败 ──▶ SS_FAILED（携带错误文本）
```

| 状态 | 触发 | 说明 |
| --- | --- | --- |
| `SS_CONNECTING` | worker 启动 | TCP 连接 |
| `SS_HANDSHAKING` | TCP 成功 | `libssh2_session_handshake`（阻塞模式） |
| `SS_HOSTKEY` | 主机密钥不在 known_hosts | 弹窗确认并写入 known_hosts |
| `SS_AUTHENTICATING` | 主机密钥通过 | 按配置选择认证方式 |
| `SS_OPENING` | 认证成功 | `channel_open_session` → `request_pty_ex("xterm-256color", cols, rows)` → `shell` |
| `SS_CONNECTED` | shell 启动 | 非阻塞工作循环；自动日志在此启动 |
| `SS_DISCONNECTED` / `SS_FAILED` | 退出 | `text` 为原因/错误信息，UI 显示在状态栏（失败时弹提示的文本来源） |

### 6.2 TCP 连接（`tcp_connect`）

`getaddrinfo(AF_UNSPEC, SOCK_STREAM)` 遍历地址：非阻塞 `connect` → `select` 写/异常集合 100ms 轮询，总超时 15s → `getsockopt(SO_ERROR)` 判定；成功后恢复阻塞模式并设置 `SO_RCVTIMEO/SO_SNDTIMEO = 20s`（握手/认证阶段阻塞调用不会永久挂死）与 `TCP_NODELAY`。整个等待期间检查 `cancel_event`；socket 发布在 `s->sock`（加锁），断开时可 `shutdown` 打断。

### 6.3 主机密钥校验（`src/core/known_hosts.c`）

- 通过 `libssh2_session_hostkey` 获取算法与公钥 blob；算法名映射为 `ssh-rsa` / `ssh-dss` / `ecdsa-sha2-nistp256/384/521` / `ssh-ed25519`。
- 指纹格式：`SHA256:<无填充 Base64>`（BCrypt SHA-256 计算公钥 blob 摘要）。
- 文件位置：`%LOCALAPPDATA%\PlexShell\known_hosts`，可用环境变量 `PLEXSHELL_KNOWN_HOSTS` 覆盖。父目录自动创建。
- 行格式：`host algo base64key`；非 22 端口写作 `[host]:port algo base64key`。
- 结果：
  - `KH_OK`：继续；
  - `KH_UNKNOWN`：弹出包含主机、算法、指纹的确认框（`PROMPT_HOSTKEY`，OK=信任），确认后追加写入并继续；
  - `KH_MISMATCH`：直接失败并给出“主机密钥不匹配”警告文本，不提供继续选项；
  - `KH_ERROR`：失败。

### 6.4 认证（`do_authenticate`）

先用 `libssh2_userauth_list` 检查服务器支持的方式，再按 `profile.auth_method` 执行：

| 方式 | 实现 |
| --- | --- |
| 密码 (`password`) | 优先使用 `profile_get_password` 从已保存的 Xshell 密文解出的密码；否则通过 `PROMPT_PASSWORD` 弹窗。`libssh2_userauth_password` 后在栈上清零。 |
| 公钥 (`publickey`) | 读入私钥（≤4 MB）及可选 `<key>.pub`；`profile_get_passphrase` 有保存则直接用，否则遇到失败时通过 `PROMPT_PASSPHRASE` 询问（允许空口令直接确定）；`libssh2_userauth_publickey_frommemory`。用完清零私钥与口令缓冲。 |
| 键盘交互 (`keyboard-interactive`) | `*libssh2_session_abstract(ssh) = s`；`libssh2_userauth_keyboard_interactive_ex` 的回调对每个 prompt 调用 `prompt_request(PROMPT_KBDINT, ...)`，按 `echo` 标志决定是否掩码输入；用户取消时返回空应答。 |

所有路径在收到取消信号后返回“已断开连接”，不会误报认证失败。

**密码错误重试**：密码认证失败（非用户取消）时 worker 置位 `Session.pw_auth_failed`（`session_password_auth_failed()` 查询），UI 在 `SEV_STATE` 收到 `SS_FAILED` 后不调用 `local_return`，而是进入 `Pane.pw_retry` 本地 Shell 密码重试模式：输出 `Permission denied, please try again.` 与 `user@host's password: `，输入不回显，回车将输入暂存到 `Pane.pw_override` 并通过 `session_set_password_override()` 一次性传给下一次连接尝试的 worker（worker 在 `do_authenticate` 中优先使用并随即清零，不写入 `Profile`），`Ctrl+C`/`Esc` 取消回到普通提示符。该逻辑对本地 Shell `ssh` 命令与打开会话完全一致。

### 6.5 非阻塞主循环

连接成功后 `libssh2_session_set_blocking(ssh, 0)`，`libssh2_keepalive_config(ssh, 1, 30)`，置 `connected=1`，随后每轮循环：

1. **读远端输出**：`libssh2_channel_read` 直到 `EAGAIN`；返回 `0` 即视为远端 EOF/通道关闭并退出循环（不能依赖 `libssh2_channel_eof` 判断：存在未读数据包时它可能持续返回 0 导致无法断开）；每块数据依次送入 `logger_feed`（logging）与 `term_feed`（libvterm），检查 `term_take_title` / `term_take_bell` 并投递事件，`term_drain_output` 收集终端自动应答（如 DA、DSR、OSC 回复），合并到待发送缓冲 `OutBuf`；`mark_dirty` 通知 UI。
2. **PTY 尺寸**：若 `resize_pending`，调用 `libssh2_channel_request_pty_size_ex`，成功后按 `resize_gen` 清除标记（失败且非 `EAGAIN` 同样清除，避免死循环）。
3. **发送数据**：从 `s->input` 队列取出到 `OutBuf`，循环 `libssh2_channel_write` 直到写完或 `EAGAIN`（未写完部分留在 `OutBuf` 下一轮继续）。
4. **Keepalive**：每 ≥1s 调用一次 `libssh2_keepalive_send`；返回错误且非 `EAGAIN` 时以 `SS_FAILED` 退出。
5. **事件驱动等待**：`SshShared` 持有 SSH socket 的 `sock_event`（`WSACreateEvent` + `WSAEventSelect(FD_READ|FD_WRITE|FD_CLOSE)`），每个 X11 中继、TCP/IP 转发本地监听 socket 与转发连接的本地 socket 同样注册事件。worker 用 `WaitForMultipleObjects` 同时等待 `wake_event`、`cancel_event`、`sock_event` 与全部 X11/转发 socket 事件（事件句柄在 relay/连接关闭后不立即销毁，而是退役到 `SshShared.retired_events` 直到 `shared_release` 统一关闭，避免等待快照中的句柄被复用）；超时为 ZMODEM 50ms、待发送/句柄截断/共享连接多通道/存在转发连接 5ms、其余 200ms。等待返回后调用 `WSAEnumNetworkEvents` 清空各 socket 的网络事件；本地 X11/转发输入与远端 SSH 数据均在 1–2ms 内唤醒处理，不再受 Windows 默认定时器分辨率（约 15–20ms）影响。

结束路径统一：回 `connected=0`；先投递最终 `SEV_STATE` 并调用 `logger_stop`，再以 500ms 的 `libssh2_session_set_timeout` 与 socket 超时做尽力而为的 EOF/关闭/释放（避免远端半关闭时阻塞导致界面一直显示已连接）；关闭 socket。若期间用户主动取消，则结束状态归一为 `SS_DISCONNECTED`（“已断开连接”）。

### 6.6 日志接入

- 自动日志：状态进入 `SS_CONNECTED` 后若 `profile.log_auto` 且在 worker 中直接按模板启动（`logger_start_path`，目录由 `config_effective_log_dir` 决定：Profile `log_dir` 指定 > 默认 `[程序目录]\logs`），成功投递 `SEV_LOG(1, path)`，失败投递 `SEV_LOG(0, err)` 由 UI 弹窗提示；若同时勾选“开始记录时，选择一个文件路径”（`log_prompt_path`），worker 不自动启动，UI 收到 `SS_CONNECTED` 后调用 `App_ToggleLog` 弹出保存对话框。
- 手动日志：未记录时 `App_ToggleLog` 计算默认路径（`App_LogDefaultPath` = 有效日志目录 + 展开模板）并调用 `dialogs_browse_logfile`（`GetSaveFileNameW`）让用户确认或另选目录/文件名，随后 `session_log_start_path` 启动；记录中再次点击直接 `session_log_toggle(false)` 停止。工具栏按钮在记录中显示绿色高亮与红色记录点，菜单项加勾选，状态栏显示“日志: 记录中”。
- `logger_stop` 会刷出剩余行并闭合 HTML 文档（raw 模式闭合 `<pre>`）。

### 6.7 Telnet 会话

`Profile.protocol` 为 `PLEX_PROTO_TELNET`（`.xsh` 中 `[CONNECTION] Protocol=TELNET`，默认 `SSH`）时，`worker_main` 在 TCP 连接成功后跳过 libssh2，直接进入 `run_telnet(s, sock, &end_state, end_text, ...)`：

- socket 设为非阻塞；状态切到 `SS_OPENING` 后发送初始协商：`WILL NAWS`、`WILL TTYPE`、`WILL SGA` 以及当前终端尺寸的 `SB NAWS`，随后置 `connected=1`、`SS_CONNECTED` 并调用 `start_auto_log`（与 SSH 共用自动日志逻辑）。
- 接收循环用状态机 `TelnetParser`（0 普通数据 / 1 收到 IAC / 2 命令+选项 / 3 子协商 / 4 子协商中的 IAC）解析字节流：
  - `IAC IAC` 还原为数据字节 `0xFF`；普通数据累积到 4096 字节后经 `tel_emit` 送入 `logger_feed` / `term_feed`，处理窗口标题、响铃与终端自动应答（`term_drain_output` 合并到待发送缓冲），并 `mark_dirty` 通知 UI；不使用 libvterm 之外的任何终端逻辑。
  - 选项协商 `tel_handle_neg`：`DO NAWS` → 回 `WILL NAWS` 并发送 `SB NAWS`；`DO TTYPE/SGA/BINARY` → 回 `WILL`；`WILL ECHO/SGA/BINARY` → 回 `DO`；其余一律 `WONT` / `DONT` 拒绝。
  - 子协商 `tel_handle_sb`：收到 `SB TTYPE SEND`（`IAC SB 24 1 IAC SE`）时回复 `SB TTYPE IS "xterm-256color"`（`24 0 ...`）。
- 输入方向：从 `s->input` 取出的数据经 `tel_append` 将数据中的 `0xFF` 转义为 `0xFF 0xFF` 后 `send` 排空；窗口尺寸变化（`resize_pending`）时调用 `tel_send_naws` 发送新的 `SB NAWS`。
- 循环休眠同为 `WaitForSingleObject(wake_event, pending ? 2 : 12)`；`recv` 返回 0 时以 `SS_DISCONNECTED`（“远端已关闭连接”）结束，Winsock 错误以 `SS_FAILED` 结束；用户主动断开时归一为 `SS_DISCONNECTED`。结束路径与 SSH 共用 worker `cleanup`（`ssh == NULL` 时跳过 libssh2 清理）。
- Telnet 会话不使用主机密钥校验、认证与 PTY 请求；终端尺寸由 NAWS 上报，终端类型由 TTYPE 上报。

### 6.7.1 串口会话

`Profile.protocol` 为 `PLEX_PROTO_SERIAL`（`.xsh` 中 `[CONNECTION] Protocol=SERIAL`）时，`worker_main` 不创建 TCP socket，直接进入 `run_serial(s, &end_state, end_text, ...)`：

- 端口来自 `Profile.serial_port`（默认 `COM1`）：普通名称前加 `\\.\` 前缀（如 `\\.\COM3`），以 `\` 开头的设备路径（如 `\\.\pipe\name`）原样使用；以 `FILE_FLAG_OVERLAPPED` 调用 `CreateFileW(GENERIC_READ|GENERIC_WRITE, OPEN_EXISTING)` 打开，失败以 `SS_FAILED` 和“无法打开串口 ... (Windows 错误 N)”结束。
- 真实串口打开后执行 `SetupComm`、`GetCommState`/`SetCommState` 配置 `DCB`（`BaudRate`、`ByteSize`、`StopBits`、`Parity`/`fParity`、`fOutxCtsFlow`/`fRtsControl`、`fOutX`/`fInX`、`fDtrControl`）以及 `SetCommTimeouts`（读超时 100 ms、写超时 3000 ms）与 `PurgeComm`；`\\.\pipe\` 命名管道跳过串口配置。
- 连接成功后置 `connected=1`、`SS_CONNECTED` 并启动自动日志；收发使用两个手动重置事件与 `OVERLAPPED` 结构异步读写，收到数据交给 `zm_process_stream`（因此终端、日志、ZMODEM 与 SSH/Telnet 共用同一管线）；输入队列写入串口，取消/断开通过 `cancel_event` 中止挂起的读写并关闭句柄。读错误按 `ERROR_BROKEN_PIPE`/`ERROR_PIPE_NOT_CONNECTED`/`ERROR_GEN_FAILURE` 等归为 `SS_DISCONNECTED`（“串口设备已断开”），其它为 `SS_FAILED`。
- 状态栏显示 `SERIAL <端口> <波特率> <数据位><校验字母><停止位> 状态`（如 `SERIAL COM3 115200 8N1 已连接`）。

### 6.8 共享 SSH 连接与复制 SSH Channel

- 每个已连接的 SSH 会话在 worker 中持有一个引用计数的 `SshShared`（`ssh` 会话、底层 `sock`、`sock_event`、`refs`、`dead`/`dead_state`/`dead_text`、`last_keepalive`、`x11_display`/`x11_relays`/`x11_count`、`retired_events` 与 `cs` 临界区）；`Session.shared` 在 `SS_CONNECTED` 后发布，完成握手/认证的初始通道也通过它统一管理。Telnet 会话不使用 `SshShared`。
- 对同一 `SshShared` 的所有 libssh2/socket 操作均在 `cs` 内串行执行；读、写、PTY 尺寸与 keepalive 调用持锁、`EAGAIN` 或数据块处理（ZMODEM/提示框）在锁外进行。每个通道仍拥有独立的 `Session`、`Term`、`Logger`、输入队列、ZMODEM 状态与 UI 事件。
- `session_can_share(s)`：当前会话为 SSH、状态 `SS_CONNECTED` 且共享连接未失效时返回真。`session_create_shared(source, profile, cfg, notify)` 在 `source->cs` 内对 `source->shared` 增加引用并创建新 `Session`（`shared_pre = true`），不复制密码/认证状态；其 worker 跳过 TCP/握手/认证，直接在共享连接上以阻塞模式（3s 超时，期间持 `cs`）执行 `channel_open_session` → `request_pty_ex` →（启用时）`x11_req` → `shell`，随后恢复非阻塞并进入相同的读写循环。因此即使传入的 profile 不含正确密码也能打开新通道。
- 错误传播：读/写/keepalive 出现非 `EAGAIN` 错误时在 `cs` 内标记 `dead` 并记录错误文本，其余通道的 worker 在下一轮循环看到后以同一错误状态退出；某个通道远端 EOF 或用户主动断开时只关闭自己的通道并释放引用。
- 清理：先向 UI 投递最终 `SEV_STATE`，再在 `cs` 内以 500ms 超时执行本通道的 `send_eof`/`close`/`free`（若连接仍存活则恢复非阻塞与 20s socket 超时），清空 `Session.shared` 并递减 `refs`；仅最后一个引用（`refs == 0`）负责 `session_disconnect_ex`、`session_free` 与关闭 socket。原会话先关闭时其余复制出的通道继续工作。
- 标签页入口：标签栏右键菜单 `WM_RBUTTONUP` 提供“复制”（`IDM_TAB_DUPLICATE`，`App_DuplicateActiveTab(false)`：用当前活动窗格的 `profile` 新建标签页并重新连接）与“复制 SSH Channel”（`IDM_TAB_DUPLICATE_CHANNEL`，`App_DuplicateActiveTab(true)`：`pane_connect_shared` 在共享连接上开新通道，不可共享时回退为重新连接）；双击标签页 `WM_LBUTTONDBLCLK` 等同“复制 SSH Channel”（Telnet/未连接时回退为重新连接）。

### 6.9 X11 转发（X DISPLAY 模式）

- **配置**：`Profile.forward_x11` 与 `Profile.x11_display`（默认 `localhost:0.0`），对应 `.xsh` 的 `[CONNECTION:SSH] ForwardX11=1/0` 与 `Display=`；写回时 `ForwardToXmanager=0`。`core/x11.c` 的 `x11_parse_display` 解析 `[IPv6]:显示号.屏幕号`（缺省主机/`unix`/`localhost` 视为本机），TCP 端口为 `6000 + 显示号`，同时返回屏幕号用于 `x11-req`。
- **连接与请求**：SSH 会话初始化后通过 `libssh2_session_callback_set2(ssh, LIBSSH2_CALLBACK_X11, x11_open_callback)` 注册入站 X11 通道回调；打开终端通道并分配 PTY 后，如启用转发则调用 `libssh2_channel_x11_req_ex(channel, 0, NULL, NULL, screen)`（libssh2 自动生成 `MIT-MAGIC-COOKIE-1` 随机 cookie）；远端拒绝请求时连接以 `SS_FAILED` 结束并提示“远端拒绝 X11 转发请求”。复制出的共享通道同样按自身 profile 请求 `x11-req`，并把使用的显示地址记录到 `SshShared.x11_display`。
- **入站通道与中继**：`SshShared` 内维护 `X11Relay` 链表（`LIBSSH2_CHANNEL*`、本地非阻塞 TCP socket、`WSAEVENT`、双向 `OutBuf` 与 EOF/关闭标志），所有字段与 libssh2 调用一样在 `SshShared.cs` 内访问。libssh2 在 `libssh2_channel_read` 等调用中收到服务器的 `x11` 通道打开请求时（此时已自动回复 OPEN_CONFIRMATION）触发 `x11_open_callback`，回调在 `sh->cs` 内连接本机 X 服务器（`localhost` 优先解析为 `127.0.0.1`，避免 Windows 仅返回 `::1` 而 Xming 只监听 IPv4；600ms 超时，启用 `TCP_NODELAY`）并挂入转发链表；连接失败时标记 dead 并在下一轮关闭通道。`x11_pump_shared` 每轮主循环调用：本地 socket `recv` → 立即 `libssh2_channel_write`（窗口满/EAGAIN 时留在 `to_remote` 缓冲），`libssh2_channel_read` → 本地 socket `send`（`WSAEWOULDBLOCK` 时留在 `to_local` 缓冲）；本地 EOF 发 `send_eof`，远端 EOF/通道关闭时在缓冲排空后关闭通道与 socket。中继读写由 socket 事件唤醒（见 6.5），在真实 `Xming + 192.168.23.6` 环境用 200 次 X11 `GetInputFocus` 往返测得中位 1.1ms、平均 1.6ms、最大 9.4ms。
- **清理**：通道正常关闭时在 `sh->cs` 内以 500ms 阻塞超时执行 `send_eof`/`close`/`free` 并恢复非阻塞；`shared_release` 在最后一个引用释放时、`libssh2_session_disconnect/free` 之前调用 `x11_free_all_locked` 关闭全部 X11 通道与本地 socket，并统一关闭退役的 `WSAEVENT`。已通过真实 Xming + Xshell 环境验证 `xeyes` 显示，并用真实 SSH（192.168.23.6）验证 X11 中继往返延迟。

### 6.10 TCP/IP 端口转发（Local / Remote / Dynamic SOCKS4/5）

- **配置与 Xshell 兼容字段**：`Profile.fwd_rules[32]` / `fwd_count`（`ForwardRule{type, source, port, local_only, host, target_port, description}`），类型编码 `PLEX_FWD_LOCAL=0`（本地(把远程目标映射到本地)：本机侦听 → 经远端连接目标主机）、`PLEX_FWD_REMOTE=1`（远程(把本地目标映射到远程)：远端侦听 → 连接本机目标主机）、`PLEX_FWD_DYNAMIC=2`（动态(SOCKS5)：本机 SOCKS4/4a/5 代理）。`.xsh` 对应 `[CONNECTION:SSH]` 的 `FwdReqCount` 与 `FwdReq_<n>_{Incoming,Source,Port,LocalOnly,Host,HostPort,Description}`（`Incoming` 值即上述类型编码；动态规则按 Xshell 约定写空 `Host` 与 `HostPort=0`；写回时删除超出当前条数的旧 `FwdReq_*` 键，端口夹在 0..65535）。
- **界面**：隧道页 `IDD_PAGE_SSH_TUNNEL` 上半部为仿 Xshell 的“TCP/IP转移”分组：`SysListView32`（`IDC_FWD_LIST`，列：类型/侦听端口/目标/说明，目标列对动态规则显示 `-`）与 `添加(A)...` / `编辑(E)...` / `删除(R)` 按钮（选中条目后可编辑/删除，双击条目直接编辑）；下半部保留“X11转发”分组。`IDD_FWD_RULE`“转移规则”对话框字段：类型(方向)（本地(把远程目标映射到本地)/远程(把本地目标映射到远程)/动态(SOCKS5)）、源主机、侦听端口、仅接受本地连接、目标主机、目标端口、说明；选择动态类型时置灰目标主机/目标端口标签与输入框，若侦听端口为空则自动填入默认端口 `1080`（新建规则侦听端口默认 `1080`）。确定时校验端口 1–65535、非动态规则目标主机非空且目标端口 1–65535；会话属性对话框内维护规则副本，点击“确定”写回 `Profile`。
- **绑定与去重**：`worker_main` 在 SSH 主连接与复制共享通道到达 `connected:` 时调用 `fwd_apply_profile_rules(s, sh)`（持 `sh->cs`）。无效规则跳过并投递 `SEV_NOTICE`；与 `sh->fwd_rules` 中已有规则（同类型/端口/仅本地/源主机；非动态还比较目标主机/端口）重复的跳过，因此复制出的共享通道不会重复绑定。本地/动态规则调用 `fwd_listen_local`（`local_only`、`localhost`、空源主机 → `127.0.0.1`，`*`/`any` → `0.0.0.0`，其它按输入解析；`getaddrinfo`/`bind`/`listen`，非阻塞，注册 `WSAEVENT` `FD_ACCEPT|FD_CLOSE`）；远程规则调用阻塞 3 秒超时的 `libssh2_channel_forward_listen_ex(sh->ssh, bind_host, port, &bound, 16)`（`local_only`/`localhost`→`localhost`，`*`→`*`）并保存 `LIBSSH2_LISTENER*`。绑定失败（端口被占用、无权限、远端拒绝等）与无效规则以 `SEV_NOTICE` 事件投递，终端窗格写入状态栏提示区显示，不影响会话本身。
- **连接状态机**：`SshShared.fwd_conns` 维护最多 `FWD_MAX_CONNS=128` 条 `FwdConn`（`rule, state, sock, ev, channel, to_remote/to_local OutBuf, target_host, target_port, sock_eof, chan_eof, eof_sent, dead, deadline, socks_ver/step/buf/len`）；状态 `FC_SOCKS → FC_NEED_OPEN → FC_OPENING → FC_RELAY → FC_CLOSING`（远程转发本机目标连接阶段为 `FC_LOCAL_CONNECT`）。所有字段与 libssh2 调用在 `sh->cs` 内访问（worker 是唯一泵电）：
  - **本地转发**：`accept` 本地连接（循环直到 `WSAEWOULDBLOCK`），设置 `TCP_NODELAY`，进入 `FC_NEED_OPEN`；在 `FC_OPENING` 用非阻塞 `libssh2_channel_direct_tcpip_ex(sh->ssh, target_host, target_port, "127.0.0.1", rule_port)` 发起通道（EAGAIN 重试，同一时刻只允许一条连接处于 OPENING 避免 libssh2 并发调用），成功后进入 `FC_RELAY`；客户端在建立通道前早到的数据先缓存在 `to_remote`。
  - **远程转发**：每轮对每个远程 listener 调用 `libssh2_channel_forward_accept`（最多 8 个/轮），收到后对目标主机做非阻塞本机 `connect`（`localhost` → `127.0.0.1`，`FC_LOCAL_CONNECT` 用 `select` 检查 `SO_ERROR`，10 秒超时），成功后进入 `FC_RELAY`。
  - **动态（SOCKS4/4a/5）**：本地 `accept` 后进入 `FC_SOCKS`，读取客户端握手（最多 600 字节缓冲）：SOCKS5 先协商方法（仅 `0x00` 无认证，否则回 `05 FF`），再解析 `CONNECT` 请求的 IPv4 / IPv6 / 域名目标，回 10 字节成功应答后进入 `FC_NEED_OPEN`；SOCKS4 解析 `USERID\0`，SOCKS4a（IP `0.0.0.x`）再解析域名；错误回对应失败码（5 连接被拒、7 命令不支持、8 地址类型不支持）并进入 `FC_CLOSING` 排空应答后关闭。
  - **中继**：`FC_RELAY` 每轮执行 `to_remote` 写通道 → 读本地 socket（最多 4×16KiB，缓冲上限 64KiB）→ 再写通道 → 读通道（`libssh2_channel_read`）→ 写本地 socket（`WSAEWOULDBLOCK` 留在 `to_local`）；本地 EOF 且 `to_remote` 排空后 `libssh2_channel_send_eof`，通道 EOF 且 `to_local` 排空后关闭。`FC_CLOSING` 写完应答后关闭，超时 5 秒兜底。
- **唤醒与清理**：`shared_collect_wait_handles_locked` 收集监听 socket 与转发连接的事件句柄，`shared_clear_net_events` 统一 `WSAEnumNetworkEvents`；存在 `fwd_conns` 时等待超时缩短为 5ms。`fwd_conn_destroy_locked` 解除事件绑定、以 500ms 阻塞超时关闭通道（`fwd_close_channel_locked`，与 X11 相同）、退役事件句柄并关闭 socket；`shared_release` 在 `libssh2_session_disconnect/free` 之前调用 `fwd_free_all_locked` 销毁所有连接、关闭监听 socket 并 `libssh2_channel_forward_cancel` 取消远端 listener。已用真实 SSH 服务器端到端验证：本地转发读取远端 SSH banner、远程转发访问本机 HTTP 服务、动态 SOCKS5（IPv4 与域名）、SOCKS4/4a 访问远端 HTTP 服务及不可达目标的失败回码。

### 6.11 SSH 通过代理连接（SOCKS5 / SOCKS4 / SOCKS4A / HTTP CONNECT）

- **配置**：`Profile` 增加 `proxy_enabled`、`proxy_type`（`PLEX_PROXY_SOCKS5=0`、`PLEX_PROXY_SOCKS4=1`、`PLEX_PROXY_SOCKS4A=2`、`PLEX_PROXY_HTTP=3`）、`proxy_host[256]`、`proxy_port`（默认 1080）、`proxy_user[128]`、`remember_proxy_pass` 与 `proxy_pass_enc[2048]`。内存中的代理密码使用 DPAPI+Base64（`profile_set_proxy_password` / `profile_get_proxy_password`），与 SSH 密码/口令一致；`.xsh` 写入时转换为 Xshell 兼容加密（`xsh_password_encrypt`），读取时用 `xsh_password_decrypt` 解密。
- **`.xsh` 持久化**：`[CONNECTION:PROXY]` 写 `StartUp=1/0` 与 `Proxy=<host>:<port>`（未配置时为空）；完整配置写入 `[PlexShell]` 的 `ProxyType` / `ProxyHost` / `ProxyPort` / `ProxyUser` / `ProxyPass`（仅当配置了代理主机、端口、用户名或启用代理时写出；清空代理时删除这些键）。加载时优先读取 `[PlexShell]` 字段；若只有纯 Xshell 风格的 `StartUp=1` 和 `Proxy=host:port`，回退按 SOCKS5 解析主机与端口。
- **连接流程**：`worker_main` 在 `SS_CONNECTING` 阶段调用 `tcp_connect`。仅当 `proxy_enabled` 且协议不是串口时启用代理：先校验代理主机/端口，再用 `tcp_open_host` 非阻塞连接代理服务器（15 秒超时、可取消、失败错误带“代理服务器”前缀），随后在仍为非阻塞的 socket 上执行 `proxy_handshake`（15 秒握手超时，`sock_wait_io`/`sock_send_all`/`sock_recv_exact` 均以 100ms `select` 轮询检查 `is_cancelled`）：
  - **SOCKS5**：提供无认证（`0x00`）或（填写了用户名时）无认证+用户名密码（`0x02`）方法；服务端选择 `0x02` 时按 RFC 1929 发送用户名/密码并校验响应；`CONNECT` 请求按目标主机类型发送 IPv4（`0x01`）/ IPv6（`0x04`）/ 域名（`0x03`）；解析应答中的 `rep` 并给出中文错误（连接被拒绝、主机不可达、连接不被允许等），完整读取绑定地址与端口且不过量读取，避免吞掉随后到达的 SSH banner。
  - **SOCKS4 / SOCKS4A**：`SOCKS4` 在本地用 `getaddrinfo(AF_INET)` 解析目标主机为 IPv4；`SOCKS4A` 发送 `0.0.0.1` 并在 USERID 后发送目标主机名，由代理解析；解析 8 字节应答 `0x5A` 成功，其余按 `0x5B/0x5C/0x5D` 给出原因。
  - **HTTP 1.1（HTTP CONNECT）**：发送 `CONNECT host:port HTTP/1.1`（IPv6 主机自动加方括号）与 `Host` / `Proxy-Connection: Keep-Alive`；提供用户名或密码时附加 `Proxy-Authorization: Basic base64(user:pass)`；响应头逐字节读取到 `

`（不消耗隧道内 SSH 数据），解析状态码，2xx 视为成功，407 提示检查用户名密码，其它状态返回状态行文本。
  - 握手成功后恢复阻塞 socket、设置 20 秒收发超时与 `TCP_NODELAY`，返回隧道 socket 继续既有的 libssh2 握手/认证流程；取消或失败时关闭 socket 并清除 `Session.sock`。
- **界面**：类别树 `连接 → SSH` 下新增“代理”节点，对应 `SESSION_PAGE_SSH_PROXY` 与 `IDD_PAGE_SSH_PROXY`（202×158 DLU）。页面控件：复选框“连接到代理服务器(C)” `IDC_PROXY_ENABLE`；类型下拉 `IDC_PROXY_TYPE`（`SOCKS5` / `SOCKS4` / `SOCKS4A` / `HTTP 1.1`）；主机 `IDC_PROXY_HOST`、端口 `IDC_PROXY_PORT`、用户名 `IDC_PROXY_USER`、密码（`ES_PASSWORD`）`IDC_PROXY_PASS`；未勾选时置灰除复选框外的所有代理控件（`session_update_proxy_controls`）。保存时读取并 trim 主机/用户名，端口必须是 1–65535；启用代理时校验主机非空与端口合法；密码非空即以 DPAPI 加密保存（无“记住密码”开关，行为与 Xshell 代理密码一致）。编辑既有会话时从 `Profile` 解密回显密码。
- **错误提示**：所有代理握手错误都带 `代理服务器 host:port`，目标阶段错误同时带 `目标 host:port` 并明确阶段：连接代理失败/被拒、代理未响应握手（方法协商/认证）、代理在握手阶段关闭，以及“经由代理服务器连接目标超时/失败（应答关闭、rep 码或 HTTP 状态）”。
- **验证**：单元测试 `test_proxy_xsh` 覆盖默认值、`.xsh` 读写往返、密码密文无明文、清空代理删除私有键、纯 `StartUp/Proxy` 回退与 DPAPI 辅助；端到端使用临时 SOCKS5（无认证/带认证）/SOCKS4/SOCKS4A/HTTP/HTTP 认证代理连接真实 SSH 服务器（192.168.23.6:61555）完成认证并执行远端命令，同时验证认证缺失/错误、目标拒绝、代理拒绝等失败提示；代理页在隔离数据目录下截图检查。

### 6.12 登录脚本（Expect/Send 规则与连接时运行脚本）

- **数据模型与 `.xsh`**：`Profile` 增加 `use_expect_send`、`expect_send[PLEX_MAX_EXPECT_SEND=32]`（`ExpectSendRule{expect[PLEX_EXPECT_LEN=128], send[PLEX_SEND_LEN=256]}`）、`expect_send_count`、`use_init_script` 与 `script_path[512]`。`.xsh` 在 `[CONNECTION:AUTHENTICATION]` 写入 Xshell 兼容键 `UseExpectSend=1/0`、`UseInitScript=1/0`、`ScriptPath=`（为空时删除该键）、`ExpectSend_Count=<n>`、`ExpectSend_Expect_<i>` 与 `ExpectSend_Send_<i>`；读取时在缺少新命名键时回退 `ExpectSend_<i>_Expect` / `ExpectSend_<i>_Send` 旧写法；写回时删除超出当前条数（以及旧计数）的冗余规则键。
- **匹配器（`core/login_script.c`）**：`LoginMatcher` 保存下一条规则索引、后缀缓冲区（512 字节）、已缓冲长度、最大 Expect 长度与完成标志。`login_matcher_reset` 在规则未启用或条数为 0 时直接标记完成，否则计算 `max_expect` 并跳过 Expect 为空的规则。`login_matcher_feed` 将远端输出逐字节追加到缓冲区（只保留末尾 `max_expect-1` 字节，避免长 Expect 无限增长），对当前规则做大小写不敏感的完整 Expect 后缀匹配；命中后通过回调发送 Send 文本并确保以 `\r` 结尾（Send 已以 `\r`/`\n` 结尾则不重复追加），再推进到下一规则并继续匹配同一数据块的后续字节；每条规则只触发一次，全部规则完成后不再匹配。
- **脚本文件**：`login_script_read_file` 使用 `CreateFileW` 读取不超过 256 KB 的脚本，自动识别 UTF-16 LE BOM（`FF FE`，转换宽字符后转 UTF-8）与 UTF-8 BOM，否则按 UTF-8 原样返回；失败返回 NULL。`login_script_next_command` 逐行取出命令，trim 首尾空格/`\t`/`\r`，跳过空行与 `#` 开头注释行。
- **会话集成（`ssh/session.c`）**：`Session` 新增 `login` 匹配器、`login_script_text/pos`（脚本内容与当前读取位置）、`login_script_active` 与 `login_script_next_ms`（下次发送时间），`session_destroy` 释放脚本内容。`login_script_begin` 在 SSH 主连接、共享 SSH Channel（`shared_pre` 分支）、Telnet 与串口连接成功并启动自动日志后调用：先 `login_matcher_reset`，若启用脚本且路径非空则读文件（失败投递 `SEV_NOTICE` 在状态栏提示），成功后置活动标志并把首条命令延后约 300 ms 发送。`login_script_feed` 在 `ssh_emit_term` 入口（`logger_feed` 之前）调用，使 Expect/Send 对 SSH 与 Telnet/串口的终端输出都生效，ZMODEM 传输帧不喂给匹配器；`login_script_tick` 在 `run_telnet`、`run_serial` 与 SSH 主循环中每轮检查，活动且无 ZMODEM、到达时间时取下一行命令追加到待写队列并追加 `\r`，间隔约 150 ms，命令耗尽后结束；SSH 主循环在脚本活动期间把 `WaitForMultipleObjects` 超时缩短为 20 ms 以保证脚本命令及时发出。
- **界面**：类别树在 `连接 → 用户身份验证` 下新增子节点“登录脚本”，对应 `SESSION_PAGE_LOGIN_SCRIPT` 与 `IDD_PAGE_LOGIN_SCRIPT`（202×158 DLU）：复选框“执行以下等待并发送规则(X)”（`IDC_ES_ENABLE`）、`SysListView32` 规则列表（`IDC_ES_LIST`，列 `Expect` / `Send`，`LVS_EX_FULLROWSELECT`，双击条目编辑）、按钮 `添加(A)...` / `编辑(E)...` / `删除(R)` / `上移(U)` / `下移(D)`（`IDC_ES_ADD/EDIT/DEL/UP/DOWN`，未选中条目时编辑/删除禁用，首行禁上移，末行禁下移）、复选框“连接会话时运行脚本(S)。”（`IDC_ES_RUNSCRIPT`）、脚本路径输入框 `IDC_ES_SCRIPT` 与浏览按钮 `IDC_ES_BROWSE`（未勾选时禁用输入框与浏览）。添加/编辑打开模态对话框 `IDD_EXPECT_RULE`（标题“等待并发送规则”/“添加等待并发送规则”，字段：等待文本 `IDC_ER_EXPECT`、发送文本 `IDC_ER_SEND` 与说明文字），确定时校验两字段非空且不超长。`SessionDlg` 持有规则工作副本（上限 32 条，超出时提示），点击“确定”写回 `Profile`；启用连接脚本但未填写路径时拒绝保存。脚本文件通过 `dialogs_browse_script`（`GetOpenFileNameW`，过滤器 `*.txt;*.sh;*.cmd;*.bat`，标题“选择登录脚本”）选择。

---

## 7. 终端内核（`src/term/term.c`）

### 7.1 libvterm 配置

- `vterm_new(rows, cols)`、`vterm_set_utf8(1)`、`vterm_output_set_callback` 捕获终端应答。
- 使用 `vterm_obtain_screen` / `vterm_obtain_state`；启用 `vterm_screen_enable_altscreen` 与 `vterm_screen_enable_reflow`；`VTERM_DAMAGE_SCROLL` 合并 damage。
- 调色板：创建后把 `PLEX_PALETTE`/`plex_xterm256` 的 256 色注入 `vterm_state_set_palette_color`，默认前/背景色设为 `PLEX_THEME_FG/BG`，使 libvterm 输出的颜色与渲染器、日志器一致。
- 屏幕回调：`damage`、`movecursor`、`settermprop`（光标可见性/形状、标题、鼠标模式由 libvterm 状态同步）、`bell`、`resize`、`sb_pushline`、`sb_popline`、`sb_clear`、`sb_clear`。

### 7.2 滚动缓冲

- `PlexLine { PlexCell *cells; int cols; bool wrapped; }` 环形缓冲，容量 `scrollback_lines`；`sb_pushline` 时把顶部被滚出的行转换成 `PlexCell` 存入；回滚缓冲与实时屏幕行在快照中拼接为统一绝对行号。
- `sb_popline` 用于终端缩放/reflow 时回填。
- 软换行判定：行最后一个有效单元格非空 → `wrapped=1`，供 `term_copy_range` 在软换行处不插入 CRLF、以及帧的 `wrapped` 输出。

### 7.3 单元格转换

- `vcell_to_plex`：libvterm 宽字符的尾格 `chars[0] == 0xFFFFFFFF` 转换为 `width=0`；宽字符基格 `width=2`；颜色通过 `vcol_to_rgb` 处理 `VTERM_COLOR_DEFAULT_MASK` 得到 `PLEX_COLOR_DEFAULT`。
- 属性位映射：bold/italic/underline/blink/reverse/strike/conceal → `PLEX_ATTR_*`。
- 光标：快照时用 `vterm_state_get_cursorpos` 取实时光标；滚动离开底部时隐藏光标。

### 7.4 输入编码与终端字符编码

- `term_encode_key(t, VTERM_KEY_*, VTERM_MOD_*)`：方向键/功能键/Enter/Tab/Backspace/Esc 等交 libvterm 编码（遵循 DECCKM 应用光标、modifier 参数等）。
- `term_encode_unichar(t, cp, mods)`：可打印字符、Ctrl 控制字符与 Alt 前缀编码。
- 粘贴：`term_encode_paste_text(t, text, out)` 把宽字符文本编码为终端输入；内容字符逐个 `encode_unichar`，换行统一归一为 `\r`；不做 bracketed paste 包裹，多条命令按原始输入逐行提交，使远端逐行显示提示符并执行（与 Xshell 5 行为一致）。
- **远程字符编码**（`core/encoding.c`）：`Profile.encoding` 保存会话编码 id（默认 `UTF-8`，可选 `GB18030`、`GBK`、`Big5`、`Shift_JIS`、`EUC-KR`、`ISO-8859-1`、`Windows-1252`、`Windows-1251`、`KOI8-R`），`.xsh` 对应 `[TERMINAL] CodePage`（Xshell 数值代码页，如 65001/936/950）。`ssh_emit_term` 在喂给 Shell Integration 过滤、登录脚本、日志与 libvterm 之前，用 `PlexDecoder`（按窗口代码页增量解码，跨块保留 1–3 字节不完整多字节序列，非法字节替换为 U+FFFD）把远端输出转为 UTF-8；`session_send` 以及登录脚本发送文本时用 `plex_encode_utf8` 把 UTF-8 转为远端编码字节；ZMODEM 二进制流绕过转换。工具栏或 `session_set_encoding` 在运行期切换编码后立即生效（已显示内容不重解码）。
- 鼠标：`term_mouse_move` / `term_mouse_button` 交给 libvterm，由远端启用的模式决定是否输出（支持 SGR 1006 等）。

### 7.5 选词与复制范围

- `term_select_word(t, abs_line, col, &sl,&sc,&el,&ec)`：按 `word_char` 规则（字母数字及 `_ - . / : @ % + ~ = ? & # ,`、非 ASCII 视为词字符）扩展选区；非词字符（如空格）则选择连续相同字符。
- `term_copy_range`：在统一绝对坐标上按行提取；越过软换行继续拼接、不插 CRLF；每行去除尾部空格；跨行用 `\r\n` 连接；宽字符正确跳过尾格/自动吸收。
- `term_find(t, query, flags, start_line, start_col, backward, wrap, &l0,&c0,&l1,&c1)`：在统一绝对坐标上跨回滚缓冲与当前屏搜索，`flags` 为 `PLEX_FIND_CASE`（1，区分大小写）、`PLEX_FIND_WORD`（2，全字匹配，按 `word_char` 判断相邻词字符）、`PLEX_FIND_REGEX`（4，内置小型回溯正则引擎：`.` `*` `+` `?` `[]` `[^]` `^` `$` `\d/\w/\s` 及其反义、`|` 分支、`\` 转义）；通过 `line_cells_locked` 读取物理行并用 `line_is_continuation_locked` 把软换行续行合并为逻辑行（匹配可跨行），结果起止为物理绝对行/列（结束列按宽字符宽度取闭区间末列）；向前查找首个起点不早于 `(start_line,start_col)` 的匹配，向后查找最后一个起点早于该位置的匹配，`wrap` 允许首尾回绕；每行末尾空白不参与匹配。

### 7.6 快照

`term_snapshot(t, scroll_offset, f)`：加锁，校正 `scroll_offset ∈ [0, sb_count]`，计算 `top = total_lines - rows - scroll_offset`，填充 `cells/wrapped`，设置 `view_top/sb_count/total_lines/alt_screen/cursor_*/mouse_mode` 等字段；`cells` 按需 `xrealloc` 复用。

---

## 8. 渲染（`src/ui/render.c`）

- **设备资源**：进程级单例 `ID2D1Factory` 与 `IDWriteFactory`（`InitOnceExecuteOnce`）；每个 `Pane` 一个 `Renderer`，持有 `ID2D1HwndRenderTarget`、单色画刷、文本格式。
- **字体格式**：等宽 `Consolas` 的 normal/bold/italic/bold-italic 四种（失败时回退 `Cascadia Mono`），CJK/非 ASCII 使用 `Microsoft YaHei UI`，占位/居中文字使用 `fmt_ui`。`cell_w` 通过 `CreateTextLayout(L"M")` 的 `GetMetrics` 实测宽度；`cell_h = height + 2`。
- **绘制流程**（`renderer_paint`）：
  1. 获取/重建目标（`D2DERR_RECREATE_TARGET` 时释放并在下一帧重建；尺寸变化调用 `Resize`）；
  2. 清屏为 `PLEX_THEME_BG`（黑）；
  3. 取 `t = pane_display_term(p)`（本地 Shell 或远端会话终端）；若为空则绘制未连接占位提示；
  4. 否则先 `term_snapshot(t, p->scroll_offset, &p->frame)`；
  5. 背景层：按行合并连续相同背景色的单元格批量 `FillRectangle`，覆盖选区底色 `#3A6EA5`（选中格前景白色）；查找命中由 `cell_find`（`Pane.find_hits/find_hit_cur`）叠加高亮：当前命中橙色 `#F3A03A`、其他命中黄色 `#FFE27A`，命中文字统一深色 `#1A1A1A`（优先级高于选区）；
  6. 文字层：ASCII 可打印字符按相同样式批量 `DrawText`；非 ASCII 与 CJK 逐字符绘制（宽字符占 2 格并水平居中）；处理下划线/删除线/隐藏属性；
  7. 光标（活动窗格半透明块 / 非活动窗格空心框）；
  8. IME 内联组合预览（在当前光标位置绘制深蓝底白字的 `p->comp` 与下划线）；
  9. 滚动条：非备用屏且 `sb_count > 0` 时在右侧绘制轨道与滑块，位置由 `scroll_offset / sb_count` 决定；
  10. 活动窗格 2px 边框；
  11. `EndDraw`。
- **主题**（`src/core/style.h` + `src/core/theme.c`）：内置 `classic`（默认前景 `0xD4D4D4`、背景 `0x000000`、选区背景 `0x3A6EA5`）、`xterm`（XTerm 标准色板：前景 `0xE5E5E5`、背景 `0x000000`，ANSI 0–15 为 `#000000 #CD0000 #00CD00 #CDCD00 #0000EE #CD00CD #00CDCD #E5E5E5` / `#7F7F7F #FF0000 #00FF00 #FFFF00 #5C5CFF #FF00FF #00FFFF #FFFFFF`）、`campbell`、`solarized-dark`、`one-dark`、`dracula`、`solarized-light`、`light` 八套配色。每个窗格通过 `pane_theme(p)` 取自己的 `PlexTheme`（会话配置优先，否则用全局默认 `g_theme`），渲染时按该主题解析前景/背景/光标/选区色（`plex_resolve_fg_in/bg_in`）；`term_apply_theme_of(Term*, const PlexTheme*)` 把对应调色板与默认色注入 libvterm 实例（`plex_xterm256_in`）。`.xsh` 读取时 `[PlexShell] ColorScheme` 优先，其次回退 `[TERMINAL:WINDOW] ColorScheme`（按方案 id 忽略大小写与空格/连字符匹配，如 `XTerm` → `xterm`、`Solarized Dark` → `solarized-dark`），未知名称保持为空并继承全局主题。终端字体族/字号由 `pane_apply_metrics` 按窗格会话配置传入 `renderer_set_font`（失败时回退 Consolas / Cascadia Mono / Courier New），光标形状读取 `pane_cursor_style(p)`。日志器仍使用全局 `g_theme` 调色板。
- **DPI**：`renderer_set_font(font_pt, dpi)` 在字体或 DPI 变化时重建文本格式与度量；`App_ApplyDpi` 遍历所有窗格更新并触发重排。
- **清晰度处理**：终端字号像素、单元格宽高（由 “M” 度量取整）和文字/下划线/光标/滚动条坐标均对齐整数像素；渲染目标显式启用 `D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE`，`DrawText` 使用 `DWRITE_MEASURING_MODE_GDI_CLASSIC`，减少小字号在深色背景上的发虚与彩边。自绘控件（`chrome.c`）使用 32bpp top-down DIB Section 双缓冲以保留 GDI ClearType；工具栏图标改为基于 16 单位网格的矢量绘制，按 17px 目标尺寸渲染（先 4x 超采样再按目标像素面积平均缩放），不再使用 24→16 的 `StretchBlt` 缩放。

---

## 9. UI 与交互（`src/ui/chrome.c`, `src/ui/pane.c`, `src/main.c`）

### 9.1 窗口结构

| 窗口类 | 创建者 | 说明 |
| --- | --- | --- |
| `PlexShellMainWindow` | `main.c` | 顶层窗口：系统标题栏与菜单栏；客户区放工具栏、标签栏、会话管理器、标签视图区、状态栏；无边框拖拽逻辑交给系统 |
| `PlexToolbar` | `chrome_create` | 经典工具栏：带自绘图标的按钮（新建、会话、左右分屏、上下分屏、复制、粘贴、查找、配色方案、编码、字体大小、日志、提醒、断开；快速连接仅保留在文件菜单）；其中“新建会话”和“打开会话（会话）”按钮仅显示图标不显示文字，其余按钮显示图标 + 文字标签；“会话”按钮右侧紧邻一个小三角下拉按钮（`g_tb_arrow_rc`，`toolbar_open_session_menu`，与图标组成分段按钮，共用悬停/选中背景），点击弹出目录树菜单：顶部“打开(O)... Alt+O”（`dialogs_show_sessions` 弹出会话窗口）与“本地Shell(L)”（新建本地 Shell 标签），分隔线后按文件夹生成子菜单（默认折叠、鼠标悬停展开，嵌套文件夹逐级展开；根目录会话直接列出在末尾），选择会话经 `App_ConnectInActivePaneOrNewTab` 连接；“会话”按钮本身（`IDM_VIEW_PANEL`）与 `查看 → 会话... Alt+O` 同样弹出会话窗口；**配色方案 / 编码 / 字体大小**三个图标＋下拉箭头按钮（`ToolbarItem.dropdown`，`IDM_VIEW_COLOR_SCHEME` / `IDM_VIEW_ENCODING` / `IDM_VIEW_FONT_SIZE`，菜单项带勾选）分别弹出主题预设（`toolbar_open_color_menu` → `App_SetColorScheme`）、终端编码（`toolbar_open_encoding_menu` → `App_SetEncoding`，无会话档案的本地 Shell 禁用）与“更改字体”下拉小窗口（`toolbar_open_font_menu` → `dialogs_show_font_popup`，`IDD_FONT_CHOOSER`：无标题栏 `WS_POPUP | WS_BORDER` 弹窗，定位在按钮正下方，仅有两个并排下拉框——左侧等宽字体名下拉、右侧可编辑字号下拉，无文字标签与确定/取消按钮；字号预设列表由 `plex_font_size_presets` 生成，可手动输入 6–200，选择或输入后立即调用 `App_SetFontFamily` / `App_SetFontSize` 生效，点击窗口外或其他窗口失焦或 Esc 自动关闭），作用于当前活动窗格并写回会话 `.xsh`（无档案时改全局 `settings.ini`）；悬停高亮、按下效果、禁用变灰；不可用时按钮点击无效并提示；每个按钮通过 `ToolbarItem.tip` 与子窗口 tooltip（`TTF_SUBCLASS`，`toolbar_sync_tips` 在按钮矩形/DPI 变化时重建工具）悬停显示功能名称与快捷键（如 `新建会话 (Alt+N)`、`复制选区 (Ctrl+Insert / Ctrl+Shift+C)`） |
| `PlexLinkBar` | `chrome_create` | 链接栏（工具栏与标签栏之间）：显示 `folder` 为 `Links` 的会话（即 `Links\` 目录下的 `.xsh` 文件）；最左侧为 Xshell 风格的“小窗口+右箭头”添加按钮（悬停提示“添加到链接栏”，`App_AddActiveSessionToLinks` 把当前活动窗格的会话移入 `Links\` 目录：已有会话用 `sessions_add_to_links` 移动 `.xsh` 文件，临时会话先在 `Links\` 新建 `.xsh`，同文件夹重名追加序号）；链接项带书签图标，点击通过 `App_ConnectInActivePaneOrNewTab` 打开会话（活动窗格为本地 Shell 时直接复用当前窗格，否则在新标签页连接）；按住拖动可调整链接顺序（`App_MoveLinkSession`，仅调整运行期内存顺序，不写回文件） |
| `PlexTabBar` | `group_tabbar_create` | 分组标签栏（每个 `Group` 一个实例）：标签显示为“序号 标题”（序号为标签在该分组 `tabs[]` 中的位置，从 1 开始，关闭标签后自动重排），编号左侧绘制连接状态圆点（绿=已连接、橙=连接中、蓝=认证/打开中、红=未连接/失败；非当前标签或非活动分组收到远端输出时改为蓝底白色叹号徽标，切回后恢复为状态圆点）；宽度随显示文本自适应（最小 68 px、最大 224 px，含圆点预留，标签上边距 2px、关闭按钮 14px，标题过长时截断）；活动标签高亮（活动分组顶部显示主题蓝条）；每标签带关闭按钮 `X`（悬停高亮红色）；末尾 `+` 在该分组新建标签页并直接进入本地 Shell；标签过多时显示左右溢出滚动箭头；滚轮滚动标签；双击空白同样新建本地 Shell 标签；标签可拖动：同组调整顺序、跨组移动，拖到目标分组终端区中心另一侧即在该分组对应半区新建分屏（悬停标签栏时显示插入线并预览整块终端区，详见 4.2） |
| `PlexPanel` | `chrome_create` | 会话管理器面板：标题“会话管理器”；按文件夹分组显示会话（文件夹头行 + 会话行，根目录空串分组排最前，其余按名称不区分大小写排序）；底部“新建/编辑/复制/删除”按钮；右键菜单：会话项“连接/编辑/复制/删除/添加到链接栏（非 Links 时）/移动到文件夹...”，文件夹头“新建会话.../新建(子)文件夹.../重命名文件夹.../删除文件夹/刷新（Links 文件夹不显示重命名/删除）”，空白处“新建文件夹.../刷新”；双击会话连接；选中项高亮；滚轮滚动 |
| `PlexStatusBar` | `chrome_create` | 状态栏：连接状态圆点与 `SSH2 user@host:port 状态`（Telnet 会话为 `TELNET host:port 状态`，串口会话为 `SERIAL 端口 波特率 8N1 状态`；失败时显示错误摘要）、当前窗格尺寸 `尺寸: 列x行`、日志状态 `日志: 记录中/关闭`、`PlexShell 版本` |
| `PlexQuickBar` | `chrome_create` | 快速命令栏（状态栏上方，高 24px 按 DPI 缩放）：按 `quick_cmds` 顺序绘制命令按钮（名称前加序号如 `1. 名称`，对应第 1 条命令的 `Ctrl+F1`；名称优先，否则命令文本，自适应宽度并省略过长文本），悬停高亮；左键单击按钮调用 `App_TriggerQuickCommand` 向活动窗格发送命令；双击空白处弹出“添加快速命令”对话框；右键按钮弹出“编辑/删除”菜单；空栏显示提示“双击空白处添加快速命令（快捷键 Ctrl+F1 起）” |
| `PlexTabView` | `tabview_create` | 每个终端标签的容器窗口（单窗格铺满，`WM_SIZE` → `tabview_layout`）；非活动标签视图隐藏 |
| `PlexSplitter` | `app.c`（`group_node_new_split`） | 分组间的 6px（DPI 缩放）分隔条（父窗口为主窗口），悬停/拖动调整分组分割树 `GroupNode.ratio` 并调用 `App_Layout`，双击恢复 50/50 |
| `PlexDragPreview` | `chrome.c`（`drag_preview_show`） | 标签拖拽预览块：`WS_EX_LAYERED \| WS_EX_TRANSPARENT \| WS_EX_TOOLWINDOW \| WS_EX_NOACTIVATE \| WS_EX_TOPMOST` 的弹出窗口（属主为主窗口），半透明主题蓝填充 + 白色 2px 内边框，`WM_NCHITTEST` 返回 `HTTRANSPARENT` 不拦截鼠标；懒创建，拖动期间只要 `App_TabDropTarget` 有结果即始终显示（光标移出窗口时按工作区边界夹取），显示目标分组对应半区的分屏区域（悬停标签栏时为整块终端区），松开/取消/丢失捕获时 `SW_HIDE` |
| `PlexPane` | `pane_create` | 终端窗格：绘制终端（远端会话或本地 Shell）、所有键盘/IME/鼠标交互、右键菜单、会话事件处理 |

`chrome_layout(app)`（`WM_SIZE` 与显示/隐藏切换时调用）自顶向下计算：工具栏高度 `chrome_toolbar_height()`（23px）、链接栏 `chrome_linkbar_height()`（24px）；底部自下而上放置状态栏（`chrome_status_height()`，22px）与快速命令栏（`chrome_quickbar_height()`，24px，位于状态栏上方）；会话管理器宽度 `chrome_panel_width()` 占据左侧。剩余工作区交给 `group_layout(g_app.group_root, ...)`：每个分组叶子在区域顶部放置自己的标签栏（`chrome_tabbar_height()`，24px；可在查看菜单隐藏），下方放置该分组的活动标签视图，其余标签视图隐藏并保持尺寸；分组之间由 6px `PlexSplitter` 分隔并可按 `ratio` 拖动。以上像素值均在 96 DPI 下定义并按 DPI 缩放。会话管理器行高：标题 24px、文件夹头 20px、会话行 22px、底部按钮区 28px。主窗口设置最小尺寸 640×420（按 DPI 缩放）。快速命令栏为全局唯一控件，命令发送到 `App_ActivePane()`（活动分组当前标签）。

### 9.2 菜单与命令

| 菜单 | 命令 | ID | 说明 |
| --- | --- | --- | --- |
| 文件 | 新建会话... | `IDM_FILE_NEW_SESSION` (1001) | 打开会话属性对话框（新建），`Alt+N` |
| 文件 | 快速连接... | `IDM_FILE_QUICK_CONNECT` (1002) | 快速连接对话框，`Alt+Q` |
| 文件 | 会话属性... | `IDM_FILE_PROPERTIES` (1004) | 打开当前活动窗格所关联会话的属性对话框；无关联已保存会话时忽略并提示音，`Alt+P` |
| 文件 | 退出 | `IDM_FILE_EXIT` (1003) | 转发 `WM_CLOSE`，有连接时确认，`Alt+X` |
| 编辑 | 复制 | `IDM_EDIT_COPY` (1010) | 当前活动窗格有选区时可用 |
| 编辑 | 粘贴 | `IDM_EDIT_PASTE` (1011) | 已连接时可用 |
| 编辑 | 全选 | `IDM_EDIT_SELECT_ALL` (1012) | 选中当前屏幕可见区域 |
| 编辑 | 查找... / 查找下一个 / 向上查找 / 清除查找标记 | `IDM_EDIT_FIND` (1013) / `_NEXT` (1014) / `_PREV` (1015) / `_CLEAR` (1016) | 打开非模态查找窗口（`IDD_FIND`，不阻塞主窗口与终端）；`F3` / `Shift+F3` 复用上次查询继续查找；清除当前窗格命中标记 |
| 查看 | 会话 | 1020 (`IDM_VIEW_PANEL`) | 弹出“会话”窗口（`dialogs_show_sessions`，`IDD_SESSIONS`），`Alt+O` |
| 查看 | 工具栏/标签栏 | 1021–1022 | 切换显示，菜单勾选与工具栏状态同步；快捷键 `Alt+T` / `Alt+B` |
| 查看 | 状态栏 | 1023 (`IDM_VIEW_STATUSBAR`) | 切换 `g_app.show_statusbar`（同步 `settings.ini` 的 `[General] ShowStatusBar`）并重新布局，`Alt+U` |
| 查看 | 快速命令栏 | 1027 (`IDM_VIEW_QUICKCMD`) | 切换 `g_app.show_quickcmd`（同步 `settings.ini` 的 `[General] ShowQuickCmd`）并重新布局，`Alt+K` |
| 查看 | 文件浏览 | 1053 (`IDM_VIEW_FILEPANEL`) | `filebrowser_toggle()` 切换右侧 SFTP 文件面板（同步 `settings.ini` 的 `[Files] ShowFilePanel`），工具栏 **文件** 按钮（文件夹图标）共用该命令 |
| 查看 | 放大/缩小/重置字体 | 1028/1029/1045 | `App_ZoomFont(±1/0)`，与 `Ctrl+加号/减号/0` 一致 |
| 查看 | 左右分屏/上下分屏/关闭窗格 | 1024–1026 | `App_SplitActive(0/1)` / `App_ClosePane`，`Alt+H` / `Alt+V` / `Alt+W` |
| 快速命令 | 触发第 1…12 条命令 | 1100–1111 (`IDM_QUICKCMD_BASE + index`) | 由 `Ctrl+F1`…`Ctrl+F12` 或快捷命令栏按钮触发，调用 `App_TriggerQuickCommand(index)` |
| 工具 | 日志记录/断开连接/重新连接/用 Xftp 打开/选项 | 1030–1033、1052 (`IDM_TOOLS_XFTP`) | `App_ToggleLog` / `App_DisconnectPane` / `App_ReconnectPane`（`Ctrl+Shift+R` 触发重新连接）；`IDM_TOOLS_XFTP` 对当前 SSH 会话调用 `App_OpenInXftp`（仅 SSH 会话可用，工具栏 **Xftp** 按钮、工具菜单与终端/标签页右键菜单共用）；`IDM_TOOLS_OPTIONS` 调用 `dialogs_show_options` 打开“选项”对话框；`Alt+L` / `Alt+D` / `Alt+R` |
| 标签页 | 新建/关闭/下一个/上一个/转到标签页/复制/复制 SSH Channel | 1040–1047 | `Ctrl+T` / `Ctrl+Shift+F4` / `Ctrl+Tab` / `Ctrl+Shift+Tab` 对应；`IDM_TAB_GOTO` 的 `param` 为 1 起始标签号（默认绑定 `Alt+1`…`Alt+9`、`Alt+0`→第 10 个）；`IDM_TAB_DUPLICATE` (1046) / `IDM_TAB_DUPLICATE_CHANNEL` (1047) 由标签栏右键菜单与标签页菜单触发 |
| 帮助 | 关于 PlexShell | 1050 | 版本与功能简介，`Alt+A` |
| 内部 | 面板复制/删除会话 | 2000/2001（`IDC_PANEL_*_INTERNAL`） | 面板右键菜单 `PostMessage(WM_COMMAND)` 内部端口 |

菜单项文本以 `\tAlt+<键>` 显示对应快捷键，由系统在展开菜单时右对齐显示。`main.c` 的消息循环在 `GetMessageW` 之后、`TranslateMessage`/`DispatchMessage` 之前拦截主窗口及其子窗口收到的 `WM_SYSKEYDOWN`/`WM_KEYDOWN`：当 `Alt` 按下且 `Ctrl` 未按下时，`menu_alt_command(vk)` 将键映射为上述命令 ID 并投递 `WM_COMMAND`，因此焦点位于终端窗格、会话管理器、工具栏或链接栏时均可触发；未映射的 `Alt+键` 仍按原逻辑发送 `ESC` + 字符（`Alt+1`…`Alt+9` 仍用于切换标签页，系统快捷键 `Alt+F4`/`Alt+Space`/`Alt+Tab` 不受影响）。

会话管理器面板右键菜单项在 `pane_open_context_menu` / `chrome.c` 中直接复用上述命令 ID，通过 `PostMessage(g_app.main, WM_COMMAND, ...)` 统一由主窗口分发。

### 9.2.1 会话属性对话框（Xshell 风格）

`IDD_SESSION` 采用仿 Xshell 5 的紧凑左右双栏布局（约 584×430 px @96dpi，模板 330×188 DLU）：左侧为“类别(C):”标签与 `SysTreeView32` 类别树，右侧页面区为 202×158 DLU，右下角为“确定/取消”按钮。新建会话时标题为“新建会话属性”，编辑既有会话时为“会话属性”。

- **类别树**：`连接`（含子节点 `用户身份验证` → `登录脚本`、`串口`、`SSH` → `隧道`、`代理`）、`终端`、`外观`、`日志记录`；默认选中 `连接`。切换节点通过 `TVN_SELCHANGEDW` 获取节点 `lParam`（页面索引），调用 `session_show_page` 显示对应子页面。
- **页面**：9 个 `WS_CHILD | DS_CONTROL` 子对话框模板按索引创建并定位到右侧页面区，切换时用 `ShowWindow` 控制显隐；每页顶部为页面标题，下方为紧凑分组框（行距约 13–14 DLU，控件高 12 DLU）：
  - `IDD_PAGE_CONN`（连接）：标题“连接”，分组“常规”，包含名称、协议（`IDC_PROTO` 下拉框：`SSH` / `Telnet` / `串口 (Serial)`）、主机、端口号（带 `msctls_updown32` 微调按钮 `IDC_PORT_SPIN`，范围 1–65535，通过 `UDM_SETBUDDY` 绑定 `IDC_PORT`）与说明（多行文本框 `IDC_DESC`）。对话框不再提供文件夹输入框（`IDC_FOLDER` 已从模板移除）。选择 Telnet 时不要求用户名与公钥文件，也不保存密码/口令；选择串口时禁用主机、端口、用户名与认证控件，不要求这些字段，也不保存密码/口令。左侧类别树在“连接”下增加“串口”页（`IDD_PAGE_SERIAL`）：端口（可编辑下拉，读取注册表 `HARDWARE\DEVICEMAP\SERIALCOMM` 只列出当前可用串口，也可输入 `\\.\pipe\...`）、波特率（可编辑下拉，默认 9600）、数据位（5–8）、停止位（1/1.5/2）、校验（None/Odd/Even/Mark/Space）与流控（None/RTS/CTS/XON/XOFF）。
  - `IDD_PAGE_AUTH`（用户身份验证）：标题“用户身份验证”，分组“登录设置”，包含用户名、认证方式、密码/记住密码、用户密钥/浏览、口令/记住与底部说明文字。新建会话时“记住密码”默认勾选，编辑既有会话时按 `remember_password` 回显。
  - `IDD_PAGE_LOGIN_SCRIPT`（登录脚本）：标题“连接 > 登录脚本”，包含“执行以下等待并发送规则(X)”复选框 `IDC_ES_ENABLE`、Expect/Send 规则列表 `IDC_ES_LIST`（列 `Expect` / `Send`）与 `添加(A)...` / `编辑(E)...` / `删除(R)` / `上移(U)` / `下移(D)` 按钮（`IDC_ES_ADD/EDIT/DEL/UP/DOWN`）、复选框“连接会话时运行脚本(S)。” `IDC_ES_RUNSCRIPT`、脚本路径编辑框 `IDC_ES_SCRIPT` 与 `...` 浏览按钮 `IDC_ES_BROWSE`；对应 `Profile.use_expect_send` / `expect_send` / `expect_send_count` / `use_init_script` / `script_path`。规则编辑使用模态对话框 `IDD_EXPECT_RULE`（等待文本 `IDC_ER_EXPECT`、发送文本 `IDC_ER_SEND`）；添加/编辑/删除/上移/下移均操作 `SessionDlg` 中的规则副本并刷新列表与按钮状态，保存时写回 `Profile`。保存校验：启用连接脚本时路径必填；规则要求 Expect 与 Send 非空且不超过字段长度。
  - `IDD_PAGE_TERM`（终端）：标题“终端”，分组“终端尺寸”，包含初始终端尺寸列/行（`cols` 20–1000、`rows` 5–300，默认 120×32）。
  - `IDD_PAGE_APPEAR`（外观）：标题“外观”，分组“字体和颜色”（配色方案 `IDC_SESS_SCHEME`、字体名 `IDC_SESS_FONT`、字体大小 `IDC_SESS_SIZE`）与“游标”（光标形状 `IDC_SESS_CURSOR`），对应 `Profile` 的 `color_scheme`/`font_family`/`font_size`/`cursor_style`。字号下拉为可编辑组合框（`CBS_DROPDOWN | CBS_AUTOHSCROLL`），列表使用 `plex_font_size_presets` 预设并可直接输入 6–200 的数字。
  - `IDD_PAGE_LOG`（日志记录）：标题“日志记录”，仿 Xshell 分为“日志文件”分组（文件路径模板 `IDC_LOG_TEMPLATE`、浏览 `IDC_BROWSE_LOG`、文件已存在时覆盖 `IDC_LOG_OVERWRITE`、占位符说明 `%n/%Y/%m/%d/%t`）与“日志选项”分组（连接时开始日志记录 `IDC_LOG_AUTO`、开始记录时选择一个文件路径 `IDC_LOG_PROMPT`（仅勾选自动记录时可用）、添加时间戳 `IDC_LOG_TS`、包括终端代码 `IDC_LOG_RAW`）；对应 Profile 的 `log_template`/`log_overwrite`/`log_auto`/`log_prompt_path`/`log_timestamps`/`log_raw`。
  - `IDD_PAGE_SSH_TUNNEL`（SSH 隧道）：标题“SSH 隧道”，上半部“TCP/IP转移”分组包含 `SysListView32` 列表（`IDC_FWD_LIST`，列：类型/侦听端口/目标/说明）与 `添加(A)...` / `编辑(E)...` / `删除(R)` 按钮（`IDC_FWD_ADD` / `IDC_FWD_EDIT` / `IDC_FWD_DEL`；未选中条目时编辑/删除禁用，双击条目触发编辑），下半部“X11转发”分组包含“转发X11连接到(X):”复选框 `IDC_X11_FORWARD`、置灰的 `Xmanager(M)` 单选框 `IDC_X11_XMANAGER`、`X DISPLAY(D):` 单选框 `IDC_X11_DISPLAY_RADIO` 与地址输入框 `IDC_X11_DISPLAY`（默认 `localhost:0.0`）；对应 `Profile.forward_x11` / `Profile.x11_display` 与 `Profile.fwd_rules` / `fwd_count`。未勾选 X11 转发时禁用 X DISPLAY 单选框与输入框；保存时若启用转发，用 `x11_parse_display` 校验地址格式并拒绝无效值。添加/编辑打开模态对话框 `IDD_FWD_RULE`（标题“转移规则”，字段：类型(方向) `IDC_FR_TYPE`、「本地(把远程目标映射到本地)/远程(把本地目标映射到远程)/动态(SOCKS5)」、源主机 `IDC_FR_SOURCE`、侦听端口 `IDC_FR_PORT`（新建规则默认 `1080`，切换到动态且端口为空时自动填 `1080`）、仅接受本地连接 `IDC_FR_LOCALONLY`、目标主机 `IDC_FR_HOST`、目标端口 `IDC_FR_TARGETPORT`、说明 `IDC_FR_DESC`；选择动态类型时置灰并禁用目标主机/目标端口；确定时校验端口 1–65535 与目标字段，动态类型清空目标字段；新建规则默认源主机/目标主机为 `localhost`）。`SessionDlg` 持有规则工作副本，点击“确定”时写回 `Profile` 并随 `.xsh` 保存。
  - `IDD_PAGE_SSH_PROXY`（SSH 代理）：标题“SSH 代理”，分组“代理服务器”，包含复选框“连接到代理服务器(C)” `IDC_PROXY_ENABLE`、类型下拉 `IDC_PROXY_TYPE`（`SOCKS5` / `SOCKS4` / `SOCKS4A` / `HTTP 1.1`）、主机 `IDC_PROXY_HOST`、端口 `IDC_PROXY_PORT`、用户名 `IDC_PROXY_USER`、密码 `IDC_PROXY_PASS`（`ES_PASSWORD`）与底部说明文字；对应 `Profile.proxy_*`。未勾选时禁用类型/主机/端口/用户名/密码控件（`session_update_proxy_controls`）；保存时校验启用代理时主机非空与端口 1–65535，密码非空时调用 `profile_set_proxy_password` 以 DPAPI 保存并在对话框关闭时清零内存中的密码副本。
- **文件夹与说明**：连接页不显示文件夹输入框；新建会话的 `folder` 取 `SessionDlg.prefill_folder`（默认空串=根目录，从会话管理器文件夹头“新建会话...”进入时预填该文件夹），编辑既有会话时保留原 `folder`；保存前 trim 并 `xsh_normalize_folder`（`\` 转 `/`、去首尾 `/`），再经 `xsh_folder_is_valid` 校验（每段符合 `xsh_name_is_valid`、不含 `.`/`..`、总长 <128 字节），名称经 `xsh_name_is_valid` 校验（不能含 `< > : " / \ | ? *` 或控制字符、不以点/空格结尾、≤120 字符、非 Windows 保留设备名）；同一文件夹内重名由 `profile_add`/`profile_update` 拒绝并提示。`description` 写入 `.xsh` 的 `[CONNECTION] Description=`（`[SessionInfo] Description` 固定为 `PlexShell session file`）。
- 页面内的控件事件（认证方式切换、浏览按钮等）由 `session_page_proc` 转发到主对话框过程处理；主对话框通过 `session_ctl` 跨子页面查找控件 ID。
- 外观页的四个下拉框（`IDC_SESS_SCHEME`/`IDC_SESS_FONT`/`IDC_SESS_SIZE`/`IDC_SESS_CURSOR`）在 `CBN_SELCHANGE` 时（字号可编辑下拉额外在 `CBN_EDITCHANGE` 时）由 `session_preview_appearance` 读取当前外观并调用 `App_PreviewProfileAppearance(&pv)`：遍历所有已打开窗格，把 `profile.id` 相同窗格的外观字段（配色/字体/字号/光标形状）更新为预览值并立即 `App_ApplyPaneAppearance`（重建字体、按新单元格尺寸重排与重绘），但暂不改写 `.xsh` 与 `g_app.cfg`；点击“取消”或关闭对话框时 `session_restore_appearance` 调用同一接口恢复为打开前的 `d->p` 外观，点击“确定”则由 `App_OnProfileUpdated(&np)` 写入配置并应用完整新配置。新建会话对话框（`index < 0`）没有已打开窗格，不触发预览。
- 新建会话时默认名称自动生成为“新建会话”，若已存在则追加序号（“新建会话 2”……）；同文件夹内重名由保存时的 `profile_add` 校验拒绝并提示。新会话的配色方案、字体族与光标形状从 `g_app.cfg` 的全局默认外观复制，字号固定为 `profile_init_defaults` 的默认值 9pt（不受 `settings.ini` 中 `FontSize` 影响）。
- 保存会话后调用 `App_OnProfileUpdated(&np)`，把已打开的同 id 窗格的 `profile` 副本同步为最新配置并重新应用外观（立即切换配色/字体/光标形状），并按 id 在 `App_PanelRebuild` 后重新定位 `panel_selected`（文件夹改变或排序变化时选中项不丢失）。
- 主对话框设置 `WS_EX_CONTROLPARENT`，子页面使用 `DS_CONTROL`，以支持 Tab 键在页面控件间切换。

### 9.2.2 外观配置

- **每会话外观**：会话属性对话框的 `外观` 页（`IDD_PAGE_APPEAR`）提供配色方案、字体名、字体大小（可编辑下拉，预设 `6,7,8,9,10,11,12,14,16,18,20,22,24,26,28,36,48,72`，也可直接输入 6–200）与光标形状；字体下拉通过 `EnumFontFamiliesExW` 枚举等宽字体并保证当前字体、Consolas、Cascadia Mono 存在。修改任一项即通过 `App_PreviewProfileAppearance` 立即预览到已打开的同 id 窗格（不改写会话文件）；点击“确定”随会话一起保存到 `.xsh`（`[TERMINAL:WINDOW] FontFace/FontSize`，以及 `[PlexShell]` 的 `ColorScheme`/`CursorStyle`），点击“取消”/关闭对话框恢复打开前的外观。
- **全局默认外观**：`settings.ini` 的 `[General]` 中 `ColorScheme`/`FontFamily`/`CursorStyle` 继续作为新建会话的初始值，`FontSize`（默认 9）与其余三项一起作为没有会话档案的本地 Shell 外观；新建会话字号固定默认 9pt，不从该字段复制。不再提供全局外观对话框（“工具”菜单已移除“外观”项），默认值需要通过编辑 `settings.ini` 或在会话属性中调整字号。
- **字号缩放与工具栏配置**：`App_SetFontSize` / `App_SetFontFamily` / `App_SetColorScheme` / `App_SetEncoding` 作用于当前活动窗格——有会话时修改该会话字段（`profile_update` 写回 `.xsh` 并应用到同 id 窗格，编码同时调用 `session_set_encoding`），否则字体/字号/配色修改全局默认（`settings.ini`；编码在无档案的本地 Shell 上禁用）；配色与编码按钮弹出带勾选的菜单，字体大小按钮在按钮下方弹出无标题栏的“更改字体”下拉小窗口（`dialogs_show_font_popup`，`IDD_FONT_CHOOSER`：左字体名下拉 + 右可编辑字号下拉两个控件，无标签与确定/取消按钮；`CBN_SELCHANGE` / `CBN_EDITCHANGE` 时立即应用到当前窗格，预设由 `plex_font_size_presets` 提供，字号范围 6–200；点击其他区域失焦或按 Esc 关闭）。`App_ZoomFont` 复用 `App_SetFontSize`，`Ctrl+0` 重置为默认字号 9。

### 9.3 快捷键

| 快捷键 | 行为 |
| --- | --- |
| `Ctrl+Insert` / `Ctrl+Shift+C` | 复制选区到剪贴板（UTF-16 文本） |
| `Ctrl+C` | 始终发送 `^C`（0x03）给远端；本地 Shell 中取消当前行（除非在按键对应中显式绑定为复制） |
| `Shift+Insert` / `Ctrl+V` / `Ctrl+Shift+V` | 粘贴剪贴板文本（不做 bracketed paste 包裹；LF/CRLF → CR，逐行发送执行） |
| `Ctrl+A` | 发送 `^A`（0x01）给远端；本地 Shell 中把光标移到行首 |
| `Ctrl+Shift+A` | 全选当前屏幕 |
| `Ctrl+F` | 打开查找窗口（`IDM_EDIT_FIND`，非模态；窗口已打开时聚焦输入框） |
| `F3` / `Shift+F3` | 查找下一个 / 向上查找（`IDM_EDIT_FIND_NEXT` / `IDM_EDIT_FIND_PREV`，无上次查询时打开查找窗口） |
| `Ctrl+T` / `Ctrl+Shift+F4` | 在当前分组新建标签页 / 关闭当前标签页 |
| `Ctrl+Shift+R` | 重新连接当前终端（通过 `IDM_TOOLS_RECONNECT` 调用 `App_ReconnectPane`，无关联会话时忽略） |
| `Ctrl+F1`…`Ctrl+F12` | 触发快速命令栏第 1…12 条命令（`PostMessage(WM_COMMAND, IDM_QUICKCMD_BASE + index)` → `App_TriggerQuickCommand`） |
| `Ctrl+Tab` / `Ctrl+Shift+Tab` | 当前分组内下一个 / 上一个标签页 |
| `Alt+1`…`Alt+9` | 切换到当前分组指定编号的标签页（`App_SetActiveTab`，编号为标签标题前的序号；超出标签数时忽略） |
| `Alt+N` / `Alt+Q` / `Alt+P` | 新建会话 / 快速连接 / 当前会话属性（`IDM_FILE_PROPERTIES` 打开当前活动窗格所关联已保存会话的属性） |
| `Alt+O` / `Alt+T` / `Alt+B` / `Alt+U` / `Alt+K` | 切换会话管理器 / 工具栏 / 标签栏 / 状态栏 / 快速命令栏 |
| `Alt+H` / `Alt+V` / `Alt+W` | 左右分屏（新建分组）/ 上下分屏（新建分组）/ 关闭当前终端标签页 |
| `Alt+L` / `Alt+D` / `Alt+R` | 日志记录 / 断开连接 / 重新连接 |
| `Alt+X` / `Alt+A` | 退出 / 关于 PlexShell |
| `Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` | 放大 / 缩小 / 重置终端字号（重置为默认 9；有会话时保存到该会话的 `.xsh`，否则保存到 `settings.ini`） |
| `Ctrl+滚轮` | 字号缩放 |
| `Shift+PageUp` / `Shift+PageDown` | 回滚缓冲上/下翻一页 |
| `Alt+键` | 未映射为菜单快捷键时发送 `ESC` + 字符；菜单快捷键（上表）优先于发送，`Alt+1`…`Alt+9` 用于切换标签页；不拦截 `Alt+F4`、`Alt+Space`、`Alt+Tab` 等系统快捷键 |
| 其他 `Ctrl+字母` | 生成对应控制字符（`^A`…`^Z`）发送；未处理的字符交由 `WM_CHAR` |
| `F1`–`F12`、方向键、Home/End/Ins/Del/PgUp/PgDn、Enter/Tab/Backspace/Esc | 经 libvterm `term_encode_key` 编码，遵循远端应用光标/键盘模式 |

实现说明：快捷键不再硬编码，而是由 `g_app.cfg->keybinds` 驱动（`keymap_set_defaults` 写入上表对应默认值，“关闭标签页”默认 `Ctrl+Shift+F4`，旧配置中仍使用 `Ctrl+W` 或 `Ctrl+Shift+F` 的“关闭标签页”绑定会在 `config_load` 时迁移为 `Ctrl+Shift+F4`，若该组合键已被占用则保持原样）：`pane_on_keydown` 在排除 AltGr 后先调用 `pane_try_keybindings`（`WM_SYSKEYDOWN` 的 `pane_on_syskeydown` 同样优先尝试），按 `keymap_match(combo, vk, ctrl, shift, alt)` 命中后执行：字符串类型调用 `pane_send_quick_cmd` 发送文本；菜单类型对 `IDM_TAB_GOTO`（解析 `param` 为标签号）、缩放、复制/粘贴/全选直接调用对应函数，其余 `PostMessageW(g_app.main, WM_COMMAND, action, 0)`。菜单中的 `Alt` 字母快捷键也由 `main.c` 消息循环按配置的 `keybindings` 分派（`dispatch_alt_binding`），焦点在菜单栏、会话管理器或工具栏时同样生效；未命中绑定时保留默认行为：`Ctrl+C` 送 `^C`（不再因存在选区而改为复制）、`Ctrl+A` 送 `^A`、`Shift+PageUp/PageDown` 翻页。`Ctrl+F1`…`Ctrl+F12` 已列为默认绑定（快速命令动作），删改绑定即改变对应快捷键。`pane_on_keydown` 仅对会被 `TranslateMessage` 再生成 `WM_CHAR` 的按键设置 `swallow_char`（由 `key_produces_char` 判断），避免方向键/Insert 等无字符按键误吞下一次正常输入。菜单 `Alt` 快捷键在 `main.c` 的消息循环中先于 `TranslateMessage`/`DispatchMessage` 拦截，因此不会进入 `pane_on_keydown`/`pane_on_syskeydown`。

### 9.4 鼠标与选区

- 普通模式（远端未开启鼠标上报，或按住 `Shift` 强制本地选择）：
  - 左键按下：清除选区并设置锚点，`SetCapture`；拖动更新选区（越界时上下边缘自动滚动，每次 1 行）；
  - 左键抬起：先处理选区与释放（若未移动视为单击并清除选区；若移动且有选区且 `copy_on_select` 开启则自动复制），最后才 `ReleaseCapture`（因为 `ReleaseCapture` 会同步发送 `WM_CAPTURECHANGED` 并清空 `dragging`）；
  - 双击：按 `word_delimiters` 选词（`term_select_word_ex`；`word_char` 将 ASCII 分隔符/空白/行尾视为分隔，CJK 等非 ASCII 字符视为词内字符；默认分隔符为 `\:;~`!@#$%^&*()-=+|[]{}'",.<>/?`（下划线等不在表中的字符视为词内字符））；双击/拖动选中后若 `copy_on_select` 开启则自动复制；系统双击间隔内（`GetDoubleClickTime()`，默认 500ms）三击：按逻辑行选中整行（`term_logical_line_bounds` 沿软换行续行向上/向下扩展到完整逻辑行，长行折行显示的多个终端行整体选中；Windows 只在偶数次按下时发送 `WM_LBUTTONDBLCLK`，第三次按下为 `WM_LBUTTONDOWN`，由 `pane_on_lbutton_down` 在 `click_count >= 2`、同一行且与上次按下间隔小于 `GetDoubleClickTime()` 时调用 `select_line_at` 并清零计数）；
  - 右键抬起：按 `mouse_right` 执行（0=不执行任何操作，1=打开上下文菜单（复制/粘贴/全选/新建标签页/左右分屏/上下分屏/关闭窗格/日志记录/断开连接/重新连接/用 Xftp 打开/关闭标签页），2=粘贴剪贴板内容，默认 1）；若远端开启鼠标上报则转发右键；
  - 滚轮：普通模式滚动 3 行/格；鼠标上报模式下转发按钮 4/5；备用屏且未开启鼠标上报时按 3 行/格发送上下方向键（类似 xterm alternateScroll，让 less/vim 等全屏程序可用滚轮翻动）；滚轮事件即使焦点不在窗格上（如焦点在主窗口、会话管理器或快速命令栏），`main.c` 的 `route_wheel_to_pane` 也会按光标位置转发给对应 `PlexPane`；
  - 点击右侧滚动条区域：按住滑块拖动可按位置定位回滚偏移；点击轨道上半页向上翻页、下半页向下翻页；
  - 中键：鼠标上报模式下转发按钮 2；否则按 `mouse_middle` 执行（0=不执行任何操作（默认），1=打开上下文菜单，2=粘贴剪贴板内容）。
- 鼠标上报模式（远端开启 xterm 鼠标协议，`term_mouse_mode != 0`）：左/中/右按下与释放、移动、滚轮均通过 `term_mouse_move/button` 交给 libvterm 编码并发送；按住 `Shift` 仍可进行本地选择。
- 窗口光标：`WM_SETCURSOR` 在客户区显示工字光标。

### 9.5 复制 / 粘贴细节

- 复制：`term_copy_range` 生成 UTF-8（CRLF 换行）→ `utf8_to_wide` → 写 `CF_UNICODETEXT`。
- 粘贴：读取 `CF_UNICODETEXT`（无则 `CF_TEXT`），不再弹出多行粘贴确认框；发送前统一换行为 `\r`，代理对字符按 Unicode 码点编码；不使用 bracketed paste 包裹，文本原样发送，末尾换行同样发送 `\r` 触发远端执行（与 Xshell 5 一致）。

### 9.6 IME（中文输入法）

- 窗格接受 `WM_IME_STARTCOMPOSITION` / `WM_IME_COMPOSITION` / `WM_IME_ENDCOMPOSITION`；`WM_IME_SETCONTEXT` 隐藏系统默认组合窗（`ISC_SHOWUICOMPOSITIONWINDOW` 清零），由 Direct2D 在光标位置内联绘制组合串预览。
- 每次组合更新时通过 `ImmSetCompositionWindow` / `ImmSetCandidateWindow` 把输入法组合窗与候选窗移动到终端光标位置（按单元格宽高与边距计算像素坐标）。
- 收到 `GCS_RESULTSTR` 时把结果（含 UTF-16 代理对拆解为码点）通过 `term_encode_unichar` 发送；`WM_IME_CHAR` 被吞掉避免重复提交。
- `WM_CHAR` 处理 BMP 与代理对组合，支持非 BMP 的 Unicode 字符。

### 9.7 会话窗口（`IDD_SESSIONS`）

- 工具栏“会话”按钮、`查看 → 会话...`（`Alt+O`）与下拉菜单“打开(O)...”调用 `dialogs_show_sessions(parent)` 弹出模态“会话”窗口；原左侧停靠会话管理器面板不再显示（`chrome_panel_width()` 恒为 0）。
- 窗口内容：文件浏览器式 `SysListView32` 报表视图，列“名称 / 主机 / 端口 / 协议 / 用户名 / 说明”，只显示当前目录（`SessionsDlg.cwd`，相对会话目录的 `\` 分隔路径）的内容：若不在根目录先显示 `..` 行（lParam 负数标记），随后列出当前目录的直接子文件夹行（来自 `cfg->session_folders` 与 `profiles[].folder`，去重排序，名称列显示叶子名），再列出 `folder` 等于当前目录的会话行。行图标使用自绘 32bpp `ImageList`（`sess_make_imagelist`：黄色文件夹、蓝色外框 + 绿色提示符的会话图标），图标由 `sess_render_icon` 以 4 倍超采样在黑白两种背景上用 GDI 绘制再降采样，生成预乘 alpha 位图以获得抗锯齿边缘，不再使用系统记事本/文件夹图标；双击 `..` 或文件夹行进入对应目录，双击会话行或选中后点击“连接”(`IDOK`) 关闭窗口并由 `App_ConnectInActivePaneOrNewTab` 连接（本地 Shell 复用当前窗格，否则新开标签）；无选中或选中文件夹/`..` 行时“连接”禁用。路径文本 `IDC_SESS_PATH` 显示“所有会话\子目录...”，离开根目录时“上一级”按钮可用。
- 顶部工具按钮：**新建**（`IDC_SESS_NEW`，`BS_OWNERDRAW`，自绘文档 + 绿色加号图标与“新建”文字，文字使用对话框字体 `WM_GETFONT`；调用 `dialogs_show_session_in_folder(dlg, -1, d->cwd)` 在当前目录新建会话）、**剪切**（`IDC_SESS_CUT`，剪刀图标）、**复制**（`IDC_SESS_COPY`，双文档图标）、**粘贴**（`IDC_SESS_PASTE`，剪贴板图标）、**删除**（`IDC_SESS_DELETE`，红叉图标）、**属性**（`IDC_SESS_PROPS`，窗口 + 金色齿轮图标并带“属性”文字，调用 `dialogs_show_session(dlg, pi)` 修改当前选中会话的属性后刷新列表）、**打开会话文件夹**（`IDC_SESS_OPEN_DIR`，黄色文件夹，`ShellExecuteW` 打开当前生效会话目录 + `cwd`）、**回到上一级目录**（`IDC_SESS_UP`，蓝色向上箭头，不可用时为灰色）、**刷新目录**（`IDC_SESS_REFRESH`，绿色圆弧箭头，重新 `config_load_sessions_from_dir` 后刷新列表）。剪切/复制把选中会话 id 记入窗口内剪贴板 `SessionsDlg.clip_id`（`clip_cut` 区分剪切与复制），粘贴时对剪切调用 `sessions_move_profile` 把会话移动到当前目录（同目录为空操作并清空剪贴板），对复制用 `profile_add` 在当前目录创建“名称 - 副本”/“名称 - 副本 (n)”新会话并选中；删除弹出确认框后调用 `profile_delete` 并重建面板/刷新（会话列表拥有焦点时按 `Delete`/`Del` 键与点击“删除”按钮等效：`sess_list_subclass` 拦截 `WM_KEYDOWN`/`VK_DELETE` 并向对话框 `PostMessage` `IDC_SESS_DELETE`，选中文件夹或 `..` 行时忽略）；未选中会话（或选中文件夹/`..` 行）时剪切/复制/删除/属性与“连接”一同禁用，剪贴板为空或源会话已不存在时粘贴禁用，禁用按钮使用 `icon_dis` 灰色位图；按钮采用扁平圆角卡片样式（对话框底色上 1px 边框、白色填充，悬停浅蓝高亮、按下更深蓝、禁用灰化），子类化 `sess_btn_subclass` 跟踪悬停（`TME_LEAVE`）并触发重绘，图标位图按 DPI 缓存在 `SessionsDlg.icon_bmp`/`icon_dis`（`AlphaBlend` 绘制），按钮均有 tooltip（`IDC_SESS_*` 与 `ToolTip` 控件）。
- 拖放移动：在会话行上按下拖动（`LVN_BEGINDRAG` → `ImageList_BeginDrag` + `SetCapture`）时显示拖动图标并高亮目标行；松开（`WM_LBUTTONUP`）命中文件夹行或 `..` 行则调用 `sessions_move_profile` 把该会话移动到目标目录（`..` 移入父目录，根目录下的 `..` 不存在；失败如重名弹出提示），成功后重建面板并刷新列表；拖到会话/空白处或丢失捕获（`WM_CAPTURECHANGED`）取消。
- 右键会话弹出菜单：连接/编辑.../复制/移动到文件夹.../删除（编辑调用 `dialogs_show_session`，复制/删除通过主窗口内部命令 `IDC_PANEL_DUPLICATE_INTERNAL` / `IDC_PANEL_DELETE_INTERNAL` 复用原有逻辑，操作后刷新列表并保持按会话 id 选中）。
- 底部“启动时显示此对话框(S)”复选框写回 `Config.sessions_show_on_startup`（`settings.ini` 的 `[General] ShowSessionsDialog`）；勾选后 `wWinMain` 在启动恢复与启动会话打开完成后自动弹出该窗口（命令行带 `-url`/`-profile` 目标时不弹出）。

#### 9.7.1 旧会话管理器面板（保留但不再显示）

- 启动时默认隐藏（`g_app.show_panel = false`），可通过 查看 菜单或工具栏“会话管理器”按钮显示；隐藏时 `chrome_panel_width()` 返回 0，终端区域占满左侧空间。
- `App_PanelRebuild` 收集文件夹（根目录空串排最前，其余来自 `cfg->session_folders` 与各 `profiles.folder` 去重后按 `_stricmp` 排序），生成 `PanelRow[]`：文件夹头行 + 该文件夹下的会话行（按名称不区分大小写排序）；选中索引 `panel_selected` 指向 profile 索引，重建后按选中会话 id 重新定位。
- 交互：单击选中并刷新；双击连接（`chrome_panel_click_profile` → `App_ConnectInActivePaneOrNewTab(..., true)` 或新建标签）；会话右键菜单：连接/编辑/复制/删除/添加到链接栏（非 `Links` 时）/移动到文件夹...（`dialogs_move_profile_to_folder` 动态菜单列出“默认（根目录）”与 `cfg->session_folders`）；文件夹头右键菜单：新建会话...（`dialogs_show_session_in_folder`）/新建(子)文件夹...（`dialogs_create_folder`，写 `folder.ini`）/重命名文件夹...（`dialogs_rename_folder`→`sessions_rename_folder`，同步改名磁盘目录与 `profiles.folder` 前缀）/删除文件夹（`dialogs_delete_folder`→`sessions_delete_folder`，需确认、仅空文件夹）/刷新（`Links` 文件夹不提供重命名与删除）；空白处右键：新建文件夹.../刷新；底部按钮：新建（`IDM_FILE_NEW_SESSION`）、编辑（当前选中）、复制（内部 2000）、删除（内部 2001，带确认，删除对应 `.xsh` 文件，失败时提示文件可能被占用）。
- 复用规则：`App_ConnectInActivePaneOrNewTab` 在活动窗格处于本地 Shell（无会话，或状态为 `SS_DISCONNECTED` / `SS_FAILED`）时直接在当前窗格连接该会话，不新开标签页；否则新建标签页。会话管理器双击/右键连接、链接栏点击与快速连接均走此路径。
- 空状态绘制提示“暂无会话 / 点击下方‘新建’创建 SSH 会话”。

### 9.8 标签页

- 标题来源：连接时默认取 `profile.name`；远端通过 OSC 0/2 设置标题后由 `App_SetPaneTitle` 记录在窗格的 `remote_title`，但标签页始终优先使用会话名（仅在窗格没有关联档案时才使用远端标题）；每个标签只承载一个终端窗格，标题跟随该窗格。标签栏绘制时统一格式化为 `"%d %ls"`（分组内序号 + 标题）。
- 状态圆点：标签栏在每个标签编号左侧绘制一个直径 9px（按 DPI 缩放）的圆点，颜色取自该标签活动窗格（`tab->active`）的会话状态（`tab_status_color`）：已连接 `SS_CONNECTED` 为绿色、`SS_CONNECTING`/`SS_HANDSHAKING` 为橙色、`SS_HOSTKEY`/`SS_AUTHENTICATING`/`SS_OPENING` 为蓝色、无会话/`SS_DISCONNECTED`/`SS_FAILED` 等其他状态为红色。标签宽度计算会为圆点额外预留约 14px（最小/最大宽度同步加宽），并用活动标签的粗体字测量文字宽度（避免未选中时显示完整、切换为活动标签后因加粗变宽而被省略），宽度公式为 `文字宽度 + 27 + 圆点预留`（最小 `54 + 圆点预留`，最大 `280 + 圆点预留`），文字右侧留白约 2px，关闭按钮宽 16px、距右边缘和文字各 2px。`SEV_STATE` 触发的 `App_RefreshChrome` 会重绘标签栏，圆点随连接状态实时更新。
- 未读输出提示：`Tab.unread_output` 记录非当前标签是否收到过远端输出。`pane_handle_event` 处理 `SEV_TERM` 时若所属标签不是 `App_ActiveTab()` 或所属分组不是 `App_ActiveGroup()` 则置位并刷新标签栏；标签栏对非活动且 `unread_output` 为真的标签绘制略大的蓝底白色叹号徽标（`draw_tab_notify_badge`，直径 11px 按 DPI 缩放）替代状态圆点。切换到该标签（`App_SetActiveTabInGroup` / `App_SetActiveTab` / `App_OnPaneFocused`）时清除标记，徽标恢复为连接状态圆点。
- 关闭：标签栏 `X` 或 `Ctrl+Shift+F4`/菜单/右键；若含活动连接弹确认框。关闭分组最后一个标签时移除该分组（若仍有其他分组）；唯一的空分组保留标签栏以便继续新建标签。
- 拖动：标签栏支持拖动标签（`WM_LBUTTONDOWN` 记录起点并 `SetCapture`，超过阈值进入拖动）：同一分组标签栏内按中点调整顺序；拖到其他分组标签栏或终端区域移入该分组（源分组变空时移除）；光标位于目标分组终端区时按相对终端区中心的归一化偏移比较 X/Y 主轴，超过中线进入哪一侧就在该分组对应半区新建分屏（左/右/上/下），通过 `PlexDragPreview` 半透明蓝色预览块（穿透鼠标的置顶分层窗口）显示新分组将占据的目标分组一半区域（间隔 6px 按 DPI 缩放）；拖动期间预览块始终可见（光标移出窗口时按工作区边界夹取，悬停标签栏时预览整块终端区并在该标签栏绘制插入竖线）；松开后预览块隐藏；`WM_CAPTURECHANGED` 取消拖动。
- 右键与双击：标签栏 `WM_RBUTTONUP` 命中的标签先设为活动标签，再弹出包含“复制”和“复制 SSH Channel”的菜单（SSH 未连接或非 SSH 时后者置灰）；双击标签页（`WM_LBUTTONDBLCLK`，不包含关闭按钮区域）复制当前终端，SSH 已连接时优先通过共享连接打开新通道，否则复用当前窗格的 `profile` 建立新的连接（详见 6.8）；复制出的新标签插入在原标签右侧（`tab_create_in_group_at`，索引为原标签索引 + 1），不追加到标签栏末尾。
- 新建空标签为“新会话”，终端区直接进入本地 Shell（见 9.9）；新建标签始终加入当前活动分组。

### 9.9 本地 Shell

- 每个 `Pane` 创建时建立独立的 `local_term`（libvterm 实例），并在窗格首次获得真实尺寸后打印欢迎语与提示符 `[c:\~]$ `（当前盘符的小写字母）。新建空标签、断开连接、远端 shell 退出或连接失败后，`pane_showing_local()` 为真，终端显示本地 Shell。
- 输入路由：`pane_on_keydown` / `pane_on_char` / IME 提交 / 粘贴均先判断是否显示本地 Shell；本地 Shell 自行维护行缓冲 `local_line[1024]`、UTF-8 字节光标 `local_pos` 与历史 `local_hist[32][512]`，不经过 libvterm 输入编码。
  - 编辑：可打印字符与中文在当前光标处插入；`Backspace`/`Delete` 按 UTF-8 码点删除；左右方向键、`Home`/`End` 移动光标；上下方向键浏览历史；`Enter` 执行；`Ctrl+C` 取消当前行（输出 `^C`）；`Ctrl+D` 退出本地 Shell（与 `quit`/`exit` 一致：多个终端时只关闭当前终端标签，分组内最后一个终端退出时移除分组，仅最后一个终端时才关闭主窗口，由 `App_LocalExit` 统一处理）；`Ctrl+L` 清屏（重建 `local_term`）；`Ctrl+U` 清空当前行；粘贴内容逐字符插入，换行逐条执行。
  - 重绘：每次编辑通过 `\r\x1b[K` + 提示符 + 当前行重绘，并按 UTF-8/CJK 显示宽度（宽字符占 2 列）用 `\x1b[<n>D` 把光标移回正确位置。
- 命令（`local_execute`，大小写不敏感）：
  - `list` / `ls`：输出 “Directory of PlexShell sessions” 表头（Name / Host / Protocol / User Name），先列出非空文件夹（`folder/`），再按 `cfg->profiles` 列出全部会话（Protocol 列显示 `Telnet` / `Serial` / `SSH`；Host 列对串口显示串口端口，非默认端口时显示为 `host:port`，Telnet 默认端口 23、SSH 默认端口 22）。
  - `ssh [user@]host [port]`：解析用户、主机与端口（命令行未指定端口时，若存在名为 `default` 的会话则用其端口，否则默认 22，范围 1–65535）。不查找或复用已保存的同主机会话：若存在名为 `default` 的会话，则复制该档案作为模板（沿用其用户名、端口、密码/密钥、认证方式、外观、日志等全部设置），再用命令行指定的主机/端口/用户名覆盖，并清空临时档案的 `id` 与 `folder`；否则使用 `profile_init_defaults` 创建临时档案，用户名为命令行指定或当前 Windows 用户名，认证方式为密码（连接时由 worker 弹窗询问）。档案 `name` 固定写为 `host:port`，连接后标签页按会话名显示为 `序号 host:port`。
  - `telnet <host> [port]`：Telnet 直连（默认端口 23，范围 1–65535）。使用 `profile_init_defaults` 创建临时档案并设置 `protocol = PLEX_PROTO_TELNET`，`name` 固定为 `host:port`，外观/日志等取全局默认值，连接后标签页标题为 `序号 host:port`、状态栏显示 `TELNET host:port`。
  - `open <名称|序号>`：按 1 起始序号或名称（不区分大小写）连接已保存会话。
  - `ping [-n 次数] [-w 超时毫秒] <host>`（也支持 `-c` 与 Windows 风格 `/n`、`/4`）：`ping_parse_args` 解析参数（次数 1–50 默认 4，超时 100–10000 ms 默认 1000，仅 IPv4）；`local_cmd_ping` 创建取消事件与 `CreateThread` 工作线程运行 `ping_run`（`IcmpSendEcho`，`iphlpapi`，通过 `getaddrinfo(AF_INET)` 解析主机并输出类似 Windows 的中文回复/统计信息），每行结果以堆对象 `LocalPingMsg{gen,done,text}` 经 `PostMessageW(hwnd, PLEX_WM_LOCAL_PING, 0, ...)`（`WM_APP + 13`）投递 UI 线程并追加到本地终端；ping 期间本地输入被忽略（可按 `Ctrl+C` 置位取消事件提前结束），收到 `done` 消息后关闭线程句柄并打印新提示符。`Pane.local_ping_gen` 在取消/重连/断开/销毁时递增，旧消息按代次丢弃；`pane_destroy` 同时排空并释放所有 `PLEX_WM_LOCAL_PING` 消息。
  - `new`：投递 `IDM_FILE_NEW_SESSION` 打开新建会话属性；`reconnect`：投递 `IDM_TOOLS_RECONNECT` 重连当前窗格的上次档案；`clear`/`cls`：重建本地终端清屏；`quit`/`exit`（以及 `Ctrl+D`）：多个标签时关闭当前标签，仅剩一个标签时关闭主窗口；`help`/`?`：显示帮助。
- 返回本地 Shell：`pane_disconnect`（用户断开/工具栏断开）直接调用 `local_return(p, "已断开连接。")`；`pane_handle_event` 在 `SEV_STATE` 进入 `SS_DISCONNECTED`/`SS_FAILED` 且前态不是断开/失败时调用 `local_return`，打印 `text`（失败时为 `连接失败: <text>`）并输出新提示符；若为密码认证失败（`session_password_auth_failed(p->session)` 且认证方式为密码），则改为调用 `local_password_begin(p)`：保留当前终端，只输出 Linux 风格重试提示并进入不回显的密码输入模式（`local_password_submit/backspace/cancel/append_cp`，粘贴直接输入、回车触发一次性密码重试）。`local_return` 会重置行编辑状态、滚动位置、选区与密码重试状态。
- 尺寸与主题：`pane_resize_now` 同时调用 `term_resize(local_term, rows, cols)`；外观切换/DPI 变化时 `pane_apply_metrics` 按 `pane_theme(p)` 对 `local_term` 调用 `term_apply_theme_of`；`pane_destroy` 释放 `local_term`。

### 9.10 链接栏（Links）

- 约定：`Profile.folder` 等于 `Links`（不区分大小写）的会话即 Xshell 的 Links 目录会话，即磁盘上位于 `<会话目录>\Links\` 下的 `.xsh` 文件，会显示在主窗口工具栏下方、标签栏上方的链接栏（`PlexLinkBar`，高 24px 按 DPI 缩放）。会话管理器中仍按 `Links` 文件夹分组显示。
- 添加：链接栏最左侧的按钮为 Xshell 风格图标（线框小窗口 + 右下实心右箭头），鼠标悬停时高亮并弹出 tooltip“添加到链接栏”；点击调用 `App_AddActiveSessionToLinks()`：活动窗格已关联已保存会话时调用 `App_AddProfileToLinks` → `sessions_add_to_links` 把对应 `.xsh` 移动到 `Links\`（原目录不再保留该会话，`Links\` 下已有同名会话时自动追加 ` (2)` 等序号）；临时会话（如 `ssh host port`）则先在 `Links\` 新建 `.xsh` 并加入 `profiles`；随后刷新会话管理器与链接栏，不再整份重写配置。无活动会话时按钮置灰，点击发出提示音。会话管理器会话右键菜单的“添加到链接栏”复用同一逻辑。
- 交互：链接项以书签轮廓图标加会话名显示；单击链接项在新标签页中连接该会话；右键单击链接项弹出上下文菜单（`WM_RBUTTONUP` → `linkbar_hit` → `linkbar_profile_menu` → `TrackPopupMenu(TPM_RETURNCMD)`）：`在新选项卡中打开(&T)`（`App_NewTabWithProfile(..., true)`）、`在新窗口中打开(&W)`（`ShellExecuteW` 以 `-profile <id>` 启动新进程）、`删除(&D)`（`App_DeleteProfile`，带确认并删除 `Links\` 中的 `.xsh` 文件）、`属性(&P)...`（`App_ShowSessionDialog`）；按住并左右拖动超过 4px 进入拖动排序，显示插入位置竖线，松开后由 `App_MoveLinkSession(from, to)` 在 `profiles` 数组中重排 `Links` 会话的槽位（仅运行期内存顺序，不写回文件，重启后按扫描顺序显示）；悬停高亮、`WM_MOUSELEAVE` 清除悬停。无链接时显示提示“点击左侧按钮将当前会话添加到链接栏”。链接项总宽度超出链接栏可用宽度（为右侧按钮预留 20px）时，只排布能放下的前若干项，右侧末端绘制一个小三角按钮（悬停高亮）；点击弹出由 `TrackPopupMenu` 构成的菜单列出其余未显示的会话，选择后调用 `App_NewTabWithProfile` 在新标签页打开。`LinkBarGeom` 用 `count` 表示可见项数、`total`/`all_profile` 保存全部链接顺序，`has_more`/`more_rc` 记录溢出按钮。

### 9.11 命令行启动（Xshell 5 兼容）

`wWinMain` 在创建窗口前调用 `cli_parse_args()`（`CommandLineToArgvW`），支持用于 **GNS3 设备 Console** 的 Xshell 风格参数：

```text
PlexShell.exe -url telnet://%h:%p -newtab %d
```

- `-url <地址>`（也接受 `-url=<地址>`、`/url`，或直接传入 `telnet://...` / `ssh://...` 参数）：解析 `telnet://[user@]host[:port]` 与 `ssh://[user@]host[:port]`，协议名不区分大小写；未指定端口时 Telnet 默认 23、SSH 默认 22；支持 `[IPv6]:port` 形式；忽略地址中的 `/路径`、`?查询`、`#片段` 部分。解析失败时把错误文本写入 `g_cli.error`（地址格式、协议或端口无效等）。
- `-newtab <标题>`（也接受 `-newtab=<标题>`、`-new-tab`）：UTF-8 保存到 `g_cli.title`，用作临时会话的 `Profile.name`，因此标签栏显示 `序号 标题`、窗口标题显示 `标题 - PlexShell`。参数顺序任意，未知参数忽略。
- `-profile <会话ID>`（也接受 `-profile=<ID>`）：保存到 `g_cli.profile_id` 并置 `have_profile`；窗口创建后由 `cli_connect_saved_profile` 按 `id`（回退按名称）查找 `g_app.cfg->profiles` 并调用 `App_ConnectPane` 连接。由于不带 `-url` 目标，不会被单实例转发，用于链接栏“在新窗口中打开”启动新窗口。`cli_parse_line` 在 `WM_COPYDATA` 中复用时仍按原规则只转发带 `-url` 的目标。
- **复用已有窗口（单实例转发）**：`wWinMain` 启动时用命名互斥量 `Local\PlexShell.Instance` 判断是否已有实例在运行；若已完成启动且本次命令行带有有效的 `-url` 目标（`cli_forward_existing`），则轮询 `FindWindowW(L"PlexShellMainWindow")` 找到已有主窗口（最多约 4 秒，覆盖另一实例正在启动的竞态），用 `SendMessageTimeoutW(WM_COPYDATA, dwData=0x504C5843)` 把 `GetCommandLineW()` 字符串发给已有窗口并退出：
  - 已有窗口的 `main_proc` 在 `WM_COPYDATA` 中调用 `cli_parse_line` 重新解析参数，成功则通过 `cli_open_new_tab` → `App_NewTabWithProfile(prof, true)` 在现有窗口中新建标签页并连接（临时档案，不写入会话目录），必要时 `ShowWindow(SW_RESTORE)` 还原最小化窗口并 `SetForegroundWindow`，返回 `PLEX_CLI_FORWARD_OK`（1）。
  - 若标签页已达上限、发送超时/失败或目标无效，则返回 0/失败，当前进程回退为正常新建窗口流程。无参数启动不转发，仍打开新窗口。
  - 所有实例都会创建/打开该互斥量句柄并在退出时关闭（进程退出时系统自动释放）。
- 窗口显示后（`ShowWindow`/`UpdateWindow` 之后）：若 `g_cli.error` 非空则弹出“PlexShell 命令行”提示框并正常进入本地 Shell；否则调用 `cli_connect_initial(&g_cli)`（初始标签页尚未连接时）：
  - 取首个标签页的窗格（`App_ActivePane()`），用 `xcalloc` 创建临时 `Profile`。
  - Telnet：`profile_init_defaults` + 复制全局默认外观（`color_scheme`/`font_family`/`cursor_style`，字号保持默认 9），设置 `protocol = PLEX_PROTO_TELNET`、`host`、`port`。
  - SSH：若存在名为 `default` 的会话则 `profile_copy` 继承其设置（清空 `id`/`folder`），否则默认档案 + 全局外观 + `USERNAME` 环境变量（回退 `root`）作为用户名，密码认证；随后覆盖 `host`/`port`/`protocol`，URL 中带有 `user@` 时覆盖 `username`。
  - `name` 取 `-newtab` 标题，否则 `host:port`；调用 `App_ConnectPane(p, prof)` 连接并释放临时档案。临时会话不加入 `cfg->profiles`，不会写入会话目录。

### 9.12 快速命令栏（Quick Command）

- 数据与持久化：`settings.ini` 中 `[General] ShowQuickCmd`（默认 1，控制快速命令栏显示）与 `[QuickCommand.N]` 节（`Name`、`Text`、`Enter`，最多 12 条，对应 `Config.quick_cmds` / `quick_cmd_count` / `show_quick_cmd` 与 `QuickCmd`）。
- 显示位置：状态栏上方的主窗口子窗口 `PlexQuickBar`；`chrome_layout` 按 `chrome_quickbar_height()`（隐藏时为 0）决定显示/隐藏，并把标签视图底部延伸到状态栏与快速命令栏之上。`查看 → 快速命令栏`（`IDM_VIEW_QUICKCMD`）切换 `g_app.show_quickcmd`、同步配置并立即保存。
- 添加/编辑：双击空白处弹出“添加快速命令”对话框；右键已有按钮弹出“编辑/删除”菜单。对话框 `IDD_QUICKCMD` 由 `dialogs_show_quickcmd(parent, edit, &QuickCmd)` 调起，包含名称 `IDC_QC_NAME`（可选）、命令 `IDC_QC_TEXT`（必填）、`IDC_QC_ENTER`“发送时追加回车（Enter）”（默认勾选）；命令为空时提示并保持对话框。确定后写入 `cfg->quick_cmds` 并调用 `App_SaveConfig()`。
- 触发：单击按钮或按 `Ctrl+F1`…`Ctrl+F12`（`Index = vk - VK_F1`）调用 `App_TriggerQuickCommand(index)`：聚焦活动窗格并调用 `pane_send_quick_cmd(p, text, enter)`。已连接会话逐码点经 `term_encode_unichar` 编码（`\r\n`/`\n` 归一为 `\r`，不包裹 bracketed paste、不做多行确认），`enter` 为真且文本未以换行结尾时追加 `\r`；本地 Shell 模式逐码点插入/逐行执行本地命令（`enter` 为真时最后再执行一次）。
- 按钮绘制：在 `name`（为空时用 `text`，控制字符替换为空格）前加序号 `N. `（`N` 为该命令在 `quick_cmds` 中的 1 起始序号，对应快捷键 `Ctrl+FN`），文本宽限制在 12–220 px（另加内边距），过长省略；悬停高亮并弹出 tooltip 显示命令内容与快捷键（如 `ifconfig(Ctrl+F1)`，由 `quickbar_sync_tips` 按按钮矩形维护 `TTM_ADDTOOLW` 工具），无命令时显示灰色提示“双击空白处添加快速命令（快捷键 Ctrl+F1 起）”。

### 9.13 选项对话框（工具 → 选项）

- `dialogs_show_options(HWND)` 以模态方式打开 `IDD_OPTIONS`（标题“选项”，300×236 DLU，子页面 278×176 DLU），顶部 `SysTabControl32`（`IDC_OPT_TAB`）含“常规”与“键盘和鼠标”两页；页面为 `WS_CHILD | DS_CONTROL` 子对话框（`IDD_PAGE_OPT_GEN`、`IDD_PAGE_OPT_KEYS`），由 `opt_page_proc` 转发 `WM_COMMAND`/`WM_NOTIFY`，主对话框在 `TCN_SELCHANGE` 时调用 `opt_show_page` 切换显隐。确定时写回 `Config` 并 `App_SaveConfig()`、`App_PanelRebuild()`、`App_RefreshChrome()`。
- **常规页**：
  - 会话文件夹路径 `IDC_OPT_DIR`：初始显示 `config_effective_session_dir`（`settings.ini` 的 `[General] SessionDir`，空则默认数据目录），`...` 调用 `dialogs_browse_folder_titled` 选择文件夹，“重置”恢复默认目录。确定时若与当前生效目录不同，调用 `config_load_sessions_from_dir(cfg, newdir)` 重新读取新目录的 `.xsh` 与 `folder.ini`；与默认目录相同时 `session_dir` 存空串。确定后保存 `settings.ini` 到新的数据位置，并按重载前选中的会话 id 重新定位 `panel_selected`。
  - 启动时打开的会话 `IDC_OPT_STARTUP_LIST`：“添加...”弹出 `IDD_STARTUP_PICK` 列出尚未加入的已保存会话（显示 `名称 (host:port)`），确定后按 ID 追加到 `startup_sessions`（最多 16 条，避免重复）；“删除”移除选中项。启动时 `wWinMain` 在 `focus_active_pane(); maybe_restore_sessions();` 之后调用 `open_startup_sessions()`：按 ID 查找档案，跳过已打开的会话，首个通过 `App_ConnectInActivePaneOrNewTab(prof, true)` 复用默认空标签，其余 `App_NewTabWithProfile(prof, true)`。
- **键盘和鼠标页**：
  - “按键对应”分组：“编辑...”打开 `IDD_KEYMAP`（标题“自定义按键对应”，452×252 DLU），`SysListView32`（`LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS`，扩展样式 `LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES`）四列显示 组合键 / 类型（菜单、字符串）/ 操作 / 参数；按钮 查找（按子串筛选组合键、动作名与参数）、新建、编辑、删除、重置（`keymap_set_defaults`，需确认），双击行直接编辑。列表数据为 `OptionsDlg.keybinds` 副本，确定选项时写回 `cfg->keybinds`。
  - `IDD_KEYMAP_EDIT`（标题“按键对应”，290×168 DLU）：组合键编辑框 `IDC_KM_COMBO` 被子类化（`km_combo_subclass`），`WM_GETDLGCODE` 请求全部按键，`WM_KEYDOWN`/`WM_SYSKEYDOWN` 时根据 `GetKeyState` 读取 Ctrl/Shift/Alt 并用 `keymap_format_combo` 生成组合键文本（忽略单独的修饰键，不拦截 Enter），`WM_CHAR`/`WM_SYSCHAR` 吞掉；类型下拉为“菜单功能/发送字符串”：菜单类型从 `keymap_actions()` 列出全部菜单动作（`KeymapAction { cmd, category, name }`），`IDM_TAB_GOTO` 的参数为 1–32 的标签号；字符串类型参数为待发送文本。确定时校验 `keymap_parse_combo` 可解析且组合键不与其他绑定重复（不区分大小写）。
  - “鼠标”分组：`IDC_OPT_MOUSE_MID`（中间按钮）与 `IDC_OPT_MOUSE_RIGHT`（右按钮）为 `CBS_DROPDOWNLIST`，选项为 不执行任何操作 / 打开弹出菜单 / 粘贴剪贴板内容，分别对应 `mouse_middle`/`mouse_right` 的 0/1/2。
  - “选择”分组：`IDC_OPT_COPY_SELECT` 复选框对应 `copy_on_select`；`IDC_OPT_WORD_DELIM` 编辑框对应 `word_delimiters`，“重置”恢复 `PLEX_WORD_DELIM_DEFAULT`。
- **持久化**：上述字段均保存在 `settings.ini`（`[General] SessionDir/MouseMiddle/MouseRight/WordDelimiters/CopyOnSelect`、`[StartupSession.N] Id`、`[KeyBinding.N] Combo/Type/Action/Param`、`[Zmodem] Enabled/CloseOnDone/Dir/UploadDir`），加载时校验取值范围与节项（`Mouse*` 限制 0..2；`KeyBinding.N` 跳过空 `Combo`、非菜单类型缺少 `Action` 的项）。`[General] Version` 仍为 2；不再读取旧版 `settings.json`（该文件保留在磁盘上但不解析、不迁移）。

### 9.14 窗口状态保存与启动会话恢复

- **窗口最大化状态**：`WM_DESTROY` 中通过 `GetWindowPlacement` 记录 `showCmd == SW_SHOWMAXIMIZED` 或最小化且带 `WPF_RESTORETOMAXIMIZED` 为 `window_maximized`，随后 `App_SaveConfig()` 写入 `settings.ini`；`wWinMain` 在 `ShowWindow` 前根据该字段选择 `SW_SHOWMAXIMIZED` / `SW_SHOWNORMAL`（命令行显式最小化时除外）。
- **关闭时收集快照**：`WM_CLOSE` 先对 `App_AnySessionConnected()` 为真的情况弹出退出确认；确认后置 `g_app.closing = true` 并 `DestroyWindow`。`WM_DESTROY` 在关闭标签页之前清空 `restore_count`，用 `App_ForEachPane(tab, collect_restore_session, NULL)` 遍历所有窗格，仅收集有 `session`、有 `has_profile` 且 `state` 不是 `SS_IDLE`/`SS_DISCONNECTED`/`SS_FAILED` 的窗格（即 SSH/Telnet 会话连接中或已连接），写入 `RestoreSession` 快照（最多 `PLEX_MAX_RESTORE_SESSIONS = 32` 条）；本地 Shell/空标签不收集。
- **启动恢复**：窗口显示并完成命令行初始连接后调用 `maybe_restore_sessions()`。若 `restore_count > 0`，用 `MessageBoxW`（“恢复会话”，`MB_YESNO | MB_ICONQUESTION`，默认“是”）列出会话名与主机；在用户选择前先把 `restore_count` 清零并 `App_SaveConfig()`，避免恢复过程中崩溃导致重复提示。选择“是”时逐个恢复：优先按 `id` 查找当前 `profiles`（`config_find_profile_by_id`），找不到再按 `name` 查找（`config_find_profile_by_name`）；仍找不到则用快照字段构造临时 `Profile`（`profile_init_defaults` + 快照的 name/host/port/protocol/username），首个会话调用 `App_ConnectInActivePaneOrNewTab(prof, true)` 直接复用启动时创建的默认空标签（若该标签已被命令行连接占用则自动新开标签），其余会话调用 `App_NewTabWithProfile(prof, true)` 在新标签页连接，最后 `focus_active_pane()`；选择“否”则直接丢弃快照。

### 9.15 终端查找（`IDD_FIND`）

- **入口**：`编辑 → 查找...`、工具栏“查找”按钮、右键菜单“查找...”、`Ctrl+F` 打开非模态查找窗口 `IDD_FIND`（`dialogs_show_find`：`CreateDialogParamW` 创建，不调用 `DialogBoxParamW`，主窗口与终端保持可用；再次触发时复用并聚焦/全选输入框）；`F3` / `Shift+F3`（或编辑菜单“查找下一个 / 向上查找”）在已有上次查询时直接继续查找，否则打开查找窗口；“清除查找标记”清除当前窗格高亮。窗口内 `F3` 触发查找下一个，`Ctrl+F` 聚焦并全选输入框。
- **对话框（仿 Xshell 5 紧凑模板 214×78 DLU，@96dpi 约 381×195，客户区 375×166；自上而下依次为查找内容行、方向/选项分组框、查找下一个/取消按钮，垂直间距已收紧）**：可编辑下拉框 `IDC_FIND_TEXT`（保留最近 16 条查询历史，输入变化时刷新按钮状态）、分组“方向”内单选按钮 `IDC_FIND_UP`（向上，默认）/`IDC_FIND_DOWN`（向下）、分组“选项”内复选框 `IDC_FIND_CASE`（区分大小写）/`IDC_FIND_REGEX`（正则表达式）、默认按钮 `IDC_FIND_NEXT`（查找下一个，输入为空时禁用，回车触发）与 `IDCANCEL`（取消，关闭窗口；`WM_CLOSE` 同效）。对话框不再包含全字匹配、标记全部、状态文本与单独清除按钮；目标窗格为当前活动窗格 `App_ActivePane()`，未找到时提示“未找到匹配项。”。
- **消息分发**：主消息循环在 `TranslateMessage`/`DispatchMessage` 之前先调用 `dialogs_find_handle_msg(&msg)`：仅当消息属于查找窗口或其子控件时（`msg->hwnd == g_find_dlg` 或 `IsChild`）先处理 `Ctrl+F`/`F3`，其余交给 `IsDialogMessageW(g_find_dlg, msg)` 完成 Tab/回车/Esc 导航；属于终端或主窗口的消息不受影响，因此查找窗口打开时可直接点击并输入终端。窗口关闭、所属窗格销毁（`dialogs_find_close_for_pane`）或主窗口销毁（`dialogs_find_close`）时销毁该窗口。
- **状态与高亮**：`Pane` 保存 `find_query[256]`、`find_flags`、`find_backward`（最近方向，供下次打开对话框回显，默认向上）、动态命中数组 `find_hits`（`FindHit { line0,col0,line1,col1 }`，统一绝对坐标，最多 20000 个）、`find_hit_cur`。新查询或选项变化时 `pane_find_collect` 从头反复调用 `term_find(..., backward=false, wrap=false)` 收集所有命中；`pane_find` 按方向从当前命中之后（向下）或之前（向上）选取目标，新查询时分别从视口顶部/底部开始，`wrap=true` 首尾回绕；命中不在视口内时 `pane_find_reveal` 调整 `scroll_offset` 使其约位于视口上 1/3 处。`render.c` 对命中单元格叠加高亮（其他命中黄底、当前命中橙底），`SEV_TERM` 回滚缓冲溢出时 `pane_find_shift` 同步平移/丢弃命中坐标，备用屏切换、尺寸变化、连接重置与窗格销毁时清理命中。
- **旧配置合并**：`config_load()` 末尾检查 `IDM_EDIT_FIND` / `IDM_EDIT_FIND_NEXT` / `IDM_EDIT_FIND_PREV` 的默认绑定（`Ctrl+F` / `F3` / `Shift+F3`），若当前配置中不存在同 action 且未占用同组合键的绑定则追加，保证旧版 `settings.ini`（`Version=2` 且只有旧默认键）升级后 `Ctrl+F` 等立即生效，同时不覆盖已有自定义绑定。

### 9.16 外部 Xftp 集成（SFTP）

- **入口**：工具栏 **Xftp** 按钮（双向传输箭头图标 + 文本，仅当前窗格为带主机的 SSH 会话时启用）、**工具 → 用 Xftp 打开**（`IDM_TOOLS_XFTP`，1052）、标签页右键菜单与终端右键菜单的“用 Xftp 打开(&X)”；`main.c` 的 `WM_COMMAND` 调用 `App_OpenInXftp(App_ActivePane(), ...)`，仅 SSH 会话可用（Telnet/串口/本地 Shell 给出提示或菜单置灰）。
- **不把密码放到命令行**：`xftp_open_session` 通过 `xftp_find_exe` 依次查找注册表 `App Paths\Xftp.exe`（HKLM/HKCU，含 WOW6432Node 默认值）、`NetSarang\Xftp\<版本>\Path`，以及 `%ProgramFiles(x86)%`/`%ProgramFiles%`/`%ProgramW6432%` 下 `NetSarang\Xftp*` 中的 `Xftp.exe`；随后 `xftp_write_temp_session` 在 `%TEMP%\PlexShell\xftp\<pid>_<tick>_<seq>\` 写入以会话名清洗后的 `<会话名>.xfp`（`[SessionInfo]`、`[Connection] Host/Protocol=1/Port/UserName/Password/...`、`[Host]`、`[InitialFolder]`、`[Transfer]`，与 Xftp 5 `.xfp` 格式一致），最后 `ShellExecuteW(NULL, L"open", exe, "\"<xfp 路径>\"", ...)` 启动 Xftp。`Password=` 使用与 PlexShell `.xsh` 相同的 NetSarang 兼容加密（`xsh_password_encrypt`：RC4 + SHA256，密钥为当前 Windows 用户 SID），临时文件内容不出现明文；命令行只包含临时 `.xfp` 路径。
- **密码策略**：仅当 `Profile.auth_method == PLEX_AUTH_PASSWORD` 且已保存密码（`remember_password` / `profile_get_password`）时把解密后的密码加密写入 `.xfp`，实现“无需再次输入用户名密码”；未保存密码、公钥或键盘交互认证的会话传入空密码（`Password=` 为空），由 Xftp 自行弹出登录提示（公钥认证不支持）；内存中的明文与 Base64 密文用 `SecureZeroMemory` 清除。
- **临时文件清理**：`App_OpenInXftp` 成功后返回临时目录，`main.c` 将其加入队列并 `SetTimer(PLEX_TIMER_XFTP_CLEANUP, 12 秒)` 在 `WM_TIMER` 中调用 `xftp_remove_temp_dir` 递归删除（Xftp 启动时已读取 `.xfp`，运行中删除不影响已连接会话）；退出时 `WM_DESTROY` 立即清理队列；启动时 `WM_CREATE` 调用 `xftp_cleanup_stale()` 删除 `%TEMP%\PlexShell\xftp` 下超过 1 小时的残留目录。
- **错误提示**：未安装 Xftp、无法写入临时文件或启动失败（`ShellExecuteW` 返回值 ≤ 32）时弹出“用 Xftp 打开”消息框显示具体原因。

### 9.17 内置文件浏览（SFTP 上传 / 下载 / 编辑）

- **入口与布局**：工具栏 **文件** 按钮、**查看 → 文件浏览(F)**（`IDM_VIEW_FILEPANEL=1053`）切换右侧 `PlexFilePanel` 子窗口；`chrome_layout` 在底部栏上方为面板预留 `MulDiv(320, dpi, 96)` 宽度（终端区域相应收窄），`chrome_update_menu_checks` 同步勾选。面板仅对 `App_ActivePane()` 的已连接 SSH 会话（`Profile.protocol==SSH && session_connected`）生效，通过 `session_sftp_ref` 在现有 `SshShared` 上新增引用并用 `libssh2_sftp_init` 打开 SFTP 通道（不重新登录、不影响外部 Xftp 集成）。
- **核心层（`src/ssh/sftp.c`）**：所有 libssh2 SFTP 调用在 `SshShared.cs` 内执行，先检查 `shared_dead_locked`/`shared_ssh_locked`，再经 `shared_enter_blocking_locked(sh, 15000)` 临时切到阻塞模式（超时 15 秒），结束后 `shared_leave_blocking_locked` 恢复非阻塞与 socket 超时；上传/下载按 32KB 分块，在块间释放锁并检查 `cancel` 标志，避免长时间阻塞终端收发。上传先写 `<remote>.plex_tmp` 再 `libssh2_sftp_rename_ex(OVERWRITE|ATOMIC|NATIVE)`（失败则删除目标后普通重命名），下载先写 `<local>.part` 再 `MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH)`；取消/失败时清理临时文件并 `sftp_conn_close` 重置 SFTP 句柄。`sftp_upload(..., check_conflict, expect_mtime)` 在 `expect_mtime != 0` 时比较远端 mtime，不一致返回“远端文件已被修改，未上传”；`expect_mtime == 0` 表示强制覆盖。错误码通过 `libssh2_sftp_last_error` 映射为中文原因。
- **面板与 worker（`src/ui/filebrowser.c`）**：UI 线程创建路径 `EDIT`（`IDC_FP_PATH=4100`，子类化处理 Enter 导航 / Esc 还原）、自绘 `LISTBOX`（`IDC_FP_LIST=4101`，`WM_DRAWITEM` 绘制名称/大小/修改时间，目录优先排序，子类化处理右键菜单/Enter/Backspace/F5/Delete）和 7 个自绘按钮（上级/刷新/上传/下载/编辑/新建/删除）；底部显示状态或进度百分比与 **取消** 按钮。独立 worker 线程消费 `FJob` 队列（`FJ_BIND/LIST/DOWNLOAD/UPLOAD/MKDIR/DELETE/RENAME/EDIT_DOWNLOAD/EDIT_UPLOAD`，携带 `gen` 与所属 `Session` 指针 `tag`），通过 `PostMessageW(g_fp.hwnd, PLEX_WM_SFTP_EVENT, 0, FMsg*)` 投递结果（列表、进度、完成/错误、编辑就绪）；过期的列表结果按 `gen` 丢弃。300ms 定时器执行 `fp_sync_binding`（面板可见时检测活动窗格/会话变化：重置状态、解绑旧连接、为新会话 `session_sftp_ref` 并列出用户主目录）与 500ms `fp_poll_edits`。
- **上传/下载/管理**：上传使用 `dialogs_browse_files_initial` 多选、远端同名时 `dialogs_ask_confirm` 确认覆盖；下载使用 `dialogs_browse_folder_initial` 选择目录（记住到 `Config.sftp_download_dir` / `[Files] DownloadDir`）并在本地重名时确认覆盖；新建/删除/重命名通过 `dialogs_ask_prompt` / `dialogs_ask_confirm` 输入，删除目录仅允许空目录（非空返回“目录不为空”）；结构变更后自动刷新当前目录。
- **编辑回传**：双击文件或 `Enter`（或右键“编辑”）执行 `FJ_EDIT_DOWNLOAD`，下载到 `sftp_edit_local_path(profile_id, remote)`（`%LOCALAPPDATA%\PlexShell\edit\<会话ID>\<路径哈希>\<清洗后文件名>`），收到 `FM_EDIT_READY` 后登记 `EditFile{remote,local,remote_mtime,local_mtime,local_size,dirty,uploading,pending,owner}` 并启动外部编辑器：`sftp_editor_find` 依次尝试 `Config.editor_path`（`[Files] EditorPath`，右键“选择外部编辑器...”设置）、注册表 `App Paths\npp++.exe`、Notepad++ 常见安装路径，都未找到时用 `ShellExecuteW(L"open", local)` 走系统关联。`fp_poll_edits` 每 500ms 比较副本 mtime/大小，变化后置 `dirty/pending`，静默约 700ms 后在 `Config.file_auto_upload` 开启时自动入队 `FJ_EDIT_UPLOAD`（关闭时状态栏提示可用右键“上传修改”）；成功后清 `dirty`、更新 `remote_mtime` 与列表项大小/时间并显示“已上传修改: <名>”；冲突失败时状态栏显示原因并提示右键“上传修改”，该菜单项以 `expect_mtime=0` 强制覆盖。编辑登记按所属 `Session` 归属，隐藏面板或切换标签不丢失；`pane_destroy`（经 `filebrowser_on_pane_destroy`）与 `pane_reset_for_connect`（`filebrowser_on_session_destroy`）清理对应本地副本，主窗口 `WM_DESTROY` 调用 `filebrowser_shutdown` 停止 worker、排空任务并释放连接引用。
- **配置与测试**：`settings.ini` 的 `[Files]` 节保存 `ShowFilePanel`、`EditorPath`、`AutoUpload`、`DownloadDir`；`tests/test_main.c` 的 `test_sftp_util` 覆盖路径规范化/拼接/父目录/基名、权限/大小/时间格式化、文件名清洗、编辑器查找与编辑副本路径。

---

## 10. 配置、数据文件与安全

### 10.1 目录与文件

| 文件 | 路径 | 内容 |
| --- | --- | --- |
| `<folder>\<name>.xsh` | 会话目录（默认 `%APPDATA%\PlexShell\`，可用 `PLEXSHELL_DATA_DIR` 覆盖；可在 工具 → 选项 的“会话文件夹路径”指定，即 `settings.ini` 的 `[General] SessionDir`） | 每个会话一个 Xshell 兼容 INI 文件（CP936/ANSI，含无法表示的字符时写 UTF-8）；受管键沿用 Xshell 名称：`[CONNECTION]` Host/Port/Protocol/Description、`[CONNECTION:AUTHENTICATION]` UserName/Method/Password/Passphrase/UseExpectSend/ExpectSend_Count/ExpectSend_Expect_<n>/ExpectSend_Send_<n>/UseInitScript/ScriptPath、`[CONNECTION:SSH]` ForwardX11/Display/ForwardToXmanager/FwdReqCount/FwdReq_<n>_*、`[CONNECTION:PROXY]` StartUp/Proxy、`[TERMINAL]` Cols/Rows/CodePage、`[TERMINAL:WINDOW]` FontFace/FontSize（读取兼容 ColorScheme，写回 `[PlexShell] ColorScheme` 保存 PlexShell 方案 id）、`[LOGGING]` AutoStart/FilePath/Overwrite/Timestamp；`[SessionInfo] Version=0.1.0`、`Description=PlexShell session file`；`[PlexShell]` 只放 Xshell 无对应项的字段（Id、KeyPath、ColorScheme、CursorStyle、LogFormat、LogDir、LogRaw、LogPromptPath、ProxyType、ProxyHost、ProxyPort、ProxyUser、ProxyPass）。读写保留未知节/键/注释/原顺序；`Protocol` 非 SSH/TELNET（如 SERIAL）的文件跳过不加载也不修改 |
| `<folder>\folder.ini` | 会话目录下各文件夹 | 标记文件夹（`[State]` 中 `Expanded=1`）；不作为会话加载；删除文件夹时一并删除 |
| `Links\*.xsh` | 会话目录下 `Links\` | 链接栏会话（即 `folder` 为 `Links` 的 `.xsh` 文件） |
| `settings.ini` | 当前生效的会话目录（默认 `%APPDATA%\PlexShell\`；设置 `SessionDir` 指向其他目录后保存到该目录） | UTF-8 CRLF INI：`[General]`（Version、LastProfile、ScrollbackLines、CopyOnSelect、FontSize、FontFamily、ColorScheme、CursorStyle、LogDir、SessionDir、MouseMiddle、MouseRight、ShowStatusBar、ShowQuickCmd、ShowSessionsDialog、WindowMaximized、WordDelimiters）、`[Zmodem]`（Enabled、CloseOnDone、Dir、UploadDir）、`[KeyBinding.N]`（Combo、Type、Action、Param）、`[QuickCommand.N]`（Name、Text、Enter）、`[StartupSession.N]`（Id）、`[RestoreSession.N]`（Id、Name、Host、Port、Protocol、Username）；值中 `\` 与换行以 `\\`/`\n`/`\r` 转义，布尔用 1/0 |
| `session_dir.txt` | 默认数据目录（`%APPDATA%\PlexShell\` 或 `PLEXSHELL_DATA_DIR`） | UTF-8 单行文本，记录生效会话目录绝对路径的指针；`config_save` 在会话目录≠默认目录时写入并删除默认目录旧的 `settings.ini`，使用默认目录时删除该指针。`config_load` 优先按指针读取该目录下的 `settings.ini`（`Config.session_dir` 同步设为该路径） |
| `known_hosts` | `%LOCALAPPDATA%\PlexShell\known_hosts`（可用 `PLEXSHELL_KNOWN_HOSTS` 覆盖） | 每行 `host algo base64key`，非 22 端口 `[host]:port` |
| 日志文件 | 默认 `[程序目录]\logs\` | 文件名默认模板 `%n_%Y-%m-%d_%t.log`（`%n` 会话名称、`%Y` 年、`%m` 月、`%d` 日、`%t` 时间 `HHMMSS`）；模板含路径分隔符/盘符时视为完整路径；扩展名 `.html`/`.htm` 决定 HTML 格式，否则 TXT；`log_overwrite` 为真时覆盖，否则同名自动追加 `_1`、`_2`… |

所有文本配置使用 `win_atomic_write`（临时文件 + 替换，降低崩溃写坏配置的风险）。`settings.ini` 随会话目录存放：`config_load` 先看默认目录的 `session_dir.txt` 指针，无指针则读默认目录 `settings.ini`，若其中 `SessionDir` 指向其他目录则把配置搬移到该目录 `settings.ini`、写指针并删除默认目录旧副本（会话目录已有 `settings.ini` 时以会话目录为准）；选项对话框切换会话目录成功后用 `config_delete_settings_in_dir` 删除旧目录的 `settings.ini`。旧版 `settings.json` / `sessions.json` 不再读取也不再迁移。

### 10.2 凭据保护（DPAPI 内存态 + Xshell 兼容密文）

- `profile_set_password` / `profile_set_passphrase`：明文先 `CryptProtectData`（当前用户作用域），结果 Base64 存入内存中的 `password_enc` / `passphrase_enc`；未勾选“记住”时清空。
- `profile_get_password` / `profile_get_passphrase`：Base64 解码 → `CryptUnprotectData`；失败返回 false 并回退到交互式弹窗。
- `.xsh` 持久化：`xsh_profile_write` 通过 `profile_get_password`/`profile_get_passphrase` 取明文，用 Xshell 兼容算法加密后 Base64 写入 `Password=`/`Passphrase=`（未保存时写空串）；`xsh_profile_load` 读入密文解密后调用 `profile_set_password`/`profile_set_passphrase` 存回内存态。`.xsh` 中绝不出现明文密码/口令；单元测试断言序列化文本不包含明文。
- 算法（`src/core/xsh.c`）：RC4 + SHA-256 校验，密文 = `RC4(明文) ‖ SHA256(明文)` 再 Base64。加密使用固定密钥 `SHA256(当前用户 SID 字符串)`（`OpenProcessToken` + `GetTokenInformation(TokenUser)` + `ConvertSidToStringSidW`，需 `advapi32`），即 Xshell 5.1/5.2 算法，使 PlexShell 写出的 `.xsh` 可被同一用户的 Xshell 5 读取。
- 解密兼容（`xsh_password_decrypt` 依次尝试）：`SHA256(username + SID)`（Xshell 5.3–7.0，真实 Xshell 5.2 目录中的 `.xsh` 即此算法）、`SHA256(SID)`（5.1/5.2，PlexShell 写出格式）、7.1 反转变体 `SHA256(reverse(SID) + username)`，最后回退 MD5(`!X@s#h$e%l^l&`) 固定密钥并检查明文是否全为可打印字符（<5.1）。校验向量：SID `S-1-5-21-917267712-1342860078-1792151419-512`、明文 `This is a test` ⇄ `hIMxIyQ3HbJsVIdbbunHvh7ZAvuN1NSJl8ZFL11+UJ+82+KAixa89O3OTAfRTg==`（`test_xsh_crypto_validation` 断言）。真实 Xshell 会话目录副本中 6 个 5.3–7.0 密文文件解密后回写时统一改为 SID 密钥密文，明文不变。

### 10.3 日志记录器（`src/core/logger.c`）

- 独立 ANSI-tap 状态机（`P_NORMAL / P_ESC / P_CSI / P_OSC / P_STR / P_CHARSET`），与 libvterm 并行消费相同的原始字节流；忽略 `:` 子参数，正确按 `;` 拆分 CSI 参数；解析 SGR 颜色/加粗/下划线/斜体/反转/删除线/隐藏等。
- TXT：逐行刷出；`\r` 回退行缓冲光标，`\n` 输出当前行（行尾 `\n`）；可选时间戳前缀 `[HH:MM:SS]`。
- HTML：文件头包含 `<meta charset="utf-8">` 与内联样式（黑底、`#d4d4d4`、Consolas/YaHei、`.line` 自动换行）；每行输出 `<div class="line">`，按样式分段 `<span style="color:...;background:...;font-weight:...">`，时间戳用 `<span class="ts">`；停止时刷出剩余行并写出 `</body></html>`。
- 文件名清洗：会话名中的非法字符替换为 `_`，空名使用 `session`。
- 模板与显式路径：`logger_expand_template` 展开 `%n/%Y/%m/%d/%t/%%`；`logger_start_path` 按显式路径创建（自动建目录，`overwrite` 决定覆盖或追加序号），`logger_format_from_path` 按扩展名决定 TXT/HTML；`include_raw` 为真时原样写入终端字节流（“包括终端代码”），HTML 包裹在 `<pre>` 中，可选时间戳仍按行首添加；旧 `logger_start` 保留供测试与兼容使用。

### 10.4 ZMODEM 文件传输（`src/core/zmodem.c` + `src/ssh/session.c`）

- **协议实现**：纯 C17，无第三方依赖。CRC16 使用 XMODEM 多项式 `0x1021`（初值 0，无补零字节，用于 HEX 头与 CRC16 子包）；CRC32 为 IEEE（初值 `0xFFFFFFFF`、结果取反，用于 ZBIN32 头与子包）。支持 HEX/ZBIN/ZBIN32 帧、`ZDLE` 转义（`0x18`、`0x10`、`0x90`、`0x11/0x13` 及其 `|0x80` 形式、`@` 后的 `\r/\n`）、子包结束符 `ZCRCE/ZCRCG/ZCRCQ/ZCRCW`、16 位与 32 位子包 CRC、`CAN` 取消序列（8×`ZDLE` + 8×`0x08` + `0x03`）。
- **接收端（远端 `sz`）**：收到 ZRQINIT 后回 ZRINIT（flags 含 `CANFC32|CANFDX|CANOVIO`）；处理 ZSINIT 注意串、ZFILE 元数据子包（`文件名\0大小 mtime mode ... \0`）、ZDATA 偏移校验（错位回 ZRPOS 重传）、连续子包写入目标文件（支持 ZCRCQ/ZCRCW 回 ZACK）、ZEOF 校验长度并回 ZRINIT、ZFIN 回 ZFIN 后等待 `OO` 结束；`lrzsz` 的 `sz` 在回 `OO` 后会立即 `tcflush(TCIOFLUSH)`，在 pty 上偶发把 `OO` 冲掉，因此收到首个非 `O` 字节（通常是 shell 提示符）或 500 ms 超时（`zmodem_finish_fin_oo`）也按成功完成，且该非 `O` 字节不消耗、原样交还终端流；文件在用户所选目录以 `CREATE_NEW` 创建，重名自动追加 ` (1)`、` (2)`…，失败/取消删除不完整文件；路径基名会清洗非法字符。
- **发送端（远端 `rz`）**：由 ZRINIT 触发，回 ZFILE（`data = {0,0,ZF1_ZMCLOB,ZCBIN}`，覆盖远端同名文件）与元数据子包，等待 ZRPOS 后按 8 KB 分块发送（末块 ZCRCE）并附 ZEOF，所有文件后发 ZFIN，收到对方 ZFIN 后发 `OO` 结束；读文件失败时发送取消序列。`zmodem_pump` 每次最多生成约 16 KB 输出，由会话层在 `out` 缓冲低于 128 KB 时持续驱动，形成背压。
- **会话层接入**：SSH 与 Telnet 收包路径将远端字节先经 `zm_process_stream` 扫描；检测器以状态机识别 `*+ ZDLE 'B' "00"`（ZRQINIT）与 `*+ ZDLE 'B' "01"`（ZRINIT），可跨多次 `read` 保持候选前缀，未命中部分照常进入终端/日志。命中后通过 `prompt_request` 询问保存目录或待上传文件，创建对应 `Zmodem` 实例并把该帧起的字节全部喂给协议层；传输期间字节不进入终端与日志，键盘输入被丢弃，`Ctrl+C` 通过 `zmodem_abort` 发送取消序列并结束传输；完成后投递 `SEV_ZMODEM` 完成事件，协议结束后的剩余字节（如 shell 提示符）重新回到终端流。取消后 1.5 秒内忽略新的触发帧，避免远端重发 ZRQINIT/ZRINIT 再次弹窗。
- **拖拽文件上传**：终端窗格与主窗口调用 `DragAcceptFiles` 接受资源管理器拖入（`WM_DROPFILES` → `pane_handle_drop_files`）；在非窗格区域拖入时转发到当前活动窗格。拖入要求窗格已连接、已启用 ZMODEM 且当前无传输（`session_zmodem_busy`），文件夹会被忽略；通过校验后把文件的完整路径以 `\n` 分隔的 UTF-8 存入 `Session.zm_upload_files` 并置 `zm_upload_req`（`session_zmodem_upload_files`，持 `cs`），worker 在 SSH/Telnet/串口三个会话循环的发送阶段调用 `zm_poll_upload_req` 向远端写入 `rz\r`；远端 `rz` 发出的 ZRINIT 命中时，`zm_start_transfer` 优先取用 15 秒内的挂起文件列表直接创建发送端（跳过 `PROMPT_ZMODEM_FILES` 文件选择对话框），无挂起或已过期时仍回退到原有文件选择对话框。`Session.zm_busy` 在创建 `Zmodem` 实例时置 1、完成或清理时清零。
- **失败/取消后的排空（draining）**：接收端因写盘失败或用户取消而中止时，`zm_finish` 立即置 `finished` 并置 `draining=true`（不设置 `P_DONE`），会话层立刻投递失败 DONE 事件，但保留 `Zmodem` 实例继续吞掉远端仍在发送的 ZMODEM 字节：对 ZFILE 回 ZSKIP、对 ZEOF 回 ZRINIT、对 ZFIN 回 ZFIN；在 ZFIN 后的等待 `OO` 阶段遇到非 `O` 字节或收到 ZCAN/ZABORT/5 个连续 CAN 时结束排空，若对端停止发送则 2 秒后由 `zmodem_stop_drain` 强制结束；排空期间字节不会进入终端与日志。断线/取消/销毁（`session_disconnect`、`session_destroy`、worker `cleanup`）会中止并释放活动的 `Zmodem`（若正处于等待 `OO` 则按成功完成）。
- **进度与速度**：传输期间协议层约每 100 ms 回调一次进度（`ZmodemCallbacks.progress`），会话层 `zm_cb_progress` 以 100 ms 窗口计算瞬时速率并做 EMA 平滑（`speed = speed*0.6 + inst*0.4`），格式化 `"ZMODEM 下载/上传 <文件>  <百分比>%  <速度>"` 后通过 `post_zmodem_event` 投递 `SEV_ZMODEM`（附带 `zm_done`/`zm_total`/`zm_speed`/`zm_name`/`zm_dir`）；状态栏显示该文本，UI 同时在 `PlexZmodemDlg` 非模态进度窗口中更新 `msctls_progress32` 进度条、文件名、已传/总量与速度。窗口内“传输完成后自动关闭此窗口(C)”复选框（`IDC_ZM_AUTOCLOSE`）在 `WM_COMMAND/BN_CLICKED` 时立即更新 `Config.zmodem_close_on_done` 并 `App_SaveConfig()`，窗口创建时按配置回显勾选状态；进度窗口的“取消”按钮向会话发送 `\x03`（与会话层 `Ctrl+C` 中止路径一致），完成后变为“关闭”；下载时显示“打开所在文件夹”，用 `ShellExecuteW` 调用 `explorer.exe` 打开 `zm_dir`。
- **配置**：`Config.zmodem_enabled`（默认 `true`）、`Config.zmodem_close_on_done`（默认 `false`，由传输窗口内复选框切换并保存，为真时传输完成后自动关闭进度窗口）、`Config.zmodem_dir`（空表示默认 `文档\PlexShell\Downloads`，由 `config_default_zmodem_dir` / `config_effective_zmodem_dir` 解析；接收前自动 `win_ensure_dir` 创建目录）、`Config.zmodem_upload_dir`（空表示系统默认位置，`config_effective_zmodem_upload_dir` 解析）；两者分别在 `PROMPT_ZMODEM_DIR` / `PROMPT_ZMODEM_FILES` 选择成功后由 `pane.c` 写回 `settings.ini`（`[Zmodem] Dir/UploadDir`），实现上传与下载分别记住上次目录。选项对话框“常规”页的“ZMODEM 文件传输”分组可开关自动识别并修改下载目录。
- **验证**：单元测试 `test_zmodem` 覆盖 CRC 向量、HEX 头字节、取消序列、发送/接收端内存回环（150 KB 二进制 + 中文文本双文件，逐字节比对）、对端取消、接收失败后继续排空远端数据流（文件删除且不泄漏字节）、ZCAN 结束排空，以及对端丢失 `OO` 时由提示符字节（不消耗）或超时完成；互操作与端到端验证使用真实 `lrzsz` 0.12.21（`lsz`/`lrz`）通过限速模拟 SSH shell 完成 `sz` 双文件下载、`rz` 上传、取消对话框、进度窗口（百分比/速度/进度条/完成状态）、下载“打开所在文件夹”、下载/上传分别记住上次目录（`zmodem_dir`/`zmodem_upload_dir` 写回并下次生效）以及传输窗口内勾选/取消“传输完成后自动关闭此窗口”后配置即时持久化、勾选时完成后自动关闭、取消勾选时保持窗口等场景（校验 SHA-256 一致，取消时远端收到 17 字节取消序列）；并在真实 SSH 服务器上以 100 MB 文件多次验证下载成功、自动关闭、取消排空无乱码与完成后 shell 继续可用。

---

## 11. 构建、运行与测试

### 11.1 依赖与工具链

- MSYS2 UCRT64（GCC 16.2、CMake 4.5.2、Ninja、windres）
- 包：`mingw-w64-ucrt-x86_64-libssh2`、`openssl`、`libvterm`
- 链接库：`ws2_32 d2d1 dwrite d3d11 dxgi dcomp comctl32 comdlg32 imm32 dwmapi shlwapi gdi32 user32 shell32 ole32 uuid` + `crypt32 bcrypt advapi32`（core）+ `libvterm` / `libssh2`

### 11.2 配置与构建

```bash
export PATH="/c/work/tools/msys64_good/ucrt64/bin:$PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_C_COMPILER=gcc -DCMAKE_RC_COMPILER=windres \
  -DCMAKE_PREFIX_PATH=C:/work/tools/msys64_good/ucrt64 \
  -DPLEX_MINGW_BIN=C:/work/tools/msys64_good/ucrt64/bin
cmake --build build
```

- `CMakeLists.txt` 中 `PLEX_MINGW_BIN` 负责在构建后把运行时 DLL（`libvterm-0.dll`、`libssh2-1.dll`、`libcrypto-4-x64.dll`、`libgnutls-30.dll` 等）复制到输出目录。
- 资源编译使用 GNU windres 并附加 `-c 65001` 以正确处理 UTF-8 源文件中的中文资源。
- 目标：`plexcore`（静态库，被应用与测试共用）、`PlexShell`（WIN32 GUI 可执行文件，`-municode`）、`plex_tests`（控制台测试程序）。

### 11.3 运行

直接运行 `build\PlexShell.exe`（同目录已包含所需 DLL）。数据目录可用环境变量 `PLEXSHELL_DATA_DIR` 隔离，主机密钥文件可用 `PLEXSHELL_KNOWN_HOSTS` 隔离。

### 11.4 测试

`tests/test_main.c` 通过 `PLEXSHELL_DATA_DIR` / `PLEXSHELL_KNOWN_HOSTS` 指向临时目录，当前 **844 项检查全部通过**：

| 测试函数 | 覆盖内容 |
| --- | --- |
| `test_util` | `StrBuf`、`xmalloc`、UTF-8 编解码/清洗、时间格式化 |
| `test_ini` | INI 解析/查询/设置/删除/序列化：节与键不区分大小写、重复键取最后、保留未知节/键/注释/顺序、raw 模式不 trim、`\r\n` 输出 |
| `test_xsh_crypto_validation` | Xshell 兼容加密已知向量（SID 512 向量往返）、含中文密码加密往返、`xsh_name_is_valid`/`xsh_folder_is_valid`/`xsh_normalize_folder` 边界（非法字符、保留设备名、点结尾、`..` 段、长度上限、反斜杠归一化） |
| `test_xsh_profile_roundtrip` | 读写真实结构 `.xsh` 夹具：未知节 `[Custom]` 保留、`[SessionInfo] Version/Description` 改写成 PlexShell 值、密码/口令往返、光标/日志/HTML/公钥路径、`[TERMINAL] CodePage` 读写往返（默认 UTF-8、改写 GBK 后写出 936 并重新加载）、X11 转发字段（`ForwardX11`/`ForwardToXmanager=0`/`Display`）往返、SERIAL 串口字段（波特率/数据位/停止位/校验/流控/COM 编号与 `\\.\pipe\` 命名管道）读写往返、非支持协议（RLOGIN）跳过、新模板写出与重新加载 |
| `test_encoding` | 编码表查找（id/代码页/别名/越界）、GBK 中文单字节分块增量解码、GB18030 四字节编码往返与拆分解码、非法字节替换 U+FFFD、UTF-8 透传、UTF-8 输入转 GBK 字节 |
| `test_font_size_presets` | `plex_font_size_presets` 预设字号列表（6–12 逐 1、14–28 逐 2、36/48/72）、递增、截断与字号边界常量 |
| `test_theme_presets` | 配色预设查找（classic/xterm/未知）、`xterm` 预设的前景/背景/光标与 ANSI 0–15 色值、预设中 `xterm` 唯一 |
| `test_x11_display` | `x11_parse_display`：`localhost:0.0`/`127.0.0.1:10.2`/`:1`/`unix:0`/`[::1]:2.1`/`host/unix:4` 解析、端口与屏幕号计算、空值/缺冒号/非法显示号或屏幕号/越界/未加括号 IPv6 拒绝；`profile_init_defaults` 默认 X11 关闭且显示地址为 `localhost:0.0` |
| `test_login_script` | 默认关闭/空路径；两条规则分块与单块连续命中、大小写不敏感、每条规则仅触发一次、全部完成后停止；Send 末尾 `\r` 不重复追加；禁用时不发送；长 Expect 跨多块且缓冲长度有界；脚本命令行 trim 与 `#` 注释/空行跳过；UTF-8 BOM 脚本读取；`.xsh` 新键读写与重新加载、缩减规则时删除旧键、`UseInitScript=0` 时删除 `ScriptPath`；旧命名 `ExpectSend_<n>_Expect/Send` 兼容读取 |
| `test_proxy_xsh` | 代理默认值（关闭、SOCKS5、端口 1080）；`.xsh` `[CONNECTION:PROXY] StartUp=1` + `[PlexShell] Proxy*` 加载与 HTTP 类型/加密密码解密；改写 SOCKS4A 回写 `StartUp=1`、`Proxy=host:port`、`ProxyType/ProxyHost/ProxyPort/ProxyUser/ProxyPass` 无明文；禁用清空后私有键删除；只有 `StartUp=1`/`Proxy=host:port` 的兼容回退；DPAPI 代理密码设置/读取/清除 |
| `test_fwd_rules_xsh` | 默认 `fwd_count=0`；`.xsh` `FwdReqCount=3` + Local/Remote/Dynamic 三条规则加载（`Incoming` 0/1/2、Source/Port/LocalOnly/Host/HostPort/Description 中文）；改写为单条规则后 `FwdReqCount=1`、中文说明写回且旧 `FwdReq_1_*`/`FwdReq_2_*` 被删除；动态规则写回 `Incoming=2`、空 `Host=` 与 `HostPort=0` 并重新加载验证 |
| `test_config_secret` | 默认配置、Profile 增删改查、`.xsh` 文件落盘（`<folder>/<name>.xsh`，无明文、含 `Password=` 与 `[PlexShell]`）、`settings.ini` 存在、重载后文件夹与端口/密码保持、删除后文件消失 |
| `test_config_folders_links` | 子目录文件夹（`office`/`office/sub`/`qn`）、同文件夹重名拒绝与跨文件夹允许、改名保留 id 并删除旧文件、`sessions_move_profile`、`sessions_create_folder`/`rename_folder`/`delete_folder`（`folder.ini`、非法名拒绝、非空拒绝）、`sessions_add_to_links` 移动 `.xsh` 到 `Links\` 与同名自动 ` (2)`、重载持久化、删除 `Links\` 文件 |
| `test_settings_and_migration` | `settings.ini` 全字段往返（`[General]`/`[Zmodem]`/`[KeyBinding.N]`/`[QuickCommand.N]`/`[StartupSession.N]`）、设置随会话目录存放（`session_dir.txt` 指针、默认目录不再保留 `settings.ini`）、从默认目录 `settings.ini` 搬移到 `SessionDir` 与 `config_delete_settings_in_dir`、旧 `settings.json` 与 `sessions.json` 被忽略且不改写 |
| `test_known_hosts` | 未知主机、添加、匹配、端口区分（`[host]:port`）、密钥不匹配检测、SHA-256 指纹格式 |
| `test_logger` | TXT 与 HTML 输出、SGR 颜色/加粗、时间戳、`\r` 回退、多行、停止时闭合 HTML |
| `test_term` | 颜色与真彩色、256 色调色板、CJK 宽字符与尾格、滚动缓冲与回滚、软换行复制、备用屏、应用光标/粘贴/鼠标编码、选词与自定义分隔符 |
| `test_keymap` | 组合键解析/格式化/匹配、非法组合键拒绝、默认 54 条绑定（含菜单 Alt 快捷键与 Ctrl+F1…F12 快速命令）、菜单动作表查询 |
| `test_config_options` | 选项默认值（含默认分隔符）、`settings.ini` 跟随会话目录写入（`session_dir.txt`、默认目录不写）、`settings.ini` 字段（`MouseMiddle`/`WordDelimiters`/`KeyBinding.N`/`StartupSession.N` 等）读写往返、`.xsh` 落盘、旧 `settings.json` 被忽略、按会话文件夹重载档案 |
| `test_zmodem` | CRC16 向量（`01 00 00 00 23`→`0xbe50`、`08 00 00 00 00`→`0x022d`、`01 00 00 00 20`→`0x8e33`）、CRC32 标准向量、ZRQINIT/ZRINIT HEX 头输出、17 字节取消序列、发送/接收内存回环双文件传输（二进制 + UTF-8 文本，逐字节比对与成功消息）、接收端忽略头部垃圾字节、远端 ZCAN 取消发送端 |

GUI 冒烟验证（开发期间完成）：主窗口布局、会话属性/快速连接对话框渲染与保存、会话管理器分组显示、快速连接失败路径（状态栏错误提示与按钮禁用状态）、左右/上下分屏与关闭窗格、新建/关闭标签页、面板显隐切换、Direct2D 渲染目标创建与 `EndDraw` 成功、经 `WM_CLOSE` 正常退出。ZMODEM 端到端验证：模拟 SSH 服务器经 shell 通道运行真实 `lrzsz` 的 `lsz`/`lrz`，PlexShell 界面自动化完成 `sz` 下载（目录选择框默认选中配置目录）、`rz` 上传（文件对话框输入路径）与取消目录选择，校验落盘文件 SHA-256 与取消序列，状态栏显示“ZMODEM 接收完成：2 个文件”“ZMODEM 上传完成：1 个文件”。登录脚本端到端验证：本地模拟 Telnet 服务器依次输出登录/密码提示，PlexShell 按 Expect/Send 规则自动发送用户名与密码，并在连接后执行脚本文件中的两条命令；会话属性“登录脚本”页面、规则编辑对话框、添加规则后列表刷新与 `.xsh` 写回经 GUI 自动化与截图检查。

真实 Xshell 会话目录验证（`PlexShell_office_thx` 副本）：`config_load_sessions_from_dir` 加载 84 个会话（根 19、Links 25、local 12、office 20、qn 7、qn/other 1）、5 个文件夹，跳过 6 个 SERIAL 会话与 `folder.ini`；84 个密码全部解密成功；回写后与原始文件对比仅 `[SessionInfo]`、`[PlexShell] Id` 与 6 个 5.3–7.0 密文密码发生变化（明文一致），其余节/键/注释/编码/顺序保持不变，重新加载后全部密码仍可解。

**尚未验证**：真实 SSH 服务器端到端登录（认证、主机密钥弹窗、远端输出显示、回滚、复制粘贴、日志文件生成）；Direct2D 终端画布的实际视觉效果（开发环境无桌面捕获，仅能确认渲染调用成功）以及与本机 Xshell 5 的逐项视觉比对；IME 输入法的实机输入体验；鼠标上报在远端应用（如 vim/htop）中的实际表现。

---

## 12. 已知限制与后续规划

### 12.1 当前限制

- 分组数上限 16（`PLEX_MAX_GROUPS`），每个分组标签数上限 32（`PLEX_MAX_TABS`），每个标签仅含一个终端窗格；会话档案上限 1024（`PLEX_MAX_PROFILES`）；会话目录内文件夹路径上限 128 个（`PLEX_MAX_SESSION_FOLDERS`）。
- 不支持把终端拖出主窗口成为独立窗口；分组分割树仅支持二叉树嵌套（无交叉网格布局）。
- 外观（配色/字体/字号/光标形状）按会话保存（会话属性 → 外观页）；`settings.ini` 中 `[General]` 的全局默认外观用于新建会话的配色/字体/光标与本地 Shell 外观，新建会话字号固定默认 9，不再提供全局外观菜单；`ScrollbackLines`、`CopyOnSelect` 仍通过 `settings.ini` 修改；字号也可用缩放快捷键调整。
- 仅支持 `password` / `publickey`（libssh2 内存私钥，支持 `.pub` 可选） / `keyboard-interactive` 三种认证；不支持 PuTTY `.ppk` 专用格式转换、智能卡、Kerberos/GSSAPI。
- 终端画布未做光标闪烁、未支持用户自定义配色（内置预设之外）与选中文本后按键自动清除选区等细节。
- 键盘映射为内置固定规则，尚不支持自定义键映射或 Xshell 的 `.key` 映射文件。
- 无窗口位置/大小记忆、无自动更新；无参数启动不限制单实例（仍可打开多个窗口），仅带 `-url` 的命令行启动会复用已有窗口新建标签；命令行仅支持 Xshell 风格的 `-url` / `-newtab` 与内部 `-profile`（GNS3 Console、链接栏新窗口等场景），不支持其余 Xshell 命令行选项（如 `-login`/`-pass`/`-ssh` 等）。
- 本地 Shell 仅支持内置命令（`list`/`ssh`/`telnet`/`open`/`new`/`reconnect`/`clear`/`quit`/`exit`/`help`），不是完整的本地命令解释器；`ssh` 直连不解析 `~/.ssh/config`、`-p` 等选项与 IPv6 字面量端口写法；Telnet 仅实现基础选项协商（NAWS/TTYPE/SGA/ECHO/BINARY），不支持 LINEMODE 等高级选项。
- 标签页关闭后不保留“最近关闭”恢复；启动时总是创建一个空标签页，不自动恢复上次会话。

### 12.2 第二阶段候选

1. 完整设置界面（滚动缓冲/粘贴行为/日志默认目录）与用户自定义配色主题。
2. 文件浏览面板增强（拖拽上传、目录树、权限/属性编辑、多会话独立面板）。
3. 跳板机（多级跳转）与被代理服务器、`ProxyCommand`。
4. 更完整的键盘映射编辑器、兼容 Xshell `.xcs` 配色方案与 `folder.ini` 展开状态记忆。
5. 外观打磨：标签拖拽重排与分离、窗格标题栏、同步输入、查找（Ctrl+F）、选中即复制默认项。
6. 健壮性：自动重连、网络状态提示、日志滚动切割、崩溃恢复、高 DPI 图标资源。
7. 测试与交付：搭建本地 SSH 测试服务做端到端自动化（认证/PTY/滚动/日志），与 Xshell 5 截图对照清单，CI 构建脚本与发布包。

---

## 13. 附录

### 13.1 环境变量

| 变量 | 作用 |
| --- | --- |
| `PLEXSHELL_DATA_DIR` | 覆盖配置数据目录（默认 `%APPDATA%\PlexShell`），测试时隔离数据 |
| `PLEXSHELL_KNOWN_HOSTS` | 覆盖 known_hosts 文件路径（默认 `%LOCALAPPDATA%\PlexShell\known_hosts`） |

### 13.2 默认快捷键与鼠标速查

- 复制：`Ctrl+Insert`、`Ctrl+Shift+C`
- 粘贴：`Shift+Insert`、`Ctrl+V`、`Ctrl+Shift+V`
- 全选：`Ctrl+Shift+A`（`Ctrl+A` 发送 `^A` 到远端/本地 Shell）
- 发送中断：`Ctrl+C`（始终发送；可在按键对应中自定义）
- 标签页：`Ctrl+T` 新建、`Ctrl+Shift+F4` 关闭、`Ctrl+Tab` / `Ctrl+Shift+Tab` 切换、`Alt+1`…`Alt+9` 按编号切换
- 菜单快捷键：`Alt+N` 新建、`Alt+Q` 快速连接、`Alt+P` 当前会话属性、`Alt+O` 会话管理器、`Alt+T/B/U/K` 工具栏/标签栏/状态栏/快速命令栏、`Alt+H/V/W` 分屏/关闭窗格、`Alt+L/D/R` 日志/断开/重连、`Alt+X` 退出、`Alt+A` 关于
- 重新连接：`Ctrl+Shift+R`
- 快速命令：`Ctrl+F1`…`Ctrl+F12` 触发快速命令栏第 1…12 条命令（双击快速命令栏空白处添加）
- 字号：`Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` / `Ctrl+滚轮`
- 回滚：滚轮（备用屏下转为上下方向键）、`Shift+PageUp` / `Shift+PageDown`、滚动条滑块拖动/点击上下翻页
- 选择：拖动、双击选词、三击选行；右键菜单
- 鼠标上报模式下按住 `Shift` 可强制本地选择/滚轮滚动

### 13.3 版本与代码对应关系

- 文档版本 0.1.0 对应 `CMakeLists.txt` 中 `project(PlexShell VERSION 0.1.0)`。
- 若后续调整了数据结构（`app.h` / `term.h` / `config.h`）、命令 ID（`resource.h`）、状态机或线程模型，应同步更新本文件对应章节。
