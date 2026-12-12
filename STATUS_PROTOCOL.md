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
| `smart_tuning_protocol` | integer | `2`：配套模块支持三项智能参数；App 同时验证 `module.prop` 的 `smartTuningProtocol=2` 与活跃状态。 |
| `battery_bias` | integer | 非负手动省电偏移；64 位十进制、无 300 业务上限。极大值不回绕，实际频点仍受硬件和原有安全策略约束。 |
| `learn_rate` | integer | 会话学习速度 `0..1000`，`0` 暂停新增会话学习，不清除已有证据；独立作息学习不受影响。 |
| `learn_progress` | integer | `-1` 自动，`0..1000` 手动。只改已有学习信号参与决策的权重，不改置信度。 |
| `learning_weight` | integer | 当前实际使用的权重 `0..1000`。 |
| `conf_model` | integer | 原学习模型置信度 `0..1000`，独立于手动权重。原 `conf` 字段口径不变。 |
| `policy<N>_cluster` | integer | 该 policy 对应的内部簇序号。 |
| `policy<N>_request_khz` | kHz | 本拍向 `scaling_max_freq` 提交的对齐值（-1=本拍未尝试写）。 |
| `policy<N>_expected_khz` | kHz | 本拍上限对齐到 `scaling_available_frequencies` 后的目标；表缺失时使用原目标。 |
| `policy<N>_readback_khz` | kHz | 本拍实际读出的 `scaling_max_freq`；写入后重读（-1=读失败/簇未确认在线）。 |
| `policy<N>_pending` | 0/1 | 在线时回读高于目标或无法确认；低于目标的上限不算待确认。 |
| `policy<N>_retry` | integer | 连续待确认拍数，非实际 write 次数。 |
| `policy<N>_write_ok` | 0/1 | 回读值等于期望 OPP；不代表本拍执行了写入。 |
| `policy<N>_offline` | 0/1 | `affected_cpus` 未确认有在线 CPU；该拍不写，`pending` 恒为 0。 |
| `policy<N>_external` | 0/1 | 回读低于期望 OPP，可能是系统/温控/其他限制，也可能是前一拍残留；不能识别写入者。 |
| `policy<N>_floor_conflict` | 0/1 | 读取的最低频高于本拍目标，FSM 不写最低频也不强压该上限。 |
| `cluster_ledger_seq` | integer | 账本更新序号；用于判断两个快照之间账本是否变化。 |

`takeover_failed_mask` 只描述**上一批写入结果**，不是恢复位图；恢复是否完成仍以 `restore_*` 账本与后续读取为准。

## capabilities keys

Capability keys use `<name>_exists=0|1`, with optional `<name>_reason` and resource-specific values such as `_max_khz` and `_min_khz`. The daemon probes nodes read-only. `node_missing`, `permission_denied`, and `read_failed` are informational reasons only.

## Ownership boundary

Kin-Daemon owns policy decisions and the existing resource writers. The App reads these snapshots and submits configuration through its existing transaction path; it does not write hardware nodes directly. A status snapshot describes a decision target, not proof that another kernel/vendor component accepted it.
