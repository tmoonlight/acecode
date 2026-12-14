# 会话轨迹文件(trajectory.jsonl)

每个会话在 `<数据目录>/projects/<项目>/<会话 id>/trajectory.jsonl` 里有一份诊断记录:每次模型请求发了什么、模型回了什么、每个工具跑了多久。轨迹页面(会话标题菜单 > 轨迹)和反馈包读它;模型看不到它,对话记录本身在 `<会话 id>.jsonl` 里,与它无关。**删掉这个文件不影响会话**,只是轨迹页面退回到从对话记录推出来的简略版。

## 出过的事

用户反馈磁盘被占满:整个数据目录 147 GB,其中一个会话的 `trajectory.jsonl` 就有 6.4 GB。

原因是 `model_request` 记录。每次请求都带着整份对话历史和工具表,旧实现原样逐次落盘,会话每走一步就把全部历史重写一遍,文件体积按步数的平方涨。本机实测(2026-12-14):1.1 万个轨迹文件共 2.4 GB,是全部对话记录(0.7 GB)的三倍多;最大的三个文件里 `model_request` 占 97%~99%,每条约 1 MB,353 次请求就是 325 MB。

## 现在怎么写

同一份内容只写一次,实现在 [session_trajectory_requests.hpp](../src/domain/session/session_trajectory_requests.hpp)。一条 `model_request` 的 payload:

```json
{
  "step_index": 12,
  "request_encoding": 2,
  "messages_total": 58,
  "messages_base": 55,
  "messages_base_seq": 431,
  "messages": [
    "9f86d081884c7d659a2f",
    { "role": "assistant", "content": "...", "_h": "2c26b46b68ffc68ff99b" },
    { "role": "tool", "content": "...", "_h": "fcde2b2edba56bf408a1" }
  ],
  "tools_hash": "7d865e959b2466918c98"
}
```

- `messages_base`:这次请求开头有多少条消息与文件里上一条 `model_request` 完全相同,这些不再写。`messages_base_seq` 是那条记录的 `sequence`,读的时候用来核对。
- `messages`:其余的消息。第一次出现的写全文,并带 `_h`(内容哈希);本文件里写过全文的只写哈希字符串。上一轮注入的上下文挪了位置、中间一条旧的工具输出被裁剪,这类「开头对不上但内容都写过」的情况靠它兜住。
- `tools_hash` / `tools`:工具表同理,第一次出现时带 `tools` 全文,之后只留哈希。
- 没有 `request_encoding` 字段的是旧格式(`messages` / `tools` 是全量),照常能读,两种可以在同一个文件里混着。

写入端([session_manager_trajectory.cpp](../src/domain/session/session_manager_trajectory.cpp) 的 `record_model_request`)只引用**本进程写过并确认落盘**的内容。进程重启、换会话、某条记录没写成功之后,下一条请求自动退回全量(`messages_base` 为 0、消息全是全文),所以恢复一次会话多写一份当前上下文,不会越写越多。

兜底:文件超过 256 MB(`kTrajectoryRequestBodyLimitBytes`)之后,`model_request` 只写条数和 `request_bodies_omitted`,不再写内容。增量写法下正常会话到不了这里,它只保证体积一定有上限。

## 怎么读

读的一方看到的仍是旧格式,还原只在两个地方做:

- **轨迹页面**(`GET /api/sessions/:id/trajectory`,[session_trajectory_reader.hpp](../src/domain/session/session_trajectory_reader.hpp) 的 `load_trajectory_window`):一遍流式扫描,只留下要返回的那一页。`model_request` 的 `messages` 只还原 system / developer 消息(页面只用这些和工具表),其余只体现在 `messages_total`。
- **反馈包**(`load_hydrated_trajectory_tail`):取文件尾部、还原后不超过 4 MB 的那些行;`model_request` 行带完整的消息和工具表,其余各行(包括解析不了的坏行)原样带上。

还原不出来的内容(依赖的上一条请求不见了、引用的哈希找不到)用占位消息顶住位置,并在 payload 上标 `request_incomplete`,不会悄悄拼出一份没发过的请求。

三条跟体积有关的规则:

