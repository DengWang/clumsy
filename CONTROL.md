# 运行时控制通道（本 fork 新增）

clumsy 在 GUI 与命令行启动参数之外提供**文件控制通道**。主线程每 250ms 检查 exe 同目录的
`control.txt`，文件更新时先完整解析和校验，再应用整份配置；启停请求、换过滤和 IUP 操作由主线程协调；定时停滤由包处理线程执行，不等待界面。
`status.txt` 通过临时文件原子替换回写应用结果、运行状态与累计计数，变化后尽快刷新，空闲时每秒刷新。

## control.txt 键值

全局：

| 键 | 取值 | 说明 |
|---|---|---|
| `filter` | WinDivert 过滤表达式 | 过滤串变化且正在开滤时，执行“干净停止→新过滤启动” |
| `filtering` | on/off | 开关过滤（幂等）；启动时写在文件里即开滤 |
| `exit` | on/off | `on` 请求退出进程，先干净停滤并放行缓冲包 |
| `preset-name` | 字母/数字/`-`/`_` | 当前场景名称，仅用于状态展示 |
| `duration-ms` | 0~86400000 ms | 成功开滤后启动倒计时，到期干净停滤；必须配合 filtering=on，0 表示不定时 |

各模块（`<m>` = lag/drop/throttle/ood/duplicate/tamper/reset/bandwidth）：

| 键 | 取值 | 说明 |
|---|---|---|
| `<m>` | on/off | 模块开关 |
| `<m>-inbound` / `<m>-outbound` | on/off | 作用方向（默认双开） |
| `<m>-chance` | 0~100（支持小数） | drop/throttle/ood/duplicate/tamper/reset 的触发概率 |
| `lag-time` | 0~15000 ms | lag 延迟 |
| `throttle-frame` | 0~1000 ms | throttle 聚束时间窗 |
| `throttle-drop` | on/off | throttle 窗口结束丢包而非放行 |
| `duplicate-count` | 2~50 | 复制份数 |
| `tamper-checksum` | on/off | 篡改后重算校验和 |
| `bandwidth-limit` | 0~99999 KB/s | 带宽上限，从首个统计窗口即生效；0 表示全部丢弃 |

布尔值兼容 `on/off`、`1/0`、`true/false`、`yes/no`（大小写不敏感）。重复键取最后一条，
`#` 开头为注释，支持带或不带 UTF-8 BOM。每行连同换行最多 511 个 UTF-8 字节，文件最多 64 KiB。

未知键、缺少 `=`、非法布尔值、越界数值和错误过滤表达式都会使**整份配置不生效**，错误写入
`last_error`；旧配置和当前过滤状态保持不变。新过滤启动失败时不提交新模块参数，并尝试恢复之前的过滤及原截止时间；若已到期或恢复失败则保持停滤。切换过滤句柄会短暂停滤。
外部 control.txt 的模块编辑暂不回填 GUI，模块状态以 status.txt 为准；模块启停由包处理主循环按边沿自动装载/卸载。GUI 选择或应用预设时会刷新对应参数预览，预览本身不启动过滤。

每次成功应用新配置都会取消旧倒计时；新配置含 `duration-ms` 时重新计时。普通 `set` 合并写会移除未显式指定的 duration-ms，避免意外延长旧场景。`stop` 和 `exit` 会清除时长。

## 弱网预设

exe 同目录 `presets/*.control` 复用模块键值格式，但禁止包含 filter/filtering/exit/duration-ms/preset-name。
应用预设时先恢复全模块默认关闭和双向方向，再覆盖预设文件参数，避免上个场景残留。
GUI 已汉化，提供场景下拉框、应用并启动、定时应用和独立的停止并恢复；高级参数始终在高级参数区显示。
`blackout` 为 100% 丢包，必须指定大于 0 的时长。GUI 输入框提供单位、范围、动态换算和即时错误提示；鼠标悬停模块名称可查看实际包处理行为。
过滤目标使用多行编辑区，提供回环 UDP 示例、即时语法检查和 loopback/inbound 误用提示；启动前会把多行内容整理为单行。
规则地址支持 IP、域名和列表。「查看 / 刷新解析」在后台显示选中规则去重后的 IPv4/IPv6、完成时间和耗时，不覆盖域名，不改变生效过滤。刷新后需要重新验证草稿；「验证并预览」会重新向系统解析（可能命中系统 DNS 缓存），再把地址写入草稿表达式。localhost 自动补 `outbound and loopback`。
解析不自动启动。域名不支持协议、路径、参数或端口；最多处理 32 个不同地址，生成结果限制在 480 字节以内，超出时明确报错而不生成不完整过滤。CDN 或 DNS 轮询导致地址变化时需要重新解析。
非法输入和控制文件错误会在过滤区正下方红色显示，修正并应用成功后恢复普通提示；错误配置不会改变当前运行状态。
选项构建支持 UDP/TCP 多选、IP/域名、源/目的地址与端口角色、方向及最多 8 条规则。规则内使用 AND，规则间可选任一规则（OR）或全部满足（AND）；协议和地址族分别展开分支。最多 32 个地址、16 个端口项或范围，表达式限制在 480 字节。
AND 要求同一数据包同时满足全部规则，协议互斥时给出可能零匹配警告，不会自动改写条件。
生成时用括号保护地址列表和端口列表的 OR 语义。回环检查只限制对应地址分支；重叠或相邻端口范围会排序合并。解析在后台执行，只有完整表达式通过 WinDivert 校验才显示预览，不覆盖手写表达式；请求期间编辑输入会使旧结果失效。
地址和端口都为空的规则必须删除或补全；只留空其中一项表示不限制该维度。选项生成 WinDivert 草稿表达式；须明确应用才会生效；新增、复制、删除、清空或验证预览均不自动启动过滤。
协议、地址、端口和角色修改会同步到当前选中的规则。
程序使用 Windows GUI 子系统，启动时不显示额外控制台窗口；内嵌 `requireAdministrator` manifest，由 Windows 在创建进程时直接请求提权，避免普通权限窗口先闪现再重启。

