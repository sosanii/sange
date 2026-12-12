!include "FileFunc.nsh"
Unicode true
RequestExecutionLevel user
ManifestDPIAware true
!include "MUI2.nsh"
!include "x64.nsh"
!define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\SCrip"
!define APP_VERSION "2.3.1"
!macro TestTrace MESSAGE
  !ifdef TEST_INSTALL_DIR
    FileOpen $9 "${TEST_INSTALL_DIR}.trace" a
    FileSeek $9 0 END
    FileWrite $9 "${MESSAGE}|$INSTDIR$\r$\n"
    FileClose $9
  !endif
!macroend

; Accept legacy payloads for old-version migration fixtures.
!if /FileExists "${PAYLOAD}\sange.exe"
!define APP_EXE "sange.exe"
!else
!define APP_EXE "SCrip.exe"
!endif
Name "Sange"
OutFile "${OUTPUT}"
!ifdef TEST_INSTALL_DIR
InstallDir "${TEST_INSTALL_DIR}"
!else
InstallDir "$LOCALAPPDATA\Programs\SCrip"
InstallDirRegKey HKCU "${UNKEY}" "InstallLocation"
!endif
BrandingText "Sange"
SetCompressor /SOLID lzma
Icon "app.ico"
VIProductVersion "${APP_VERSION}.0"
VIAddVersionKey /LANG=1049 "ProductName" "Sange"
VIAddVersionKey /LANG=1049 "FileDescription" "Установка Sange"
VIAddVersionKey /LANG=1049 "FileVersion" "${APP_VERSION}"
VIAddVersionKey /LANG=1049 "LegalCopyright" "Copyright (c) 2026 sykia"
!define MUI_ICON "app.ico"
!define MUI_UNICON "app.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "welcome.bmp"
!define MUI_WELCOMEPAGE_TITLE "Установить Sange"
!define MUI_WELCOMEPAGE_TEXT "Ваша музыка из SoundCloud на компьютере.$\r$\n$\r$\nПриложение установится для текущего пользователя. Ярлыки появятся в меню «Пуск» и на рабочем столе."
!define MUI_WELCOMEPAGE_BUTTON "Установить"
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_TITLE "Sange установлен"
!define MUI_FINISHPAGE_TEXT "Откройте приложение и войдите в свой аккаунт SoundCloud."
!define MUI_FINISHPAGE_RUN "$INSTDIR\${APP_EXE}"
!define MUI_FINISHPAGE_RUN_TEXT "Открыть Sange"
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "Russian"

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_OK|MB_ICONSTOP "Для Sange требуется 64-разрядная Windows."
    Abort
  ${EndIf}
FunctionEnd

Function un.onInit
  ReadRegStr $INSTDIR HKCU "${UNKEY}" "InstallLocation"
  StrCmp $INSTDIR "" 0 un_init_done
  StrCpy $INSTDIR "$EXEDIR"
  un_init_done:
FunctionEnd

!macro CheckClosed
  StrCpy $7 0
  check_closed_retry:
  nsExec::Exec '"$SYSDIR\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -NonInteractive -Command "if (Get-Process -Name SCrip,sange -ErrorAction SilentlyContinue) { exit 42 } else { exit 0 }"'
  Pop $0
  !insertmacro TestTrace "process_check=$0"
  StrCmp $0 "0" check_closed_done check_closed_running
  check_closed_running:
  StrCmp $0 "42" 0 check_closed_unknown
  ; The application may still be exiting (e.g. it quit right after launching
  ; this setup). Wait briefly before asking the user to close it.
  IntCmp $7 30 check_closed_prompt check_closed_wait check_closed_prompt
  check_closed_wait:
  IntOp $7 $7 + 1
  Sleep 100
  Goto check_closed_retry
  check_closed_prompt:
  StrCpy $7 0
  IfSilent check_closed_abort
  MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "Закройте Sange (включая значок в трее), затем нажмите «Повторить»." IDRETRY check_closed_retry
  check_closed_abort:
  SetErrorLevel 2
  Quit
  check_closed_unknown:
  ; The check itself is unavailable (e.g. PowerShell blocked by policy).
  ; Only exit code 42 proves the application is running; anything else must
  ; not loop forever. If the app really is running, the file copy below
  ; fails and the transaction rollback reports the real problem.
  !insertmacro TestTrace "process_check_unknown=$0"
  check_closed_done:
