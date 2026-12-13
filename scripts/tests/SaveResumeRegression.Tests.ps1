# Scoped save/load oracle regression. No game files or launches.
param([string]$OracleRoot = (Split-Path -Parent $PSScriptRoot))
$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $OracleRoot 'CoopOracles.psm1') -Force
$failed = @()
function Check([string]$Name, [bool]$Ok) {
    if (-not $Ok) { $script:failed += $Name; Write-Host "FAIL $Name" }
}

# The initial sync push finishes before the scenario. Neither its ACK nor the
# scenario's latched SAVESENT/SAVECOMMIT proves a coopresume transfer.
$bootstrap = @("[save] XFER-BEGIN id=1 name='sync' files=34 bytes=3720347",
    '[save] XFER-SENT id=1 files=34 bytes=3720347 ms=3765',
    '[save] XFER-ACK id=1 ok=1 files=34 bytes=3720347')
$send = @("[save] QUIESCED kind=settled name='coopresume' files=34 bytes=3721448 waitMs=1750",
    "[save] XFER-BEGIN id=2 name='coopresume' files=34 bytes=3721448",
    '[save] XFER-SENT id=2 files=34 bytes=3721448 ms=3000',
    '[save] XFER-ACK id=2 ok=1 files=34 bytes=3721448')
$receive = @("[save] XFER-RECV id=2 name='coopresume' files=34 bytes=3721448",
    "[save] XFER-COMMIT id=2 name='coopresume' files=34 bytes=3721448 badCrc=0 ms=4532")
$site = "hand=1.2.3.4.5 sid='runtime-site' prog=0.500 complete=0"
$build = "rc=1 ok=1 sid='runtime-site' hand=1.2.3.4.5"

$savedAppData = $env:LOCALAPPDATA
$root = Join-Path ([IO.Path]::GetTempPath()) ('coop-load-' + [guid]::NewGuid().ToString('N'))
try {
    $env:LOCALAPPDATA = $root
    $saveDir = Join-Path $root 'kenshi\save\coopresume'
    [void][IO.Directory]::CreateDirectory($saveDir)
    [IO.File]::WriteAllBytes((Join-Path $saveDir 'portraits_texture.png'), [byte[]]@(1))
    function Load-Gate([string[]]$HostLines, [string[]]$JoinLines) {
        $hostLog = Join-Path $root 'host.log'; $joinLog = Join-Path $root 'join.log'
        [IO.File]::WriteAllLines($hostLog, $HostLines); [IO.File]::WriteAllLines($joinLog, $JoinLines)
        Reset-GateResults
        Invoke-OneOracle -Id load_sync -HostLog $hostLog -JoinLog $joinLog
    }
    $save = $bootstrap + @("SCENARIO LSBUILD $build", "SCENARIO LSSAVE name='coopresume' ok=1")
    $swap = @('[load] session reset', 'SCENARIO LSSWAPDONE', "SCENARIO LSSITE $site")
    $load = @('SCENARIO LSACK ok=1', "[load] GO->join id=42 name='coopresume' fp=ab") + $swap
    $match = "[load] GO id=42 name='coopresume' fp=ab MATCH -> loading"
    $hostLines = $save + $send + $load; $joinLines = $receive + $match + $swap
    Check 'matching load transaction preserves actual runtime site' ((Load-Gate $hostLines $joinLines) -eq 'PASS')
    Check 'different load transaction cannot satisfy swap proof' ((Load-Gate $hostLines ($joinLines -replace 'id=42','id=43')) -eq 'FAIL')
    Check 'different save fingerprint cannot prove coordinated load' ((Load-Gate $hostLines ($joinLines -replace 'fp=ab','fp=ac')) -eq 'FAIL')
    Check 'pre-swap site cannot prove post-load identity' ((Load-Gate $hostLines ($receive + $swap[2] + $match + $swap[0..1])) -eq 'FAIL')
    Check 'bootstrap ACK cannot justify immediate load before transfer' ((Load-Gate ($save + $load + $send) $joinLines) -eq 'FAIL')
    Check 'post-GO fallback is not the coordinated pre-load commit' ((Load-Gate $hostLines (@($match) + $receive + $swap)) -eq 'FAIL')
    Check 'zero fingerprint cannot MATCH' ((Load-Gate ($hostLines -replace 'fp=ab','fp=00000000') ($joinLines -replace 'fp=ab','fp=00000000')) -eq 'FAIL')
} finally {
    $env:LOCALAPPDATA = $savedAppData
    Remove-Item -LiteralPath $root -Recurse -Force
}

