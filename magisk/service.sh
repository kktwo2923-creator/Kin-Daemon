#!/system/bin/sh
MODDIR="${0%/*}"
[ "$MODDIR" = "." ] && MODDIR="$(pwd)"

LOG_FILE="$MODDIR/service.log"

log_msg() {
  ts="$(date '+%Y-%m-%d %H:%M:%S')"
  echo "[$ts] $*" >> "$LOG_FILE"
  if command -v log >/dev/null 2>&1; then
    log -t OnePlusVPro "$*"
  fi
}

log_msg "service.sh 启动"

# Other modules belong to the user; resolve conflicts in the module manager.

wait_boot_completed() {
  i=0
  while [ "$i" -lt 180 ]; do
    if [ "$(getprop sys.boot_completed)" = "1" ]; then
      return 0
    fi
    i=$((i + 1))
    sleep 1
  done
  return 1
}

wait_until_login() {
    # 通篇检测 #17: 这里原本是对同一属性再写一个无上限的 while,
    # 安全模式/异常开机下会永久挂住模块。复用已有的 180 秒上限等待。
    wait_boot_completed
    # /sdcard 可能在 FUSE 就绪前不可访问；不要无限阻塞整个模块启动。
    local test_file=""
    local candidates="/sdcard/Android/.PERMISSION_TEST /storage/emulated/0/Android/.PERMISSION_TEST"
    i=1
    while [ "$i" -le 60 ]; do
        for candidate in $candidates; do
            mkdir -p "${candidate%/*}" 2>/dev/null
            if printf '1\n' > "$candidate" 2>/dev/null && [ -f "$candidate" ]; then
                test_file="$candidate"
                break 2
            fi
        done
        i=$((i + 1))
        sleep 5
    done
    if [ -n "$test_file" ]; then
        rm -f "$test_file"
    else
        log_msg "共享存储登录检测超时，继续启动并由后续路径回退处理"
    fi
}

# Recovery 安装失败时仅重试本模块的待装 APK，不覆盖用户后来装入的版本。
retry_pending_kin_apk() {
    local marker="$MODDIR/.kin_apk_pending" apk="$MODDIR/Kin_pending.apk"
    [ -f "$marker" ] && [ -s "$apk" ] || return 0
    local packages pkg size result
    packages=$(pm list packages --user 0 com.ktwo.kin 2>/dev/null) || return 1
    for pkg in $packages; do
        if [ "$pkg" = 'package:com.ktwo.kin' ]; then
            rm -f "$marker" "$apk"
            return 0
        fi
    done
    size=$(wc -c < "$apk") || return 1
    result=$(pm install -R --user 0 -S "$size" - < "$apk" 2>&1) \
        || result=$(pm install -R --user 0 "$apk" 2>&1)
    case "$result" in
        Success|*INSTALL_FAILED_ALREADY_EXISTS*)
            rm -f "$marker" "$apk"
            log_msg "Kin App 已就绪，保留已有数据"
            ;;
        *) log_msg "Kin App 首装未完成，保留开机安装队列"; return 1 ;;
    esac
}

if wait_boot_completed; then
    if [ -f "$MODDIR/.kin_apk_pending" ]; then
        (retry_pending_kin_apk) &
    fi
else
    log_msg "开机等待超时"
fi

