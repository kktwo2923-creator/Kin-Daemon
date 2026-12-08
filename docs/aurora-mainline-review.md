# 2026-12-08：主线接收审查后的修复

## 固定来源与边界

- 远端主线基准：`22a487a33ee94d77906237f49b14d522aa192311`。
- 出货 261208 的守护源码基准：`2f7664bb068a382c692451eb0111ed740b6d99aa`（含 `8833ead` 的屏幕发现修复、前台游戏线程亲和）。本批保留这些改动。
- 第三方审查样本：[likatwt/Kin-Aurora@d17541cc](https://github.com/likatwt/Kin-Aurora/tree/d17541cc3e6e8d691eac8dd59e6062247d1b28a6)，实际发行 ZIP SHA-256 `40a190bc8a0d33cf5bb056e798b3f8249ea1d2af700afe6e974ed02b801736e4`。不是整包替换，未引入第三方 APK、签名、授权变更、界面素材、机型预设或七拍让位。
- 只是源码同步：未改变现网模块 261208、App 20208、OTA、签名、频率预设、设备状态或已有预编译附件。仓库附件是旧发行材料，不宣称由本批源码生成；正式发布必须重建、核对真实 APK versionCode 后写入 `appVersionCode`。

## CPU

上限不是权限锁。CPU 节点没有新增 `chmod`，没有 `444 MHz`，也没有一次旧回读后跳过七拍。静态档位请求在实际写入前完成 OPP 对齐；表读取不局限于 255 字节，读失败/坏表按有界间隔重试而不是永久缓存失败。普通巡检也会在表恢复后重算对齐值。

常规 FSM 每拍读取实时 `scaling_max_freq`，低于目标时默认保留；只有本模块曾实际写入且之后仍回读吻合时才允许随目标放宽。读失败、目标实例变化或回读不匹配撤销该证明。失败后若仍读到原自持值，保留重试资格；这不是内核原子所有权，同值外部写入无法辨认，最后一次读与写也无法原子化。

黑名单手动前台不套应用画像，但继续守全局上限；普通手动的 governor/min 漂移按节点处理，不再为这两项重套整个画像、反向抬高外部上限。FSM 只写上限，最低频冲突记入 `policyN_floor_conflict`，不靠修改最低频强压上限。游戏 ROM 放权、显式切档/初始化和退出恢复的既有策略不是全部重新设计；因此本批不声称所有路径完全消除多写入者竞争。`fsm_enable=false` 的智能整档策略保持原来的边沿行为。

## Mali / FPSGO / 温区

- Mali 使用同一选中 devfreq 目录的 min/max/available_frequencies，精确 Hz，不能把当前 max 当硬件最高频。周期与 min-only 路径不抬外部较低 max，升档只放宽仍可确认的自持 cap。失败重试、读回不同、缺失 OPP/目标低于最低 OPP均有用例。
- Mali 读写 ENOENT/ENOTDIR 后撤销路径、OPP 和归属，30 秒退避重探；重探期不转进 KGSL 盲写。EBUSY/EACCES 保持后端，读失败撤销归属。KGSL 既有策略及 GPU 旧兼容权限回退未全量重写。
- FPSGO 仍默认关闭。没有接管不执行“恢复 0”；成功接管后保存原值，只在当前仍等于本模块写值时归还，读失败留待重试。
- CPU 温区 0–127、最多 24 路；满容量时大核/prime优先，CPU fd 独占 21–44；配置显式温区变化时清旧 fd/温度基线。原温度阈值、皮肤选路、尖峰判断与屏幕 2 秒无面板重探退避保持。

## 生命周期

- 兼容桥取正式 261208 版本，拒绝兼容预设覆盖合法 `auto`，保留用户显式切档；App 本身未改。
- App 升级只对已确认更旧的版本执行 `pm install -r`，同版/高版/未知版本保持，不卸载。`module.prop appVersionCode` 必须与实际内置 APK 一致；缺失则只首装，不能把 20208 硬贴给旧 APK。
- 卸载检查真实 exe、精确 NUL 参数和 PID starttime，先监督器后守护；排除忙碌的 vi/cat 等 BusyBox applet和同名诱饵。纯 shell 复查/发信仍非原子，未知管理器调用方式不猜杀。
- `kinetic_lock.sh` 在仓库早已纳管；默认打包器本来会递归包含，新增的是缺件拒绝出包与字节/权限验证。261208 漏件在仓库外的独立打包器，不是假称 Aurora 新增了唯一锁实现。既有 mkdir 锁的完整并发重构暂缓。

## 验证

```sh
cmake -S . -B build-host -DBUILD_TESTING=ON -DCMAKE_BUILD_TYPE=Debug -DNO_LICENSE=OFF
cmake --build build-host --parallel 4
ctest --test-dir build-host --output-on-failure
clang++ -std=c++23 -pthread -Iinclude -fsyntax-only src/main.cpp
```

49 个 CTest 用例全部通过；脚本与打包 Python 测试分别包含 24 与 5 项。新增 6 个 CTest：CPU OPP/归属决策、FPSGO 原值恢复、Mali 单向决策、真实 AutoMode 热采样、真实 Schedule 黑名单上限与模式交接、真实 Function 节点消失恢复。CPU/Mali I/O 夹具映射到匿名临时文件，不执行完整守护；以替换值模拟 sysfs store，不给生产写入增加 `O_TRUNC`。

红→绿记录覆盖：静态→FSM 上限卡住、外部较低 max 与 min/governor 漂移组合、OPP 首次缺失后恢复、升档失败后重试、BusyBox vi 被误判 keeper、Mali max 低于最低 OPP、实例替换后缓存残留。修复了已有 OIface fixture 的 CTest 工作目录依赖。GCC 和 Clang 主机验证不等于 Android 内核/SELinux、帧率或功耗实测。
