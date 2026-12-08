#!/system/bin/sh
SKIPMOUNT=false
PROPFILE=true
POSTFSDATA=true
LATESTARTSERVICE=true

log_info()  { ui_print "[INFO] $*"; }
log_warn()  { ui_print "[WARN] $*"; }
log_error() { ui_print "[ERROR] $*"; }

if command -v busybox >/dev/null 2>&1; then
    chattr() { busybox chattr "$@"; }
fi

# 旧 WIG 网络验证已弃用(改为 App 卡密激活 + license.json 离线校验),相关变量/脚本已移除。

identify_chip() {
    SOC_MODEL=$(getprop ro.soc.model | tr 'A-Z' 'a-z')
    SOC_PLAT=$(getprop ro.board.platform | tr 'A-Z' 'a-z')
    case "$SOC_MODEL" in
        sm8750|sm8750p)
            [ "$SOC_PLAT" = "sun" ] && { echo "8E"; return 0; }
            echo "8E"; return 0
            ;;
        sm8850|sm8850p)
            [ "$SOC_PLAT" = "canoe" ] && { echo "8E5"; return 0; }
            echo "8E5"; return 0
            ;;
        sm8650|sm8650p)
            echo "8G3"; return 0
            ;;
        sm8550|sm8550p)
            echo "8G2"; return 0
            ;;
        sm8450|sm8450p)
            echo "8G1"; return 0
            ;;
        sm8845|sm8845p)
            echo "8G5"; return 0
            ;;
        sm7675|sm7675p)
            echo "7P3"; return 0
            ;;
        mt6989)
            echo "D9300"; return 0
            ;;
        mt6991|mt6991w)
            echo "D9400"; return 0
            ;;
    esac
    case "$SOC_PLAT" in
        mt6989) echo "D9300"; return 0 ;;
        mt6991) echo "D9400"; return 0 ;;
    esac
    return 1
}

unlock_file() {
    [ -e "$1" ] && chattr -R -i -a "$1" 2>/dev/null
}
lock_file() {
    [ -e "$1" ] && chattr +i "$1" 2>/dev/null
}

