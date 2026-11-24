# 运行时控制通道（本 fork 新增）

clumsy 在 GUI 与命令行启动参数之外提供**文件控制通道**。主线程每 250ms 检查 exe 同目录的
`control.txt`，文件更新时先完整解析和校验，再应用整份配置；启停、换过滤与 IUP 操作不跨线程。
`status.txt` 通过临时文件原子替换回写应用结果、运行状态与累计计数，变化后尽快刷新，空闲时每秒刷新。

## control.txt 键值

全局：

| 键 | 取值 | 说明 |
|---|---|---|
| `filter` | WinDivert 过滤表达式 | 过滤串变化且正在开滤时，执行“干净停止→新过滤启动” |
| `filtering` | on/off | 开关过滤（幂等）；启动时写在文件里即开滤 |
| `exit` | on/off | `on` 请求退出进程，先干净停滤并放行缓冲包 |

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
`last_error`；旧配置和当前过滤状态保持不变。修正文件后会生成新版本并重新应用。
GUI 显示不回填，控制文件为权威；模块启停由包处理主循环按边沿自动装载/卸载。

## status.txt 回读

| 字段 | 含义 |
|---|---|
| `pid` | 写入状态的 clumsy 进程 PID，用于排除历史状态文件 |
| `running` / `filter` | 当前是否开滤及实际生效的过滤串；停滤时 filter 为空 |
| `revision` / `applied_revision` | 最新配置版本与已处理版本，两者相等表示本次已有处理结果 |
| `apply_state` | `ok` 或 `error`；`error` 时查看 `last_error` |
| 各模块键值 | 开关、方向和参数的实际快照 |
| `recv_total` | 过滤表达式累计匹配并捕获的包数；不增长表示零匹配 |
| `send_total` / `send_fail_total` | 成功重注入与重注入失败的累计包数 |
| `drop_total` / `dup_total` / `tamper_total` / `reset_total` / `bandwidth_drop_total` | 各破坏性模块累计生效包数 |

## 推荐控制方式

项目驱动脚本提供原子写入、参数预检、应用回执和 PID 校验：

```powershell
$ctrl = 'F:\Workspace\EF3\EF3_FlyController_Network\Tools\clumsy_ctrl.ps1'
$filter = 'outbound and loopback and udp and (udp.DstPort == 5055 or udp.SrcPort == 5055)'

powershell -NoProfile -File $ctrl start -Filter $filter
powershell -NoProfile -File $ctrl set lag=on lag-time=300 drop=on drop-chance=2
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
- 运行必须提权（WinDivert 驱动）；命令行参数化模式（如 `--filter ...`）要求进程已提权否则静默退出。
- 产物目录需可写（control.txt/status.txt 就近读写）。
