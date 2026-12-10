# SDK-only: each side proves its own native root/child contract. No cross-peer
# native-handle equivalence or network READY/acceptance is inferred here.
function Get-EnvironmentGroupDigest([string]$Value) {
    [uint64]$hash=2166136261
    foreach($byte in [Text.Encoding]::ASCII.GetBytes($Value)){$hash=(($hash -bxor $byte)*16777619) -band 4294967295L}
    return $hash.ToString('x8')
}
function Get-EnvironmentGroupUInt([string]$Value,[uint64]$Max=4294967295L) {
    [uint64]$n=0
    if($Value -cnotmatch '^(0|[1-9][0-9]*)$' -or -not [uint64]::TryParse($Value,[ref]$n) -or $n -gt $Max){throw "invalid unsigned native value: $Value"}
    return $n
}
function Assert-EnvironmentGroupHand([string]$Value,[switch]$Resolvable) {
    if($Value -cnotmatch '^\d+\.\d+\.\d+\.\d+\.\d+$'){throw 'native hand must contain five words'}
    $parts=$Value.Split('.');foreach($part in $parts){[void](Get-EnvironmentGroupUInt $part)}
    if($Resolvable -and $parts[3] -eq '0' -and $parts[4] -eq '0'){throw 'unresolvable native hand'}
}
function Get-EnvironmentGroupFloat([string]$Value) {
    if($Value -cnotmatch '^[0-9a-f]{8}$'){throw 'invalid native rate bits'}
    $bytes=New-Object byte[] 4
    for($i=0;$i -lt 4;$i++){$bytes[$i]=[Convert]::ToByte($Value.Substring($i*2,2),16)}
    return [BitConverter]::ToSingle($bytes,0)
}
function Assert-EnvironmentGroupSame($A,$B,[string[]]$Keys) {
    foreach($key in $Keys){if($A[$key] -cne $B[$key]){throw "native $key mismatch"}}
}
function Assert-EnvironmentGroupSide([string[]]$Lines,[string]$Role) {
    $schemas=@{
        BEGIN='role seq phase ms world load gen count complete paired live speed paused nativeSpeed appliedSpeed actors target donor'
        ROW='role seq idx hand source known physical type qty sid recipe pose values parent owner persistent state'
        CHILD='role seq source complete present hand recipe pose values parent owner persistent'
        END='role seq count digest complete'
        MUTATE='role phase ms source expected out ok'
        REQUEST='role phase ms source expected out ok pending complete recipe pose values parent owner persistent'
        PENDING='role phase ms source expected complete preObservation'
        TERMINAL='role pass sdkOnly networkAcceptance phases'
    }
    $zero='0.0.0.0.0';$batch=$null;$baseline=$null;$previousChild=$null;$mutation=$null;$request=$null
    $seq=0;$stage=0;$counts=@(0,0,0,0);$first=@(0L,0L,0L,0L);$last=@(0L,0L,0L,0L);$terminal=$false;$lastMs=0L
    $names=@('baseline','replace','remove','restore');$targetRow=$null;$donorRow=$null;$unrelated=@{}
    $failure=@();$failureDetail=@()
    foreach($line in $Lines){
        if($line -match 'SCENARIO ENVGROUP (?:ACTORS|CURRENT|RATE|CHILD-READ|PRESENCE|HAND)(?:\s|$)'){$failureDetail+=$line}
        if($line -match 'SCENARIO (?:RESULT FAIL|admission .*FAIL)|SCENARIO ENVGROUP FAIL'){$failure+=$line;$failureDetail+=$line}
    }
    if($failure.Count){throw "$Role scenario failure: $($failureDetail -join ' || ')"}
    foreach($line in $Lines) {
        if($line -notmatch 'SCENARIO ENVGROUP'){continue}
        if($terminal){throw 'native evidence follows terminal'}
        if($line -match 'SCENARIO ENVGROUP (?:ACTORS|CURRENT|RATE|CHILD-READ|PRESENCE|HAND)(?:\s|$)'){throw "$Role native diagnostic without explicit failure: $line"}
        if($line -cnotmatch 'SCENARIO ENVGROUP (?<kind>BEGIN|ROW|CHILD|END|MUTATE|REQUEST|PENDING|TERMINAL) (?<payload>.+)$'){throw 'malformed native contract record'}
        $kind=$Matches.kind;$payload=$Matches.payload
        if([regex]::Replace($payload,'[A-Za-z][A-Za-z0-9]*=[^\s=]+','').Trim()){throw 'malformed native field syntax'}
        $f=ConvertFrom-EnvironmentFields $payload
        $keys=$schemas[$kind].Split(' ')
        if($f.Keys.Count -ne $keys.Count){throw 'unknown or missing native field'}
        foreach($key in $keys){if(-not $f.ContainsKey($key)){throw "missing $kind $key"}}
        if($f.role -cne $Role){throw 'wrong native role'}
        foreach($key in 'seq','idx','count','gen','load','type','qty','phases'){if($f.ContainsKey($key)){[void](Get-EnvironmentGroupUInt $f[$key])}}
        foreach($key in 'ms','world'){if($f.ContainsKey($key)){[void](Get-EnvironmentGroupUInt $f[$key] ([uint64]::MaxValue))}}
        foreach($key in 'complete','paired','live','known','physical','present','paused','ok','pass','sdkOnly','networkAcceptance','preObservation','pending'){
            if($f.ContainsKey($key) -and $f[$key] -cnotmatch '^[01]$'){throw 'invalid native boolean'}
        }
        foreach($key in 'hand','parent','owner','persistent','expected','out'){
            if($f.ContainsKey($key)){Assert-EnvironmentGroupHand $f[$key]}
        }
        foreach($key in 'source','recipe','pose','values','state','actors','target','donor'){
            if($f.ContainsKey($key) -and $f[$key] -cne '-' -and $f[$key] -cnotmatch '^(?:[0-9a-f]{2})+$'){throw "invalid canonical $key"}
        }
        if($f.ContainsKey('ms')){
            if([long]$f.ms -le 0 -or [long]$f.ms -lt $lastMs){throw 'native real clock regressed'}
            $lastMs=[long]$f.ms
        }
        switch($kind) {
            REQUEST {
                if($null -ne $batch -or $null -eq $baseline -or $null -ne $mutation -or $stage -notin @(0,1,2) -or
                    $f.phase -cne $names[$stage+1] -or $f.source -cne $baseline.target -or $f.expected -cne $previousChild.hand -or
                    $f.out -cne $zero -or $f.ok -cne '0' -or $f.pending -cne '1' -or $f.complete -cne '0'){throw 'retry requires positive retained native pending request, never generic failure'}
                if($stage -eq 1 -and ($counts[1] -lt 8 -or $last[1]-$first[1] -lt 6000)){throw 'remove pending request preceded complete replacement phase'}
                if($stage -eq 2 -and ($counts[2] -lt 8 -or $last[2]-$first[2] -lt 6000)){throw 'restore pending request preceded complete absence phase'}
                if($stage -eq 1){
                    foreach($key in 'recipe','pose','values'){if($f[$key] -cne '-'){throw 'remove pending request contains desired state'}}
                    foreach($key in 'parent','owner','persistent'){if($f[$key] -cne $zero){throw 'remove pending request contains desired ownership'}}
                }else{
                    $wanted=if($stage -eq 0){$donorRow}else{$targetRow}
                    Assert-EnvironmentGroupSame $f $wanted @('recipe','values')
                    Assert-EnvironmentGroupSame $f $targetRow @('pose','parent','owner','persistent')
                }
                if($null -eq $request){$request=$f}else{
                    Assert-EnvironmentGroupSame $f $request @('phase','source','expected','recipe','pose','values','parent','owner','persistent')
                    if([long]$f.ms-[long]$request.ms -ge 6000){throw 'positive native pending request deadline'}
                }
            }
            PENDING {
                if($null -ne $batch -or $null -eq $mutation -or $stage -notin @(1,3) -or $counts[$stage] -ne 0 -or
                    $f.phase -cne $names[$stage] -or $f.source -cne $baseline.target -or $f.expected -cne $mutation.out -or
                    $f.expected -ceq $zero -or $f.complete -cne '0' -or $f.preObservation -cne '1' -or
                    [long]$f.ms -lt [long]$mutation.ms -or [long]$f.ms-[long]$mutation.ms -ge 6000){throw 'invalid or overdue pre-observation materialization wait'}
            }
            MUTATE {
                if($null -ne $batch -or $null -eq $baseline -or $null -ne $mutation -or $stage -ge 3){throw 'unexpected mutation'}
                if($stage -gt 0 -and ($counts[$stage] -lt 8 -or $last[$stage]-$first[$stage] -lt 6000)){throw 'phase lacks eight real observations over six seconds'}
                if($null -ne $request){
                    Assert-EnvironmentGroupSame $f $request @('phase','source','expected')
                    if([long]$f.ms-[long]$request.ms -ge 6000){throw 'positive native pending completion deadline'}
                    $request=$null
                }
                ++$stage
                if($f.phase -cne $names[$stage] -or $f.ok -cne '1' -or $f.source -cne $baseline.target -or $f.expected -cne $previousChild.hand){throw 'mutation source/expected child mismatch'}
                if($stage -ne 3){Assert-EnvironmentGroupHand $f.expected -Resolvable}
                if($stage -ne 2){Assert-EnvironmentGroupHand $f.out -Resolvable}
                if(($stage -eq 2) -ne ($f.out -ceq $zero)){throw 'mutation returned wrong child presence'}
                $mutation=$f
            }
            BEGIN {
                if($null -ne $batch -or $null -ne $request -or [long]$f.seq -ne $seq+1 -or $f.phase -cne $names[$stage]){throw 'missing/duplicate/out-of-order native observation or uncompleted pending request'}
                if($stage -eq 0 -and $counts[0] -ne 0){throw 'duplicate baseline'}
                if($stage -gt 0 -and $null -eq $mutation -and $counts[$stage] -eq 0){throw 'missing native mutation'}
                foreach($key in 'complete','paired','live'){if($f[$key] -cne '1'){throw "native BEGIN $key failed"}}
                if($f.speed -cne '1' -or $f.paused -cne '0' -or $f.world -ceq '0' -or $f.load -ceq '0' -or $f.gen -ceq '0' -or $f.actors -ceq '-' -or $f.target -ceq '-' -or $f.donor -ceq '-' -or $f.target -ceq $f.donor -or
                    $f.target -cnotmatch '[1-9a-f]' -or $f.donor -cnotmatch '[1-9a-f]'){throw 'invalid native scope/time/source/actor baseline'}
                $nativeSpeed=Get-EnvironmentGroupFloat $f.nativeSpeed
                $appliedSpeed=Get-EnvironmentGroupFloat $f.appliedSpeed
                if([single]::IsNaN($nativeSpeed) -or [single]::IsInfinity($nativeSpeed) -or
                    [single]::IsNaN($appliedSpeed) -or [single]::IsInfinity($appliedSpeed) -or
                    $nativeSpeed -lt 0.05 -or $nativeSpeed -gt 5 -or $appliedSpeed -lt 0.05 -or $appliedSpeed -gt 5 -or
                    $nativeSpeed -ne $appliedSpeed){throw 'native effective speed differs from bounded applied speed'}
                if($null -ne $baseline){Assert-EnvironmentGroupSame $f $baseline @('world','load','gen','actors','target','donor')}
                $seq=[long]$f.seq;$batch=@{Begin=$f;Rows=@{};Sources=@{};Payloads=New-Object System.Collections.ArrayList;Child=$null}
            }
            ROW {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or $null -ne $batch.Child -or [long]$f.idx -ne $batch.Rows.Count+1 -or $batch.Rows.ContainsKey($f.hand)){throw 'duplicate/missing/out-of-order census row'}
                Assert-EnvironmentGroupHand $f.hand -Resolvable
                if(($f.known -ceq '1') -eq ($f.source -ceq '-') -or $f.recipe -ceq '-' -or $f.pose -ceq '-' -or $f.values -ceq '-' -or $f.state -ceq '-' -or -not $f.sid -or $f.qty -ceq '0'){throw 'unreadable native member'}
                if($f.known -ceq '1'){
                    if($f.source -cnotmatch '[1-9a-f]'){throw 'empty native group source identity'}
                    if($batch.Sources.ContainsKey($f.source)){throw 'duplicate full native group source membership'}
                    $batch.Sources[$f.source]=$true
                }
                $batch.Rows[$f.hand]=$f
                [void]$batch.Payloads.Add(($payload -replace '^role=\w+ seq=\d+ ',''))
            }
            CHILD {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or $null -ne $batch.Child -or $f.complete -cne '1' -or $f.source -cne $batch.Begin.target){throw 'missing/duplicate/incomplete native child read'}
                if($f.present -ceq '1'){Assert-EnvironmentGroupHand $f.hand -Resolvable}
                $batch.Child=$f
            }
            END {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or $null -eq $batch.Child -or $f.complete -cne '1' -or [long]$f.count -ne $batch.Rows.Count -or $f.count -cne $batch.Begin.count){throw 'incomplete native census closure'}
                if($f.digest -cne (Get-EnvironmentGroupDigest ((@($batch.Payloads) -join '|')+'|'))){throw 'full native world digest mismatch'}
                $child=$batch.Child;$rows=$batch.Rows;$b=$batch.Begin
                $target=@($rows.Values|Where-Object {$_.source -ceq $b.target})
                if($stage -eq 0){
                    $donor=@($rows.Values|Where-Object {$_.source -ceq $b.donor})
                    if($target.Count -ne 1 -or $donor.Count -ne 1){throw 'ambiguous native source selection'}
                    $targetRow=$target[0];$donorRow=$donor[0]
                    if($targetRow.sid -cne '42309-changes_otto.mod' -or $targetRow.type -cne '4' -or $donorRow.type -cne '4' -or $targetRow.recipe -ceq $donorRow.recipe -or $targetRow.sid -ceq $donorRow.sid){throw 'selection did not use two different real type4 recipes'}
                    foreach($row in $rows.Values){if($row.source -cne $b.target){$unrelated[$row.hand]=$row}}
                    if($unrelated.Count -lt 1 -or @($unrelated.Values|Where-Object {$_.known -ceq '0'}).Count -lt 1){throw 'no untouched unknown/unmanaged sentinel in full native census'}
                    $baseline=$b
                }
                $wanted=if($stage -eq 1){$donorRow}else{$targetRow}
                if($stage -eq 2){
                    if($child.present -cne '0' -or $target.Count -ne 0 -or $child.hand -cne $zero){throw 'absence not certified by full native group read'}
                    foreach($key in 'recipe','pose','values'){if($child[$key] -cne '-'){throw 'absent child contains stale state'}}
                    foreach($key in 'parent','owner','persistent'){if($child[$key] -cne $zero){throw 'absent child contains stale ownership'}}
                }else{
                    if($child.present -cne '1' -or $target.Count -ne 1 -or $target[0].hand -cne $child.hand -or $target[0].physical -cne '1' -or $target[0].known -cne '1' -or $target[0].type -cne '4'){throw 'native original physical membership mismatch'}
                    Assert-EnvironmentGroupSame $target[0] $wanted @('recipe','values','qty','sid')
                    Assert-EnvironmentGroupSame $target[0] $targetRow @('pose','parent','owner','persistent')
                    Assert-EnvironmentGroupSame $child $target[0] @('hand','recipe','pose','values','parent','owner','persistent')
                }
                $expectedCount=$unrelated.Count+$(if($stage -eq 2){0}else{1})
                if($rows.Count -ne $expectedCount){throw 'dynamic full-world set count mismatch'}
                foreach($key in $unrelated.Keys){
                    if(-not $rows.ContainsKey($key)){throw 'unrelated native identity missing'}
                    Assert-EnvironmentGroupSame $rows[$key] $unrelated[$key] @('hand','source','known','physical','type','qty','sid','recipe','pose','values','parent','owner','persistent','state')
                }
                if($stage -gt 0 -and $counts[$stage] -eq 0){
                    if($child.hand -cne $mutation.out -or [long]$b.ms -lt [long]$mutation.ms){throw 'mutation result does not match actual native read'}
                    $mutation=$null
                }elseif($stage -gt 0 -and $child.hand -cne $previousChild.hand){throw 'deferred native child identity drift'}
                if($counts[$stage] -gt 0 -and [long]$b.ms-$last[$stage] -lt 1000){throw 'native observations must be at least one real second apart'}
                if($counts[$stage] -eq 0){$first[$stage]=[long]$b.ms}
                $last[$stage]=[long]$b.ms;++$counts[$stage];$previousChild=$child;$batch=$null
            }
            TERMINAL {
                if($null -ne $batch -or $null -ne $request -or $stage -ne 3 -or $null -ne $mutation -or $f.pass -cne '1' -or $f.sdkOnly -cne '1' -or $f.networkAcceptance -cne '0' -or $f.phases -cne '3'){throw 'invalid native SDK terminal'}
                for($i=1;$i -le 3;$i++){if($counts[$i] -lt 8 -or $last[$i]-$first[$i] -lt 6000){throw 'native phase must observe at least eight samples and six real seconds'}}
                $terminal=$true
            }
        }
    }
    if(-not $terminal){throw 'missing native SDK terminal/full evidence'}
    return @{Observations=$seq;BaselineCount=[long]$baseline.count;Unknown=@($unrelated.Values|Where-Object {$_.known -ceq '0'}).Count}
}
function Test-EnvironmentGroupNativePair {
    param([string[]]$HostLines,[string[]]$JoinLines)
    $errors=@();$sides=@{}
    foreach($role in 'HOST','JOIN'){
        try{$lines=if($role -eq 'HOST'){$HostLines}else{$JoinLines};$sides[$role]=Assert-EnvironmentGroupSide $lines $role}
        catch{$errors+="$role`: $($_.Exception.Message)"}
    }
    return @{Passed=($errors.Count -eq 0);Errors=$errors;Sides=$sides;SdkOnly=$true;NetworkAcceptance=$false}
}
function Test-EnvironmentGroupNativeContract {
    param([string]$HostFile,[string]$JoinFile)
    if(-not (Test-Path -LiteralPath $HostFile) -or -not (Test-Path -LiteralPath $JoinFile)){
        return (Add-GateResult -Name 'environment_group_native_contract' -Status FAIL -Detail 'Both native SDK logs are required; no network acceptance')
    }
    $result=Test-EnvironmentGroupNativePair -HostLines @(Get-Content -LiteralPath $HostFile) -JoinLines @(Get-Content -LiteralPath $JoinFile)
    $status=if($result.Passed){'PASS'}else{'FAIL'}
    return (Add-GateResult -Name 'environment_group_native_contract' -Status $status -Metrics @{sdkOnly=$true;networkAcceptance=$false;sides=$result.Sides} -Detail $(if($result.Passed){'Separate native SDK contract only; network acceptance remains unproven'}else{$result.Errors -join '; '}))
}