!macroend

Var BackupDir
Var StageDir
Var Marker
Var RecoveryReady
Var HadPrevious
Var PreviousName
Var PreviousVersion
Var PreviousExe

; Writes shortcuts and registration for $PreviousName/$PreviousExe/$PreviousVersion.
!macro WriteInstallMetadata
  Delete "$SMPROGRAMS\SCrip.lnk"
  Delete "$SMPROGRAMS\Sange.lnk"
  CreateShortcut "$SMPROGRAMS\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  Delete "$DESKTOP\SCrip.lnk"
  Delete "$DESKTOP\Sange.lnk"
  CreateShortcut "$DESKTOP\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "$PreviousName"
  WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "$PreviousVersion"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe" _?=$INSTDIR'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
  WriteRegStr HKCU "Software\Classes\scrip" "" "URL:Sange"
  WriteRegStr HKCU "Software\Classes\scrip" "URL Protocol" ""
  WriteRegStr HKCU "Software\Classes\scrip\DefaultIcon" "" "$INSTDIR\$PreviousExe,0"
  WriteRegStr HKCU "Software\Classes\scrip\shell\open\command" "" '$\"$INSTDIR\$PreviousExe$\" $\"%1$\"'
!macroend

Function FindPreviousExe
  StrCpy $PreviousExe "SCrip.exe"
  IfFileExists "$INSTDIR\sange.exe" 0 +2
  StrCpy $PreviousExe "sange.exe"
FunctionEnd

