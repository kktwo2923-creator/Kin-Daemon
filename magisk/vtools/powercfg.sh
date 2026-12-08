#!/system/bin/sh
read_mode() {
    [ -e "$1" ] || return 0
    raw=$(head -n 1 "$1" 2>/dev/null) || return 1
    bom=$(printf '\357\273\277')
    printf '%s\n' "${raw#"$bom"}" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//' | tr 'A-Z' 'a-z'
}

audit_blocked() {
    # 只留最后一条不同的冲突请求，供日志页定位兼容入口；不记录包名、参数之外的内容。
    audit="$dir/mode-bridge.log"
    entry="source=compat action=blocked current=auto requested=$1"
    case "$(head -n 1 "$audit" 2>/dev/null)" in *" $entry") return 0 ;; esac
    at="$audit.$$.tmp"
    if ! { printf '%s %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$entry" > "$at" && mv -f "$at" "$audit"; } 2>/dev/null; then
        rm -f "$at" 2>/dev/null
    fi
    return 0
}

switch_mode() {
    # Scene 等兼容入口负责手动档。正在运行智能档时，不接受兼容入口的普通档请求。
    # KinAPP 的显式切档仍直接写模式文件，关闭智能后 Scene 也可照常使用。
    dir=/sdcard/Android/Kin
    mkdir -p "$dir" 2>/dev/null || return 1
    mode="$dir/mode.txt"
    current=$(read_mode "$mode") || return 1
    [ "$current" = "$1" ] && return 0
    if [ "$current" = auto ]; then audit_blocked "$1"; return 0; fi

    tmp="$mode.vt.$$.tmp"
    if ! printf '%s\n' "$1" > "$tmp" 2>/dev/null; then rm -f "$tmp" 2>/dev/null; return 1; fi
    # 在提交前再读一次，减少旧兼容请求和刚开启智能档同时到达时的窗口。
    if ! current=$(read_mode "$mode"); then rm -f "$tmp" 2>/dev/null; return 1; fi
    if [ "$current" = "$1" ]; then rm -f "$tmp" 2>/dev/null; return 0; fi
    if [ "$current" = auto ]; then rm -f "$tmp" 2>/dev/null; audit_blocked "$1"; return 0; fi
    if mv -f "$tmp" "$mode" 2>/dev/null; then return 0; fi
    rm -f "$tmp" 2>/dev/null
    return 1
}

case "$1" in
    powersave|balance|performance|fast|auto)
        switch_mode "$1" ;;
    init)     switch_mode "balance" ;;
    pedestal) switch_mode "performance" ;;
    *) ;;
esac
