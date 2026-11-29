#!/system/bin/sh
switch_mode() {
    # 原子替换: 直接 `> mode.txt` 会先截断, 守护的 inotify 消费方可能读到空文件
    # 而按 balance 回退(切档瞬间抖一下)。与 App / service.sh 的写法保持一致。
    dir=/sdcard/Android/Kin
    mkdir -p "$dir" 2>/dev/null || return 1
    # 内容没变就不动文件: 开机时 service.sh 会以当前档调一次 switch_mode, 每次都 mv 会让
    # mode.txt 拿到全新 mtime, 从而在"mode.txt vs perapp * 谁最后写"的裁决里永远赢。
    [ "$(cat "$dir/mode.txt" 2>/dev/null)" = "$1" ] && return 0
    printf '%s\n' "$1" > "$dir/mode.txt.vt.tmp" 2>/dev/null || return 1
    mv -f "$dir/mode.txt.vt.tmp" "$dir/mode.txt" 2>/dev/null
}

case "$1" in
    powersave|balance|performance|fast|auto)
        switch_mode "$1" ;;
    init)     switch_mode "balance" ;;
    pedestal) switch_mode "performance" ;;
    *) ;;
esac
