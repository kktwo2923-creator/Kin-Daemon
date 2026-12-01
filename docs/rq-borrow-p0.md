# RQ 可借鉴项落地记录（P0 第一批）

日期：2026-12-01
来源：`RQ_v11.28_与Kin_复审及可借鉴项_2026-12-01.md` 的 P0/P1 清单
原则：**只加观测，不改调频决策**。本批所有新字段都不影响 cap 计算、写入顺序或学习公式。

## 1. 本批落地内容

### 1.1 模型元数据（P0-1 / P0-3）

新增 `include/ModelMeta.hpp`（纯头文件，无 Android 依赖）：

- `ModelOrigin`：`unknown / new / continued / config_reset / integrity_reset`
- `HashBuilder`：64 位 FNV-1a，字符串带 `0xFF` 分隔符，防止字段拼接碰撞
- `ModelMeta`：`onLoad / onConfigApplied / onPersistResult / addSamples / toLine / parseLine`

接入 `AutoModeCtl`：

- `learningConfigHash()`：只把影响学习解释的字段算进指纹（热阈值、学习率、会话权重、
  时段/夜间/低电、探索、FSM 覆盖、簇拓扑），日志级别/UI/路径不参与。
- `loadState()`：解析 `meta=` 行；旧版无 meta 但存在桶数据时按“同配置续接”处理，
  空文件/坏行按 `integrity_reset` 处理。
- `saveState()`：先写 `meta=` 再写 12 桶；`writeFile` 改为返回结果，失败写入
  `model_persist=failed` + errno。
- `noteConfigApplied()`：配置重载后比较指纹，变化时 `generation++`、落盘并写日志；
  **不清空 alpha**（换代语义先只做标记，清样本留给后续版本真机验证后再开）。

状态新增：

```text
model_origin=...
model_generation=N
model_config_hash=16位hex
model_persist=ok|failed
model_persist_errno=N
model_samples=N
```

### 1.2 接管事务视图（P0-2 的可观测部分）

`AutoModeCtl` 新增只读状态：

- `takeover_phase`：`inactive / checking / active / restoring`
- `takeover_seq`：进入/退出 auto 递增
- `takeover_reject_count`：写批次存在失败节点的累计次数
- `takeover_last_result`：`checking / active / write_ok / write_failed / restoring / restore_pending / idle / none`
- `takeover_failed_mask`：上一批失败节点按域归类
  （bit0 CPU 上限、bit1 governor/参数、bit2 GPU、bit3 核心在线、bit4 uclamp、bit5 `/proc/sys`）
- `takeover_owner`：`fsm` / `none`

接入点：

- `applyCurrentMode()` 进入 auto → `takeoverEnter("fsm")`，预置完成 → `takeoverMarkActive()`
- 退出 auto / `AutoMode.enable=false` 回退 → `takeoverExit()` → `onlineAll()` → `takeoverSettled()`
- `writeFsmCaps()` 批次结束 → `takeoverNoteBatch(failed, mask)`

说明：`takeover_failed_mask` 描述的是**上一批写入结果**，不是恢复位图；
恢复位图需要后续把各域账本统一后才输出，本批不伪造。

### 1.3 逐簇上限账本（P1-1 的只读版）

`writeFsmCaps()` 每簇写完 `scaling_max_freq` 后立即回读，记录：

```text
policy<N>_cluster=序号
policy<N>_request_khz=请求值
policy<N>_readback_khz=回读值
policy<N>_pending=0|1
policy<N>_retry=N
policy<N>_write_ok=0|1
policy<N>_external=0|1
cluster_ledger_seq=N
```

- `pending`：请求与回读不一致（含簇离线读失败）。
- `retry`：连续不一致次数，回读一致清零。
- `external`：写入成功但回读低于请求，可能是系统/温控/其他模块收紧。

只增加每簇一次 `scaling_max_freq` 读取（2s 一拍），不增加写入、不改 PolicyResolver。

### 1.4 启动习惯模块（P1-4 的独立模块，尚未接入）

新增 `include/LaunchHabit.hpp`：

- 24 条定长环、30 天保鲜、`kMinSamples=4`
- `medianMs / p90Ms / reservedMs`
- `reservedMs()` 上限 3000ms；样本 <8 且 p90 > 2×median 时回落 median

本批**未接入** `Config::LaunchBoost`，只提供可单测的纯模块；接入需要真机对照。

## 2. 测试与验证

新增测试并注册进 CTest：

- `tests/test_model_meta.cpp`：68 条断言（FNV 标准向量、分隔符防碰撞、四种载入分支、
  指纹换代、持久化结果、样本饱和、往返、畸形输入）
- `tests/test_launch_habit.cpp`：131 条断言 / 11 个用例（中位数、p90 边界、环覆盖、
  过期修剪、clamp、2 倍中位数保护、随机不变量）

结果：

```text
100% tests passed, 0 tests failed out of 40
```

构建：

```text
cmake -S . -B <build> -DCMAKE_BUILD_TYPE=Release -DNO_LICENSE=ON -DCMAKE_EXE_LINKER_FLAGS=-static
```

产物：`build-rqborrow/bin/Kinetic`（仓库内构建目录，已加入 .git/info/exclude），1,078,576 B，静态 AArch64。

## 3. 明确未做（下一批）

1. `restore_pending_mask` 真恢复位图：需要统一 caps/governor/GPU/cores/uclamp/sched 账本。
2. `AppEvidence`（按 App + 设置代际的负载/功耗证据）与建议页。
3. `EnergyModel`（情景功耗/频点能效，只读候选）。
4. `LaunchHabit` 接入 `LaunchBoost`（需真机验证预留收益）。
5. 样本去重 `sample_seq/fresh/reused`：本批只在会话提交时累加 `model_samples`，
   尚未对重复样本做跨来源去重。
6. 逐 TID 线程策略、AFC 帧闭环：按复审报告结论，暂不进入主循环。

## 4. 文件清单

```text
include/ModelMeta.hpp          新增
include/LaunchHabit.hpp        新增
tests/test_model_meta.cpp      新增
tests/test_launch_habit.cpp    新增
include/AutoMode.hpp           模型元数据 / 接管视图 / 逐簇账本 / writeFile 返回值
include/scheduler.hpp          接管接入 / 写后回读 / 失败域归类 / 配置换代调用
STATUS_PROTOCOL.md             schema-2 观测字段文档
CMakeLists.txt                 注册两个新测试
```
