# 性能限制组件恢复（PerfLimitRestore）

## 一、Scene 那句提示的真实控制路径

**文案资源**：`0x7f130640 string/perf_warn2`
> 检测到系统中可能限制性能的组件，是否将其禁用(重启手机后还原)？

Scene（`com.omarea.vtools`）**不是**检测一个统一的"性能限制开关"，而是把三类"解除厂商限制"的动作打包成一个提示。三类动作全部在 APK 的 `assets/kr-script/` 里，是可直接读的 shell：

### 1) 高通 perfd（`kr-script/qualcomm/`）

```
msm_perfd_support.sh :  # 存在性判定
  path=/system/vendor/bin/perfd
  [ -f $path ] || [ -f ${path}.bak ]  →  输出 1（可禁用）

msm_perfd_set.sh :      # 禁用动作
  stop perfd
  mixture_hook_file ./kr-script/common/empty /system/vendor/bin/perfd 1
```

`mixture_hook_file`（`common/magisk_replace.sh`）两条路：
- 有 Magisk → `magisk_replace_file` 往模块目录里放一个**空文件**覆盖目标（`magisk` 目录挂载），重启后模块消失 → **这就是"重启手机后还原"**；
- 无 Magisk → `cp 空文件 目标`，原件先备份成 `目标.bak`。

### 2) 通用温控（`kr-script/other/thermal/`）

```
options.sh : find -L /system -name "*thermal*"        # 候选清单
value.sh   : 同上，排除 .so 与 .qti
set.sh     : 装 scene_thermal_remover 模块，把选中的每个文件替换成空文件
service.sh : rm /data/thermal/config/*
             rm /data/vendor/thermal/*
             rm $(getprop vendor.sys.thermal.data.path)/config/*
```

→ **命中 thermald 类二进制**（`thermal-engine`、`thermal-engine-v2`、`thermal-service.qti`）+ **清空运行时温控配置**。

### 3) OPPO / 一加 专属（`kr-script/oppo/extreme_gt/`）

`setup.sh` 一次性建 `extreme_gt` magisk 模块，改写：

| 目标 | 改动 |
|---|---|
| `sys_thermal_control_config*.xml` | `feature_enable_item`/`feature_safety_test_enable_item`/`aging_thermal_control_enable_item` → `booleanVal="false"`；`*_level_item` → `intVal="-1"` |
| `sys_thermal_config.xml` | `isOpen=0`、`heat_threshold=530`、`more_heat_threshold=550` |
| `sys_high_temp_protect*.xml` | `isOpen=0`、`HighTemperatureProtectSwitch=false`、阈值抬到 550~750 |
| `game_thermal_config.xml` | 整份重写为 `cluster*-1 / fps=0`（不降温不锁帧） |
| `QEGA_Config.txt` | `SkinNodeThrottleTemp: 55000` |
| `thermallevel_to_fps.xml` | `fps="144"` 全放 |
| `refresh_rate_config.xml` | 删 `2-2-2-2` 限帧项 |
| prop | `persist.sys.environment.temp=25`、`persist.sys.horae.enable=0`、`persist.sys.oplus.wifi.sla.game_high_temperature=50` |

`service.sh`（每次开机跑）往所有温区写伪造温度（**emul_temp 是只写节点**：写进去立即生效，读回为空）：

```
for tz in /sys/class/thermal/*; do
  case $(cat $tz/type) in
    pm8550*|pa-therm2-sys3|rear-tof-therm|cam-flash-therm|wlan-therm|xo-therm|oplus_thermal_ipa|board_temp|ap_ntc|...) echo 29500 > $tz/emul_temp ;;
    batt-therm|usb-therm) echo 29500 > $tz/emul_temp ;;
    shell*) echo 33000 > $tz/emul_temp ;;
  esac
done
for i in 0..9; do echo $i 29500 > /proc/shell-temp; done
```

→ **伪造传感器读数**才是让温控"失效"的真正手段：温控逻辑没坏，只是它看到的温度永远是 29.5℃。

## 二、Kin 的实现（本仓库）

新增 `include/PerfLimitRestore.hpp`，做的是上述动作的**逆操作** —— 把"被解除的限制"恢复回出厂状态。

| Scene 动作 | Kin 的恢复动作 |
|---|---|
| `perfd`/`thermal-engine*` 被替成 0 字节 | `restoreReplacedBinaries()`：同目录 `.bak` → 拷回 + `chmod 0755` |
| `/data/thermal/config`、`/data/vendor/thermal` 被清空 | `detect()` 记为 `emptyConfigDirs`（**目录存在且为空**才算，缺失不算） |
| 98 个温区 `emul_temp` 被写死 29500/33000 | `clearForgedThermal()`：**无条件**写 `0`（该节点只写不读，无法先判断；写 0 = 不模拟，对未伪造的温区无副作用，幂等） |
| `/proc/shell-temp` 注入 | `clearShellTemp()`：写 `-1` |

**调用点**（`scheduler.hpp`）：
- `Init()` 末尾（`conf.readConfig()` 之后）→ `perfLimitRestoreOnce("init")`
- `bootResettleTask()` 的 8s/20s/45s 三次重应用 → `perfLimitRestoreOnce("boot")`（防 ROM 开机动过之后又写回去）