deploy_cts_daemon() {
    ui_print "[INFO] 部署 Kin 调度调度进程 + 配置"

    if [ ! -f "$MODPATH/Kinetic" ]; then
        ui_print "⚠️ Kin 调度进程缺失,跳过"
        return 1
    fi

    local CHIP DEV_MODEL SRC_CFG
    DEV_MODEL=$(getprop ro.product.model 2>/dev/null)
    CHIP=$(identify_chip 2>/dev/null)
    ui_print "  机型: $DEV_MODEL  SoC 探测: $CHIP"

    case "$CHIP" in
        8E)  SRC_CFG="$MODPATH/config/config_8E.json" ;;
        8E5) SRC_CFG="$MODPATH/config/config_8E5.json" ;;
        8G3) SRC_CFG="$MODPATH/config/config_8G3.json" ;;
        8G2) SRC_CFG="$MODPATH/config/config_8G2.json" ;;
        8G1) SRC_CFG="$MODPATH/config/config_8G1.json" ;;
        8G5) SRC_CFG="$MODPATH/config/config_8G5.json" ;;
        7P3) SRC_CFG="$MODPATH/config/config_7P3.json" ;;
        D9300) SRC_CFG="$MODPATH/config/config_D9300.json" ;;
        D9400) SRC_CFG="$MODPATH/config/config_D9400.json" ;;
        *)   SRC_CFG="$MODPATH/config/config_8E5.json"
             # identify_chip 在 $(...) 子 shell 运行, 其内设置的 SOC_MODEL/SOC_PLAT 不会传出,
             # 故此处重新读取属性以输出可用的诊断值(供用户反馈/开发者增补 identify_chip)。
             _sm=$(getprop ro.soc.model 2>/dev/null)
             _sp=$(getprop ro.board.platform 2>/dev/null)
             ui_print "  ⚠️ 未识别 SoC, 频率表可能不匹配, 请手动选型"
             ui_print "     原始值: ro.soc.model=${_sm:-<空>} ro.board.platform=${_sp:-<空>}"
             ui_print "     (供开发者增补 identify_chip; 反馈时附上这两项)" ;;
    esac
    [ -f "$SRC_CFG" ] || SRC_CFG="$MODPATH/config/config.json"
    if [ ! -f "$SRC_CFG" ]; then
        ui_print "⚠️ config 缺失,跳过"
        return 1
    fi
    ui_print "  选用配置: ${SRC_CFG##*/}"

    local CTS_DIR="/sdcard/Android/Kin"
    mkdir -p "$CTS_DIR" 2>/dev/null
    local AI_DIR="$CTS_DIR/AI"
    mkdir -p "$AI_DIR" 2>/dev/null

    # ── 改名迁移(旧代号 → Kin): 把旧目录的学习记录/卡密/画像搬到新路径, 尽量不丢学习。 ──
    # 仅迁移一次: 新目录还没学习状态时, 从最近用过的旧目录(按新→旧顺序)搬过来。
    if [ ! -f "$CTS_DIR/auto_state.txt" ]; then
        for OLD_DIR in /sdcard/Android/Oxygen /sdcard/Android/Kinetic /sdcard/Android/CTS; do
            [ -d "$OLD_DIR" ] || continue
            ui_print "  ↪ 检测到旧数据 $OLD_DIR, 迁移到 Kin ..."
            for ff in auto_state.txt auto_status.txt mode.txt perapp_powermode.txt license.json night_state.txt; do
                [ -f "$OLD_DIR/$ff" ] && [ ! -f "$CTS_DIR/$ff" ] && cp -af "$OLD_DIR/$ff" "$CTS_DIR/$ff" 2>/dev/null
            done
            ui_print "  ✓ 旧学习记录/卡密已迁移(旧目录保留备份)"
            break
        done
    fi

    # ── 运行数据文件收进 AI/ 子目录(把旧版留在根目录的搬进来, 保持根目录整洁) ──
    for ff in perapp_powermode.txt auto_status.txt power_log.txt power_sessions.txt; do
        [ -f "$CTS_DIR/$ff" ] && [ ! -f "$AI_DIR/$ff" ] && mv -f "$CTS_DIR/$ff" "$AI_DIR/$ff" 2>/dev/null
    done

    command -v chattr >/dev/null 2>&1 && chattr -i "$CTS_DIR/config.json" 2>/dev/null
    # Preserve user overrides on upgrade; publish defaults only on first install.
    if [ ! -e "$CTS_DIR/config.json" ]; then
        if cp "$SRC_CFG" "$CTS_DIR/config.json.tmp" 2>/dev/null \
            && cmp -s "$SRC_CFG" "$CTS_DIR/config.json.tmp"; then
            mv -f "$CTS_DIR/config.json.tmp" "$CTS_DIR/config.json" 2>/dev/null
        else
            rm -f "$CTS_DIR/config.json.tmp" 2>/dev/null
        fi
    fi
    cp -af "$SRC_CFG" "$MODPATH/config/.config_backup" 2>/dev/null
    if [ -s "$CTS_DIR/config.json" ]; then
        ui_print "  ✓ config.json 已就绪（升级保留用户配置）: $CTS_DIR"
    else
        ui_print "  ⚠️ config.json 部署失败"
    fi

    [ -f "$CTS_DIR/mode.txt" ] || echo "balance" > "$CTS_DIR/mode.txt"

    if [ ! -f "$AI_DIR/perapp_powermode.txt" ]; then
        if [ -f "$MODPATH/config/perapp_powermode.txt" ]; then
            cp -af "$MODPATH/config/perapp_powermode.txt" "$AI_DIR/perapp_powermode.txt" 2>/dev/null
            ui_print "  ✓ 已部署预填应用画像表(含游戏)"
        else
            {
                echo "# 应用画像: 包名 模式(powersave/balance/performance/fast/game_heavy/game_lite/video/social/reading/music)"
                echo "# 第一行 * 开头为全局默认"
                echo "* balance"
            } > "$AI_DIR/perapp_powermode.txt"
            ui_print "  ✓ 已生成默认 perapp_powermode.txt"
        fi
    elif [ -f "$MODPATH/config/perapp_powermode.txt" ]; then
        OLD="$AI_DIR/perapp_powermode.txt"
        NEW="$MODPATH/config/perapp_powermode.txt"
        MERGED="$AI_DIR/.perapp_merged.tmp"
        cp -af "$OLD" "$MERGED" 2>/dev/null
        added=0
        while IFS= read -r line; do
            case "$line" in
                ""|"#"*|"*"*) continue ;;
            esac
            pkg=$(echo "$line" | awk '{print $1}')
            [ -z "$pkg" ] && continue
            if awk -v p="$pkg" '$1==p{f=1} END{exit !f}' "$OLD" 2>/dev/null; then
                continue
            fi
            echo "$line" >> "$MERGED"
            added=$((added + 1))
        done < "$NEW"
        mv -f "$MERGED" "$OLD" 2>/dev/null
        if [ "$added" -gt 0 ]; then
            ui_print "  ✓ 应用画像表已智能合并(保留自定义,新增 $added 条预置)"
        else
            ui_print "  ✓ 应用画像表已是最新(保留用户自定义)"
        fi
    fi

    chmod 0755 "$MODPATH/Kinetic" 2>/dev/null

    # binary.version: 单独记录 Kinetic 二进制版本号(versionCode),供 App 检测二进制更新通道用。
    # 注意: 它与 module.prop 同步生成,但与模块版本解耦 —— App 通过它判断是否需要推送二进制热更新。
    local BIN_VER
    BIN_VER=$(grep -m1 '^versionCode=' "$MODPATH/module.prop" 2>/dev/null | cut -d= -f2 | tr -dc '0-9')
    [ -z "$BIN_VER" ] && BIN_VER=0
    echo "$BIN_VER" > "$MODPATH/binary.version" 2>/dev/null
    chmod 0644 "$MODPATH/binary.version" 2>/dev/null

    sh "$MODPATH/vtools/init_vtools.sh" 2>/dev/null
    [ -s /data/powercfg.sh ] && ui_print "  ✓ Scene 接管插件已生成(可选,不影响 Kin 自启)"

    echo "$CHIP" > "$MODPATH/.cts_enabled"
    ui_print "✅ Kin 调度调度已就绪(开机自启+自带场景识别; 装了 Scene 也可接管)"
}

