param([switch]$Capture)

# Local synthetic fixtures only. The coordinator creates disposable child
# processes; the UI views use fake sinks and never inspect the installed game.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if (-not $IsWindows) { throw 'The native launcher fixtures require Windows.' }
$taskRoot = Split-Path -Parent $PSScriptRoot
$outputRoot = Join-Path $taskRoot 'artifacts/windows-launcher-tests'
$previousLocation = Get-Location
$records = [System.Collections.Generic.List[object]]::new()
$binaries = [ordered]@{}
$sourceBefore = $null
$passed = $false
$captureVariables = @('STFC_UI_FIXTURE_CAPTURE', 'STFC_UI_FIXTURE_DIAGNOSTIC_CAPTURE',
    'STFC_UI_FIXTURE_PANEL_CAPTURE', 'STFC_UI_FIXTURE_READER_CAPTURE',
    'STFC_UI_FIXTURE_ACTIVE_CAPTURE', 'STFC_UI_FIXTURE_ARCHIVED_CAPTURE', 'STFC_UI_FIXTURE_DELETE_CAPTURE',
    'STFC_UI_FIXTURE_FOCUS_CAPTURE', 'STFC_UI_FIXTURE_LOADING_CAPTURE', 'STFC_UI_FIXTURE_EMPTY_ARCHIVE_CAPTURE',
    'STFC_UI_FIXTURE_VERSION_PROMPT_CAPTURE', 'STFC_UI_FIXTURE_EMPTY_VERSIONS_CAPTURE')
$previousCapture = @{}
foreach ($variable in $captureVariables) {
    $previousCapture[$variable] = [Environment]::GetEnvironmentVariable($variable, 'Process')
}

