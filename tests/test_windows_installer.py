import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class WindowsInstallerTests(unittest.TestCase):
    def test_update_has_staging_backup_and_startup_recovery(self):
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        self.assertIn('"$INSTDIR.__SCrip_stage"', script)
        self.assertIn('"$INSTDIR.__SCrip_backup"', script)
        self.assertIn('"$INSTDIR.__SCrip_marker"', script)
        self.assertIn('Function .onInstFailed', script)
        self.assertIn('Function RestorePrevious', script)
        self.assertIn('_?=$INSTDIR', script)
        self.assertIn('InstallDirRegKey HKCU "${UNKEY}" "InstallLocation"', script)
        recovery = script.split("Function RecoverInterruptedUpdate", 1)[1].split("FunctionEnd", 1)[0]
        self.assertIn('"$WINDIR\\Sysnative\\robocopy.exe" "$BackupDir" "$INSTDIR" /MIR', recovery)

    def test_uninstall_only_removes_manifest_entries_and_empty_directories(self):
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        uninstall = script.split('Section "Uninstall"', 1)[1]
        self.assertIn('!include "${FILELIST}"', uninstall)
        self.assertIn('RMDir "$INSTDIR"', uninstall)
        self.assertNotIn("RMDir /r", uninstall)

    def test_package_manifest_rejects_symlinks_and_uses_stable_order(self):
        package = (ROOT / "packaging/windows/package.py").read_text(encoding="utf-8")
        self.assertIn("item.is_symlink()", package)
        self.assertIn(".casefold(), reverse=True", package)
        self.assertIn('command = "RMDir" if item.is_dir() else "Delete"', package)

    def test_windows_workflow_runs_real_nsis_integration(self):
        workflow = (ROOT / ".github/workflows/windows-installer-test.yml").read_text(encoding="utf-8")
        self.assertIn("windows-2022", workflow)
        self.assertIn("tests/windows_installer_integration.ps1", workflow)
        self.assertIn("pull_request:", workflow)
        self.assertIn("workflow_dispatch:", workflow)

    def test_unmarked_leftovers_from_interrupted_install_are_cleaned(self):
        # An interrupted first install leaves stage/backup without a marker;
        # that state must be cleaned up, not abort every later install.
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        self.assertIn('IfFileExists "$Marker" 0 recover_unmarked', script)
        recovery = script.split("Function RecoverInterruptedUpdate", 1)[1].split("FunctionEnd", 1)[0]
        unmarked = recovery.split("recover_unmarked:", 1)[1]
        self.assertIn('RMDir /r "$StageDir"', unmarked)
        self.assertIn('RMDir /r "$BackupDir"', unmarked)
        self.assertIn('Delete "$Marker"', unmarked)
        self.assertIn("recover_unmarked_cleaned", unmarked)

    def test_empty_marker_and_missing_backup_do_not_brick_install(self):
        # Real-world wreckage: a zero-byte marker (setup died before flushing
        # it), a staged payload and no backup copy. Recovery must discard
        # the leftovers and let the new setup proceed, not abort forever.
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        recovery = script.split("Function RecoverInterruptedUpdate", 1)[1].split("FunctionEnd", 1)[0]
        self.assertIn('StrCmp $5 "" recover_unmarked', recovery)
        self.assertIn('IfFileExists "$BackupDir\\*.*" 0 recover_unmarked', recovery)

    def test_staging_error_check_ignores_stale_error_flag(self):
        # FileRead of an empty marker sets the NSIS error flag (EOF); without
        # ClearErrors the IfErrors after File /r staging aborts a good payload.
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        self.assertIn('ClearErrors\n  File /r "${PAYLOAD}\\*"', script)

    def test_only_running_process_exit_code_blocks_install(self):
        # Only PowerShell exit 42 (app running) may block; an unavailable
        # check (e.g. "error") must not loop the Retry prompt forever.
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        check_closed = script.split("!macro CheckClosed", 1)[1].split("!macroend", 1)[0]
        self.assertIn('StrCmp $0 "42" 0 check_closed_unknown', check_closed)
        self.assertIn("check_closed_wait", check_closed)
        self.assertNotIn('StrCmp $0 "0" check_closed_done check_closed_prompt', check_closed)

    def test_failure_paths_explain_and_report_error_level(self):
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        for label in ("preexisting_stage_abort", "staging_failed_abort",
                      "backup_failed_abort", "new_copy_failed_abort",
                      "marker_failed_abort", "recover_unmarked_abort"):
            self.assertIn(f"  {label}:", script)
        self.assertIn("Не удалось очистить временные каталоги", script)
        self.assertIn("Не удалось распаковать файлы приложения", script)
        self.assertIn("Не удалось создать резервную копию", script)

    def test_commit_marker_records_installed_name_and_version(self):
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        self.assertIn('FileWrite $4 "Sange$\\r$\\n${APP_VERSION}$\\r$\\n"', script)
        recovery = script.split("Function RecoverInterruptedUpdate", 1)[1].split("FunctionEnd", 1)[0]
        committed = recovery.split("recovery_committed:", 1)[1]
        self.assertIn("!insertmacro WriteInstallMetadata", committed)

    def test_installer_version_has_single_source(self):
        script = (ROOT / "packaging/windows/installer.nsi").read_text(encoding="utf-8")
        self.assertIn('!define APP_VERSION "2.3.1"', script)
        self.assertIn('VIProductVersion "${APP_VERSION}.0"', script)
        self.assertNotIn('VIProductVersion "2.3.1.0"', script)

    def test_windows_updater_exits_app_before_setup(self):
        # The setup cannot replace files of the running app, and closing the
        # window only hides Sange to the tray; the updater must quit fully.
        updates = (ROOT / "src/soundcloudupdates.cpp").read_text(encoding="utf-8")
        installer = updates.split("void SoundCloud::startUpdateInstaller()", 1)[1]
        windows = installer.split("#elif defined(Q_OS_WIN)", 1)[1].split("#elif defined(Q_OS_MACOS)", 1)[0]
        self.assertIn("QTimer::singleShot(0, this, [] { QCoreApplication::quit(); })", windows)


if __name__ == "__main__":
    unittest.main()