verify_status() {
    local MY_MODEL="[$(getprop ro.product.model)]"
    local DATA_DIR="${KIN_DIR:-/sdcard/Android/Kin}"
    local mode_desc=""
    local cts_ok=1
    [ -f "$MODDIR/.cts_enabled" ]        || cts_ok=0
    [ -f "$MODDIR/Kinetic" ]   || cts_ok=0
    [ -f "$DATA_DIR/config.json" ] \
        || [ -f "$MODDIR/config/config.json" ] \
        || [ -f "$MODDIR/config/.config_backup" ] \
        || cts_ok=0
    if [ "$cts_ok" -eq 1 ] && pidof Kinetic >/dev/null 2>&1; then
        mode_desc="✅Kin守护运行中"
    elif [ "$cts_ok" -eq 1 ] && [ ! -s "$DATA_DIR/license.json" ]; then
        mode_desc="⚠️未激活,请在 Kin App 输入卡密激活"
    elif [ "$cts_ok" -eq 1 ]; then
        mode_desc="⚠️Kin已部署未运行"
    else
        mode_desc="❌Kin模式失败"
    fi

    local desc="$MY_MODEL $mode_desc"
    if [ -f "$MODDIR/module.prop" ]; then
        # 仅在状态变化时改写 module.prop,避免无谓写盘;激活后守护起来会自动刷新为「运行中」
        local cur="$(awk -F= '/^description=/{print substr($0, index($0, "=")+1); exit}' "$MODDIR/module.prop" 2>/dev/null)"
        if [ "$cur" != "$desc" ]; then
            local tmp_prop="$MODDIR/module.prop.tmp"
            if awk -v desc="$desc" 'BEGIN { done=0 } /^description=/ { print "description=" desc; done=1; next } { print } END { if (!done) print "description=" desc }' "$MODDIR/module.prop" > "$tmp_prop" 2>/dev/null && mv -f "$tmp_prop" "$MODDIR/module.prop" 2>/dev/null; then
                log_msg "状态: $desc"
            else
                rm -f "$tmp_prop" 2>/dev/null
                log_msg "状态写入失败: $MODDIR/module.prop"
            fi
        fi
    fi
    # 返回:是否已达「运行中」(供刷新循环判断是否可停止)
    [ "$cts_ok" -eq 1 ] && pidof Kinetic >/dev/null 2>&1
}

wait_until_login

# mode.txt 是 App 与守护进程共用的控制面。安装阶段可能早于 FUSE 用户存储挂载，
# 因此这里再次创建并验证，不能依赖 customize.sh 或后台循环的时序。
ensure_kin_data() {
    local dir="$1"
    local file="$dir/mode.txt"
    mkdir -p "$dir" 2>/dev/null || return 1
    if [ ! -f "$file" ]; then
        printf '%s\n' balance > "$file" 2>/dev/null || return 1
    fi
    [ -r "$file" ] && [ -w "$file" ]
}

KIN_DIR="/sdcard/Android/Kin"
if ! ensure_kin_data "$KIN_DIR"; then
    KIN_DIR="/storage/emulated/0/Android/Kin"
    if ensure_kin_data "$KIN_DIR"; then
        log_msg "使用真实共享存储路径: $KIN_DIR"
    else
        log_msg "mode.txt 创建失败: /sdcard/Android/Kin 和 /storage/emulated/0/Android/Kin 均不可用"
    fi
fi