Function RecoverInterruptedUpdate
  !insertmacro TestTrace "recover_fn"
  IfFileExists "$Marker" 0 recover_unmarked
  !insertmacro TestTrace "recover_marker_found"
  ClearErrors
  FileOpen $4 "$Marker" r
  IfErrors recovery_restore
  FileRead $4 $5
  FileRead $4 $PreviousName
  FileRead $4 $PreviousVersion
  StrCpy $PreviousName $PreviousName -2
  StrCpy $PreviousVersion $PreviousVersion -2
  StrCmp $PreviousName "Sange" +2
  StrCpy $PreviousName "SCrip"
  FileClose $4
  ; An empty marker means the creating setup died before flushing it (seen
  ; in the wild: a zero-byte marker next to a staged payload and no backup).
  ; Nothing was committed, so there is no transaction to resume: clean up
  ; like the unmarked case instead of aborting every later install.
  StrCmp $5 "" recover_unmarked
  StrCmp $5 "COMMIT$\r$\n" recovery_committed recovery_restore
  recovery_committed:
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  IfFileExists "$BackupDir\*.*" recovery_failed
  Delete "$Marker"
  ; The new version is already copied, but the old uninstaller removed the
  ; shortcuts and registration before the interruption, and this setup may
  ; have died before recreating them. Restore the metadata for the copied
  ; executable so the committed install is usable as-is.
  Call FindPreviousExe
  IfFileExists "$INSTDIR\$PreviousExe" 0 recovery_done
  StrCmp $PreviousExe "sange.exe" 0 +2
  StrCpy $PreviousName "Sange"
  StrCmp $PreviousName "Sange" +2
  StrCpy $PreviousName "SCrip"
  StrCmp $PreviousVersion "" 0 +2
  StrCpy $PreviousVersion "${APP_VERSION}"
  !insertmacro WriteInstallMetadata
  Goto recovery_done
  recovery_restore:
  ; A prior setup was interrupted after taking its recovery copy. If that
  ; copy no longer exists there is nothing to restore; aborting would brick
  ; all later installs, so discard the leftovers and let this setup proceed
  ; as a fresh transaction over whatever is currently in $INSTDIR.
  IfFileExists "$BackupDir\*.*" 0 recover_unmarked
  ClearErrors
  ExecWait '"$WINDIR\Sysnative\robocopy.exe" "$BackupDir" "$INSTDIR" /MIR /COPY:DAT /R:3 /W:1' $0
  IfErrors recovery_failed
  !insertmacro TestTrace "recover_robocopy_started"
  IntCmp $0 8 recovery_failed recovery_recovered recovery_failed
  recovery_recovered:
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  IfFileExists "$BackupDir\*.*" recovery_failed
  Delete "$Marker"
  Call FindPreviousExe
  Delete "$SMPROGRAMS\SCrip.lnk"
  Delete "$SMPROGRAMS\Sange.lnk"
  CreateShortcut "$SMPROGRAMS\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  Delete "$DESKTOP\SCrip.lnk"
  Delete "$DESKTOP\Sange.lnk"
  CreateShortcut "$DESKTOP\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "$PreviousName"
  WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "$PreviousVersion"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe" _?=$INSTDIR'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
  WriteRegStr HKCU "Software\Classes\scrip" "" "URL:Sange"
  WriteRegStr HKCU "Software\Classes\scrip" "URL Protocol" ""
  WriteRegStr HKCU "Software\Classes\scrip\DefaultIcon" "" "$INSTDIR\$PreviousExe,0"
  WriteRegStr HKCU "Software\Classes\scrip\shell\open\command" "" '$\"$INSTDIR\$PreviousExe$\" $\"%1$\"'

  Goto recovery_done
  recovery_failed:
  !insertmacro TestTrace "recover_failed"
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP "Не удалось восстановить предыдущую версию приложения. Файлы восстановления сохранены в $BackupDir."
  Abort
  recover_unmarked:
  ; No (readable) marker: a previous transaction died before committing, so
  ; it never finished replacing $INSTDIR. The stage/backup siblings are our
  ; own temporary copies; discarding them (and any empty marker) is safe and
  ; is required, otherwise an interrupted install bricks every later install
  ; with a silent abort.
  !insertmacro TestTrace "recover_unmarked"
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  Delete "$Marker"
  IfFileExists "$StageDir\*.*" recover_unmarked_failed
  IfFileExists "$BackupDir\*.*" recover_unmarked_failed
  !insertmacro TestTrace "recover_unmarked_cleaned"
  Goto recovery_done
  recover_unmarked_failed:
  !insertmacro TestTrace "recover_unmarked_failed"
  SetErrorLevel 2
  IfSilent recover_unmarked_abort
  MessageBox MB_OK|MB_ICONSTOP "Не удалось очистить временные каталоги предыдущей установки:$\r$\n$\r$\n$StageDir$\r$\n$BackupDir$\r$\n$\r$\nЗакройте Sange (включая значок в трее), удалите эти каталоги вручную и запустите установку снова."
  recover_unmarked_abort:
  Abort
  recovery_done:
FunctionEnd

