param([Parameter(Mandatory)][string]$CliPath)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$taskRoot = Join-Path ([IO.Path]::GetTempPath()) ('profiles-recovery-cli-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($taskRoot)
$taskRoot = (Resolve-Path -LiteralPath $taskRoot).Path
function Invoke-RecoveryCli([string[]]$Arguments, [int]$ExpectedExit = 0) {
    $taskText = (& $CliPath @Arguments --root $taskRoot --json 2>&1 | Out-String).Trim()
    if ($LASTEXITCODE -ne $ExpectedExit) { throw "CLI exit $LASTEXITCODE, expected $ExpectedExit`: $taskText" }
    return ($taskText | ConvertFrom-Json)
}
try {
    $taskCreated = Invoke-RecoveryCli -Arguments @('create', 'Synthetic repair')
    $taskId = $taskCreated.profile.id
    $taskDirectory = Join-Path $taskRoot "profiles/$taskId"
    $taskPending = Join-Path $taskDirectory ('.write-' + ('a' * 32) + '.tmp')
    [IO.File]::WriteAllText($taskPending, '{truncated')
    $taskStatus = Invoke-RecoveryCli -Arguments @('recovery', 'inspect')
    $taskEntry = @($taskStatus.entries | Where-Object entry -EQ $taskId)[0]
    if ($taskEntry.healthy -or $taskEntry.actions -notcontains 'keep-current') { throw 'Interrupted write was not inspectable' }
    $taskRepairArgs = @('recovery','repair','--scope','profiles','--entry',$taskId,'--action','keep-current','--expected-revision',$taskEntry.revision)
    [void](Invoke-RecoveryCli -Arguments $taskRepairArgs -ExpectedExit 2)
    if (-not (Test-Path -LiteralPath $taskPending)) { throw 'Missing confirmation changed data' }
    $taskRepaired = Invoke-RecoveryCli -Arguments ($taskRepairArgs + '--confirm')
    if (-not $taskRepaired.repaired -or (Test-Path -LiteralPath $taskPending)) { throw 'Confirmed repair did not complete' }
    if ([IO.File]::ReadAllText((Join-Path $taskRepaired.preservedAt ([IO.Path]::GetFileName($taskPending)))) -ne '{truncated') { throw 'Pending bytes were not preserved' }
    [void](Invoke-RecoveryCli -Arguments ($taskRepairArgs + '--confirm') -ExpectedExit 1)
    $taskHealthy = Invoke-RecoveryCli -Arguments @('list')
    if (@($taskHealthy.profiles | Where-Object id -EQ $taskId).Count -ne 1) { throw 'Repair changed immutable identity' }
    [void](Invoke-RecoveryCli -Arguments @('list','--confirm') -ExpectedExit 2)
    Write-Output 'Recovery CLI passed: explicit confirmation, stale refusal, preserved bytes and unchanged identity'
} finally {
    $taskResolved = [IO.Path]::GetFullPath($taskRoot)
    $taskTemp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
    if (-not $taskResolved.StartsWith($taskTemp, [StringComparison]::OrdinalIgnoreCase) -or [IO.Path]::GetFileName($taskResolved) -notlike 'profiles-recovery-cli-*') { throw 'Refusing cleanup outside the disposable fixture' }
    Remove-Item -LiteralPath $taskResolved -Recurse -Force
}