if [ -f "$MODDIR/.cts_enabled" ] && [ -f "$MODDIR/Kinetic" ]; then
    log_msg "开机自动启动 Kin 调度守护进程(完全独立运行,无需 Scene 接管)"

    if [ -d /data/data/com.omarea.vtools ] || [ -d /data/data/com.omarea.gesture ]; then
        ( sh "$MODDIR/vtools/init_vtools.sh" >/dev/null 2>&1 ) &
    fi

    # Supervise the process and validate mode.txt; hardware policy belongs to the daemon.
    (
        CTS_DIR="${KIN_DIR:-/sdcard/Android/Kin}"
        CTS_BIN="$MODDIR/Kinetic"
        CTS_LIB="$MODDIR/lib/arm64"
        MODE_FILE="$CTS_DIR/mode.txt"
        # /sdcard 是 FUSE 别名，登录前可能尚未可用；显式创建并验证，失败时切到真实路径。
        i=1
        while [ "$i" -le 60 ]; do
            mkdir -p "$CTS_DIR" 2>/dev/null
            if [ -d "$CTS_DIR" ] && { [ -w "$CTS_DIR" ] || [ "$(id -u)" = "0" ]; }; then
                if [ -f "$MODE_FILE" ] || echo "balance" > "$MODE_FILE" 2>/dev/null; then
                    break
                fi
            fi
            if [ "$i" -eq 60 ]; then
                CTS_DIR="/storage/emulated/0/Android/Kin"
                MODE_FILE="$CTS_DIR/mode.txt"
                mkdir -p "$CTS_DIR" 2>/dev/null
                [ -f "$MODE_FILE" ] || echo "balance" > "$MODE_FILE" 2>/dev/null
                log_msg "/sdcard/Android/Kin 不可写，切换真实路径 $CTS_DIR"
            fi
            i=$((i + 1))
            sleep 1
        done
        if [ ! -r "$MODE_FILE" ]; then
            log_msg "mode.txt 创建/读取失败: $MODE_FILE"
        fi
        AUTH_CFG="$MODDIR/config/.config_backup"
        [ -f "$AUTH_CFG" ] || AUTH_CFG="$MODDIR/config/config.json"
        if [ -f "$AUTH_CFG" ] && [ ! -s "$CTS_DIR/config.json" ]; then
            command -v chattr >/dev/null 2>&1 && chattr -i "$CTS_DIR/config.json" 2>/dev/null
            cp -f "$AUTH_CFG" "$CTS_DIR/config.json" 2>/dev/null
        fi
        [ -f "$MODE_FILE" ] || echo "balance" > "$MODE_FILE"
        chmod 0755 "$CTS_BIN" 2>/dev/null
        chmod 0644 "$CTS_LIB/libc++_shared.so" 2>/dev/null

        is_base() { case "$1" in powersave|balance|performance|fast|auto) return 0 ;; *) return 1 ;; esac; }
        [ -f "$MODDIR/kinetic_lock.sh" ] && . "$MODDIR/kinetic_lock.sh"

        last_good="balance"
        tick=0
        while true; do
            # 守护拉起: 每 ~10s(每 5 个 tick)检一次
            if [ $((tick % 5)) -eq 0 ] && ! pidof Kinetic >/dev/null 2>&1; then
                _locked=0
                if command -v kinetic_lock_acquire >/dev/null 2>&1 && kinetic_lock_acquire "$CTS_DIR"; then
                    _locked=1
                fi
                # 拿不到锁说明动作面板正在重启, 这一拍让给它, 下一拍再检查。
                if [ "$_locked" -eq 1 ] || ! command -v kinetic_lock_acquire >/dev/null 2>&1; then
                    if ! pidof Kinetic >/dev/null 2>&1; then
                        LD_LIBRARY_PATH="$CTS_LIB:$LD_LIBRARY_PATH" nohup "$CTS_BIN" >> "$CTS_DIR/console.log" 2>&1 &
                        # 锁要盖住进程出现在 pidof 之前的窗口, 否则另一路会再拉起一份。
                        sleep 1
                    fi
                fi
                [ "$_locked" -eq 1 ] && kinetic_lock_release "$CTS_DIR"
            fi
            # mode.txt 被删/不可读时重建: 旧逻辑在 m 为空时直接跳过, 文件就永久缺失,
            # App 侧读不到 mode, 守护也永远按 balance 兜底。
            [ -r "$MODE_FILE" ] || {
                printf '%s\n' "$last_good" > "$MODE_FILE.sv.tmp" 2>/dev/null \
                    && mv -f "$MODE_FILE.sv.tmp" "$MODE_FILE" 2>/dev/null
            }
            # Validate mode.txt without overriding per-group CPU placement.
            # 与守护/App 保持同一套归一化: 去 UTF-8 BOM、两端空白, 转小写。
            # 否则用户手写 "Auto" 或记事本保存的 BOM 会被这里判成非法值纠回 balance,
            # 而守护其实认它 —— 表现为"切到智能 2 秒后又变回均衡"。
            # 只取第一行 + 两端 trim: 与守护 JsonConfig::LoadConfig 逐字节对齐。
            # (旧写法用 tr -d 删掉所有空白, 多行会被拼成 "autobalance" 判成非法并"纠回"。)
            m=$(head -n 1 "$MODE_FILE" 2>/dev/null | tr -d '\357\273\277\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | tr 'A-Z' 'a-z')
            if [ -n "$m" ]; then
                if is_base "$m"; then
                    last_good="$m"
                else
                    # 原子替换: 直接 `> mode.txt` 会先截断目标, 守护 inotify 可能读到空文件
                    # 而按 balance 回退, 与这里的 last_good 短暂不一致(档位抖一拍)。
                    _tmp="$MODE_FILE.sv.tmp"
                    if printf '%s\n' "$last_good" > "$_tmp" 2>/dev/null; then
                        mv -f "$_tmp" "$MODE_FILE" 2>/dev/null
                    else
                        rm -f "$_tmp" 2>/dev/null
                    fi
                    log_msg "mode.txt 非法值 '$m' 已纠回 $last_good"
                    m="$last_good"
                fi
            fi
            tick=$((tick + 1))
            sleep 2
        done
    ) &
    log_msg "Kin 守护循环已启动(拉起 + mode 校验, 单进程)"

