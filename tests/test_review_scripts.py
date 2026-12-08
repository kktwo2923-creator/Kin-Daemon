import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ModuleRegressionTests(unittest.TestCase):
    def test_boot_has_no_unowned_system_overrides(self):
        source = (ROOT / "magisk/post-fs-data.sh").read_text(encoding="utf-8")
        for forbidden in ("mount -o", "umount", "chmod", "resetprop", "lock_val", "cp -f"):
            self.assertNotIn(forbidden, source)

    def test_anticlamp_has_no_vendor_writer(self):
        source = (ROOT / "include/scheduler.hpp").read_text(encoding="utf-8")
        self.assertNotIn("applyAntiClampNode", source)
        controller = (ROOT / "include/AutoMode.hpp").read_text(encoding="utf-8")
        self.assertNotIn("antiClampTick", controller)
        config = (ROOT / "include/JsonConfig.hpp").read_text(encoding="utf-8")
        self.assertNotIn('readBool(a, "anticlamp_attack_enable"', config)

    def test_system_tuning_has_no_persistent_shell_overrides(self):
        source = (ROOT / "include/SysTweaks.hpp").read_text(encoding="utf-8")
        for forbidden in ("pm disable", "settings put", "resetprop", "ip link set"):
            self.assertNotIn(forbidden, source)

    def test_system_tuning_restore_is_wired(self):
        source = (ROOT / "include/SysTweaks.hpp").read_text(encoding="utf-8")
        scheduler = (ROOT / "include/scheduler.hpp").read_text(encoding="utf-8")
        self.assertIn("if (!Config::SysTune::enable) { restoreAll(); return; }", source)
        self.assertIn("settings_.apply(path, val, io)", source)
        self.assertIn("settings_.restore(io)", source)
        self.assertIn("settings_.retryRestore(nodes)", source)
        self.assertIn("sysTweaks_.restoreAll();", scheduler)
        self.assertIn("sysTweaks_.retryRestores();", scheduler)

    def test_validation_report_is_sanitized_and_scheduled(self):
        source = (ROOT / "include/DeviceValidation.hpp").read_text(encoding="utf-8")
        scheduler = (ROOT / "include/scheduler.hpp").read_text(encoding="utf-8")
        self.assertIn("kind=beta_device_validation", source)
        self.assertIn("anonymous_read_only", source)
        self.assertIn("validationTask", scheduler)
        self.assertIn("DeviceValidation::requestPath()", scheduler)
        self.assertIn("kRequestPath", source)
        self.assertNotIn("ro.serialno", source)
        self.assertNotIn("ro.serialno", source.lower())
        self.assertNotIn("auth.json", source.lower())

    def test_boot_preserves_vendor_thermal_control(self):
        source = (ROOT / "magisk/post-fs-data.sh").read_text(encoding="utf-8")
        for forbidden in ("/proc/shell-temp", "stop horae", "/system_ext/bin/horae",
                          "/proc/game_opt/", "lock_targets_empty"):
            self.assertNotIn(forbidden, source)

    def test_service_preserves_other_modules(self):
        source = (ROOT / "magisk/service.sh").read_text(encoding="utf-8")
        self.assertNotIn("cleanup_legacy", source)
        self.assertNotIn("rm -rf", source)

    def test_installer_preserves_other_modules(self):
        source = (ROOT / "magisk/customize.sh").read_text(encoding="utf-8")
        self.assertNotIn("remove_legacy_modules", source)
        self.assertNotIn("rm -rf", source)
        self.assertNotIn('touch "$d/remove"', source)

    def test_installer_preserves_installed_apps(self):
        source = (ROOT / "magisk/customize.sh").read_text(encoding="utf-8")
        self.assertNotIn("pm uninstall", source)

    def test_bundled_apk_preserves_data_and_only_upgrades_known_older_builds(self):
        customize = (ROOT / "magisk/customize.sh").read_text(encoding="utf-8")
        service = (ROOT / "magisk/service.sh").read_text(encoding="utf-8")
        functions = ""
        for source, name in ((customize, "install_cts_apk"), (service, "retry_pending_kin_apk")):
            start = source.index(name + "() {")
            functions += source[start:source.index("\n}\n", start) + 3] + "\n"
        script = r'''
set -eu
MODPATH="$1"
MODDIR="$1"
ui_print() { :; }
log_msg() { :; }
dumpsys() {
    case "$state" in
        older|signature_failure|update_failure|bad_metadata) echo '    versionCode=20207 minSdk=33' ;;
        same) echo '    versionCode=20208 minSdk=33' ;;
        newer) echo '    versionCode=20209 minSdk=33' ;;
        unknown) echo '    versionCode=unknown' ;;
    esac
}
pm() {
    case "$1 $2" in
        'list packages')
            case "$state" in
                unavailable) return 1 ;;
                absent) printf 'package:com.ktwo.kin.other\n' ;;
                *) printf 'package:com.ktwo.kin\n' ;;
            esac
            ;;
        'install -R'|'install -r')
            printf '%s\n' "$2" >> "$MODDIR/calls"
            case "$state:$2" in
                absent:-R|older:-r) echo Success ;;
                signature_failure:-r) echo 'INSTALL_FAILED_UPDATE_INCOMPATIBLE'; return 1 ;;
                update_failure:-r) echo 'Failure [TEMPORARY]'; return 1 ;;
                *) return 88 ;;
            esac
            ;;
        *) printf 'unexpected %s\n' "$*" >> "$MODDIR/calls"; return 88 ;;
    esac
}
pending="$MODDIR/Kin_pending.apk"
marker="$MODDIR/.kin_apk_pending"
state="$2"
case "$state" in
    same|newer|unknown|bad_metadata)
        touch "$marker"; cp "$MODDIR/Kin.apk" "$pending"
        install_cts_apk
        test ! -e "$MODDIR/calls" && test ! -e "$marker" && test ! -e "$pending"
        touch "$marker"; cp "$MODDIR/Kin.apk" "$pending"
        retry_pending_kin_apk
        test ! -e "$MODDIR/calls" && test ! -e "$marker" && test ! -e "$pending"
        ;;
    older)
        install_cts_apk
        test "$(cat "$MODDIR/calls")" = '-r' && test ! -e "$marker"
        ;;
    signature_failure|update_failure)
        if install_cts_apk; then exit 88; fi
        test "$(cat "$MODDIR/calls")" = "$(printf '%s\n' -r -r)"
        test ! -e "$marker" && test ! -e "$pending"
        ;;
    fresh)
        state=absent
        install_cts_apk
        test "$(cat "$MODDIR/calls")" = '-R' && test ! -e "$marker"
        ;;
    queued)
        state=unavailable
        install_cts_apk
        test -f "$marker" && test -s "$pending" && test ! -e "$MODDIR/calls"
        if retry_pending_kin_apk; then exit 89; fi
        test -f "$marker" && test -s "$pending"
        state=absent
        retry_pending_kin_apk
        retry_pending_kin_apk
        test "$(cat "$MODDIR/calls")" = '-R' && test ! -e "$marker" && test ! -e "$pending"
        ;;
    copy_failure)
        state=unavailable
        cp() { return 1; }
        if install_cts_apk; then exit 90; fi
        test ! -e "$marker" && test ! -e "$pending"
        ;;
esac
'''
        for case in ("older", "same", "newer", "unknown", "bad_metadata", "fresh",
                     "signature_failure", "update_failure", "queued", "copy_failure"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as temp:
                (Path(temp) / "Kin.apk").write_bytes(b"fixture APK")
                if case != "fresh":
                    code = "20208bad" if case == "bad_metadata" else "20208"
                    (Path(temp) / "module.prop").write_text(f"appVersionCode={code}\n")
                subprocess.run(["sh", "-c", functions + script, "test", temp, case],
                               check=True, timeout=5)

    def test_uninstaller_preserves_user_data_and_other_modules(self):
        source = (ROOT / "magisk/uninstall.sh").read_text(encoding="utf-8")
        self.assertNotIn("rm -rf", source)
        self.assertNotIn("/data/adb/modules/", source)
        self.assertNotIn("/Android/qinghe/", source)
        self.assertNotIn("/dev/opgce", source)

    def test_uninstall_signals_only_owned_processes_keeper_first(self):
        source = (ROOT / "magisk/uninstall.sh").read_text(encoding="utf-8")
        self.assertNotIn("pkill", source)
        for mode in ('normal', 'stuck'):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as temp:
                self.run_uninstall_process_fixture(source, Path(temp), mode)

    def run_uninstall_process_fixture(self, source, root, mode):
        mod = root / "module Kin"
        mod.mkdir()
        (mod / "service.sh").touch()
        proc = root / "proc"
        proc.mkdir()

        def process(pid, exe, *argv):
            entry = proc / str(pid)
            entry.mkdir()
            (entry / "exe").symlink_to(exe)
            (entry / "cwd").symlink_to(mod)
            (entry / "stat").write_text(f"{pid} (a ) name) S {'0 ' * 18}100 0\n")
            (entry / "cmdline").write_bytes(os.fsencode("\0".join(argv) + "\0"))

        service = str(mod / "service.sh")
        process(101, "/system/bin/mksh", "/system/bin/sh", service)
        process(102, "/system/bin/mksh", "/system/bin/sh", str(mod / "uninstall.sh"), service)
        process(103, "/system/bin/mksh", "/system/bin/sh", "-c", service)
        process(104, "/system/bin/mksh", "/system/bin/sh", service + ".old")
        process(105, "/some/launcher", "/system/bin/sh", service)
        process(106, "/data/adb/ksu/bin/busybox", "busybox", "sh", "./service.sh")
        process(107, "/system/bin/mksh", "sh", service)  # inherited by legacy child
        process(108, "/system/bin/mksh", "sh", str(root / "KinOther/service.sh"))
        process(109, "/data/adb/magisk/busybox", "vi", service)
        process(110, "/data/adb/magisk/busybox", "busybox", "vi", service)
        process(111, "/system/bin/toybox", "cat", service)
        process(201, str(mod / "Kinetic") + " (deleted)", str(mod / "Kinetic"))
        process(202, str(root / "other/Kinetic"), str(mod / "Kinetic"))
        process(203, str(mod / "Kinetic"), str(mod / "Kinetic"))

        script = root / "uninstall.sh"
        # Run the real stop block, with a fake proc tree and no Android commands or signals.
        stop = source.split('log_msg "开始卸载清理..."', 1)[1].split('remove_owned_vtools()', 1)[0]
        funcs = source.split('kinetic_start_time() {', 1)[1].split('log_msg "开始卸载清理..."', 1)[0]
        script.write_text(r'''
MODDIR="$1"
proc="$2"
kill() {
    printf '%s %s\n' "$1" "$2"
    case "$1:$2" in
        -TERM:203|-KILL:106|-KILL:201) rm "$fixture/$2/exe" ;;
        -KILL:107) [ "$mode" = stuck ] || rm "$fixture/$2/exe" ;;
    esac
}
sleep() {
    # PID 101 was recycled with the same argv before escalation, then exits.
    case "$sleeps" in
        0) printf '101 (recycled) S %s200 0\n' '0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 ' > "$fixture/101/stat" ;;
        1) rm "$fixture/101/exe" ;;
    esac
    sleeps=$((sleeps + 1))
}
log_msg() { printf '%s\n' "$*"; }
fixture="$proc"
mode="$3"
sleeps=0
''' + 'kinetic_start_time() {' + funcs + stop.replace('/proc/', '"$fixture"/'), encoding="utf-8")
        # Android mksh / BusyBox ash support read -d for NUL-separated argv.
        # Ubuntu /bin/sh is dash, which does not; use bash for this host-only fixture.
        run = subprocess.run(["bash", str(script), str(mod), str(proc), mode],
                             check=True, timeout=5, capture_output=True, text=True)
        daemon = ['-TERM 201', '-TERM 203', '-KILL 201'] if mode == 'normal' else [
            '未确认监督器退出，跳过守护终止以避免重启竞争']
        self.assertEqual(run.stdout.splitlines(), [
            '-TERM 101', '-TERM 106', '-TERM 107', '-KILL 106', '-KILL 107', *daemon,
        ])

    def test_shipped_compat_bridge_preserves_auto_and_manual_switching(self):
        source = (ROOT / "magisk/vtools/powercfg.sh").read_text(encoding="utf-8")
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            script = root / "powercfg.sh"
            script.write_text(source.replace('dir=/sdcard/Android/Kin', 'dir=' + shlex.quote(temp)),
                              encoding="utf-8")
            mode = root / "mode.txt"
            audit = root / "mode-bridge.log"

            def request(arg):
                subprocess.run(["sh", str(script), arg], check=True, timeout=5)

            mode.write_bytes(b'\xef\xbb\xbf  AuTo \r\n')
            original = (mode.read_bytes(), mode.stat().st_ino, mode.stat().st_mtime_ns)
            for arg in ('powersave', 'balance', 'performance', 'fast', 'init', 'pedestal', 'auto'):
                request(arg)
                self.assertEqual((mode.read_bytes(), mode.stat().st_ino, mode.stat().st_mtime_ns), original)
            self.assertIn('action=blocked current=auto requested=performance', audit.read_text())
            mtime = audit.stat().st_mtime_ns
            request('pedestal')
            self.assertEqual(audit.stat().st_mtime_ns, mtime)
            mode.write_text('balance\n')  # explicit change by the App
            request('fast')
            self.assertEqual(mode.read_text(), 'fast\n')
            request('init')
            self.assertEqual(mode.read_text(), 'balance\n')
            self.assertEqual(list(root.glob('*.tmp')), [])

    def test_uninstaller_only_removes_owned_vtools(self):
        source = (ROOT / "magisk/uninstall.sh").read_text(encoding="utf-8")
        start = source.index("remove_owned_vtools() {")
        end = source.index("\n}\n", start) + 3
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            original = root / "original.sh"
            target = root / "powercfg.sh"
            original.write_text("Kin")
            for content in ("Other module", "Kin"):
                target.write_text(content)
                subprocess.run(["bash", "-c", 'un_chattr_file() { :; };\n' +
                                source[start:end] + '\nremove_owned_vtools "$1" "$2"',
                                "test", target.as_posix(), original.as_posix()], check=True)
                self.assertEqual(target.exists(), content != "Kin")

    def test_release_requires_host_tests(self):
        source = (ROOT / ".github/workflows/build.yml").read_text(encoding="utf-8")
        for job in ("bundle", "rolling-release"):
            body = source.split("\n  " + job + ":", 1)[1].split("\n  #", 1)[0]
            self.assertIn("needs: [build, host-tests]", body)

    def test_service_does_not_write_cpuset(self):
        source = (ROOT / "magisk/service.sh").read_text(encoding="utf-8")
        self.assertNotIn("set_cpuset", source)
        self.assertNotIn("/dev/cpuset/", source)
        self.assertIn('nohup "$CTS_BIN"', source)
        self.assertIn('is_base "$m"', source)

    def test_kinetic_start_lock_is_shared_and_exclusive(self):
        if not (ROOT / "magisk/kinetic_lock.sh").exists():
            self.skipTest("magisk/kinetic_lock.sh 已于 261110-r3 移除（Ktwo 决定），启动互斥锁不再随模块发布")
        service = (ROOT / "magisk/service.sh").read_text(encoding="utf-8")
        action = (ROOT / "magisk/action.sh").read_text(encoding="utf-8")
        self.assertIn("kinetic_lock.sh", service)
        self.assertIn("kinetic_lock.sh", action)
        self.assertNotIn("rm -rf", (ROOT / "magisk/kinetic_lock.sh").read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory() as temp:
            env = {"KIN_DIR": temp}
            script = r'''
set -eu
. "$1"
dir="$2"
kinetic_lock_acquire "$dir"
# 同一进程再次获取必须失败(锁还在)。
if kinetic_lock_acquire "$dir"; then
    echo "second acquire succeeded" >&2
    exit 1
fi
kinetic_lock_release "$dir"
mkdir "$dir/.kinetic.start.d"
echo 999999 > "$dir/.kinetic.start.d/pid"
kinetic_lock_acquire "$dir"
# 活着的 pid 配上过期时间戳(重启后 pid 被复用)也必须能抢走, 否则守护再也拉不起来。
kinetic_lock_release "$dir"
mkdir "$dir/.kinetic.start.d"
echo "$$ 0" > "$dir/.kinetic.start.d/pid"
kinetic_lock_acquire "$dir"
kinetic_lock_release "$dir"
test ! -d "$dir/.kinetic.start.d"
'''
            subprocess.run(["bash", "-c", script, "test",
                            str(ROOT / "magisk/kinetic_lock.sh"), temp],
                           check=True, env={**os.environ, **env})

    def run_uninstall(self, fail_copy=False):
        source = (ROOT / "magisk/uninstall.sh").read_text(encoding="utf-8")
        start = source.index("if [ -d /storage/emulated/0/Android/Kin ]; then")
        end = source.index('log_msg "════════', start)
        with tempfile.TemporaryDirectory() as temp:
            parent = Path(temp) / "Android"
            data = parent / "Kin"
            data.mkdir(parents=True)
            payload = '{"mode":"powersave"}'
            (data / "config.json").write_text(payload, encoding="utf-8")
            (data / "settings.json").write_text('{"custom":true}')
            (data / "auto_state.txt").write_text("learned-state")
            script = source[start:end].replace(
                "/storage/emulated/0/Android", parent.as_posix())
            mocks = "log_msg() { :; };\n"
            if fail_copy:
                mocks += "cp() { return 1; };\n"
            subprocess.run(["bash", "-c", mocks + script], check=True)
            if fail_copy:
                self.assertEqual((data / "config.json").read_text(), payload)
            else:
                self.assertEqual((data / "config.json").read_text(), payload)
                self.assertEqual((parent / "Kin-config.json.bak").read_text(), payload)
            self.assertEqual((data / "settings.json").read_text(), '{"custom":true}')
            self.assertEqual((data / "auto_state.txt").read_text(), "learned-state")

    def run_config_install(self, existing, fail_copy=False):
        source = (ROOT / "magisk/customize.sh").read_text(encoding="utf-8")
        start = source.index('    command -v chattr', source.index('# ── 运行数据文件'))
        end = source.index('    [ -f "$CTS_DIR/mode.txt" ]', start)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "config").mkdir()
            default = root / "default.json"
            default.write_text('{"factory":true}')
            config = root / "config.json"
            if existing:
                config.write_text('{"custom":true}')
            mocks = 'ui_print() { :; }; chattr() { :; };\n'
            if fail_copy:
                mocks += 'cp() { return 1; };\n'
            subprocess.run(["bash", "-c", mocks +
                            'CTS_DIR="$1"; MODPATH="$1"; SRC_CFG="$1/default.json";\n' +
                            source[start:end], "test", root.as_posix()], check=True)
            if existing:
                self.assertEqual(config.read_text(), '{"custom":true}')
            elif fail_copy:
                self.assertFalse(config.exists())
            else:
                self.assertEqual(config.read_text(), default.read_text())

    def test_config_upgrade_preserves_customization(self):
        self.run_config_install(existing=True)

    def test_config_upgrade_copy_failure_preserves_customization(self):
        self.run_config_install(existing=True, fail_copy=True)

    def test_config_first_install(self):
        self.run_config_install(existing=False)

    def test_config_first_install_copy_failure(self):
        self.run_config_install(existing=False, fail_copy=True)

    def test_uninstall_backup_survives(self):
        self.run_uninstall()

    def test_uninstall_copy_failure_preserves_data(self):
        self.run_uninstall(fail_copy=True)

    def test_install_permissions(self):
        source = (ROOT / "magisk/customize.sh").read_text(encoding="utf-8")
        self.assertNotIn("0777", source)
        start = source.index("set_module_permissions() {")
        end = source.index("\n}\n", start) + 3
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "vtools").mkdir()
            for name in ("Kinetic", "service.sh", "module.prop", "vtools/powercfg.sh"):
                (root / name).write_text("test")
            subprocess.run(["bash", "-c", source[start:end] +
                            '\nMODPATH="$1"; set_module_permissions', "test",
                            root.as_posix()], check=True)
            if os.name != "nt":
                for name in ("Kinetic", "service.sh", "vtools/powercfg.sh"):
                    self.assertEqual((root / name).stat().st_mode & 0o777, 0o755)
                self.assertEqual((root / "module.prop").stat().st_mode & 0o777, 0o644)
                self.assertEqual((root / "vtools").stat().st_mode & 0o777, 0o755)


if __name__ == "__main__":
    unittest.main()