function Get-SourceSnapshot {
    $revision = (& git rev-parse HEAD | Out-String).Trim()
    if ($LASTEXITCODE -ne 0) { throw 'Cannot resolve the Profiles source revision.' }
    $dirty = @(& git status --porcelain=v1)
    if ($LASTEXITCODE -ne 0) { throw 'Cannot inspect Profiles source state.' }
    $paths = @(& git ls-files --cached --others --exclude-standard -- src include adapters/windows_launcher tests/maintenance_test.cc tests/windows_launcher_ui_test.cc tests/windows_maintenance_ui_test.cc tests/windows_maintenance_panel_test_support.h xmake.lua xmake/library.lua scripts/Test-WindowsLauncher.ps1)
    if ($LASTEXITCODE -ne 0) { throw 'Cannot enumerate fixture sources.' }
    $hashes = [ordered]@{}
    foreach ($path in ($paths | Sort-Object -Unique)) {
        $hashes[$path] = (Get-FileHash -LiteralPath (Join-Path $taskRoot $path) -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    return [ordered]@{ revision = $revision; dirty = $dirty; files = $hashes }
}

function Invoke-RecordedCommand {
    param([string]$Executable, [string[]]$Arguments)
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $output = (& $Executable @Arguments 2>&1 | Out-String).Trim()
    $exitCode = $LASTEXITCODE
    $timer.Stop()
    $records.Add([ordered]@{
        executable = $Executable
        arguments = $Arguments
        cwd = (Get-Location).Path
        durationMs = $timer.ElapsedMilliseconds
        exitCode = $exitCode
        output = $output.Substring(0, [Math]::Min(8000, $output.Length))
    })
    Write-Host $output
    if ($exitCode -ne 0) { throw "$Executable exited with code $exitCode." }
}

function Invoke-Fixture {
    param([string]$Target, [string[]]$Arguments = @(), [string]$ImageName)
    $binary = Join-Path $taskRoot "build/windows/x64/release/$Target.exe"
    $hash = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($binaries.Contains($binary) -and $binaries[$binary] -ne $hash) {
        throw "The executed fixture binary changed between cases: $Target"
    }
    $binaries[$binary] = $hash
    foreach ($variable in $captureVariables) { [Environment]::SetEnvironmentVariable($variable, $null, 'Process') }
    if ($Capture -and $ImageName) {
        [Environment]::SetEnvironmentVariable('STFC_UI_FIXTURE_CAPTURE', (Join-Path $outputRoot "$ImageName.png"), 'Process')
        [Environment]::SetEnvironmentVariable('STFC_UI_FIXTURE_DIAGNOSTIC_CAPTURE', (Join-Path $outputRoot "$ImageName-diagnostic.png"), 'Process')
        if ($Target -eq 'windows-launcher-ui-tests') {
            $env:STFC_UI_FIXTURE_PANEL_CAPTURE = Join-Path $outputRoot 'mod.png'
            $env:STFC_UI_FIXTURE_READER_CAPTURE = Join-Path $outputRoot 'reader.png'
            $env:STFC_UI_FIXTURE_ACTIVE_CAPTURE = Join-Path $outputRoot 'active.png'
            $env:STFC_UI_FIXTURE_FOCUS_CAPTURE = Join-Path $outputRoot 'focused.png'
            $env:STFC_UI_FIXTURE_ARCHIVED_CAPTURE = Join-Path $outputRoot 'archived.png'
            $env:STFC_UI_FIXTURE_DELETE_CAPTURE = Join-Path $outputRoot 'delete.png'
            $env:STFC_UI_FIXTURE_LOADING_CAPTURE = Join-Path $outputRoot 'loading.png'
            $env:STFC_UI_FIXTURE_EMPTY_ARCHIVE_CAPTURE = Join-Path $outputRoot 'empty-archive.png'
            $env:STFC_UI_FIXTURE_VERSION_PROMPT_CAPTURE = Join-Path $outputRoot 'version-prompt.png'
            $env:STFC_UI_FIXTURE_EMPTY_VERSIONS_CAPTURE = Join-Path $outputRoot 'empty-versions.png'
        }
    }
    Invoke-RecordedCommand -Executable $binary -Arguments $Arguments
}

try {
    Set-Location $taskRoot
    [void][IO.Directory]::CreateDirectory($outputRoot)
    $sourceBefore = Get-SourceSnapshot
    Invoke-RecordedCommand -Executable 'xmake' -Arguments @('f', '-p', 'windows', '-a', 'x64', '-m', 'release', '-o', 'build', '-y')
    foreach ($target in @('maintenance-tests', 'windows-launcher-ui-tests', 'windows-maintenance-ui-tests')) {
        Invoke-RecordedCommand -Executable 'xmake' -Arguments @('build', '-y', $target)
    }
    Invoke-Fixture -Target 'maintenance-tests'
    Invoke-Fixture -Target 'windows-launcher-ui-tests' -ImageName 'picker'
    foreach ($case in @('cancel', 'restart-preview', 'oversized-plan', 'update-retry', 'acceptance-failure', 'no-reopen',
            'no-reopen-unavailable', 'partial-close-failure', 'continuation-loss', 'no-reopen-apply-failure', 'long-error', 'layout-stability')) {
        $image = if ($case -in @('restart-preview', 'long-error', 'layout-stability')) { "maintenance-$case" } else { $null }
        Invoke-Fixture -Target 'windows-maintenance-ui-tests' -Arguments @($case) -ImageName $image
    }
    $sourceAfter = Get-SourceSnapshot
    if (($sourceBefore.files | ConvertTo-Json -Compress) -ne ($sourceAfter.files | ConvertTo-Json -Compress)) {
        throw 'Fixture sources changed during the check; rerun against frozen source.'
    }
    $passed = $true
} finally {
    foreach ($variable in $captureVariables) {
        [Environment]::SetEnvironmentVariable($variable, $previousCapture[$variable], 'Process')
    }
    try {
        $receipt = [ordered]@{
            scope = 'Local synthetic coordinator and native presentation fixtures; no installed-game actions'
            timestampUtc = [DateTime]::UtcNow.ToString('o')
            passed = $passed
            sourceBefore = $sourceBefore
            sourceAfter = (Get-SourceSnapshot)
            executedBinaries = $binaries
            commands = $records.ToArray()
            capturesRequested = [bool]$Capture
            limits = 'Native rendering uses the current Windows theme/monitors; virtual layout checks and synthetic DPI notifications do not qualify genuine mixed-DPI transitions or alternate themes.'
        }
        [IO.File]::WriteAllText((Join-Path $outputRoot 'receipt.json'), (($receipt | ConvertTo-Json -Depth 8) + "`n"), [Text.UTF8Encoding]::new($false))
    } finally { Set-Location $previousLocation }
}