install_cts_apk() {
    local APK="$MODPATH/Kin.apk"
    [ -f "$APK" ] || APK="$MODPATH/bin/Kin.apk"
    [ -f "$APK" ] || APK="$MODPATH/app/Kin.apk"

    if [ ! -f "$APK" ]; then
        ui_print "  ⚠️ 找不到内置 Kin.apk,跳过 APP 安装"
        return 1
    fi

    local packages size result installed_code embedded_code installed_info install_flag
    if packages=$(pm list packages --user 0 com.ktwo.kin 2>/dev/null); then
        if printf '%s\n' "$packages" | grep -qx 'package:com\.ktwo\.kin'; then
            # 正式 261208：仅已知的旧版走原地升级，同版、较新版或版本不明均保留。
            # 旧的 Recovery 首装队列也不能覆盖已经存在的 App。
            rm -f "$MODPATH/.kin_apk_pending" "$MODPATH/Kin_pending.apk" 2>/dev/null
            embedded_code=$(grep -m1 '^appVersionCode=' "$MODPATH/module.prop" 2>/dev/null || true)
            embedded_code=${embedded_code#appVersionCode=}
            installed_info=$(dumpsys package com.ktwo.kin 2>/dev/null | grep -m1 'versionCode=' || true)
            installed_code=$(printf '%s\n' "$installed_info" | sed -n 's/^[[:space:]]*versionCode=\([0-9][0-9]*\)\([[:space:]].*\)\{0,1\}$/\1/p')
            case "$embedded_code:$installed_code" in
                :*|*:|*[!0-9:]*) ui_print "  ⚠️ App 版本不明，保留当前 App 和数据。"; return 0 ;;
            esac
            if ! [ "$installed_code" -lt "$embedded_code" ] 2>/dev/null; then
                ui_print "  ✓ 已安装 Kin App versionCode=$installed_code（模块内置=$embedded_code），保留 App 与数据"
                return 0
            fi
            install_flag=-r
            ui_print "[INFO] 更新 Kin App: $installed_code → $embedded_code；保留用户数据..."
        else
            # -R 拒绝在查询与安装之间出现的同包名 App；无版本元数据也可安全首装。
            install_flag=-R
            ui_print "[INFO] 首次安装内置 Kin 控制 APP..."
        fi
        size=$(wc -c < "$APK") || return 1
        result=$(pm install "$install_flag" --user 0 -S "$size" - < "$APK" 2>&1) \
            || result=$(pm install "$install_flag" --user 0 "$APK" 2>&1)
        case "$result" in
            Success|*INSTALL_FAILED_ALREADY_EXISTS*)
                ui_print "  ✓ Kin App 已更新/安装，用户数据保留"
                rm -f "$MODPATH/.kin_apk_pending" "$MODPATH/Kin_pending.apk" 2>/dev/null
                return 0
                ;;
            *INSTALL_FAILED_UPDATE_INCOMPATIBLE*|*INCONSISTENT_CERTIFICATES*|*'signatures do not match'*)
                ui_print "  ⚠️ App 签名不匹配；原安装和用户数据未卸载，跳过更新。"
                return 1
                ;;
        esac
        # Recovery 仅重试首装；升级失败不留下无限重试或意外补装的队列。
        [ "$install_flag" = -R ] || return 1
    fi

    local pending="$MODPATH/Kin_pending.apk"
    if [ ! -s "$pending" ] || [ ! -f "$MODPATH/.kin_apk_pending" ]; then
        if ! cp -f "$APK" "$pending.tmp" || ! mv -f "$pending.tmp" "$pending" || \
           ! touch "$MODPATH/.kin_apk_pending"; then
            rm -f "$pending.tmp" 2>/dev/null
            ui_print "  ⚠️ 未能排队安装 Kin App"
            return 1
        fi
    fi
    ui_print "  ✓ 已排队，重启后尝试首次安装"
    return 0
}