Function RestorePrevious
  StrCmp $RecoveryReady 1 0 restore_done
  ClearErrors
  ExecWait '"$WINDIR\Sysnative\robocopy.exe" "$BackupDir" "$INSTDIR" /MIR /COPY:DAT /R:3 /W:1' $0
  !insertmacro TestTrace "rollback_copy_exit=$0"
  IfErrors restore_failed
  IntCmp $0 8 restore_failed restore_cleanup restore_failed
  restore_failed:
  SetErrorLevel 3
  MessageBox MB_OK|MB_ICONSTOP "Не удалось восстановить предыдущую версию. Резервная копия сохранена в $BackupDir."
  Abort
  restore_cleanup:
  RMDir /r "$BackupDir"
  IfFileExists "$BackupDir\*.*" restore_cleanup_pending
  Delete "$Marker"
  RMDir /r "$StageDir"
  StrCpy $RecoveryReady 0
  StrCmp $HadPrevious 1 0 restore_done
  Call FindPreviousExe
  Delete "$SMPROGRAMS\SCrip.lnk"
  Delete "$SMPROGRAMS\Sange.lnk"
  CreateShortcut "$SMPROGRAMS\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  Delete "$DESKTOP\SCrip.lnk"
  Delete "$DESKTOP\Sange.lnk"
  CreateShortcut "$DESKTOP\$PreviousName.lnk" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "$PreviousName"
  WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "$PreviousVersion"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\$PreviousExe"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe" _?=$INSTDIR'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
  WriteRegStr HKCU "Software\Classes\scrip" "" "URL:Sange"
  WriteRegStr HKCU "Software\Classes\scrip" "URL Protocol" ""
  WriteRegStr HKCU "Software\Classes\scrip\DefaultIcon" "" "$INSTDIR\$PreviousExe,0"
  WriteRegStr HKCU "Software\Classes\scrip\shell\open\command" "" '$\"$INSTDIR\$PreviousExe$\" $\"%1$\"'

  Goto restore_done
  restore_cleanup_pending:
  RMDir /r "$StageDir"
  StrCpy $RecoveryReady 0
  restore_done:
FunctionEnd

Function .onInstFailed
  Call RestorePrevious
FunctionEnd