### 规则草稿与生效状态

点击规则行编辑该条，使用「新增空白」「复制选中」「删除选中」操作。验证预览只检查草稿；修改任何规则、方向或组合方式后，必须重新预览。展开「查看草稿与生效表达式」可核对两者。要改变捕获范围，需要明确点击「应用并启动」或「应用到当前过滤」。运行中切换只改过滤目标，保留模块参数和原定时截止时间；失败尝试恢复旧过滤。手写表达式是独立入口。

「添加到草稿」会追加模板规则，保留原有规则和全局组合、方向。回环模板默认 UDP 5056，可改端口，但不适用于仅入站；服务器模板默认 UDP，请填写 IP 或域名；端口模板默认 TCP + UDP，请填写端口。源/目标描述包头字段，入站/出站描述流量相对本机的方向，两者互不替代。

运行中状态栏显示本次过滤从 WinDivert 收到的匹配包数，与现有的场景计数分开。新启动或重新打开过滤会重新计数。连续 3 秒未捕获时给出排查提示，不代表故障，也不代表弱网模块已处理包。

### 复用具名过滤目标

验证并预览后，在「已保存目标」一栏点击「保存…」，输入名称，可保存最多 16 个目标。同名覆盖和删除都需要确认。目标预设保存原始规则、网络方向和规则组合，不保存解析出的临时 IP、弱网参数或时长；它也不会替换手写表达式。加载仅填入草稿，有未保存修改时先确认，然后重新验证（域名会重新解析），明确应用才更新生效过滤。

预设位于程序同目录的 `filter-targets.dat`。关掉 clumsy 后可复制这个文件做备份或迁移。它可能含内网地址或域名，不应提交到仓库。格式有版本和长度校验；文件损坏或版本不支持时会保留原文件，并禁用写入。保存使用临时文件，写入失败不会丢掉之前的预设。

## status.txt 回读

| 字段 | 含义 |
|---|---|
| `pid` | 写入状态的 clumsy 进程 PID，用于排除历史状态文件 |
| `running` / `filter` | 当前是否开滤及实际生效的过滤串；停滤时 filter 为空 |
| `preset` / `remaining-ms` | 当前场景名称与剩余毫秒数，非定时场景为 0 |
| `revision` / `applied_revision` | 最新配置版本与已处理版本，两者相等表示本次已有处理结果 |
| `apply_state` | `ok` 或 `error`；`error` 时查看 `last_error` |
| 各模块键值 | 开关、方向和参数的实际快照 |
| `recv_total` | 过滤表达式累计匹配并捕获的包数；不增长表示零匹配 |
| `send_total` / `send_fail_total` | 成功重注入与重注入失败的累计包数 |
| `drop_total` / `dup_total` / `tamper_total` / `reset_total` / `bandwidth_drop_total` | 各破坏性模块累计生效包数 |
| `scene_recv_total` / `scene_drop_total` / `scene_send_fail_total` | 当前场景开始后的计数增量 |

## 推荐控制方式

项目驱动脚本提供原子写入、参数预检、应用回执和 PID 校验：

```powershell
$ctrl = 'F:\Workspace\EF3\EF3_FlyController_Network\Tools\clumsy_ctrl.ps1'
$filter = 'outbound and loopback and udp and (udp.DstPort == 5055 or udp.SrcPort == 5055)'

powershell -NoProfile -File $ctrl start -Filter $filter
powershell -NoProfile -File $ctrl set lag=on lag-time=300 drop=on drop-chance=2
powershell -NoProfile -File $ctrl preset balanced -Duration 10
powershell -NoProfile -File $ctrl status
powershell -NoProfile -File $ctrl stop
powershell -NoProfile -File $ctrl exit
```

`start` 失败会撤销开滤请求并检查停滤状态；`set` 等待应用回执；`stop` 和 `exit` 未确认时会报错。
手工或其他程序写入时，应使用同目录临时文件加原子替换，避免控制端读到正在写入的中间内容。

回环（loopback）过滤只能 outbound（双向均呈现为 outbound，按 SrcPort/DstPort 区分方向），
因此回环 RTT 增量 ≈ 2×lag。**WinDivert 2.x 起过滤串必须显式测试 `loopback` 字段才会捕获环回包**。
缺失时可能 `running=yes` 但 `recv_total=0`。

## 构建与运行

- 构建：`bash scripts/build-mingw.sh`（MinGW-w64 工具链，默认 `E:\Download\mingw64`，可用 `GCC`/`WINDRES` 覆盖；`SIGN=A/B/C`、`CONF=Release|Debug`）。
- 源文件统一使用 UTF-8；构建参数 `-fexec-charset=GBK` 适配旧版 IUP 的系统 ANSI 界面，`-mwindows` 隐藏额外控制台。
- 构建从链接 specs 精确移除 `default-manifest.o`，只保留应用内嵌的提权清单，避免 multiple non-default manifests。
- 运行必须提权（WinDivert 驱动）；命令行参数化模式（如 `--filter ...`）要求进程已提权否则静默退出。
- 产物目录需可写（control.txt/status.txt 就近读写）；如果路径超过本程序的 Windows 路径缓冲区，启动或加载预设会明确失败。