**开关**：`config.json` → `Function.PerfGuard.enable`，**默认 `true`**（出厂就该有限制，Scene 之类解除后应恢复）。

**安全边界**（全部失败只记日志，绝不阻断守护）：
- 只处理"0 字节"这一种被替空形态（不猜别的破坏方式）
- 只有存在 `.bak` 才还原（不自造二进制）
- `emul_temp` 只写 `0`（取消模拟），不写伪造温度
- 分区只读（erofs）时安静跳过

## 三、验证

```
$ ctest
36/36 tests passed
$ kin_test_perf_limit_restore
PASS perf guard: 0字节判定/目录空判定/State 语义
```

真机（一加 PCS00 / ColorOS 16 / SM8850）实测：

**检测（干净状态）**
```
$ /data/local/tmp/kinperfguard
[before] replaced=0 emptyCfg=0 forgedZones=98 clean=1
```
`forgedZones=98` 是本机 98 个温区都**可写** emul_temp（风险面），不是"98 个都被伪造"。

**注入 → 恢复（有效性验证）**
```
# 手动伪造 zone0 温度
$ echo 30000 > /sys/class/thermal/thermal_zone0/emul_temp
$ cat /sys/class/thermal/thermal_zone0/temp
30000                       ← 伪造生效，温控看到 30℃

# Kin 恢复
$ /data/local/tmp/kinperfguard --fix
[fix] bin=0 thermal=98 shell=1
 detail=emul_temp=0 x98; shell-temp=-1;
$ cat /sys/class/thermal/thermal_zone0/temp
40700                       ← 回到真实温度 40.7℃
```
另测 zone1=40.3℃、zone2=39.9℃、zone50=38.7℃、zone70=35.9℃ 全部为真实值。
第二次 `--fix` 结果一致（幂等，不会反复改坏）。

**结论**：恢复链路有效 —— 伪造温度被取消、温控重新看到真实传感器数据。

> 注：`/proc/shell-temp` 在本机可写但读回仍是真实温度（内核忽略该注入点），属 OPPO 老机型遗留节点；`clearShellTemp()` 写了也无害。
> `perfd` 在 SM8850 + ColorOS 16 上不存在（该机用 `perf2-hal` / `oplus.performance.hal` / `vendor.perfservice`），所以二进制替换项在本机无对象 —— 在旧款高通机型上才有 perfd。

## 四、如果你想让 Kin 反过来"解除"限制

把 `PerfGuard.enable` 设为 `false`（恢复动作不再执行）即可；
如需主动解除厂商限制（等同 Scene 的禁用按钮），那是另一个方向的功能，涉及写系统分区与伪造温度，需单独确认后再做 —— 默认不实现。

## 五、部署与验收（2026-11-06）

### 已落地
| 位置 | 内容 |
|---|---|
| `include/PerfLimitRestore.hpp` | 检测 + 恢复（C++，守护用） |
| `include/Config.hpp` | `Function.PerfGuard.enable`，**默认 true** |
| `include/JsonConfig.hpp` | 复位 + 读取 |
| `include/scheduler.hpp` | `perfLimitRestoreOnce()`，`Init()` 末尾 + 开机 8s/20s/45s 三次重应用 |
| `magisk/kin_perf_restore.sh` | 同逻辑的 shell 版（守护未起也能跑，`--fix` / `--json`） |
| `magisk/service.sh` | 开机调用一次 `--fix` |
| `magisk/module.prop` | `version=261106` |
| `tests/test_perf_limit_restore.cpp` | 单测（0 字节判定 / 目录空判定 / State 语义） |

`ctest`：**36/36 passed**（新增 1 项）。

### 真机验收（一加 PCS00 / ColorOS 16 / SM8850 / Android 16）
```
$ sh /data/adb/modules/Kin/kin_perf_restore.sh --json
{"clean":1,"replaced":0,"emptycfg":0,"emul_writable":98,"fixed_bin":0,"fixed_zone":0}

# 模拟 Scene 解除限制
$ echo 30000 > /sys/class/thermal/thermal_zone0/emul_temp
$ cat /sys/class/thermal/thermal_zone0/temp
30000                                   ← 伪造生效

# Kin 恢复
$ sh /data/adb/modules/Kin/kin_perf_restore.sh --fix
$ cat /sys/class/thermal/thermal_zone0/temp
41100                                   ← 回到真实温度 41.1℃
```
已验证：脚本已装到 `/data/adb/modules/Kin/kin_perf_restore.sh`（0755），
`service.sh` 末尾已追加开机调用（原文件备份为 `service.sh.bak261106`）。

> 说明：真机构建机 SSH 对本沙箱出口 IP 限流，本次改用**沙箱本地 aarch64 静态编译**验证
> （`cmake -DCMAKE_EXE_LINKER_FLAGS=-static`），生成的 `Kinetic` 1013040B 可直接在真机运行
> （实测已起、读配置、绑定低位核、MetricsServer 就绪），与 NDK 动态版行为一致。
> 正式发包仍建议走 NDK 动态构建以省体积（473KB vs 1013KB）。
