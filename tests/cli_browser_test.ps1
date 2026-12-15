param([Parameter(Mandatory=$true)][string]$CliPath)
$ErrorActionPreference = 'Stop'
$profileCli = [IO.Path]::GetFullPath($CliPath)
$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('stfc-profiles-browser-cli-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $fixtureRoot | Out-Null
$scopeError = 'browser options apply only to macOS profile launch'

function Assert-CliError {
    param([string[]]$CliArguments, [string]$ExpectedCode, [string]$ExpectedMessage = '')
    $resultText = & $profileCli --root $fixtureRoot --json @CliArguments | Out-String
    $resultCode = $LASTEXITCODE
    $result = $resultText | ConvertFrom-Json
    $expectedExit = if ($ExpectedCode -eq 'invalid_command') { 2 } else { 1 }
    if ($resultCode -ne $expectedExit -or $result.ok -or $result.error.code -ne $ExpectedCode -or
        ($ExpectedMessage -and $result.error.message -ne $ExpectedMessage)) {
        throw "Unexpected CLI reply for $($CliArguments -join ' '): $resultText"
    }
}

try {
    foreach ($operation in @('launch', 'launcher-launch')) {
        foreach ($browser in @('chrome', 'edge')) {
            foreach ($mode in @('', 'isolated', 'incognito-test')) {
                # A nonexistent ID must reach catalog validation on macOS. No game,
                # browser, account data or installed runtime is used by this fixture.
                $arguments = @($operation, '--profile', '00000000000000000000000000000000',
                    '--game', $fixtureRoot, '--browser', $browser)
                if ($mode) { $arguments += @('--browser-mode', $mode) }
                if ($IsMacOS) {
                    Assert-CliError -CliArguments $arguments -ExpectedCode 'profile_missing'
                } else {
                    Assert-CliError -CliArguments $arguments -ExpectedCode 'invalid_command' -ExpectedMessage $scopeError
                }
            }
        }
        if ($IsMacOS) {
            Assert-CliError -CliArguments @($operation, '--browser', 'firefox') `
                -ExpectedCode 'invalid_command' -ExpectedMessage 'browser must be chrome or edge'
            Assert-CliError -CliArguments @($operation, '--browser', 'chrome', '--browser-mode', 'unknown') `
                -ExpectedCode 'invalid_command' -ExpectedMessage 'browser mode must be isolated or incognito-test'
            Assert-CliError -CliArguments @($operation, '--browser-mode', 'isolated') `
                -ExpectedCode 'invalid_command' -ExpectedMessage 'browser mode requires an explicit browser'
        }
    }
    foreach ($arguments in @(
        @('list', '--browser', 'chrome'),
        @('list', '--browser-mode', 'isolated')
    )) {
        Assert-CliError -CliArguments $arguments -ExpectedCode 'invalid_command' -ExpectedMessage $scopeError
    }
    foreach ($arguments in @(
        @('list', '--all-games'),
        @('launcher-state', '--all-games', '--game-dir', $fixtureRoot),
        @('launcher-state', '--all-games', '--installation', 'unused'),
        @('launcher-state', '--all-games', '--all-games'),
        @('launch', '--profile', '00000000000000000000000000000000', '--expected-revision', 'stale')
    )) {
        Assert-CliError -CliArguments $arguments -ExpectedCode 'invalid_command'
    }
    if ($IsMacOS) {
        $state = & $profileCli --root $fixtureRoot --json launcher-state --all-games | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0 -or -not $state.ok -or $state.ordinaryActivity -notin @('running', 'stopped', 'unavailable')) {
            throw 'The all-games selector did not request ordinary activity.'
        }
        $created = & $profileCli --root $fixtureRoot --json create Synthetic | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0 -or -not $created.ok) { throw 'Could not create a synthetic profile.' }
        $id = $created.profile.id
        $edited = & $profileCli --root $fixtureRoot --json edit --profile $id --game $fixtureRoot | ConvertFrom-Json
        if ($LASTEXITCODE -ne 0 -or -not $edited.ok) { throw 'Could not edit the synthetic profile.' }
        Assert-CliError -CliArguments @('launcher-launch', '--profile', $id, '--game', $fixtureRoot,
            '--browser', 'edge', '--browser-mode', 'isolated', '--expected-revision', $created.profile.revision) `
            -ExpectedCode 'stale_revision'
    } else {
        Assert-CliError -CliArguments @('launcher-state', '--all-games') -ExpectedCode 'invalid_command'
        Assert-CliError -CliArguments @('launcher-launch', '--profile', '00000000000000000000000000000000',
            '--game', $fixtureRoot, '--expected-revision', 'stale') -ExpectedCode 'invalid_command'
    }
    Write-Host 'CLI browser and launcher checks passed.'
} finally {
    # Delete only this generated fixture, after verifying its parent and prefix.
    $resolvedFixture = [IO.Path]::GetFullPath($fixtureRoot)
    $temporaryParent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd([IO.Path]::DirectorySeparatorChar)
    if ([IO.Path]::GetDirectoryName($resolvedFixture) -ne $temporaryParent -or
        [IO.Path]::GetFileName($resolvedFixture) -notmatch '^stfc-profiles-browser-cli-[0-9a-f]{32}$') {
        throw 'Synthetic browser CLI fixture escaped the temporary directory.'
    }
    Remove-Item -LiteralPath $resolvedFixture -Recurse -Force
}
