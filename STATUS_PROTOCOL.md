# Kin Runtime Status Protocol

`AI/auto_status.txt` and `AI/capabilities.txt` are daemon-owned, read-only snapshots for the App.

## File rules

- Files use UTF-8 key/value lines: `key=value`.
- The daemon writes through a same-directory temporary file, completes the write, calls `fsync`, then renames it over the target.
- Readers must tolerate missing files, unknown keys, empty values, and older schema versions.
- A missing capability is reported as unavailable; it must not prevent unrelated scheduling.
- `auto_status.txt` is sampled at approximately 1 Hz and must not be interpreted as a hardware write acknowledgement.

## auto_status keys

Existing keys retain their historical meaning. The App parser accepts the following optional metadata keys; daemon producers should add them only when the corresponding decision value is available:

| Key | Unit | Meaning |
| --- | --- | --- |
| `schema_version` | integer | Status schema version; absent means version 1 |
| `seq` | integer | Monotonic snapshot sequence when present |
| `timestamp` | Unix seconds | Snapshot creation time when present |
| `resolved` | string | Resolved mode (`fsm` or a profile) |
| `fsm` | string | Current FSM state: `DEEP_IDLE` / `LIGHT_IDLE` / `MODERATE` / `HEAVY` / `SUSTAINED` / `GAMING`, or `SMART` when `fsm_enable=false` (smart single-band: learned alpha picks powersave/balance/performance, no state machine) |
| `resolved_policy` | token | Final ordinary CPU cap source, or `rom_managed` in the Fengchi branch |
| `policy_reason` | token | Binding cap reason (e.g. `frame_target`, `category`, `joint_dvfs`), candidate reason, or `fengchi_takeover` |
| `policy_scope` | token | `cpu`; these diagnostics do not describe the independent GPU policy |
| `fas_state` | token | `engaged`, `inactive` (including warm-up/unavailable), or `blocked` by Fengchi takeover |
| `write_verification` | token | `daemon_write_result`: describes the daemon writer result; it is not a hardware acceptance/readback assertion |
| `last_write_nodes` | string | Per-node tally of the last FSM CPU write batch (`total=,written=,unchanged=,failed=`, plus `unknown=`/`dropped=` when non-zero). Absent when the batch recorded no node path, or when Fengchi takeover skipped the batch. Counts daemon writer results, not kernel acceptance. |
| `last_write_failed` | string | Comma-separated node paths that failed in that batch, at most 4, sanitized to path-safe characters. Absent when nothing failed. |
| `battery_state` | token | `disabled`, `charging`, `normal`, `low`, `critical`, `unknown`, or `low_held_unknown`; describes the actual low-battery hysteresis used for alpha |
| `foreground_package` / `foreground_category` | string / integer | Foreground app accepted for policy and its category; empty package / `-1` on an accepted blacklist hit or unknown foreground |
| `foreground_source` | token | `accessibility`, `top_app_cpuset`, `accessibility_blacklist`, `top_app_cpuset_blacklist`, `screen_off`, or `unknown`; blacklist sources are explicit hits, not missing samples |
| `bucket` | integer | Smart bucket 0..11 |
| `daypart` | integer | Smart day-part index |
| `alpha` / `alpha_raw` | x1000 | Smart power-saving tendency and raw bucket value |
| `conf` | x1000 | Smart confidence |
| `cpu_max_little` / `cpu_max_big` | MHz | Current target CPU caps (the daemon converts kHz to MHz before writing: `caps / 1000`; consumers must not divide again) |
| `temp` | Celsius | Decision temperature |
| `headroom` | percent | Vendor thermal headroom; valid only when `headroom_valid=1` |
| `gpu` / `load1` / `cpu_busy` / `cur_ma` | mixed | Runtime telemetry |

The additional policy keys are schema-2 diagnostics; legacy `resolved=fsm` and `reason=smart_policy` remain unchanged. For registered caps that tie at a final cluster maximum, the summary reason prefers thermal, battery, power, app category, camera, then FAS. A reason can describe a binding cap on either cluster; it is not a full per-cluster explanation or an acknowledgement from the hardware. `last_write_scope` identifies the daemon writer path (for example `fsm_cpu_batch`) and `last_write_result` is `written`, `unchanged`, `failed`, or `unknown`. `last_write_nodes`/`last_write_failed` narrow that single result to the individual nodes the daemon attempted, so a batch that was entirely `unchanged` can be told apart from one that partially failed; they still do not prove the kernel kept the value, and nodes written outside `FileWriteIfChangedBlocking` (trigger writes, GPU atomic channel, uclamp boost) are not counted. Battery state is sourced from the alpha controller's hysteresis; the final resolver also applies an explicit battery cap after FSM overrides/boost.

