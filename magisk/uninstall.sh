#!/system/bin/sh

case "$0" in */*) MODDIR="${0%/*}" ;; *) MODDIR=. ;; esac
MODDIR=$(CDPATH= cd -P "$MODDIR" && pwd -P) || exit 1

export PATH="${PATH}:/data/adb/magisk:/data/adb/ksu/bin:/data/adb/ap/bin"
export TZ="Asia/Shanghai"

if command -v busybox >/dev/null 2>&1 && [ "$(which -a busybox)" != "" ]; then
    chattr() { busybox chattr "$@"; }
fi

log_msg() {
    if command -v log >/dev/null 2>&1; then
        log -t "OnePlusVPro-uninstall" "$*"
    fi
}

un_chattr_file() {
    local target="$1"
    [ -e "$target" ] || return 0
    if [ -d "$target" ]; then
        chattr -R -i -a "$target" 2>/dev/null
    else
        chattr -i -a "$target" 2>/dev/null
    fi
}

kinetic_start_time() {
    local stat_line
    IFS= read -r stat_line < "$1/stat" || return 1
    # comm 允许空格和右括号；从最后的 ') ' 后读取，starttime 是剩余的第 20 列。
    set -- ${stat_line##*) }
    case "$1" in ''|Z|X) return 1 ;; esac
    case "${20}" in ''|*[!0-9]*) return 1 ;; esac
    printf '%s\n' "${20}"
}

kinetic_service_arg() {
    local arg script
    IFS= read -r -d '' arg || return 1
    # 直接执行/shebang、sh SCRIPT、busybox sh SCRIPT；不解释 sh -c 的字符串，
    # 也不检查后来才出现的普通参数。旧版后台子 shell 继承 service.sh 的 argv。
    case "${arg##*/}" in
        busybox)
            IFS= read -r -d '' arg || return 1
            case "$arg" in sh|ash) ;; *) return 1 ;; esac ;;
        sh|mksh|ash|dash|bash) ;;
        *) return 1 ;;
    esac
    IFS= read -r -d '' script || return 1
    [ "$script" != -- ] || IFS= read -r -d '' script || return 1
    [ "${script##*/}" = service.sh ] || return 1
    case "$script" in /*) ;; *) script="$1/cwd/$script" ;; esac
    [ "$(readlink -f "$script" 2>/dev/null)" = "$MODDIR/service.sh" ]
}

kinetic_process_identity() {
    local dir="$1" kind="$2" pid exe start
    pid=${dir##*/}
    case "$pid" in ''|*[!0-9]*|0|1|"$$") return 1 ;; esac
    start=$(kinetic_start_time "$dir") || return 1
    exe=$(readlink "$dir/exe") || return 1
    case "$kind:$exe" in
        "daemon:$MODDIR/Kinetic"|"daemon:$MODDIR/Kinetic (deleted)") ;;
        keeper:*/sh|keeper:*/mksh|keeper:*/ash|keeper:*/dash|keeper:*/bash|keeper:*/busybox)
            kinetic_service_arg "$dir" < "$dir/cmdline" || return 1 ;;
        *) return 1 ;;
    esac
    [ "$start" = "$(kinetic_start_time "$dir")" ] || return 1
    printf '%s\n' "$start"
} 2>/dev/null

kinetic_signal() {
    local proc="$1" kind="$2" signal="$3" identity="$4"
    [ "$identity" = "$(kinetic_process_identity "$proc" "$kind")" ] || return 1
    kill "-$signal" "${proc##*/}" 2>/dev/null
}

kinetic_stop_processes() {
    local kind="$1" proc ident remaining='' item
    shift
    for proc do
        ident=$(kinetic_process_identity "$proc" "$kind") || continue
        remaining="$remaining ${proc##*/}:$ident"
        kinetic_signal "$proc" "$kind" TERM "$ident" || true
    done
    [ -n "$remaining" ] || return 0
    local round
    for round in KILL verify; do
        sleep 1
        for item in $remaining; do
            proc="${1%/*}/${item%%:*}"
            if [ "$round" = KILL ]; then
                kinetic_signal "$proc" "$kind" KILL "${item#*:}" || true
            elif [ "${item#*:}" = "$(kinetic_process_identity "$proc" "$kind")" ]; then
                return 1
            fi
        done
    done
}

log_msg "开始卸载清理..."
# 先停 service.sh（含旧版监督子 shell），再给本模块守护一次正常退出和恢复设置的机会。
if ! kinetic_stop_processes keeper /proc/[0-9]* || ! kinetic_stop_processes keeper /proc/[0-9]*; then
    log_msg "未确认监督器退出，跳过守护终止以避免重启竞争"
else
    kinetic_stop_processes daemon /proc/[0-9]* || log_msg "守护仍在退出，请重启手机"
fi
remove_owned_vtools() {
    local target="$1"
    local source="$2"
    if [ -f "$source" ] && [ -f "$target" ] && cmp -s "$source" "$target"; then
        un_chattr_file "$target"
        rm -f "$target" 2>/dev/null
    fi
}
remove_owned_vtools /data/powercfg.sh "$MODDIR/vtools/powercfg.sh"
remove_owned_vtools /data/powercfg.json "$MODDIR/vtools/powercfg.json"
log_msg "仅清理内容仍与 Kin 一致的 /data 调度文件"

# Other modules and their runtime files are not owned by this uninstaller.

if [ -d /storage/emulated/0/Android/Kin ]; then
    if [ -f /storage/emulated/0/Android/Kin/config.json ]; then
        backup=/storage/emulated/0/Android/Kin-config.json.bak
        if cp /storage/emulated/0/Android/Kin/config.json "$backup.tmp" 2>/dev/null \
            && cmp -s /storage/emulated/0/Android/Kin/config.json "$backup.tmp" \
            && mv -f "$backup.tmp" "$backup"; then
            log_msg "已备份用户配置到 $backup"
        else
            rm -f "$backup.tmp" 2>/dev/null
            log_msg "配置备份失败，保留 Kin 数据目录"
        fi
    fi
    log_msg "保留 Kin 用户配置、应用策略和学习数据；需要时请手动删除。"
fi

log_msg "════════════════════════════════════"
log_msg "卸载清理完成"
log_msg "建议重启设备以确保完全清理"
log_msg "════════════════════════════════════"
