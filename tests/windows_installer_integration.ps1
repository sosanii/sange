$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$installerDir = Join-Path $repo 'packaging\windows'
$work = Join-Path $env:RUNNER_TEMP ('scrip-installer-' + [guid]::NewGuid().ToString('N'))
$install = Join-Path $work 'installed'
$payload1 = Join-Path $work 'payload-v1'
$payload2 = Join-Path $work 'payload-v2'
$output1 = Join-Path $work 'v1.exe'
$output2 = Join-Path $work 'v2.exe'
$settings = Join-Path $work 'user-settings\settings.ini'

function Assert($condition, $message) {
    if (!$condition) { throw $message }
}

function Build-Installer($payload, $output, $version, $pauseAfterUninstall = $false) {
    $fileList = Join-Path $work "$version.uninstall.nsh"
    $entries = Get-ChildItem -LiteralPath $payload -Recurse -File |
        Sort-Object { $_.FullName.Length } -Descending |
        ForEach-Object {
            $relative = [IO.Path]::GetRelativePath($payload, $_.FullName).Replace('/', '\')
            'Delete "$INSTDIR\' + $relative.Replace('$', '$$') + '"'
        }
    $entries += Get-ChildItem -LiteralPath $payload -Recurse -Directory |
        Sort-Object { $_.FullName.Length } -Descending |
        ForEach-Object {
            $relative = [IO.Path]::GetRelativePath($payload, $_.FullName).Replace('/', '\')
            'RMDir "$INSTDIR\' + $relative.Replace('$', '$$') + '"'
        }
    Set-Content -LiteralPath $fileList -Value $entries -Encoding utf8
    Write-Host "$version uninstall manifest:`n$($entries -join "`n")"
    $args = @("-DPAYLOAD=$payload", "-DOUTPUT=$output", "-DFILELIST=$fileList", "-DTEST_INSTALL_DIR=$install")
    if ($pauseAfterUninstall) { $args += '-DTEST_PAUSE_AFTER_UNINSTALL' }
    & makensis @args 'installer.nsi'
    if ($LASTEXITCODE -ne 0) { throw "makensis failed for $version ($LASTEXITCODE)" }
}

try {
    Push-Location $installerDir
    New-Item -ItemType Directory -Path $work, $payload1, $payload2 -Force | Out-Null
    $helperSource = Join-Path $work 'locked-app.cs'
    Set-Content $helperSource 'using System.Threading; internal static class TestApp { private static void Main() { Thread.Sleep(60000); } }'
    $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc '/nologo' '/target:exe' "/out:$(Join-Path $payload1 'SCrip.exe')" $helperSource
    if ($LASTEXITCODE -ne 0) { throw "Could not build locked EXE fixture ($LASTEXITCODE)." }
    Set-Content (Join-Path $payload1 'version.txt') 'version-one'
    Set-Content (Join-Path $payload1 'obsolete.dll') 'old-only application file'
    Copy-Item (Join-Path $payload1 'SCrip.exe') (Join-Path $payload2 'sange.exe')
    Set-Content (Join-Path $payload2 'version.txt') 'version-two'
    Build-Installer $payload1 $output1 'v1'
    Build-Installer $payload2 $output2 'v2' $true

    # Leftovers of an interrupted first install (stage/backup without a
    # transaction marker, plus a zero-byte marker left by a setup that died
    # before flushing it) must be cleaned up, not abort every later install.
    New-Item -ItemType Directory -Path "${install}.__SCrip_stage", "${install}.__SCrip_backup" -Force | Out-Null
    Set-Content (Join-Path "${install}.__SCrip_stage" 'junk.txt') 'partial payload'
    Set-Content (Join-Path "${install}.__SCrip_backup" 'junk.txt') 'partial backup'
    New-Item -ItemType File -Path "${install}.__SCrip_marker" -Force | Out-Null
    $initialInstall = Start-Process -FilePath $output1 -ArgumentList '/S' -PassThru -Wait
    Write-Host "Initial NSIS installer exit code: $($initialInstall.ExitCode)"
    Assert ($initialInstall.ExitCode -eq 0) 'Initial install failed.'
    if (!(Test-Path (Join-Path $install 'Uninstall.exe'))) {
        Get-ChildItem -LiteralPath $work -Force | Format-Table FullName, Length | Out-String | Write-Host
        $defaultInstall = Join-Path $env:LOCALAPPDATA 'Programs\SCrip'
        if (Test-Path $defaultInstall) { Get-ChildItem -LiteralPath $defaultInstall -Force | Format-Table FullName, Length | Out-String | Write-Host }
        $trace = "${install}.trace"
        if (Test-Path $trace) { Get-Content -LiteralPath $trace -Raw | Write-Host }
        throw 'Installer did not use the isolated test directory.'
    }
    if (Test-Path "${install}.trace") { Get-Content -LiteralPath "${install}.trace" -Raw | Write-Host }
    Get-ChildItem -LiteralPath $install -Recurse -Force | Select-Object FullName, Length | Format-Table | Out-String | Write-Host
    Assert ((Get-Content (Join-Path $install 'version.txt') -Raw).Trim() -eq 'version-one') 'Version 1 was not installed.'
    Assert (Test-Path (Join-Path $install 'obsolete.dll')) 'Legacy-only file was not installed for the upgrade test.'
    $uninstallEntry = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\SCrip'
    Write-Host "Registry install location: $($uninstallEntry.InstallLocation)"
    Assert ($uninstallEntry.InstallLocation -eq $install) 'Install location was not registered.'

    Set-Content (Join-Path $install 'user-notes.txt') 'keep this user file'
    New-Item -ItemType Directory -Path (Split-Path $settings) -Force | Out-Null
    Set-Content $settings 'keep user settings'

    # Pause after the old uninstaller has removed version 1. Kill setup to model
    # power loss in the exact interval that used to leave no working version.
    Set-Content "${install}.__SCrip_test_pause" 'pause once'
    $upgrade = Start-Process -FilePath $output2 -ArgumentList '/S' -PassThru
    $marker = "${install}.__SCrip_marker"
    $deadline = (Get-Date).AddSeconds(45)
    while ((Get-Date) -lt $deadline) {
        $upgrade.Refresh()
        if ($upgrade.HasExited) {
            $trace = if (Test-Path "${install}.trace") { Get-Content "${install}.trace" -Raw } else { '<no trace>' }
            $failure = if (Test-Path "${install}.failure") { Get-Content "${install}.failure" -Raw } else { '<no failure detail>' }
            throw "Upgrade exited too early ($($upgrade.ExitCode)); marker=$(Test-Path $marker), exe=$(Test-Path (Join-Path $install 'SCrip.exe')), pause=$(Test-Path "${install}.__SCrip_test_pause"). Failure: $failure Trace: $trace"
        }
        if ((Test-Path $marker) -and !(Test-Path (Join-Path $install 'SCrip.exe'))) { break }
        Start-Sleep -Milliseconds 100
    }
    if (!(Test-Path $marker) -or (Test-Path (Join-Path $install 'SCrip.exe'))) {
        $trace = if (Test-Path "${install}.trace") { Get-Content "${install}.trace" -Raw } else { '<no trace>' }
        throw "Did not reach interrupted-upgrade window; marker=$(Test-Path $marker), exe=$(Test-Path (Join-Path $install 'SCrip.exe')), pause=$(Test-Path "${install}.__SCrip_test_pause"). Trace: $trace"
    }
    Stop-Process -Id $upgrade.Id -Force
    try { $upgrade.WaitForExit() } catch { }
    Assert (!(Test-Path (Join-Path $install 'SCrip.exe'))) 'Fault injection did not interrupt setup after the old version was removed.'
    Remove-Item -LiteralPath "${install}.__SCrip_test_pause" -Force -ErrorAction SilentlyContinue

    # The next real setup must recover v1 first, then finish upgrading to v2.
    $recoveryInstall = Start-Process -FilePath $output2 -ArgumentList '/S' -PassThru -Wait
    Write-Host "Recovery NSIS installer exit code: $($recoveryInstall.ExitCode)"
    Assert ($recoveryInstall.ExitCode -eq 0) 'Recovery and upgrade failed.'
    if (Test-Path "${install}.trace") { Write-Host 'Recovery trace:'; Get-Content -LiteralPath "${install}.trace" -Raw | Write-Host }
    Get-ChildItem -LiteralPath $install -Recurse -Force | Select-Object FullName, Length | Format-Table | Out-String | Write-Host
    Assert ((Get-Content (Join-Path $install 'version.txt') -Raw).Trim() -eq 'version-two') 'Version 2 was not installed after recovery.'
    Assert (!(Test-Path (Join-Path $install 'obsolete.dll'))) 'Stale application file survived the upgrade.'
    Assert ((Get-Content (Join-Path $install 'user-notes.txt') -Raw).Trim() -eq 'keep this user file') 'An unrelated file in the install folder was changed.'
    Assert ((Get-Content $settings -Raw).Trim() -eq 'keep user settings') 'User settings were changed.'
    Assert (!(Test-Path $marker)) 'Recovery marker was not cleared after successful upgrade.'

    Assert (Test-Path (Join-Path $install 'sange.exe')) 'The new executable was not installed.'
    Assert (!(Test-Path (Join-Path $install 'SCrip.exe'))) 'The legacy executable survived migration.'

    # Reinstalling the same version must be safe and idempotent.
    Build-Installer $payload2 $output2 'v2-repeat'
    & $output2 '/S'
    Assert ($LASTEXITCODE -eq 0) 'Repeated installation failed.'
    Assert ((Get-Content (Join-Path $install 'user-notes.txt') -Raw).Trim() -eq 'keep this user file') 'Repeated installation removed a user file.'

    # Run the fixture executable: setup must wait and leave v2 intact.
    $runningApp = Start-Process -FilePath (Join-Path $install 'sange.exe') -PassThru
    try {
        Start-Sleep -Seconds 2
        $runningApp.Refresh()
        Assert (!$runningApp.HasExited) 'The locked-EXE fixture process exited early.'
        $busyInstall = Start-Process -FilePath $output2 -ArgumentList '/S' -PassThru -Wait
        if (Test-Path "${install}.trace") { Write-Host 'Busy-check trace:'; Get-Content -LiteralPath "${install}.trace" -Raw | Write-Host }
        Assert ($busyInstall.ExitCode -ne 0) 'Setup unexpectedly succeeded while sange.exe was locked.'
    } finally { Stop-Process -Id $runningApp.Id -Force -ErrorAction SilentlyContinue }
    Assert ((Get-Content (Join-Path $install 'version.txt') -Raw).Trim() -eq 'version-two') 'Locked-executable failure damaged the installed version.'

    $uninstall = Start-Process -FilePath (Join-Path $install 'Uninstall.exe') -ArgumentList @('/S', "_?=$install") -PassThru -Wait
    Assert ($uninstall.ExitCode -eq 0) 'Uninstall failed.'
    Assert (!(Test-Path (Join-Path $install 'sange.exe'))) 'Uninstall left the application executable behind.'
    Assert ((Get-Content (Join-Path $install 'user-notes.txt') -Raw).Trim() -eq 'keep this user file') 'Uninstall removed an unrelated user file.'
    Assert ((Get-Content $settings -Raw).Trim() -eq 'keep user settings') 'Uninstall removed user settings.'
    Write-Host 'Windows NSIS integration passed: install, interrupted upgrade recovery, stale files, user data, repeat install, locked EXE, uninstall.'
} finally {
    Pop-Location
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