1. **读文件一律逐行**(`TrajectoryLineReader`),不许整份读进内存。旧格式文件有几个 GB。
2. **取最后一条记录的序号只读文件尾部**(`SessionTrajectoryStorage::last_sequence`)。恢复会话后写第一条记录前要用它;旧实现为此把整份文件读一遍。
3. **超过 512 MB 的文件不扫**(`kSessionTrajectoryMaxScanBytes`)。只可能是还没被压缩的旧文件:轨迹页面这时只显示简略版,反馈包退回直接截文件尾部(旧格式每行自带全量,截尾就是对的)。

读文件用的句柄不会被子进程继承,也不妨碍别人替换这个文件。Windows 上普通文件流两样都做不到:子进程会一直占着文件,之后的替换就失败。

## 存量文件的压缩

旧版本留下的大文件要自己收回来。[session_trajectory_compaction.hpp](../src/domain/session/session_trajectory_compaction.hpp) 把旧格式的 `model_request` 重写成上面的增量形式,内容一条不丢,其余记录原样照抄。

本机五个真实文件(副本)的结果,2026-12-15,压缩前后逐条比较内容全部相同:

| 文件 | 记录数 | 压缩前 | 压缩后 | 耗时 |
|---|---:|---:|---:|---:|
| 10 月的长会话 | 2884 | 341.5 MB | 4.2 MB | 4.0 秒 |
| 11 月的长会话 | 2376 | 329.6 MB | 5.1 MB | 3.6 秒 |
| 带图片的会话 | 997 | 76.0 MB | 3.2 MB | 0.9 秒 |
| 8 月的会话 | 1047 | 57.7 MB | 3.0 MB | 0.7 秒 |
| 12 月的会话 | 375 | 19.9 MB | 1.7 MB | 0.2 秒 |

处理速度约每秒 85 MB,6.4 GB 的文件一分多钟。

后台线程([trajectory_maintenance.hpp](../src/host/session_host/trajectory_maintenance.hpp),daemon 和 TUI 都起)在启动 90 秒后扫一遍 `projects/*/*/trajectory.jsonl`,之后每 6 小时再扫一遍:

- 只看 1 MB 以上的文件,从大到小处理;压完省不下一成的不换。
- 同一个数据目录同一时刻只有一个进程在扫(`.session-writer-locks/trajectory-compaction.lock`,内核文件锁)。桌面版每个工作区一个 daemon,不加这把锁会各扫各的。
- 耗时的重写写到同目录的 `trajectory.jsonl.compact.tmp`,不占会话。只在最后替换的一瞬间独占会话(与清理旧会话同一把写入租约):有进程正开着这个会话就跳过;文件自开始读取以来变过也跳过。跳过的留到下一遍。
- 处理过且之后没再变的文件记在 `<数据目录>/cache/trajectory-compaction.json`(项目目录名/会话 id → 大小与修改时间),下次直接跳过。删掉这个文件只是让下一遍重新检查一次。
- 数据目录迁移进行中或刚完成时不动任何文件。
- daemon 退出时马上停,临时文件清掉,下次启动接着做。

所以正在使用的会话要等它不再被打开之后的那一遍才会被压缩;它新写的记录已经是增量形式,不会再涨。

## 要用户手动腾空间时

升级之前(或等不及后台压缩)可以直接删轨迹文件,对话不受影响:

- macOS / Linux:`find ~/.acecode/projects -name trajectory.jsonl -delete`
- Windows(PowerShell):`Get-ChildItem "$env:USERPROFILE\.acecode\projects" -Recurse -Filter trajectory.jsonl | Remove-Item`

**不要删整个 `.acecode` 目录**,配置、会话、记忆都在里面。

## 改这一块之前

- 新格式只能加字段。旧版本读到新文件时,`messages` 里的哈希字符串会被当成普通元素忽略,页面上系统提示可能显示不全,但不会出错。
- 往 `model_request` 里加新的大字段之前,先想清楚它是不是每次请求都重复;是的话照 `tools` 的做法只写一次。
- 轨迹页面要用到请求里别的内容时,在 `load_trajectory_window` 里按需还原,不要改回把整份请求塞进响应。
- 单测:`tests/session/session_trajectory_requests_test.cpp`(体积、还原、恢复会话)、`tests/session/session_trajectory_compaction_test.cpp`(存量压缩;设 `ACECODE_TRAJECTORY_SAMPLE_DIR` 指向一批真实文件的副本可以批量验证「压缩前后逐条相同」)。