fi

# 【真机项】开机调 powercfg 前与监督循环同一套归一化：
# 首行 + 去 UTF-8 BOM/CR + trim + 小写；非法/空 → balance。不改五档集合。
_norm_boot_mode() {
  head -n 1 "$1" 2>/dev/null | tr -d '\357\273\277\r' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' | tr 'A-Z' 'a-z'
}
MODE=""
for _mf in "$KIN_DIR/mode.txt" "/sdcard/Android/Kin/mode.txt" "/storage/emulated/0/Android/Kin/mode.txt"; do
  [ -r "$_mf" ] || continue
  MODE="$(_norm_boot_mode "$_mf")"
  [ -n "$MODE" ] && break
done
case "$MODE" in
  powersave|balance|performance|fast|auto) ;;
  *) MODE="balance" ;;
esac

if [ -x /data/powercfg.sh ] || [ -s /data/powercfg.sh ]; then
  sh /data/powercfg.sh "$MODE" 2>/dev/null
  log_msg "powercfg 已执行: $MODE"
elif [ -f "$MODDIR/vtools/powercfg.sh" ]; then
  sh "$MODDIR/vtools/powercfg.sh" "$MODE" 2>/dev/null
  log_msg "vtools powercfg 已执行: $MODE"
else
  log_msg "未找到可执行的 powercfg.sh"
fi

# 通篇检测 #19: 只在用户启用了本模块(而不是一开机就)才关 CTA, 并记录原值供卸载还原。
if [ -f "$MODDIR/.cts_enabled" ]; then
  CTA_OLD=$(settings get system oplus_customize_cta_user_experience 2>/dev/null)
  [ -n "$CTA_OLD" ] && echo "$CTA_OLD" > /sdcard/Android/Kin/.cta_backup 2>/dev/null
  settings put system oplus_customize_cta_user_experience 0
fi
USER_EXP=$(settings get system oplus_customize_cta_user_experience 2>/dev/null)
if [ "$USER_EXP" = "0" ]; then
    log_msg "用户体验计划已关闭"
else
    log_msg "警告：用户体验计划设置可能未生效"
fi

(
    # 刷新模块状态:用户激活卡密后守护会在 ~10s 内由上面的循环拉起。
    # 每 30s 复查一次写入 module.prop;一旦确认「运行中」即停止刷新以省开销。
    while true; do
        verify_status && break   # 已运行 → 状态已写「运行中」,停止循环
        sleep 30
    done
) &

# 性能限制恢复（Scene「可能限制性能的组件」的反向操作）：守护未起时也先跑一次。
# 脚本幂等：没被破坏时不产生任何副作用；节点只读则安静跳过。
[ -f "$MODDIR/kin_perf_restore.sh" ] && sh "$MODDIR/kin_perf_restore.sh" --fix >/dev/null 2>&1

log_msg "service.sh 全部完成"