The App must show `stale` when `timestamp` is older than its freshness threshold and must not label stale data as a successful live write.

### Schema-2 观测扩展（接管事务 / 模型元数据 / 逐簇账本）

以下键是**只读观测**，不参与调频决策，也不改变任何写入顺序；旧 App 可忽略。

| Key | Unit | Meaning |
| --- | --- | --- |
| `takeover_phase` | token | `inactive` / `checking` / `active` / `restoring`。描述自动接管当前处于哪个阶段，不是硬件状态。 |
| `takeover_seq` | integer | 接管事务序号；每次进入或退出 auto 递增，用于识别状态文件是否来自新一轮接管。 |
| `takeover_reject_count` | integer | 累计"写批次存在失败节点"的次数。它是守护侧写入结果计数，不代表内核拒绝原因。 |
| `takeover_last_result` | token | `checking` / `active` / `write_ok` / `write_failed` / `restoring` / `restore_pending` / `idle` / `none`。 |
| `takeover_failed_mask` | bitmask | 上一批失败节点按资源域归类：bit0 CPU 频率上限、bit1 governor/参数、bit2 GPU、bit3 核心在线、bit4 uclamp、bit5 `/proc/sys`。0=上一批无失败。 |
| `takeover_owner` | string | 当前接管来源（`fsm` / `none`）。 |
| `model_origin` | token | `new` / `continued` / `config_reset` / `integrity_reset` / `unknown`：本代学习模型是怎么开始的。 |
| `model_generation` | integer | 学习模型代际，配置指纹变化时递增。 |
| `model_config_hash` | hex | 学习相关配置的 64 位 FNV-1a 指纹（热阈值、学习率、会话权重、时段/夜间/低电、探索、FSM 覆盖、簇拓扑）。 |
| `model_persist` | token | `ok` / `failed`：最近一次学习状态落盘结果。 |
| `model_persist_errno` | integer | 落盘失败时的 errno；成功为 0。 |
| `model_samples` | integer | 本代累计会话样本数（饱和计数）。样本数不代表效果评分。 |
| `policy<N>_cluster` | integer | 该 policy 对应的内部簇序号。 |
| `policy<N>_request_khz` | kHz | 本拍请求写入 `scaling_max_freq` 的值（-1=本拍未写）。 |
| `policy<N>_expected_khz` | kHz | 请求值按本簇 `scaling_available_frequencies` 向下对齐后的期望频点（内核通常把非 OPP 请求落到较低档，这是正常行为）。 |
| `policy<N>_readback_khz` | kHz | 写后立即回读的 `scaling_max_freq`（-1=读失败/簇离线）。 |
| `policy<N>_pending` | 0/1 | 回读与**期望 OPP** 不一致。1 表示尚未确认，不代表失败。 |
| `policy<N>_retry` | integer | 连续未确认次数；回读一致即清零。 |
| `policy<N>_write_ok` | 0/1 | 回读值等于期望 OPP。 |
| `policy<N>_offline` | 0/1 | 该簇整簇离线（`affected_cpus` 为空），本轮没有可写对象；离线时 `pending` 恒为 0、`retry` 不累计。 |
| `policy<N>_external` | 0/1 | 回读低于期望 OPP，可能被系统/温控/其他模块收紧。 |
| `cluster_ledger_seq` | integer | 账本更新序号；用于判断两个快照之间账本是否变化。 |

`takeover_failed_mask` 只描述**上一批写入结果**，不是恢复位图；恢复是否完成仍以 `restore_*` 账本与后续读取为准。

## capabilities keys

Capability keys use `<name>_exists=0|1`, with optional `<name>_reason` and resource-specific values such as `_max_khz` and `_min_khz`. The daemon probes nodes read-only. `node_missing`, `permission_denied`, and `read_failed` are informational reasons only.

## Ownership boundary

Kin-Daemon owns policy decisions and the existing resource writers. The App reads these snapshots and submits configuration through its existing transaction path; it does not write hardware nodes directly. A status snapshot describes a decision target, not proof that another kernel/vendor component accepted it.