$stage1Host = $bootstrap + @('SCENARIO SAVESENT id=1 t=0', "SCENARIO SAVEBUILD $build",
    'SCENARIO SAVEPROG step=1 ok=1 prog=0.250', 'SCENARIO SAVEPROG step=2 ok=1 prog=0.500',
    "SCENARIO SAVEISSUE name='coopresume' ok=1") + $send
$stage1Join = @("[save] XFER-COMMIT id=1 name='sync' files=34 bytes=3720347 badCrc=0 ms=4203",
    'SCENARIO SAVECOMMIT ok=1 t=0') + $receive
$resumed = @("[load] LOCAL-LOAD name='coopresume' suppressed=0 bypass=0 via=name",
    'SCENARIO RESUMECOUNT n=1 t=0', "SCENARIO RESUMESITE $site t=0")
$proof = @{Stage1HostLines=$stage1Host; Stage1JoinLines=$stage1Join; Stage2HostLines=$resumed; Stage2JoinLines=$resumed}
$result = Test-SaveResumeLineage @proof
Check 'current transfer and exact site on both sides' ($result.ok -and !$result.reasons.Count -and $result.metrics.transferId -eq 2)
function Reject([string]$Key, [string[]]$Lines, [string]$Name) {
    $changed = $proof.Clone(); $changed[$Key] = $Lines
    $result = Test-SaveResumeLineage @changed
    Check $Name (!$result.ok -and $result.reasons.Count -gt 0)
}
Reject Stage1HostLines ($stage1Host -notmatch 'SAVEBUILD') 'missing build'
Reject Stage1HostLines ($stage1Host -replace 'step=2 ok=1','step=2 ok=0') 'failed progress'
Reject Stage1HostLines ($stage1Host -replace '0.500','0.499') 'wrong baked progress'
Reject Stage1HostLines ($stage1Host -notmatch 'SAVEISSUE') 'missing save issue'
Reject Stage1HostLines ($stage1Host -notmatch 'XFER-ACK id=2') 'bootstrap ACK only'
Reject Stage1HostLines ($stage1Host -replace 'XFER-SENT id=2','XFER-SENT id=3') 'wrong sent transaction'
Reject Stage1HostLines ($stage1Host -replace 'XFER-ACK id=2 ok=1','XFER-ACK id=2 ok=0') 'failed ACK'
Reject Stage1JoinLines ($stage1Join -replace 'id=2','id=3') 'unrelated join transfer'
Reject Stage1JoinLines ($stage1Join -replace 'coopresume','sync') 'wrong committed name'
Reject Stage1JoinLines ($stage1Join -replace 'badCrc=0','badCrc=1') 'bad CRC'
Reject Stage1JoinLines ($stage1Join -replace '3721448','3721449') 'byte mismatch'
Reject Stage1JoinLines ($stage1Join -replace 'files=34','files=33') 'file count mismatch'
foreach ($side in 'Stage2HostLines','Stage2JoinLines') {
    Reject $side @() 'empty stage'
    Reject $side ($resumed -replace 'coopresume','sync') 'wrong save loaded'
    Reject $side ($resumed -replace '1\.2\.3\.4\.5','1.2.3.4.6') 'unrelated site'
    Reject $side ($resumed -replace 'runtime-site','other') 'changed sid'
    Reject $side ($resumed -replace '0\.500','0.501') 'inexact progress'
    Reject $side ($resumed -replace 'complete=0','complete=1') 'completed site'
    Reject $side ($resumed + 'SCENARIO RESUMECOUNT n=0 t=1000') 'stale census'
}
if ($failed.Count) { throw "Save/load regressions: $($failed -join '; ')" }
Write-Host 'SaveResumeRegression: PASS'
