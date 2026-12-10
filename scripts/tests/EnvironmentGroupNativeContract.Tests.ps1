$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../oracles/EnvironmentItems.ps1')
. (Join-Path $PSScriptRoot '../oracles/EnvironmentGroupNativeContract.ps1')
# Synthetic log consumers only: these fixtures never claim SDK or network proof.
function New-GroupContractEvidence([string]$Role,[switch]$Deferred,[switch]$RetainedPending) {
    $seq=0;$ms=100000L;$hand='4.2.3.4.5';$zero='0.0.0.0.0'
    foreach($phase in 'baseline','replace','remove','restore') {
        if($phase -ne 'baseline') {
            $old=$hand;$hand=switch($phase){replace {'4.2.3.8.9'} remove {$zero} restore {'4.2.3.12.13'}}
            if($RetainedPending){
                $requestedRecipe=switch($phase){replace {'22'} remove {'-'} restore {'11'}}
                $requestedPose=if($phase -eq 'remove'){'-'}else{'55'}
                $requestedValues=switch($phase){replace {'44'} remove {'-'} restore {'33'}}
                $requestedParent=if($phase -eq 'remove'){$zero}else{'2.1.1.1.1'}
                $requestedOwner=if($phase -eq 'remove'){$zero}else{'11.0.0.0.0'}
                $requestedPersistent=if($phase -eq 'remove'){$zero}else{'13.2.232299808.0.0'}
                for($retry=0;$retry -lt 2;$retry++){
                    "SCENARIO ENVGROUP REQUEST role=$Role phase=$phase ms=$ms source=aa expected=$old out=$zero ok=0 pending=1 complete=0 recipe=$requestedRecipe pose=$requestedPose values=$requestedValues parent=$requestedParent owner=$requestedOwner persistent=$requestedPersistent"
                    $ms+=250
                }
            }
            "SCENARIO ENVGROUP MUTATE role=$Role phase=$phase ms=$ms source=aa expected=$old out=$hand ok=1"
            if($Deferred -and $phase -in @('replace','restore')){
                "SCENARIO ENVGROUP PENDING role=$Role phase=$phase ms=$ms source=aa expected=$hand complete=0 preObservation=1"
                $ms+=3000
            }
        }
        $samples=if($phase -eq 'baseline'){1}else{8}
        for($i=0;$i -lt $samples;$i++) {
            ++$seq;$present=$phase -ne 'remove';$count=if($present){3}else{2}
            $recipe=if($phase -eq 'replace'){'22'}else{'11'};$values=if($phase -eq 'replace'){'44'}else{'33'}
            "SCENARIO ENVGROUP BEGIN role=$Role seq=$seq phase=$phase ms=$ms world=99 load=3 gen=7 count=$count complete=1 paired=1 live=1 speed=1 paused=0 nativeSpeed=d7a3303f appliedSpeed=d7a3303f actors=abcd target=aa donor=bb"
            $rows=@()
            if($present) {
                $sid=if($phase -eq 'replace'){'donor'}else{'42309-changes_otto.mod'}
                $rows+="idx=1 hand=$hand source=aa known=1 physical=1 type=4 qty=2 sid=$sid recipe=$recipe pose=55 values=$values parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.232299808.0.0 state=abcd"
            }
            $idx=$rows.Count+1
            $rows+="idx=$idx hand=4.3.3.5.6 source=bb known=1 physical=1 type=4 qty=2 sid=donor recipe=22 pose=66 values=44 parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.232299808.0.0 state=dcba"
            $idx=$rows.Count+1
            $rows+="idx=$idx hand=4.4.4.6.7 source=- known=0 physical=1 type=4 qty=1 sid=unknown recipe=77 pose=88 values=99 parent=$zero owner=11.0.0.0.0 persistent=13.2.232299808.0.0 state=aabb"
            foreach($row in $rows){"SCENARIO ENVGROUP ROW role=$Role seq=$seq $row"}
            if($present){
                "SCENARIO ENVGROUP CHILD role=$Role seq=$seq source=aa complete=1 present=1 hand=$hand recipe=$recipe pose=55 values=$values parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.232299808.0.0"
            }else{
                "SCENARIO ENVGROUP CHILD role=$Role seq=$seq source=aa complete=1 present=0 hand=$zero recipe=- pose=- values=- parent=$zero owner=$zero persistent=$zero"
            }
            $digest=Get-EnvironmentGroupDigest (($rows -join '|')+'|')
            "SCENARIO ENVGROUP END role=$Role seq=$seq count=$count digest=$digest complete=1"
            $ms+=1000
        }
    }
    "SCENARIO ENVGROUP TERMINAL role=$Role pass=1 sdkOnly=1 networkAcceptance=0 phases=3"
}
function Assert-GroupContract($H,$J,[bool]$Expected,[string]$Case) {
    $r=Test-EnvironmentGroupNativePair -HostLines $H -JoinLines $J
    if($r.Passed -ne $Expected){throw "$Case expected $Expected; errors: $($r.Errors -join '; ')"}
}
$h=@(New-GroupContractEvidence HOST);$j=@(New-GroupContractEvidence JOIN)
Assert-GroupContract $h $j $true 'complete independent native SDK contract on each side'
Assert-GroupContract @(New-GroupContractEvidence HOST -Deferred) @(New-GroupContractEvidence JOIN -Deferred) $true 'bounded native materialization precedes, never replaces, continuous strict observations'
Assert-GroupContract @(New-GroupContractEvidence HOST -RetainedPending -Deferred) @(New-GroupContractEvidence JOIN -RetainedPending -Deferred) $true 'positive retained native operation retries the same request before completing materialization and strict observations'
$requested=@(New-GroupContractEvidence JOIN -RetainedPending)
Assert-GroupContract $h @($requested|ForEach-Object {$_.Replace('pending=1','pending=0')}) $false 'generic false is never retry permission'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST '){$_.Replace('out=0.0.0.0.0','out=4.2.3.8.9')}else{$_}}) $false 'false reconcile must not expose a successful child hand'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*ms=101250'){$_.Replace('expected=4.2.3.4.5','expected=4.2.3.8.9')}else{$_}}) $false 'retry must retain the original expected old child, not the pending new child'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*ms=101250'){$_.Replace('recipe=22','recipe=11')}else{$_}}) $false 'retry must retain the exact wanted recipe'
Assert-GroupContract $h @($requested|Where-Object {$_ -notmatch 'MUTATE .*phase=replace'}) $false 'pending is never mutation completion or ACK'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*ms=101250'){$_.Replace('ms=101250','ms=107000')}else{$_}}) $false 'positive pending cannot extend its bounded deadline'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('recipe=-','recipe=11')}else{$_}}) $false 'remove pending request must have absent desired recipe'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('pose=-','pose=55')}else{$_}}) $false 'remove pending request must have absent desired pose'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('values=-','values=33')}else{$_}}) $false 'remove pending request must have absent desired values'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('parent=0.0.0.0.0','parent=2.1.1.1.1')}else{$_}}) $false 'remove pending request must have zero ownership'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('owner=0.0.0.0.0','owner=11.0.0.0.0')}else{$_}}) $false 'remove pending request must have zero owner'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove'){$_.Replace('persistent=0.0.0.0.0','persistent=13.2.232299808.0.0')}else{$_}}) $false 'remove pending request must have zero persistent owner'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove ms=109750'){$_.Replace('expected=4.2.3.8.9','expected=4.2.3.4.5')}else{$_}}) $false 'remove retry must retain the replaced child hand'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove ms=109750'){$_.Replace('source=aa','source=bb')}else{$_}}) $false 'remove retry must retain exact source'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove ms=109750'){$_.Replace('pending=1','pending=0')}else{$_}}) $false 'remove generic failure is never retry permission'
Assert-GroupContract $h @($requested|ForEach-Object {if($_ -match 'REQUEST .*phase=remove ms=109750'){$_.Replace('ms=109750','ms=115500')}else{$_}}) $false 'remove pending cannot extend its bounded deadline'
$earlyRemove=(@($requested|Where-Object {$_ -match 'REQUEST .*phase=remove'})[0]).Replace('ms=109500','ms=101500')
Assert-GroupContract $h @($requested|ForEach-Object {$_;if($_ -match 'END .*seq=2 '){$earlyRemove}}) $false 'remove pending cannot start before complete replacement observations'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'MUTATE .*phase=replace'){$_.Replace('ok=1','ok=0')}else{$_}}) $false 'permanent native failure cannot pass as a retry or mutation'
Assert-GroupContract $h @($j|ForEach-Object {$_;if($_ -match 'END .*seq=2 '){'SCENARIO ENVGROUP PENDING role=JOIN phase=replace ms=101000 source=aa expected=4.2.3.8.9 complete=0 preObservation=1'}}) $false 'materialization waits forbidden after first strict sample'
Assert-GroupContract $h @((New-GroupContractEvidence JOIN -Deferred)|ForEach-Object {$_.Replace('preObservation=1','preObservation=0')}) $false 'incomplete deferred objects are never accepted observations'
Assert-GroupContract $h @((New-GroupContractEvidence JOIN -Deferred)|ForEach-Object {if($_ -match 'PENDING .*phase=replace'){$_.Replace('ms=101000','ms=107000')}else{$_}}) $false 'normal materialization wait is bounded to six seconds'
Assert-GroupContract $h @() $false 'missing JOIN'
Assert-GroupContract $h @($j|Where-Object {$_ -notmatch 'CHILD .*present=0'}) $false 'absence needs complete positive native group read'
Assert-GroupContract $h @($j|Where-Object {$_ -notmatch 'seq=5\b'}) $false 'missing observation sequence'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('complete=1','complete=0')}) $false 'incomplete observation'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('source=aa','source=cc')}) $false 'selected full source identity changed'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'seq=3\b'){$_.Replace('owner=11.0.0.0.0','owner=11.1.0.0.0')}else{$_}}) $false 'post-mutation owner mismatch'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('digest=','digest=ff')}) $false 'full set digest mismatch'
Assert-GroupContract $h @($j|Where-Object {$_ -notmatch 'ROW .*known=0'}) $false 'unmanaged sentinel missing'
Assert-GroupContract $h @($j|ForEach-Object {$_;if($_ -match 'ROW .*known=0'){$_}}) $false 'duplicate observation member'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'seq=3\b'){$_.Replace('state=aabb','state=aacc')}else{$_}}) $false 'unrelated unknown state mutation'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('paused=0','paused=1')}) $false 'paused world does not exercise deferred destruction'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('speed=1','speed=2')}else{$_}}) $false 'consensus nominal speed must stay exactly one'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('paired=1','paired=0')}) $false 'native SDK case still requires genuine paired readiness'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('networkAcceptance=0','networkAcceptance=1')}) $false 'SDK result cannot claim network acceptance'
Assert-GroupContract $h @($j|Where-Object {$_ -notmatch 'TERMINAL'}) $false 'truncated log'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('actors=abcd','actors=abcd actors=abcd')}) $false 'duplicate field'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*phase=replace'){$_.Replace('actors=abcd','actors=abce')}else{$_}}) $false 'actor inventory or pose changed'
function Change-GroupRows([string[]]$Lines,[scriptblock]$Change) {
    $rows=@()
    foreach($line in $Lines){
        if($line -match ' ROW '){$line=& $Change $line;$rows+=($line -replace '^.* seq=\d+ ','')}
        if($line -match ' END '){$digest=Get-EnvironmentGroupDigest (($rows -join '|')+'|');$line=$line -replace 'digest=\w+',"digest=$digest";$rows=@()}
        $line
    }
}
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'seq=3\b'){$l.Replace('state=aabb','state=aacc')}else{$l}}) $false 'valid digest cannot hide unrelated state mutation'
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'seq=3\b' -and $l -match 'known=0'){$l.Replace('persistent=13.2.232299808.0.0','persistent=13.2.232299809.0.0')}else{$l}}) $false 'valid digest cannot hide changed opaque protected metadata'
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'seq=3\b' -and $l -match 'known=0'){$l.Replace('persistent=13.2.232299808.0.0','persistent=13.2.4294967296.0.0')}else{$l}}) $false 'opaque metadata still consists of five UInt32 words'
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'seq=3\b'){$l.Replace('4.4.4.6.7','4.4.4.6.8')}else{$l}}) $false 'same count cannot hide unrelated identity replacement'
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'source=aa'){$l.Replace('pose=55','pose=56')}else{$l}}) $false 'native child and census pose must agree'
Assert-GroupContract $h @(Change-GroupRows $j {param($l) if($l -match 'seq=3\b' -and $l -match 'source=aa'){$l.Replace('hand=4.2.3.8.9','hand=4.2.3.0.0')}else{$l}}) $false 'selected target row needs a resolvable native hand'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'CHILD .*seq=3\b'){$_.Replace('hand=4.2.3.8.9','hand=11.0.0.0.0')}else{$_}}) $false 'present native child cannot be a typed null hand'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'MUTATE .*phase=replace'){$_.Replace('expected=4.2.3.4.5','expected=11.0.0.0.0')}else{$_}}) $false 'mutation source child needs a resolvable hand'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('target=aa','target=-')}else{$_}}) $false 'target source identity cannot disappear'
Assert-GroupContract $h @($j|ForEach-Object {$_.Replace('target=aa','target=00').Replace('source=aa','source=00')}) $false 'all-zero source identity is invalid even when internally consistent'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'ROW .*seq=3\b' -and $_ -match 'source=bb'){$_.Replace('source=bb','source=-')}else{$_}}) $false 'known donor source identity cannot disappear'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('nativeSpeed=d7a3303f','nativeSpeed=d7a3303')}else{$_}}) $false 'native speed needs exactly eight hex digits'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace(' nativeSpeed=d7a3303f','')}else{$_}}) $false 'BEGIN requires both independent rate witnesses'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('appliedSpeed=d7a3303f','appliedSpeed=d7a3303g')}else{$_}}) $false 'applied speed needs exactly eight hex digits'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('nativeSpeed=d7a3303f','nativeSpeed=0000803f')}else{$_}}) $false 'native speed must equal separately applied speed'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('nativeSpeed=d7a3303f appliedSpeed=d7a3303f','nativeSpeed=0000c07f appliedSpeed=0000c07f')}else{$_}}) $false 'non-finite native and applied rates are invalid'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('nativeSpeed=d7a3303f appliedSpeed=d7a3303f','nativeSpeed=0000c040 appliedSpeed=0000c040')}else{$_}}) $false 'native and applied rates cannot exceed engine bounds'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=3\b'){$_.Replace('nativeSpeed=d7a3303f appliedSpeed=d7a3303f','nativeSpeed=00000000 appliedSpeed=00000000')}else{$_}}) $false 'native and applied rates cannot fall below engine bounds'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match ' ms=(\d+)'){$_.Replace("ms=$($Matches[1])","ms=$([long]$Matches[1]/10)")}else{$_}}) $false 'eight fast observations cannot replace six real seconds'
Assert-GroupContract $h @($j|ForEach-Object {if($_ -match 'BEGIN .*seq=([3-8]) phase=replace '){$_.Replace("ms=$([long]102000+([long]$Matches[1]-3)*1000)","ms=$([long]101000+([long]$Matches[1]-2))")}else{$_}}) $false 'late final sample cannot hide a burst of subsecond observations'
foreach($diagnostic in @(
    'SCENARIO ENVGROUP PRESENCE role=JOIN phase=remove expected=0 native=1',
    'SCENARIO ENVGROUP CURRENT role=JOIN reason=native_rate_mismatch',
    'SCENARIO ENVGROUP ACTORS role=JOIN readable=0')){
    Assert-GroupContract $h (@($j[0..6])+@($diagnostic)) $false 'diagnostic alone is not complete native proof'
    Assert-GroupContract $h (@($j[0..($j.Count-2)])+@($diagnostic,$j[-1])) $false 'successful terminal cannot conceal a native diagnostic'
}
Assert-GroupContract $h (@($j[0..($j.Count-2)])+@('SCENARIO ENVGROUP SURPRISE role=JOIN',$j[-1])) $false 'unknown native marker fails closed'
Write-Output 'Environment native-group contract oracle negative fixtures passed (synthetic consumers only)'