Section
  !insertmacro CheckClosed
  StrCpy $BackupDir "$INSTDIR.__SCrip_backup"
  StrCpy $StageDir "$INSTDIR.__SCrip_stage"
  StrCpy $Marker "$INSTDIR.__SCrip_marker"
  StrCpy $RecoveryReady 0
  StrCpy $HadPrevious 0
  Call RecoverInterruptedUpdate
  IfFileExists "$Marker" preexisting_backup
  ; Recovery above already discards unmarked/empty-marker leftovers; reaching
  ; this abort means that cleanup failed (e.g. files locked by antivirus).
  IfFileExists "$BackupDir\*.*" preexisting_backup
  CreateDirectory "$BackupDir"
  Goto begin_transaction
  preexisting_backup:
  !insertmacro TestTrace "preexisting_backup"
  SetErrorLevel 2
  IfSilent preexisting_abort
  MessageBox MB_OK|MB_ICONSTOP "Временные каталоги предыдущей установки не удалось очистить:$\r$\n$\r$\n$BackupDir$\r$\n$StageDir$\r$\n$\r$\nЗакройте Sange (включая значок в трее), удалите эти каталоги вручную и запустите установку снова."
  preexisting_abort:
  Abort
  begin_transaction:
  ; A nonempty stage here means recovery could not delete it (locked files).
  IfFileExists "$StageDir\*.*" preexisting_stage
  CreateDirectory "$StageDir"
  SetOutPath "$StageDir"
  ; Extraction success must be judged by this File command alone: earlier
  ; probes (e.g. FileRead EOF on an empty recovery marker) set the error
  ; flag and would otherwise abort a perfectly staged payload.
  ClearErrors
  File /r "${PAYLOAD}\*"
  !insertmacro TestTrace "payload_staged"
  IfErrors staging_failed
  ; Keep an exact copy until the new payload and metadata are installed.
  IfFileExists "$INSTDIR\*.*" 0 no_previous_files
  ClearErrors
  ExecWait '"$WINDIR\Sysnative\robocopy.exe" "$INSTDIR" "$BackupDir" /E /COPY:DAT /R:3 /W:1' $0
  !insertmacro TestTrace "backup_copy_exit=$0"
  IfErrors backup_failed
  IntCmp $0 8 backup_failed backup_ready backup_failed
  backup_failed:
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  SetErrorLevel 2
  IfSilent backup_failed_abort
  MessageBox MB_OK|MB_ICONEXCLAMATION "Не удалось создать резервную копию предыдущей версии. Закройте Sange (включая значок в трее), проверьте антивирус и свободное место на диске, затем повторите установку."
  backup_failed_abort:
  Abort
  backup_ready:
  ReadRegStr $PreviousName HKCU "${UNKEY}" "DisplayName"
  StrCmp $PreviousName "Sange" +2
  StrCpy $PreviousName "SCrip"
  ReadRegStr $PreviousVersion HKCU "${UNKEY}" "DisplayVersion"
  ClearErrors
  FileOpen $4 "$Marker" w
  IfErrors marker_failed
  FileWrite $4 "SCrip update in progress$\r$\n"
  FileWrite $4 "$PreviousName$\r$\n$PreviousVersion$\r$\n"
  FileClose $4
  StrCpy $RecoveryReady 1
  StrCpy $HadPrevious 1
  Goto remove_previous
  no_previous_files:
  StrCpy $RecoveryReady 1
  remove_previous:
  IfFileExists "$INSTDIR\Uninstall.exe" 0 copy_staged
  ClearErrors
  ExecWait '"$INSTDIR\Uninstall.exe" /S _?=$INSTDIR' $0
  !insertmacro TestTrace "old_uninstall_exit=$0"
  StrCmp $0 0 uninstall_exit_ok old_uninstall_exit_failed
  uninstall_exit_ok:
  ; A just-written executable can stay locked briefly by antivirus scanning;
  ; give the pending deletion a short chance before treating the old
  ; uninstaller as failed and rolling back.
  StrCpy $8 10
  old_uninstall_retry:
  IfFileExists "$INSTDIR\SCrip.exe" old_uninstall_remains
  IfFileExists "$INSTDIR\sange.exe" old_uninstall_remains
  Goto uninstall_ok
  old_uninstall_remains:
  IntOp $8 $8 - 1
  IntCmp $8 0 old_uninstall_delay old_uninstall_file_remains old_uninstall_file_remains
  old_uninstall_delay:
  Sleep 500
  Goto old_uninstall_retry
  old_uninstall_exit_failed:
  !ifdef TEST_INSTALL_DIR
    FileOpen $8 "${TEST_INSTALL_DIR}.failure" w
    FileWrite $8 "uninstaller exit=$0$\r$\n"
    FileClose $8
  !endif
  Goto old_uninstall_restore
  old_uninstall_file_remains:
  !ifdef TEST_INSTALL_DIR
    FileOpen $8 "${TEST_INSTALL_DIR}.failure" w
    FileWrite $8 "uninstaller left SCrip.exe; result=$0$\r$\n"
    FileClose $8
  !endif
  old_uninstall_restore:
  Call RestorePrevious
  SetErrorLevel 2
  IfSilent old_uninstall_abort
  MessageBox MB_OK|MB_ICONEXCLAMATION "Не удалось завершить удаление предыдущей версии; выполнена попытка её восстановления. Закройте Sange (включая значок в трее) и повторите установку."
  old_uninstall_abort:
  Abort
  uninstall_ok:
  !ifdef TEST_PAUSE_AFTER_UNINSTALL
    IfFileExists "$INSTDIR.__SCrip_test_pause" 0 test_pause_done
    !insertmacro TestTrace "test_pause_entered"
    test_pause_wait:
    IfFileExists "$INSTDIR.__SCrip_test_pause" 0 test_pause_done
    Sleep 100
    Goto test_pause_wait
    test_pause_done:
  !endif
  Goto copy_staged
  copy_staged:
  ClearErrors
  ExecWait '"$WINDIR\Sysnative\robocopy.exe" "$StageDir" "$INSTDIR" /E /COPY:DAT /R:3 /W:1' $0
  !insertmacro TestTrace "payload_copy_exit=$0"
  IfErrors new_copy_failed
  !insertmacro TestTrace "payload_copy_exit=$0"
  IntCmp $0 8 new_copy_failed write_new_uninstaller new_copy_failed
  new_copy_failed:
  !insertmacro TestTrace "new_copy_failed"
  Call RestorePrevious
  SetErrorLevel 2
  IfSilent new_copy_failed_abort
  MessageBox MB_OK|MB_ICONEXCLAMATION "Не удалось установить файлы приложения; выполнена попытка восстановления предыдущей версии. Закройте Sange (включая значок в трее), проверьте антивирус и свободное место на диске, затем повторите установку."
  new_copy_failed_abort:
  Abort
  write_new_uninstaller:
  SetOutPath "$INSTDIR"
  ClearErrors
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  IfErrors new_copy_failed
  ClearErrors
  FileOpen $4 "$Marker" w
  IfErrors new_copy_failed
  FileWrite $4 "COMMIT$\r$\n"
  FileWrite $4 "Sange$\r$\n${APP_VERSION}$\r$\n"
  FileClose $4
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  IfFileExists "$BackupDir\*.*" commit_cleanup_pending
  Delete "$Marker"
  commit_cleanup_pending:
  StrCpy $RecoveryReady 0
  Goto install_shortcuts
  marker_failed:
  !insertmacro TestTrace "marker_failed"
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  SetErrorLevel 2
  IfSilent marker_failed_abort
  MessageBox MB_OK|MB_ICONEXCLAMATION "Не удалось создать служебный файл установки в $Marker. Проверьте свободное место на диске и права доступа к папке установки, затем повторите установку."
  marker_failed_abort:
  Abort
  staging_failed:
  RMDir /r "$StageDir"
  RMDir /r "$BackupDir"
  SetErrorLevel 2
  IfSilent staging_failed_abort
  MessageBox MB_OK|MB_ICONEXCLAMATION "Не удалось распаковать файлы приложения. Проверьте свободное место на диске; антивирус мог заблокировать временные файлы в $StageDir. Повторите установку."
  staging_failed_abort:
  Abort
  preexisting_stage:
  !insertmacro TestTrace "preexisting_stage"
  SetErrorLevel 2
  IfSilent preexisting_stage_abort
  MessageBox MB_OK|MB_ICONSTOP "Временный каталог установки не удалось очистить:$\r$\n$\r$\n$StageDir$\r$\n$\r$\nЗакройте Sange (включая значок в трее), удалите этот каталог вручную и запустите установку снова."
  preexisting_stage_abort:
  Abort
  install_shortcuts:
  SetOutPath "$INSTDIR"
  Delete "$SMPROGRAMS\SCrip.lnk"
  CreateShortcut "$SMPROGRAMS\Sange.lnk" "$INSTDIR\${APP_EXE}"
  Delete "$DESKTOP\SCrip.lnk"
  CreateShortcut "$DESKTOP\Sange.lnk" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNKEY}" "DisplayName" "Sange"
  WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\${APP_EXE}"
  WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\Uninstall.exe" _?=$INSTDIR'
  WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
  WriteRegStr HKCU "Software\Classes\scrip" "" "URL:Sange"
  WriteRegStr HKCU "Software\Classes\scrip" "URL Protocol" ""
  WriteRegStr HKCU "Software\Classes\scrip\DefaultIcon" "" "$INSTDIR\${APP_EXE},0"
  WriteRegStr HKCU "Software\Classes\scrip\shell\open\command" "" '$\"$INSTDIR\${APP_EXE}$\" $\"%1$\"'

SectionEnd

Section "Uninstall"
  !insertmacro CheckClosed
  !include "${FILELIST}"
  Delete "$DESKTOP\SCrip.lnk"
  Delete "$SMPROGRAMS\SCrip.lnk"
  Delete "$DESKTOP\Sange.lnk"
  Delete "$SMPROGRAMS\Sange.lnk"
  DeleteRegKey HKCU "Software\Classes\scrip"
  DeleteRegKey HKCU "${UNKEY}"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd

Function .onInstSuccess
  ${GetParameters} $0
  ClearErrors
  ${GetOptions} $0 "/AUTORESTART" $1
  IfErrors done_restart
  Exec '"$INSTDIR\${APP_EXE}"'
  done_restart:
FunctionEnd