# ── ColorOS 专属 system.prop ──
# Magisk/KernelSU 只自动加载模块根目录的 system.prop；system.prop.coloros 里是 ColorOS(oppo/oplus)
# 专属 prop, 只能让 ColorOS 用。ColorOS / OxygenOS / realme UI 三者都有 ro.build.version.oplusrom,
# 故以 ro.oplus.image.my_stock.type(<区域>_<品牌>, 系统更新服务器用作 osType) 区分:
#   domestic_OnePlus = 国行一加(ColorOS); *_OPPO = ColorOS(含海外)；
#   其它 *_OnePlus(GDPR_/export_/IN_…) = OxygenOS；*_realme 或有 ro.build.version.realmeui = realme UI。
# 拿不准(无 oplusrom / my_stock.type 为空或不认识)一律按「不加载」。
detect_oplus_rom() {
    _rom=$(getprop ro.build.version.oplusrom 2>/dev/null)
    _stock=$(getprop ro.oplus.image.my_stock.type 2>/dev/null | tr 'A-Z' 'a-z')
    if [ -z "$_rom" ]; then echo none; return 0; fi
    if [ -n "$(getprop ro.build.version.realmeui 2>/dev/null)" ]; then echo realmeui; return 0; fi
    case "$_stock" in
        *_realme)         echo realmeui ;;
        domestic_oneplus) echo coloros ;;
        *_oneplus)        echo oxygenos ;;
        *_oppo)           echo coloros ;;
        *)                echo unknown ;;
    esac
}

