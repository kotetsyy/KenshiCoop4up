$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../oracles/EnvironmentItems.ps1')
. (Join-Path $PSScriptRoot '../oracles/EnvironmentGroupNativeContract.ps1')
. (Join-Path $PSScriptRoot '../oracles/EnvironmentGroupNativePickup.ps1')

# Synthetic consumer fixtures check semantic rejection only. They do not claim
# native game or network acceptance.
function New-PickupRecipe([string]$Name='rock') {
    $bytes=New-Object 'System.Collections.Generic.List[byte]'
    $bytes.AddRange([BitConverter]::GetBytes([uint32]$Name.Length))
    $bytes.AddRange([Text.Encoding]::ASCII.GetBytes($Name))
    $bytes.AddRange([BitConverter]::GetBytes([uint32]4))
    $bytes.AddRange([BitConverter]::GetBytes([uint16]2))
    $bytes.AddRange([BitConverter]::GetBytes([uint16]0))
    $bytes.Add([byte]0);$bytes.Add([byte]0)
    $bytes.AddRange([BitConverter]::GetBytes([uint32]0))
    $bytes.AddRange([BitConverter]::GetBytes([uint32]0))
    return ([BitConverter]::ToString($bytes.ToArray())).Replace('-','').ToLowerInvariant()
}
function New-PickupEvidence([string]$Role) {
    $recipe=New-PickupRecipe;$key=(Get-GroupPickupRecipeParts $recipe).Key
    $otherRecipe=New-PickupRecipe 'ore';$otherKey=(Get-GroupPickupRecipeParts $otherRecipe).Key
    $target='5.2.3.4.5';$other='5.3.3.5.6';$unknown='5.4.4.6.7'
    for($seq=1;$seq -le 9;$seq++) {
        $after=$seq -gt 1;$phase=if($after){'after'}else{'baseline'}
        $ms=if($after){99000+$seq*1000}else{100000}
        $clock=if($after){(10+$seq/10).ToString('0.0',[Globalization.CultureInfo]::InvariantCulture)}else{'10'}
        $ground=if($after){2}else{3}
        "SCENARIO ENVGROUP_PICKUP BEGIN role=$Role seq=$seq phase=$phase ms=$ms world=99 load=3 gen=7 clock=$clock ground=$ground roots=3 actors=2 target=aa hand=$target item=$key qty=2 recipient=5.1.1.1.1 complete=1 paired=1 live=1 paused=0"
        $payload=@()
        if(-not $after){$payload+="idx=1 hand=$target source=aa state=abcd item=$key qty=2 physical=1 parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"}
        $idx=$payload.Count+1
        $payload+="idx=$idx hand=$other source=bb state=bcde item=$otherKey qty=2 physical=1 parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"
        $idx=$payload.Count+1
        $payload+="idx=$idx hand=$unknown source=- state=cdef item=bb qty=1 physical=1 parent=0.0.0.0.0 owner=0.0.0.0.0 persistent=0.0.0.0.0"
        foreach($p in $payload){"SCENARIO ENVGROUP_PICKUP GROUND role=$Role seq=$seq $p"}
        $child=if($after){'present=0 hand=0.0.0.0.0 rootPose=01020304 respawn=100 recipe=- pose=- values=- parent=0.0.0.0.0 owner=0.0.0.0.0 persistent=0.0.0.0.0'}else{
            "present=1 hand=$target rootPose=01020304 respawn=0 recipe=$recipe pose=aa values=bb parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"
        }
        $payload+="idx=1 source=aa $child"
        $payload+="idx=2 source=bb present=1 hand=$other rootPose=02030405 respawn=0 recipe=$otherRecipe pose=bb values=cc parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"
        $payload+="idx=3 source=cc present=0 hand=0.0.0.0.0 rootPose=03040506 respawn=0 recipe=- pose=- values=- parent=0.0.0.0.0 owner=0.0.0.0.0 persistent=0.0.0.0.0"
        foreach($p in $payload[$ground..($ground+2)]){"SCENARIO ENVGROUP_PICKUP ROOT role=$Role seq=$seq $p"}
        $units=if($after){3}else{1}
        $itemCount=if($after){3}else{2}
        $payload+='idx=1 owner=0 key=1.1.1.1.1 hand=5.1.1.1.1 targetUnits='+$units+' count='+$itemCount
        "SCENARIO ENVGROUP_PICKUP ACTOR role=$Role seq=$seq $($payload[-1])"
        $payload+="actor=1 idx=1 hand=6.1.1.1.1 item=$key qty=1 detail=0000"
        "SCENARIO ENVGROUP_PICKUP ITEM role=$Role seq=$seq $($payload[-1])"
        if($after){
            $payload+="actor=1 idx=2 hand=5.1.1.9.9 item=$key qty=2 detail=0000"
            "SCENARIO ENVGROUP_PICKUP ITEM role=$Role seq=$seq $($payload[-1])"
        }
        $otherIndex=if($after){3}else{2}
        $payload+="actor=1 idx=$otherIndex hand=6.1.1.2.2 item=aa qty=4 detail=0000"
        "SCENARIO ENVGROUP_PICKUP ITEM role=$Role seq=$seq $($payload[-1])"
        $payload+='idx=2 owner=1 key=1.1.1.2.2 hand=5.1.1.2.2 targetUnits=0 count=1'
        "SCENARIO ENVGROUP_PICKUP ACTOR role=$Role seq=$seq $($payload[-1])"
        $payload+='actor=2 idx=1 hand=6.1.1.3.3 item=bb qty=5 detail=0000'
        "SCENARIO ENVGROUP_PICKUP ITEM role=$Role seq=$seq $($payload[-1])"
        $digest=Get-EnvironmentGroupDigest (($payload -join '|')+'|')
        $totalItems=if($after){4}else{3}
        "SCENARIO ENVGROUP_PICKUP END role=$Role seq=$seq ground=$ground roots=3 actors=2 items=$totalItems digest=$digest complete=1"
        if($seq -eq 1){"SCENARIO ENVGROUP_PICKUP PICKUP role=$Role ms=100050 source=aa hand=$target actor=5.1.1.1.1 before=1 out=5.1.1.9.9 ok=1"}
    }
    "SCENARIO ENVGROUP_PICKUP TERMINAL role=$Role pass=1 sdkOnly=1 networkAcceptance=0 samples=8"
}
function Update-PickupDigest([string[]]$Lines) {
    $payload=@()
    foreach($line in $Lines) {
        if($line -match 'SCENARIO ENVGROUP_(?:PICKUP|NATIVE_TRYADD) (?:GROUND|ROOT|ACTOR|ITEM) role=\w+ seq=\d+ (?<row>.+)$'){$payload+=$Matches.row}
        if($line -match 'SCENARIO ENVGROUP_(?:PICKUP|NATIVE_TRYADD) END '){
            $digest=Get-EnvironmentGroupDigest (($payload -join '|')+'|')
            $line=$line -replace 'digest=[0-9a-f]+',"digest=$digest"
            $payload=@()
        }
        $line
    }
}
function New-NativeEvidence([string]$Role,[string[]]$FirstRows) {
    $recipe=New-PickupRecipe 'ore';$key=(Get-GroupPickupRecipeParts $recipe).Key
    $settled=@($FirstRows|Where-Object {$_ -match 'SCENARIO ENVGROUP_PICKUP (?:GROUND|ROOT|ACTOR|ITEM) role=\w+ seq=9 '})
    for($seq=1;$seq -le 9;$seq++){
        $after=$seq -gt 1;$phase=if($after){'after'}else{'baseline'}
        $ms=108000+$seq*1000;$clock=if($after){(11+$seq/10).ToString('0.0',[Globalization.CultureInfo]::InvariantCulture)}else{'11'}
        $ground=if($after){1}else{2};$items=if($after){5}else{4}
        "SCENARIO ENVGROUP_NATIVE_TRYADD BEGIN role=$Role seq=$seq phase=$phase ms=$ms world=99 load=3 gen=7 clock=$clock ground=$ground roots=3 actors=2 target=bb hand=5.3.3.5.6 item=$key qty=2 recipient=5.1.1.1.1 complete=1 paired=1 live=1 paused=0"
        $payload=@()
        foreach($old in $settled){
            $line=$old -replace 'ENVGROUP_PICKUP','ENVGROUP_NATIVE_TRYADD' -replace ' seq=9 ',(" seq=$seq ")
            if($after -and $line -match ' GROUND .* source=bb '){continue}
            if($after -and $line -match ' GROUND .* source=- '){$line=$line -replace ' idx=2 ',' idx=1 '}
            if($after -and $line -match ' ROOT .* source=bb '){
                $line=$line -replace 'present=1 hand=5\.3\.3\.5\.6 rootPose=02030405 respawn=0 recipe=[0-9a-f]+ pose=bb values=cc parent=2\.1\.1\.1\.1 owner=11\.0\.0\.0\.0 persistent=13\.2\.3\.0\.0',
                    'present=0 hand=0.0.0.0.0 rootPose=02030405 respawn=100 recipe=- pose=- values=- parent=0.0.0.0.0 owner=0.0.0.0.0 persistent=0.0.0.0.0'
            }
            if($line -match ' ACTOR .* idx=1 '){
                $units=if($after){'2'}else{'0'};$count=if($after){'4'}else{'3'}
                $line=$line -replace 'targetUnits=3',("targetUnits=$units") -replace 'count=3',("count=$count")
            }
            if($after -and $line -match ' ACTOR .* idx=2 '){
                $added="SCENARIO ENVGROUP_NATIVE_TRYADD ITEM role=$Role seq=$seq actor=1 idx=4 hand=5.3.3.9.9 item=$key qty=2 detail=0000"
                $payload+=($added -replace '^.+ seq=[0-9]+ ','');$added
            }
            $payload+=($line -replace '^.+ seq=[0-9]+ ','');$line
        }
        $digest=Get-EnvironmentGroupDigest (($payload -join '|')+'|')
        "SCENARIO ENVGROUP_NATIVE_TRYADD END role=$Role seq=$seq ground=$ground roots=3 actors=2 items=$items digest=$digest complete=1"
        if($seq -eq 1){
            "SCENARIO ENVGROUP_NATIVE_TRYADD ATTEMPT role=$Role ms=109050 source=bb hand=5.3.3.5.6 actor=5.1.1.1.1 before=0 qty=2 called=1 fault=0 nativeReturn=1 sourceReadable=1 occupied=0 respawn=100 actorUnitsReadable=1 actorUnits=2 originalInActor=1 originalHand=5.3.3.9.9 oldChildResolves=0 sourceReferenceReadable=1 oldChildReferencesSource=0 targetReadSafe=0 targetMutationSafe=0"
        }
    }
}
function Assert-PickupFixture([string[]]$HostLines,[string[]]$JoinLines,[bool]$Expected,[string]$Case) {
    $result=Test-EnvironmentGroupNativePickupPair -HostLines $HostLines -JoinLines $JoinLines
    if($result.Passed -ne $Expected){throw "$Case expected $Expected; $($result.Errors -join '; ')"}
}
$hostFirst=@(New-PickupEvidence HOST);$joinFirst=@(New-PickupEvidence JOIN)
$hostRows=@($hostFirst|Where-Object {$_ -notmatch ' TERMINAL '})+@(New-NativeEvidence HOST $hostFirst)+@($hostFirst[-1])
$joinRows=@($joinFirst|Where-Object {$_ -notmatch ' TERMINAL '})+@(New-NativeEvidence JOIN $joinFirst)+@($joinFirst[-1])
Assert-PickupFixture $hostRows $joinRows $true 'complete independent two-path native SDK evidence'
$bad=@($joinRows|ForEach-Object {
    if($_ -match 'BEGIN role=JOIN ' -or $_ -match 'END role=JOIN '){
        if($_ -match 'ground=3'){$_.Replace('ground=3','ground=4')}else{$_.Replace('ground=2','ground=3')}
    }elseif($_ -match 'GROUND role=JOIN seq=([0-9]+) idx=([0-9]+) .*source=- '){
        $_
        $next=[int]$Matches[2]+1
        $_ -replace ' idx=[0-9]+ '," idx=$next "
    }else{$_}
})
$duplicateGround=Test-EnvironmentGroupNativePickupPair -HostLines $hostRows -JoinLines @(Update-PickupDigest $bad)
if($duplicateGround.Passed -or -not (@($duplicateGround.Errors|Where-Object {$_ -match 'duplicate native ground physical hand'}).Count)){
    throw "duplicate unknown physical hand must fail for full-hand uniqueness; $($duplicateGround.Errors -join '; ')"
}
$bad=@($joinRows|ForEach-Object {
    if($_ -match 'ITEM role=JOIN seq=2 actor=1 idx=2'){$_.Replace('qty=2','qty=3')}
    elseif($_ -match 'ACTOR role=JOIN seq=2 idx=1'){$_.Replace('targetUnits=3','targetUnits=4')}
    else{$_}
})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'target quantity conservation rejects valid digest with extra unit'
$bad=@($joinRows|ForEach-Object {if($_ -match 'GROUND role=JOIN seq=1 idx=2'){$_.Replace('source=bb','source=aa')}else{$_}})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'duplicate original native source row is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'PICKUP role=JOIN'){$_.Replace('source=aa','source=bb')}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'wrong original source cannot count as pickup'
$bad=@($joinRows|ForEach-Object {if($_ -match 'ITEM role=JOIN seq=2 actor=2'){$_.Replace('qty=5','qty=4')}else{$_}})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'unrelated actor inventory loss is rejected'
$recipe=New-PickupRecipe;$key=(Get-GroupPickupRecipeParts $recipe).Key
$bad=@($joinRows|ForEach-Object {
    if($_ -match 'BEGIN role=JOIN seq=2 '){$_.Replace('ground=2','ground=3')}
    elseif($_ -match 'ROOT role=JOIN seq=2 idx=1'){
        $_ -replace 'present=0 hand=0\.0\.0\.0\.0 rootPose=01020304 respawn=100 recipe=- pose=- values=- parent=0\.0\.0\.0\.0 owner=0\.0\.0\.0\.0 persistent=0\.0\.0\.0\.0',
            "present=1 hand=5.2.3.9.9 rootPose=01020304 respawn=100 recipe=$recipe pose=aa values=bb parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"
    }
    elseif($_ -match 'END role=JOIN seq=2 '){$_.Replace('ground=2','ground=3')}
    elseif($_ -match 'GROUND role=JOIN seq=2 idx=2'){
        $_
        "SCENARIO ENVGROUP_PICKUP GROUND role=JOIN seq=2 idx=3 hand=5.2.3.9.9 source=aa state=dddd item=$key qty=2 physical=1 parent=2.1.1.1.1 owner=11.0.0.0.0 persistent=13.2.3.0.0"
    }
    else{$_}
})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'premature native respawn is rejected'
$bad=@($joinRows|Where-Object {$_ -notmatch 'GROUND role=JOIN seq=2 idx=2'})
Assert-PickupFixture $hostRows $bad $false 'incomplete original physical census is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'ROOT role=JOIN seq=2 idx=1'){$_.Replace('respawn=100','respawn=10')}else{$_}})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'native clock must remain in the future'
$bad=@($joinRows|ForEach-Object {if($_ -match 'BEGIN role=JOIN seq=4'){$_.Replace('ms=103000','ms=102001')}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'burst samples cannot replace one-second spacing'
Assert-PickupFixture $hostRows @($joinRows|Where-Object {$_ -notmatch 'TERMINAL role=JOIN'}) $false 'terminal cannot be inferred from rows'
Assert-PickupFixture $hostRows $joinFirst $false 'first path alone is not complete two-path evidence'
$bad=@($joinRows|Where-Object {$_ -notmatch 'SCENARIO ENVGROUP_NATIVE_TRYADD ATTEMPT '})
Assert-PickupFixture $hostRows $bad $false 'native attempt cannot be inferred from readbacks'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace ' fault=0 ',' '}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'malformed native attempt is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_;$_}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'duplicate native attempt is rejected'
$attempt=@($joinRows|Where-Object {$_ -match 'NATIVE_TRYADD ATTEMPT '})[0]
$bad=@($joinRows|Where-Object {$_ -ne $attempt})
$start=@($bad|Where-Object {$_ -match 'NATIVE_TRYADD BEGIN .* seq=1 '})[0]
$index=[Array]::IndexOf($bad,$start)
$bad=@($bad[0..($index-1)])+@($attempt)+@($bad[$index..($bad.Count-1)])
Assert-PickupFixture $hostRows $bad $false 'native attempt before its baseline is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace ' fault=0 ',' fault=1 '}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native fault is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace 'oldChildReferencesSource=0','oldChildReferencesSource=1'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'retained native source link is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace 'targetReadSafe=0','targetReadSafe=1'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'stale native child read safety claim is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace 'source=bb','source=aa'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'attempt must name the second physical source'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace 'actorUnits=2','actorUnits=3'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native immediate actor quantity mismatch is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ATTEMPT '){$_ -replace 'originalHand=5.3.3.9.9','originalHand=5.3.3.9.8'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native original physical hand must reach actor inventory'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD ITEM .* seq=2 actor=1 idx=4 '){$_ -replace ' qty=2 ',' qty=3 '}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native row digest mismatch is rejected'
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'native item quantity mismatch is rejected despite valid digest'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD GROUND .* seq=1 idx=1 '){$_ -replace 'source=bb','source=dd'}else{$_}})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'second baseline must retain settled physical source identity'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD GROUND .* seq=2 idx=1 '){$_ -replace ' qty=1 ',' qty=2 '}else{$_}})
Assert-PickupFixture $hostRows @(Update-PickupDigest $bad) $false 'native after sample must conserve other physical ground items'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD BEGIN .* seq=2 '){$_ -replace 'gen=7','gen=8'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native readback generation drift is rejected'
$bad=@($joinRows|ForEach-Object {if($_ -match 'NATIVE_TRYADD BEGIN .* seq=4 '){$_ -replace 'ms=112000','ms=111001'}else{$_}})
Assert-PickupFixture $hostRows $bad $false 'native readbacks must be a second apart'
$bad=@($joinRows|Where-Object {$_ -notmatch 'ENVGROUP_NATIVE_TRYADD .* seq=9 '})
Assert-PickupFixture $hostRows $bad $false 'seven native readbacks cannot pass'
