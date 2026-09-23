# 运行时控制通道（本 fork 新增）

clumsy 在 GUI 与命令行启动参数之外，提供**文件控制通道**：进程运行期间轮询 exe 同目录的
`control.txt`（200ms，mtime 变化才重读，键值幂等），弱网参数改写即生效；
每秒把运行状态与累计生效计数回写同目录 `status.txt`（临时文件+替换，读方不会读到半截）。
测试脚本因此无需触碰 GUI——启动、调参、换过滤、停止、退出全程走文件。

## control.txt 键值

全局：

| 键 | 取值 | 说明 |
|---|---|---|
| `filter` | WinDivert 过滤表达式 | 目标过滤；与当前不同则触发"干净停止→新过滤启动" |
| `filtering` | on/off | 开关过滤（幂等）；启动时写在文件里即开滤 |
| `exit` | on | 退出进程（先干净停滤放行缓冲包，再关闭） |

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
| `bandwidth-limit` | 0~99999 KB/s | 带宽上限 |

未识别的键静默忽略；`#` 开头为注释。GUI 显示不回填（控制文件为权威），
模块启停由包处理主循环按边沿自动装载/卸载，与 GUI 勾选等价。

## status.txt 回读

`running` / `filter` / 各模块开关与参数快照，以及累计生效计数
`drop_total`（丢包）、`dup_total`（额外复制）、`tamper_total`（篡改）、
`reset_total`（注入 RST）、`bandwidth_drop_total`（限带宽丢弃）——
用于对账"期望劣化 vs 实际生效"。

## 使用示例

```bash
# 时间线弱网：正常 → 300ms 延迟 10 秒 → 恢复 → 退场
cd <clumsy 目录>   # 提权环境启动 clumsy.exe
printf 'filter=outbound and loopback and udp and (udp.DstPort==5055 or udp.SrcPort==5055)\nfiltering=on\n' > control.txt
sleep 30
printf 'filter=...\nfiltering=on\nlag=on\nlag-time=300\n' > control.txt
sleep 10
printf 'filter=...\nfiltering=on\nlag=off\n' > control.txt
printf 'exit=on\n' > control.txt
```

回环（loopback）过滤只能 outbound（双向均呈现为 outbound，按 SrcPort/DstPort 区分方向），
因此回环 RTT 增量 ≈ 2×lag。**WinDivert 2.x 起过滤串必须显式测试 `loopback` 字段才会捕获环回包**
（1.x 无此要求）；缺失时表现为 running=yes 但零匹配（ping 不动、drop_total=0）。

## 构建与运行

- 构建：`bash scripts/build-mingw.sh`（MinGW-w64 工具链，默认 `E:\Download\mingw64`，可用 `GCC`/`WINDRES` 覆盖；`SIGN=A/B/C`、`CONF=Release|Debug`）。
- 运行必须提权（WinDivert 驱动）；命令行参数化模式（如 `--filter ...`）要求进程已提权否则静默退出。
- 产物目录需可写（control.txt/status.txt 就近读写）。