deploy_coloros_prop() {
    _os=$(detect_oplus_rom)
    _st=$(getprop ro.oplus.image.my_stock.type 2>/dev/null)
    if [ "$_os" = coloros ] && [ -f "$MODPATH/system.prop.coloros" ]; then
        if cp -f "$MODPATH/system.prop.coloros" "$MODPATH/system.prop"; then
            ui_print "  ✓ 检测到 ColorOS (my_stock.type=${_st:-<空>}), 已启用 system.prop.coloros → system.prop"
        else
            rm -f "$MODPATH/system.prop"
            ui_print "  ⚠️ system.prop 复制失败, 本次不加载 ColorOS prop"
        fi
    else
        rm -f "$MODPATH/system.prop"
        ui_print "  ↪ 非 ColorOS (判定=$_os, my_stock.type=${_st:-<空>}), 跳过 system.prop.coloros"
    fi
}

ui_print "Kin 安装开始"

ui_print "其他模块保持不变；请在模块管理器中停用冲突的调度模块。"

command -v chattr >/dev/null 2>&1 && chattr -i /data/coreturbo_powermode 2>/dev/null
rm -f /data/coreturbo_powermode 2>/dev/null

deploy_cts_daemon
install_cts_apk
deploy_coloros_prop

# Root-owned executable code must not be writable by other users.
set_module_permissions() {
    find "$MODPATH" -type d -exec chmod 0755 {} \; || return 1
    find "$MODPATH" -type f -exec chmod 0644 {} \; || return 1
    find "$MODPATH" -type f -name '*.sh' -exec chmod 0755 {} \; || return 1
    chmod 0755 "$MODPATH/Kinetic" || return 1
    if [ -f "$MODPATH/META-INF/com/google/android/update-binary" ]; then
        chmod 0755 "$MODPATH/META-INF/com/google/android/update-binary" || return 1
    fi
}
set_module_permissions || abort "Cannot secure module permissions"

echo "A" > "$MODPATH/.install_mode" 2>/dev/null

# ── 更新热生效 ──
# 关键: Magisk 更新时新文件此刻在 modules_update/Kin, 而【正在运行的 keeper】仍指向 live 的
# modules/Kin/Kinetic(旧二进制)。只杀旧守护, keeper 会把【旧】二进制又拉起来 → 用户装了新模块却
# 一直跑旧守护(旧 bug 反复出现)。故: 先杀旧守护(避免覆盖运行中文件 ETXTBSY), 再把新二进制直接覆盖
# 到 live 模块目录, keeper 下一拍(~5s)即拉起【新】版, 真正做到更新免重启。全部非致命, 失败退回重启生效。
OLD_PID=$(pidof Kinetic 2>/dev/null)
[ -n "$OLD_PID" ] && kill $OLD_PID 2>/dev/null

HOT_OK=0
if [ -f "$MODPATH/Kinetic" ]; then
    for LIVE in /data/adb/modules/Kin /data/adb/ksu/modules/Kin; do
        [ -d "$LIVE" ] && [ "$LIVE" != "$MODPATH" ] || continue
        command -v chattr >/dev/null 2>&1 && chattr -i "$LIVE/Kinetic" 2>/dev/null
        if cp -f "$MODPATH/Kinetic" "$LIVE/Kinetic" 2>/dev/null; then
            chmod 0755 "$LIVE/Kinetic" 2>/dev/null
            HOT_OK=1
        fi
        # binary.version 一并同步到 live 目录, 让 App 立即识别新二进制版本号
        if [ -f "$MODPATH/binary.version" ]; then
            cp -f "$MODPATH/binary.version" "$LIVE/binary.version" 2>/dev/null
            chmod 0644 "$LIVE/binary.version" 2>/dev/null
        fi
    done
fi
if [ "$HOT_OK" = 1 ]; then
    ui_print "  ↪ 已结束旧守护并热更新二进制到运行目录, keeper 将在数秒内拉起新版"
elif [ -n "$OLD_PID" ]; then
    ui_print "  ↪ 已结束旧守护; 新守护将在【重启手机后】生效"
fi

# Include files created during installation in the final permission pass.
set_module_permissions || abort "Cannot secure module permissions"

ui_print "Kin 安装完成"
ui_print "请打开 Kin App 激活；如未生效请重启手机"

sleep 0.1
