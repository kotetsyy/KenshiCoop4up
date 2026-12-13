# Real native world-item and complete inventory observations only; submission is not success.
# A pending JOIN pickup SAMPLE is complete native evidence, never READY:
# pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1
# targetEpoch/targetDigest name the authenticated newer HOST catalogue; epoch/
# digest remain the applied BEFORE, identityGeneration stays pinned, ITEM bound=0.
# Pending ITEM interaction is the actual native query: -1 occupied, 0 empty.
# There is no inventory grant claim. Only a real complete target AFTER closes it.
# Pending loaded rows retain actual raw identity/hash and add baselineNative,
# baselineLoadedSource/Instance/Zone as explicit comparison evidence. Only a
# pinned local witness (including loadedOnGround=0/1) permits a copied view.
# JOIN native queue completion is a distinct, positively witnessed local phase:
# selected empty ITEM and its pending SAMPLE both carry nativeOperationPending=0
# nativeOperationComplete=1. It already matches the independently reconstructed
# HOST native target/deadline, but grants no catalogue readiness or actor delta.
# HOST before-publication pickup evidence is a separate read-only phase:
# handoffBasis=host_native_before_publish hostNativePending=1, with the original
# epoch/digest and no target forecast. interactionPolicy=host_authority retains
# actual native interactions; only JOIN catalogue handoff blocks interactions.
# Its exact retained request and full native AFTER must close in a genuinely
# published newer HOST checkpoint, never count as READY or a paired AFTER.
function ConvertFrom-EnvironmentFields([string]$Line) {
    $result=@{}
    foreach ($m in [regex]::Matches($Line,"(?<key>[A-Za-z][A-Za-z0-9]*)=(?:'(?<quoted>[^']*)'|(?<plain>[^\s]+))")) {
        $key=$m.Groups['key'].Value
        if ($result.ContainsKey($key)) { throw "duplicate environment field: $key" }
        $result[$key]=if ($m.Groups['quoted'].Success) { $m.Groups['quoted'].Value } else { $m.Groups['plain'].Value }
    }
    return $result
}
# GetTickCount is a uint32 clock. Only differences shorter than half a cycle
# have an unambiguous order; callers reject the exact half-cycle boundary.
function Get-EnvironmentTickDelta([uint32]$Tick,[uint32]$Reference) {
    [long]$delta=([uint64]$Tick+4294967296-[uint64]$Reference)%4294967296
    if($delta -ge 2147483648){$delta-=4294967296}
    return $delta
}
function Assert-EnvironmentObservationClock($Fields,[string]$StartTick='') {
    foreach($field in @('t','tick','startTick')){
        if($Fields[$field] -cnotmatch '^(0|[1-9][0-9]*)$'){throw "missing/invalid native observation $field"}
        [void][uint32]::Parse($Fields[$field])
    }
    if($StartTick -cne '' -and $Fields.startTick -cne $StartTick){throw 'native observation changed its original start tick'}
    $elapsed=([uint64][uint32]$Fields.tick+4294967296-[uint64][uint32]$Fields.startTick)%4294967296
    if($elapsed -ge 2147483648 -or $elapsed -lt [uint32]$Fields.t -or
        $elapsed -gt [uint64][uint32]$Fields.t+1000){throw 'native observation elapsed time is rebased or outside its original absolute frame'}
}
function Test-EnvironmentFullHand([string]$Hand) {
    if ($Hand -cnotmatch '^(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*)$' -or $Hand -eq '0,0,0,0,0') { return $false }
    foreach ($part in $Hand.Split(',')) { [uint32]$value=0; if (-not [uint32]::TryParse($part,[ref]$value)) { return $false } }
    return $true
}
function Test-EnvironmentZeroHand([string]$Hand) { return $Hand -ceq '0,0,0,0,0' }
function Get-EnvironmentGroupKey($Row) {
    return "$($Row.groupSource)`0$($Row.groupInstance)`0$($Row.groupSID)`0$($Row.groupPlacement)"
}
function Test-EnvironmentGroupNumberList([string]$Value,[int]$Count) {
    $parts=$Value.Split(',')
    if($parts.Count -ne $Count){return $false}
    foreach($part in $parts){
        [double]$number=0
        if(-not [double]::TryParse($part,[Globalization.NumberStyles]::Float,
            [Globalization.CultureInfo]::InvariantCulture,[ref]$number) -or
            [double]::IsNaN($number) -or [double]::IsInfinity($number)){return $false}
    }
    return $true
}
function Test-EnvironmentParentAnchor($Row) {
    if ($Row.parentPresent -cnotin @('0','1') -or $Row.parentType -cnotin @('0','1') -or
        $Row.parentOwner -cnotmatch '^(0|[1-9][0-9]*)$' -or
        -not (Test-EnvironmentGroupNumberList $Row.parentPos 3)) { return $false }
    $key=$Row.parentKey.Split(',')
    if ($key.Count -ne 5) { return $false }
    try {
        [void][uint32]::Parse($Row.parentOwner)
        foreach ($part in $key) {
            if ($part -cnotmatch '^(0|[1-9][0-9]*)$') { return $false }
            [void][uint32]::Parse($part)
        }
        foreach ($part in $Row.parentPos.Split(',')) {
            if ([Math]::Abs([double]::Parse($part,[Globalization.CultureInfo]::InvariantCulture)) -gt 9.0e15) { return $false }
        }
    } catch { return $false }
    if ($Row.parentPresent -ceq '0') {
        return $Row.parent -ceq '' -and $Row.parentSID -ceq '' -and $Row.parentType -ceq '0' -and
            $Row.parentOwner -ceq '0' -and $Row.parentKey -ceq '0,0,0,0,0' -and $Row.parentPos -ceq '0,0,0'
    }
    if ($Row.parentSID -ceq '') { return $false }
    if ($Row.parentType -ceq '0') { return $Row.parentOwner -ceq '0' -and $Row.parentKey -ceq '0,0,0,0,0' }
    return $Row.parent -cne '' -and $key[0] -ceq '1' -and ($key[3] -cne '0' -or $key[4] -cne '0')
}
function Test-EnvironmentSameParentAnchor($A,$B) {
    foreach ($field in @('parent','parentSID','parentPresent','parentType','parentOwner','parentKey')) {
        if ($A[$field] -cne $B[$field]) { return $false }
    }
    $aPos=$A.parentPos.Split(',');$bPos=$B.parentPos.Split(',')
    for ($i=0;$i -lt 3;$i++) {
        $aNumber=[double]::Parse($aPos[$i],[Globalization.CultureInfo]::InvariantCulture)
        $bNumber=[double]::Parse($bPos[$i],[Globalization.CultureInfo]::InvariantCulture)
        if ([Math]::Abs($aNumber-$bNumber) -ge 0.01) { return $false }
    }
    return $true
}
function Test-EnvironmentSameGroupKey($A,$B) {
    return $A.groupPresent -ceq '1' -and $B.groupPresent -ceq '1' -and
        (Get-EnvironmentGroupKey $A) -ceq (Get-EnvironmentGroupKey $B)
}
function Test-EnvironmentSameGroupRoot($A,$B) {
    return (Test-EnvironmentSameGroupKey $A $B) -and
        $A.groupPos -ceq $B.groupPos -and $A.groupRot -ceq $B.groupRot
}
# Group sources keep their occupied-slot contract. A standalone candidate must
# name the authenticated saved source in the exact observed reported bar.
function Test-EnvironmentPickupCandidate($Row,$Sample) {
    if (-not (Test-EnvironmentFullHand $Row.hand)) { return $false }
    if ($Sample.ContainsKey('roomSID') -and ($Row.parentPresent -cne '1' -or
        $Row.parent -cne $Sample.room -or $Row.parentSID -cne $Sample.roomSID)) { return $false }
    if ($Row.groupPresent -ceq '1') { return $Row.groupOccupied -ceq '1' }
    return $Row.loadedPresent -ceq '1' -and $Row.loadedKnown -ceq '1' -and
        $Row.loadedSource -cne '' -and $Row.loadedInstance -cne '' -and
        $Row.loadedZone -cmatch '^(0|[1-5]?[0-9]|6[0-3]),(0|[1-5]?[0-9]|6[0-3])$' -and
        $Row.loadedLocalSource -cne '' -and $Row.loadedLocalInstance -cne '' -and
        $Row.loadedToken -cmatch '^[1-9][0-9]*$' -and $Row.loadedGeneration -cmatch '^[1-9][0-9]*$' -and
        $Row.loadedRevision -cmatch '^[1-9][0-9]*$' -and
        $Sample.room -cne '' -and $Sample.roomSID -cne '' -and
        $Row.parentPresent -ceq '1' -and $Row.parent -ceq $Sample.room -and $Row.parentSID -ceq $Sample.roomSID
}
function Test-EnvironmentStandaloneSourceProof($Sample,$Id,[string]$Instances) {
    return $Sample.Fields.selectedId -ceq $Id -and $Sample.Fields.sourceKind -ceq 'standalone' -and
        $Sample.Fields.sourceInstances -ceq $Instances -and $Sample.Fields.sourceCensus -ceq '1'
}
# Inventory metadata is losslessly escaped by the harness, not truncated to fit
# a log line. Native char[48] identities have at most 47 non-NUL bytes.
function ConvertFrom-EnvironmentInventoryString([string]$Value) {
    $bytes=New-Object 'System.Collections.Generic.List[byte]'
    for($i=0;$i -lt $Value.Length;$i++){
        $c=[int][char]$Value[$i]
        if($c -eq 37){
            if($i+2 -ge $Value.Length -or $Value.Substring($i+1,2) -cnotmatch '^[0-9A-F]{2}$'){throw 'invalid inventory metadata escape'}
            $c=[Convert]::ToInt32($Value.Substring($i+1,2),16);$i+=2
            if($c -ge 32 -and $c -lt 127 -and $c -notin @(37,39)){throw 'noncanonical inventory metadata escape'}
        }elseif($c -lt 32 -or $c -ge 127 -or $c -eq 39){throw 'unescaped inventory metadata byte'}
        if($c -eq 0){throw 'embedded NUL in inventory metadata'}
        $bytes.Add([byte]$c)
    }
    if($bytes.Count -gt 47){throw 'truncated or overlong inventory metadata'}
    # Latin-1 preserves every native byte; no locale-dependent decoding loss.
    return [Text.Encoding]::GetEncoding(28591).GetString($bytes.ToArray())
}
function Get-EnvironmentInventoryIdentity($Row) {
    $key=''
    foreach($field in @('sid','type','quality','level','equipped','slot','locked','section','manufacturer','material')){
        $value=[string]$Row[$field];$key+="$($value.Length):$value"
    }
    return $key
}
function Test-EnvironmentInventoryParents($Rows) {
    foreach($row in $Rows){
        $parent=[int]$row.parentIdx
        if($parent -ne 0 -and ($parent -gt $Rows.Count -or $parent -eq [int]$row.ordinal -or
            [int]$Rows[$parent-1].parentIdx -ne 0)){return $false}
    }
    return $true
}
function Get-EnvironmentInventoryUnits($Rows,[int]$Parent) {
    $units=New-Object 'System.Collections.Generic.Dictionary[string,decimal]' ([StringComparer]::Ordinal)
    foreach($row in $Rows){
        if([int]$row.parentIdx -ne $Parent -or [decimal]$row.qty -eq 0){continue}
        $identity=Get-EnvironmentInventoryIdentity $row
        if(-not $units.ContainsKey($identity)){$units[$identity]=0}
        $units[$identity]+=[decimal]$row.qty
    }
    return ,$units
}
function Test-EnvironmentInventoryUnitMaps($A,$B) {
    if($A.Count -ne $B.Count){return $false}
    foreach($key in $A.Keys){if(-not $B.ContainsKey($key) -or $A[$key] -ne $B[$key]){return $false}}
    return $true
}
function Test-EnvironmentInventoryEquivalent($A,$B) {
    if($A.Count -gt 4096 -or $B.Count -gt 4096 -or
        -not (Test-EnvironmentInventoryParents $A) -or -not (Test-EnvironmentInventoryParents $B)){return $false}
    $containers=New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
    foreach($rows in @(@{Rows=$A},@{Rows=$B})){
        foreach($row in $rows.Rows){
            if([int]$row.parentIdx -ne 0){[void]$containers.Add((Get-EnvironmentInventoryIdentity $rows.Rows[[int]$row.parentIdx-1]))}
        }
    }
    $matched=@{}
    foreach($row in $A){
        if([int]$row.parentIdx -ne 0 -or -not $containers.Contains((Get-EnvironmentInventoryIdentity $row))){continue}
        $found=$false
        foreach($candidate in $B){
            if([int]$candidate.parentIdx -ne 0 -or $matched.ContainsKey([string]$candidate.ordinal) -or
                (Get-EnvironmentInventoryIdentity $row) -cne (Get-EnvironmentInventoryIdentity $candidate) -or
                [decimal]$row.qty -ne [decimal]$candidate.qty){continue}
            if(Test-EnvironmentInventoryUnitMaps (Get-EnvironmentInventoryUnits $A ([int]$row.ordinal)) (Get-EnvironmentInventoryUnits $B ([int]$candidate.ordinal))){
                $matched[[string]$candidate.ordinal]=$true;$found=$true;break
            }
        }
        if(-not $found){return $false}
    }
    foreach($row in $B){
        if([int]$row.parentIdx -eq 0 -and $containers.Contains((Get-EnvironmentInventoryIdentity $row)) -and
            -not $matched.ContainsKey([string]$row.ordinal)){return $false}
    }
    $aUnits=Get-EnvironmentInventoryUnits $A 0;$bUnits=Get-EnvironmentInventoryUnits $B 0
    foreach($key in $containers){[void]$aUnits.Remove($key);[void]$bUnits.Remove($key)}
    return (Test-EnvironmentInventoryUnitMaps $aUnits $bUnits)
}
function Test-EnvironmentInventoryPickup($Before,$After,$Source,[decimal]$Quantity) {
    if($Quantity -le 0 -or $Quantity -ne [decimal]$Source.qty){return $false}
    foreach($row in $After){
        $same=$true
        foreach($field in @('sid','type','quality','level','locked','manufacturer','material')){
            if($row[$field] -cne $Source[$field]){$same=$false;break}
        }
        if(-not $same -or $row.equipped -cne '0' -or [decimal]$row.qty -lt $Quantity){continue}
        $original=$row.qty
        try{
            $row.qty=([decimal]$row.qty-$Quantity).ToString([Globalization.CultureInfo]::InvariantCulture)
            if(Test-EnvironmentInventoryEquivalent $Before $After){return $true}
        }finally{$row.qty=$original}
    }
    return $false
}
function Get-EnvironmentInventoryRecipeUnits($Rows,$Source) {
    [decimal]$units=0
    foreach($row in $Rows){
        $same=$true
        foreach($field in @('sid','type','quality','level','locked','manufacturer','material')){
            if($row[$field] -cne $Source[$field]){$same=$false;break}
        }
        if($same){$units+=[decimal]$row.qty}
    }
    return $units
}
function Get-EnvironmentNativeEvidence([string[]]$Lines,[string]$Side,[switch]$Lifecycle) {
    $open=@{}; $inventory=@{}; $inventoryRows=@{}; $samples=@(); $pendingSamples=@(); $phases=@(); $pickups=@(); $errors=@(); $seen=@{}; $seenTimes=@{}; $lineNumber=0;$admitted=$false
    $startTick='';$rebind=$null;$rebindPhase=$null;$rebindReject=$null
    foreach ($line in $Lines) {
        $lineNumber++
        if ($line -notmatch 'SCENARIO ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE|PHASE|PICKUP|MUTATE|FIXTURE-REJECT|TERMINAL|SENTINEL-REBIND) ') { continue }
        $kind=$Matches[1]
        try {
            $f=ConvertFrom-EnvironmentFields $line
            if ($f.side -cne $Side) { throw 'wrong native evidence side' }
            if($f.ContainsKey('failed') -and $f.failed -cne '0'){throw 'native environment evidence reports failure'}
            $hostSampleFields=@('hostNativePending','nativeRequestOwner','nativeRequestId','interactionPolicy')
            $hostEmptyFields=@('hostNativeEmpty','hostEmptyExpectedNative','hostObservedNative','hostObservedRespawn')
            if($Lifecycle -and (@(($hostSampleFields+$hostEmptyFields)|Where-Object {$f.ContainsKey($_)}).Count -or
                ($Side -ceq 'HOST' -and $f.ContainsKey('nativeOperationPending')))){
                throw 'HOST native before-publication witness is not supported in lifecycle mode'
            }
            if(@($hostSampleFields|Where-Object {$f.ContainsKey($_)}).Count -and
                ($kind -cne 'SAMPLE' -or $Side -cne 'HOST')){throw 'HOST native pickup sample witness on unrelated evidence'}
            if(@($hostEmptyFields|Where-Object {$f.ContainsKey($_)}).Count -and
                ($kind -cne 'ITEM' -or $Side -cne 'HOST')){throw 'HOST native empty witness on unrelated evidence'}
            if($f.ContainsKey('nativeOperationComplete') -and
                ($Lifecycle -or $Side -cne 'JOIN' -or $kind -cnotin @('ITEM','SAMPLE') -or
                 $f.nativeOperationComplete -cne '1' -or $f.nativeOperationPending -cne '0')){
                throw 'invalid or wrong-side completed native operation witness'
            }
            if($f.ContainsKey('nativeOperationPending') -and
                $kind -cne 'ITEM' -and ($kind -cne 'SAMPLE' -or
                ($Side -cne 'HOST' -and -not $f.ContainsKey('nativeOperationComplete')))){
                throw 'native operation marker on unrelated evidence'
            }
            if($kind -in @('SAMPLE','PICKUP')){
                Assert-EnvironmentObservationClock $f $startTick
                if($startTick -ceq ''){$startTick=$f.startTick}
            }
            if($kind -eq 'SENTINEL-REBIND'){
                if(-not $Lifecycle -or -not $admitted -or $rebind){throw 'unexpected or overlapping protected-set rebind proof'}
                foreach($field in @('world','oldLoad','load','oldGeneration','identityGeneration','scope','epoch','protected')){
                    if($f[$field] -cnotmatch '^[1-9][0-9]*$'){throw "invalid protected-set rebind $field"}
                    if($field -ceq 'world'){[void][uint64]::Parse($f[$field])}else{[void][uint32]::Parse($f[$field])}
                }
                if($f.transition -cnotin @('native_unload_return','native_reconnect_new_load') -or
                    $f.priorSetBijection -cne '1' -or $f.semanticStateUnchanged -cne '1' -or
                    $f.censusClosed -cne '1' -or $f.envAuthority -cne 'none' -or
                    $f.digest -cnotmatch '^[0-9a-fA-F]{8}$' -or
                    -not (Test-EnvironmentFullHand $f.oldHand) -or -not (Test-EnvironmentFullHand $f.hand)){throw 'missing complete native protected-set rebind proof'}
                $prior=$samples[-1].Fields
                if($f.world -cne $prior.world -or $f.oldLoad -cne $prior.load -or $f.protected -cne $prior.protected -or
                    ($f.transition -ceq 'native_unload_return' -and ($f.load -cne $f.oldLoad -or $f.identityGeneration -cne $f.oldGeneration -or [uint32]$f.scope -le [uint32]$prior.scope)) -or
                    ($f.transition -ceq 'native_reconnect_new_load' -and $f.load -ceq $f.oldLoad)){
                    throw 'protected-set rebind does not follow its prior native scope'
                }
                $rebind=$f;continue
            }
            if($kind -eq 'TERMINAL'){
                if($f.pass -cne '1' -or $f.failed -cne '0'){throw 'native environment terminal reports failure'}
                continue
            }
            if($kind -eq 'FIXTURE-REJECT'){
                if($Lifecycle -and $admitted -and $rebind -and $rebindPhase -and -not $rebindReject -and
                    $f.phase -ceq 'stabilize' -and $f.reason -ceq 'rebound_full_set_awaiting_fresh_unchanged_sample' -and
                    $f.terminal -ceq '0' -and $f.t -ceq $rebindPhase.t){
                    $rebindReject=$f;continue
                }
                if($f.terminal -ceq '1' -or $admitted){throw 'native environment capture rejected after admitted baseline'}
                continue
            }
            if ($kind -eq 'PHASE') {
                if($f.name -in @('protected_set_rebound_after_native_return','protected_set_rebound_after_native_reconnect')){
                    $expected=if($rebind -and $rebind.transition -ceq 'native_unload_return'){'protected_set_rebound_after_native_return'}else{'protected_set_rebound_after_native_reconnect'}
                    if(-not $Lifecycle -or -not $rebind -or $rebindPhase -or $f.name -cne $expected -or
                        $f.ok -cne '1' -or $f.t -cnotmatch '^(0|[1-9][0-9]*)$'){throw 'unproven positive protected-set rebind phase'}
                    [void][uint32]::Parse($f.t);$rebindPhase=$f
                }elseif($rebind){throw 'interrupted protected-set rebind evidence'}
                $phases+=,$f; continue
            }
            if ($kind -eq 'MUTATE') { throw 'direct MUTATE removal is not actual world pickup evidence' }
            if ($kind -eq 'PICKUP') {
                foreach ($field in @('t','world','load','scope','region','epoch','id','sourceHand','actorOwner','actorKey','qty','beforeUnits','nativeSubmitted','localId')) {
                    if (-not $f.ContainsKey($field)) { throw "missing pickup field $field" }
                }
                foreach ($field in @('world','load','scope','epoch','id','qty')) {
                    if ($f[$field] -notmatch '^[1-9][0-9]*$') { throw "invalid pickup $field" }
                    if ($field -in @('world','id')) { [void][uint64]::Parse($f[$field]) } else { [void][uint32]::Parse($f[$field]) }
                }
                if ($f.t -notmatch '^[0-9]+$' -or $f.region -notmatch '^-?[0-9]+,-?[0-9]+$' -or $f.actorOwner -notmatch '^(0|[1-9][0-9]*)$' -or $f.localId -notmatch '^(0|[1-9][0-9]*)$' -or $f.actorOwner -cne $f.localId -or $f.beforeUnits -notmatch '^[0-9]+$' -or $f.nativeSubmitted -cne '1' -or -not (Test-EnvironmentFullHand $f.sourceHand) -or -not (Test-EnvironmentFullHand $f.actorKey)) { throw 'unproven native pickup/recipient ownership' }
                [void][long]::Parse($f.t); [void][uint32]::Parse($f.actorOwner); [void][uint32]::Parse($f.localId); [void][uint32]::Parse($f.beforeUnits)
                $pickups+=,@{Fields=$f;Line=$lineNumber}; continue
            }
            foreach ($field in @('stage','t','world','load','scope','region','epoch')) { if (-not $f.ContainsKey($field)) { throw "missing native scope $field" } }
            if ($f.stage -notmatch '^[0-4]$' -or $f.t -notmatch '^[0-9]+$' -or $f.world -notmatch '^[0-9]+$' -or $f.load -notmatch '^[0-9]+$' -or $f.scope -notmatch '^[0-9]+$' -or $f.region -notmatch '^-?[0-9]+,-?[0-9]+$' -or $f.epoch -notmatch '^[0-9]+$') { throw 'invalid native scope' }
            [void][long]::Parse($f.t); [void][uint32]::Parse($f.load); [void][uint32]::Parse($f.scope); [void][uint32]::Parse($f.epoch)
            $key="$($f.stage)|$($f.t)|$($f.world)|$($f.load)|$($f.scope)|$($f.region)|$($f.epoch)"
            if ($seen.ContainsKey($key)) { throw 'duplicate native sample closure or row after closure' }
            if($kind -in @('INVENTORY','INVROW')){
                foreach($field in @('id','actorOwner','actorKey')){if(-not $f.ContainsKey($field)){throw "missing inventory field $field"}}
                if($f.id -cnotmatch '^[1-9][0-9]*$' -or $f.actorOwner -cnotmatch '^(0|[1-9][0-9]*)$' -or
                    -not (Test-EnvironmentFullHand $f.actorKey)){throw 'invalid native inventory actor'}
                [void][uint64]::Parse($f.id);[void][uint32]::Parse($f.actorOwner)
            }
            if($kind -eq 'INVROW'){
                $payload=($line -split 'SCENARIO ENVIRONMENT INVROW ',2)[1]
                if($payload -cnotmatch "^(?:[A-Za-z][A-Za-z0-9]*=(?:'[^']*'|[^\s']+)(?:\s+|$))+$"){throw 'malformed inventory row fields'}
                foreach($field in @('ordinal','parentIdx','hand','sid','type','qty','quality','level','equipped','slot','locked','section','manufacturer','material')){
                    if(-not $f.ContainsKey($field)){throw "missing inventory row field $field"}
                    if($field -in @('sid','manufacturer','material') -and
                        $payload -cnotmatch "(?:^|\s)$field='[^']*'(?:\s|$)"){throw "unquoted inventory metadata $field"}
                }
                foreach($field in @('ordinal','parentIdx','type','qty','quality','level','slot','section')){
                    if($f[$field] -cnotmatch '^(0|[1-9][0-9]*)$'){throw "invalid inventory row $field"}
                    [void][uint32]::Parse($f[$field])
                }
                if([uint32]$f.ordinal -lt 1 -or [uint32]$f.ordinal -gt 4096 -or [uint32]$f.parentIdx -gt 4096 -or
                    [uint32]$f.qty -lt 1 -or [uint32]$f.qty -gt 65535 -or [uint32]$f.quality -gt 65535 -or
                    [uint32]$f.level -gt 255 -or [uint32]$f.slot -gt 255 -or [uint32]$f.section -gt 65535 -or
                    $f.equipped -cnotin @('0','1') -or $f.locked -cnotin @('0','1') -or
                    $f.type -cnotin @('2','3','4','46') -or -not (Test-EnvironmentFullHand $f.hand) -or
                    $f.hand.Split(',')[0] -cnotin @('2','3','4','46')){throw 'invalid native inventory item'}
                foreach($field in @('sid','manufacturer','material')){$f[$field]=ConvertFrom-EnvironmentInventoryString $f[$field]}
                if($f.sid -ceq ''){throw 'empty inventory item identity'}
                if(-not $inventoryRows.ContainsKey($key)){$inventoryRows[$key]=@()}
                $inventoryRows[$key]+=,$f;continue
            }
            if ($kind -eq 'ITEM') {
                foreach ($field in @('id','bound','native','hand','sid','type','qty','condition','charges','manufacturer','material','grade','level','quality','locked','pos','rot','floor','flags','parent','parentSID','parentPresent','parentType','parentOwner','parentKey','parentPos','owner','persistent','ownerSID','ownerStream','ownerKey','persistentSID','persistentStream','persistentKey','groupPresent','groupOccupied','groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot','groupRespawn')) {
                    if (-not $f.ContainsKey($field)) { throw "missing native item field $field" }
                }
                foreach($field in @('sid','manufacturer','material')){$f[$field]=ConvertFrom-EnvironmentInventoryString $f[$field]}
                if($f.level -cnotmatch '^(0|[1-9][0-9]*)$' -or [uint32]$f.level -gt 255){throw 'invalid native source level'}
                [void](Get-EnvironmentGroupPlacementBytes $f.groupPlacement)
                if($f.groupPresent -cnotin @('0','1') -or $f.groupOccupied -cnotin @('0','1') -or
                    -not (Test-EnvironmentGroupNumberList $f.groupPos 3) -or
                    -not (Test-EnvironmentGroupNumberList $f.groupRot 4) -or
                    -not (Test-EnvironmentGroupNumberList $f.groupRespawn 1)){
                    throw 'invalid native group descriptor'
                }
                if($f.groupPresent -ceq '0'){
                    if($f.groupOccupied -cne '0' -or $f.groupSID -cne '' -or $f.groupSource -cne '' -or
                        $f.groupInstance -cne '' -or $f.groupPos -cne '0,0,0' -or
                        $f.groupRot -cne '0,0,0,0' -or $f.groupRespawn -cne '0' -or $f.groupPlacement -cne ('00'*32)){
                        throw 'standalone row carries fabricated native group state'
                    }
                }elseif($f.groupSID -ceq '' -or $f.groupSource -ceq '' -or $f.groupInstance -ceq ''){
                    throw 'native group lacks exact source identity'
                }
                if(-not (Test-EnvironmentParentAnchor $f)){throw 'invalid native parent anchor'}
                if($f.groupPresent -ceq '1' -and $f.groupOccupied -ceq '0'){
                    if(-not (Test-EnvironmentZeroHand $f.hand) -or $f.sid -cne '' -or $f.type -cne '0' -or
                        $f.qty -cne '0' -or $f.quality -cne '0' -or $f.locked -cne '0' -or
                        $f.grade -cne '0' -or $f.level -cne '0' -or $f.manufacturer -cne '' -or $f.material -cne '' -or
                        $f.condition -cne '0' -or $f.charges -cne '0/0' -or $f.floor -cne '0' -or
                        $f.flags -cne '0' -or $f.pos -cne $f.groupPos -or $f.rot -cne $f.groupRot -or
                        $f.owner -cne '' -or
                        $f.persistent -cne '' -or $f.ownerSID -cne '' -or $f.ownerStream -cne '0' -or
                        $f.ownerKey -cne '0,0,0,0,0' -or $f.persistentSID -cne '' -or
                        $f.persistentStream -cne '0' -or $f.persistentKey -cne '0,0,0,0,0'){
                        throw 'explicit empty group contains ghost item or owner bytes'
                    }
                }elseif($f.groupPresent -ceq '1' -and $f.type -cne '4'){
                    throw 'native group child is not a physical ITEM'
                }
                if ($f.ContainsKey('loadedPresent')) {
                    foreach ($field in @('loadedSource','loadedInstance','loadedZone','loadedKnown')) {
                        if (-not $f.ContainsKey($field)) { throw "missing native loaded source field $field" }
                    }
                    if ($f.loadedPresent -cnotin @('0','1') -or $f.loadedKnown -cnotin @('0','1') -or
                        $f.loadedZone -cnotmatch '^(0|[1-5]?[0-9]|6[0-3]),(0|[1-5]?[0-9]|6[0-3])$') {
                        throw 'invalid authenticated loaded source descriptor'
                    }
                    if ($f.loadedPresent -ceq '1' -and ($f.groupPresent -cne '0' -or
                        $f.loadedSource -ceq '' -or $f.loadedInstance -ceq '' -or $f.loadedKnown -cne '1')) {
                        throw 'standalone saved source lacks exact current native loaded witness'
                    }
                    if ($f.loadedPresent -ceq '1') {
                        foreach ($field in @('loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration','loadedRevision')) {
                            if (-not $f.ContainsKey($field) -or $f[$field] -ceq '') { throw "missing exact local saved witness $field" }
                        }
                        foreach ($field in @('loadedToken','loadedGeneration','loadedRevision')) {
                            if ($f[$field] -cnotmatch '^[1-9][0-9]*$') { throw "invalid local saved witness $field" }
                            [void][uint64]::Parse($f[$field])
                        }
                    }
                    if ($f.loadedPresent -ceq '0' -and ($f.loadedSource -cne '' -or
                        $f.loadedInstance -cne '' -or $f.loadedZone -cne '0,0' -or $f.loadedKnown -cne '0')) {
                        throw 'absent loaded source carries fabricated provenance'
                    }
                }
                if (-not $open.ContainsKey($key)) { $open[$key]=@() }
                $open[$key]+=,$f; continue
            }
            if ($kind -eq 'INVENTORY') {
                foreach ($field in @('qty','complete','inventoryCount','inventoryComplete','inventoryConserved')) { if (-not $f.ContainsKey($field)) { throw "missing inventory field $field" } }
                if ($f.qty -cnotmatch '^(0|[1-9][0-9]*)$' -or $f.complete -cne '1' -or
                    $f.inventoryCount -cnotmatch '^(0|[1-9][0-9]*)$' -or [uint32]$f.inventoryCount -gt 4096 -or
                    $f.inventoryComplete -cne '1' -or $f.inventoryConserved -cnotin @('0','1')) { throw 'incomplete/invalid native inventory' }
                [void][uint32]::Parse($f.qty)
                if (-not $inventory.ContainsKey($key)) { $inventory[$key]=@() }
                $inventory[$key]+=,$f; continue
            }
            $seen[$key]=$true
            $rows=@(if ($open.ContainsKey($key)) { $open[$key] })
            $actors=@(if ($inventory.ContainsKey($key)) { $inventory[$key] })
            $fullRows=@(if($inventoryRows.ContainsKey($key)){$inventoryRows[$key]})
            [void]$open.Remove($key); [void]$inventory.Remove($key);[void]$inventoryRows.Remove($key)
            if($rebind){
                $returning=$rebind.transition -ceq 'native_unload_return'
                $validStage=if($returning){$f.stage -ceq '3' -and [uint32]$f.t -ge 80000 -and [uint32]$f.t -lt 135000}else{$f.stage -ceq '4' -and [uint32]$f.t -ge 135000}
                if(-not $rebindPhase -or -not $rebindReject -or -not $validStage -or
                    $f.t -cne $rebindPhase.t -or $f.ready -cne '0' -or $f.preserved -cne '0' -or
                    $f.rosterComplete -cne '1'){throw 'protected-set rebind lacks its exact same-time pending observation'}
                foreach($field in @('world','load','scope','epoch','digest','protected')){
                    if($f[$field] -cne $rebind[$field]){throw "pending protected-set rebind scope mismatch: $field"}
                }
                foreach($field in @('region','room','roomSID','localId','actorCount')){
                    if($f[$field] -cne $samples[-1].Fields[$field]){throw "pending protected-set rebind changed native room/roster: $field"}
                }
                $rebind=$null;$rebindPhase=$null;$rebindReject=$null
                continue
            }
            $pendingFields=@('pending','authority','handoffBasis','interactionsBlocked','targetEpoch','targetDigest')+$hostSampleFields+@('nativeOperationPending','nativeOperationComplete')
            $pending=@($pendingFields|Where-Object {$f.ContainsKey($_)}).Count -gt 0
            $hostPending=$pending -and $Side -ceq 'HOST'
            if($pending){
                if($f.ContainsKey('granted') -or $f.ContainsKey('grantCheckpoint')){throw 'catalogue handoff is not an inventory grant'}
                if($Lifecycle -or -not $admitted -or $f.ready -cne '0' -or $f.pending -cne '1' -or $f.authority -cne 'none'){
                    throw 'invalid explicit native pickup handoff marker'
                }
                if($hostPending){
                    if($f.stage -cne '1' -or $f.handoffBasis -cne 'host_native_before_publish' -or
                        $f.hostNativePending -cne '1' -or $f.nativeOperationPending -cne '1' -or
                        $f.interactionPolicy -cne 'host_authority' -or $f.ContainsKey('interactionsBlocked') -or
                        $f.ContainsKey('targetEpoch') -or $f.ContainsKey('targetDigest')){
                        throw 'invalid HOST native before-publication marker or fabricated target/interaction policy'
                    }
                    foreach($field in @('nativeRequestOwner','nativeRequestId')){
                        if($f[$field] -cnotmatch '^[1-9][0-9]*$'){throw "missing/invalid HOST native pickup $field"}
                        [void][uint32]::Parse($f[$field])
                    }
                    if([uint32]$f.nativeRequestOwner -gt 3){throw 'HOST native pickup request owner is not a JOIN participant'}
                }elseif($Side -cne 'JOIN' -or $f.stage -cnotin @('1','2') -or
                    $f.handoffBasis -cne 'host_catalogue' -or $f.interactionsBlocked -cne '1'){
                    throw 'invalid explicit native pickup handoff marker'
                }
                foreach($field in $(if($hostPending){@('identityGeneration')}else{@('targetEpoch','identityGeneration')})){
                    if($f[$field] -cnotmatch '^[1-9][0-9]*$'){throw "missing/invalid native handoff $field"}
                    [void][uint32]::Parse($f[$field])
                }
                if(-not $hostPending -and ($f.targetDigest -cnotmatch '^[0-9a-fA-F]{8}$' -or
                    [uint32]$f.targetEpoch -le [uint32]$f.epoch)){
                    throw 'invalid native handoff target'
                }
                $prior=$samples[-1].Fields
                foreach($field in @('world','load','scope','region','epoch','digest','room','roomSID','localId','actorCount','protected','identityGeneration')){
                    if($f[$field] -cne $prior[$field]){throw "native handoff changed admitted baseline $field"}
                }
            }
            foreach($row in $rows){
                if(@($hostEmptyFields|Where-Object {$row.ContainsKey($_)}).Count -and -not $hostPending){
                    throw 'HOST native empty witness lacks its explicit HOST pending closure'
                }
            }
            if ($f.ready -cne '1' -and -not $pending) {
                # Intentional travel-away streaming remains the sole general wait.
                if($f.ready -cne '0' -or ($admitted -and (-not $Lifecycle -or $f.stage -cne '2' -or
                    [uint32]$f.t -lt 40000 -or [uint32]$f.t -ge 80000))){throw 'failed native observation after admitted baseline'}
                continue
            }
            $timeKey="$($f.stage)|$($f.t)"
            if ($seenTimes.ContainsKey($timeKey)) { throw 'repeated native observation time' }
            $seenTimes[$timeKey]=$true
            if ($f.world -eq '0' -or $f.load -eq '0' -or $f.scope -eq '0') { throw 'ready without admitted world/load/region scope' }
            foreach ($field in @('count','nativeCount','digest','nativeDigest','room','roomSID','protected','preserved','localId','actorCount','rosterComplete','clock')) {
                if (-not $f.ContainsKey($field)) { throw "missing native sample field $field" }
            }
            if(-not (Test-EnvironmentGroupNumberList $f.clock 1)){throw 'unreadable native world clock'}
            if ($f.count -notmatch '^[0-9]+$' -or $f.nativeCount -notmatch '^[0-9]+$' -or $f.protected -notmatch '^[1-9][0-9]*$' -or $f.preserved -ne '1') { throw 'missing native preservation/count proof' }
            if ($f.localId -notmatch '^(0|[1-9][0-9]*)$' -or $f.actorCount -notmatch '^[1-9][0-9]*$' -or $f.rosterComplete -cne '1') { throw 'missing complete native claimed-actor roster proof' }
            [void][uint32]::Parse($f.localId)
            if ($actors.Count -ne [int]$f.actorCount) { throw 'partial native claimed-actor inventory set' }
            if ($rows.Count -ne [int]$f.count -or $rows.Count -ne [int]$f.nativeCount -or $f.epoch -eq '0') { throw 'partial native membership' }
            if ($f.digest -notmatch '^[0-9a-fA-F]{8}$' -or $f.nativeDigest -notmatch '^[0-9a-fA-F]{8}$') { throw 'invalid native digest' }
            $ids=@{}; $hands=@{}; $groups=@{}; $actorRows=@{}
            if ([int]$f.stage -eq 0 -and @($rows|Where-Object {Test-EnvironmentPickupCandidate $_ $f}).Count -eq 0) {
                throw 'no authenticated physical source in the reported native room before pickup'
            }
            foreach ($row in $rows) {
                $emptyProofFields=@('emptyTransition','emptyExpectedNative','targetNative','targetRespawn','nativeOperationPending','nativeOperationComplete')
                if(@($emptyProofFields|Where-Object {$row.ContainsKey($_)}).Count -and
                    (-not $pending -or $row.groupPresent -cne '1' -or $row.groupOccupied -cne '0')){
                    throw 'empty transition proof is not a pending native empty group'
                }
                if(@($hostEmptyFields|Where-Object {$row.ContainsKey($_)}).Count -and
                    (-not $hostPending -or $row.groupPresent -cne '1' -or $row.groupOccupied -cne '0')){
                    throw 'HOST native empty proof is not a HOST pending empty group'
                }
                if($hostPending -and @(@('emptyTransition','emptyExpectedNative','targetNative','targetRespawn')|Where-Object {$row.ContainsKey($_)}).Count){
                    throw 'HOST native observation cannot claim a JOIN published target'
                }
                if($row.ContainsKey('nativeOperationComplete') -and
                    (-not $f.ContainsKey('nativeOperationComplete') -or $row.nativeOperationPending -cne '0')){
                    throw 'completed native ITEM lacks its matching pending SAMPLE phase'
                }
                if($Side -ceq 'JOIN' -and $f.ContainsKey('nativeOperationComplete') -and
                    $row.ContainsKey('nativeOperationPending') -and -not $row.ContainsKey('nativeOperationComplete')){
                    throw 'completed native SAMPLE contradicts selected ITEM phase'
                }
                $empty=$row.groupPresent -ceq '1' -and $row.groupOccupied -ceq '0'
                $bound=if($pending){'0'}else{'1'}
                if($hostPending){
                    if($row.interaction -cnotin @('-1','0','1') -or ($empty -and $row.interaction -cne '0')){
                        throw 'HOST pending item lacks its actual native interaction'
                    }
                }elseif($pending){
                    $interaction=if($empty){'0'}else{'-1'}
                    if($row.interaction -cne $interaction){throw 'pending native item interaction is not blocked'}
                }
                if ($row.bound -cne $bound -or $row.id -notmatch '^[1-9][0-9]*$' -or
                    $row.native -notmatch '^[0-9a-fA-F]{8}$' -or
                    (!$empty -and ($row.qty -notmatch '^[1-9][0-9]*$' -or -not (Test-EnvironmentFullHand $row.hand)))){
                    throw 'unbound/invalid native row'
                }
                [void][uint64]::Parse($row.id); [void][uint32]::Parse($row.qty)
                if(!$empty -and ($row.type -notin @('2','3','4','46') -or
                    $row.hand.Split(',')[0] -notin @('2','3','4','46'))){
                    throw 'non-item native object cannot prove world-item membership'
                }
                if ($ids.ContainsKey($row.id) -or (!$empty -and $hands.ContainsKey($row.hand))) { throw 'duplicate native/network identity' }
                if($row.groupPresent -ceq '1'){
                    $groupKey=Get-EnvironmentGroupKey $row
                    if($groups.ContainsKey($groupKey)){throw 'duplicate exact native group source key'}
                    $groups[$groupKey]=$row
                }
                $ids[$row.id]=$row;if(!$empty){$hands[$row.hand]=$true}
            }
            if($f.ContainsKey('nativeOperationComplete') -and
                @($rows|Where-Object {$_.ContainsKey('nativeOperationComplete')}).Count -ne 1){
                throw 'completed native SAMPLE lacks exactly one selected empty ITEM witness'
            }
            $physicalHands=New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::Ordinal)
            foreach($hand in $hands.Keys){[void]$physicalHands.Add($hand)}
            foreach ($actor in $actors) {
                $actorKey="$($actor.actorOwner)|$($actor.actorKey)"
                if ($actorRows.ContainsKey($actorKey)) { throw 'duplicate canonical inventory actor' }
                $entries=@($fullRows|Where-Object {$_.actorOwner -ceq $actor.actorOwner -and $_.actorKey -ceq $actor.actorKey})
                if($entries.Count -ne [int]$actor.inventoryCount){throw 'partial full native actor checkpoint'}
                $ordinals=@{}
                foreach($entry in $entries){
                    if($entry.id -cne $actor.id -or $ordinals.ContainsKey($entry.ordinal) -or
                        -not $physicalHands.Add($entry.hand)){throw 'duplicate physical inventory item or invalid checkpoint ordinal/selected ID'}
                    $ordinals[$entry.ordinal]=$entry
                }
                $ordered=@()
                for($index=1;$index -le $entries.Count;$index++){
                    if(-not $ordinals.ContainsKey([string]$index)){throw 'missing full inventory checkpoint ordinal'}
                    $ordered+=,$ordinals[[string]$index]
                }
                if(-not (Test-EnvironmentInventoryParents $ordered)){throw 'invalid/self/cyclic native inventory parent'}
                $actor['Rows']=$ordered
                $actorRows[$actorKey]=$actor
            }
            foreach($entry in $fullRows){
                if(-not $actorRows.ContainsKey("$($entry.actorOwner)|$($entry.actorKey)")){throw 'inventory row without claimed actor checkpoint'}
            }
            if ($actors.Count -lt 2 -or @($actors | Where-Object {$_.actorOwner -ceq $f.localId}).Count -eq 0) { throw 'missing current local claimed-actor inventory' }
            $sample=@{Fields=$f;Rows=$ids;Inventory=$actorRows;Line=$lineNumber}
            if($pending){$pendingSamples+=,$sample}
            else{$admitted=$true;$samples+=,$sample}
        } catch { $errors+="line ${lineNumber}: $($_.Exception.Message)";$rebind=$null;$rebindPhase=$null;$rebindReject=$null }
    }
    if ($open.Count -or $inventory.Count -or $inventoryRows.Count) { $errors+='unclosed/unpaired native item or inventory scope' }
    if($rebind){$errors+='unclosed protected-set rebind pending observation'}
    return @{Samples=$samples;PendingSamples=$pendingSamples;Phases=$phases;Pickups=$pickups;Errors=$errors}
}
function Test-EnvironmentSampleAgreement($HostSample,$JoinSample) {
    $h=$HostSample.Fields; $j=$JoinSample.Fields
    foreach ($field in @('world','stage','region','room','roomSID','epoch','digest','nativeDigest','count','nativeCount','actorCount')) { if ($h[$field] -cne $j[$field]) { return $false } }
    if ($h.localId -ceq $j.localId) { return $false }
    foreach ($actor in $HostSample.Inventory.Values) { if ($actor.actorOwner -cne $h.localId -and $actor.actorOwner -cne $j.localId) { return $false } }
    if ([Math]::Abs((Get-EnvironmentTickDelta $h.tick $j.tick)) -gt 1500 -or $HostSample.Rows.Count -ne $JoinSample.Rows.Count -or $HostSample.Inventory.Count -ne $JoinSample.Inventory.Count) { return $false }
    foreach ($id in $JoinSample.Rows.Keys) {
        if (-not $HostSample.Rows.ContainsKey($id)) { return $false }
        foreach ($field in @('native','sid','type','qty','condition','charges','pos','manufacturer','material','grade','level','quality','locked','floor','flags','owner','persistent','ownerSID','ownerStream','ownerKey','persistentSID','persistentStream','persistentKey','groupPresent','groupOccupied','groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot','groupRespawn','loadedPresent','loadedSource','loadedInstance','loadedZone','loadedKnown')) {
            if ($HostSample.Rows[$id][$field] -cne $JoinSample.Rows[$id][$field]) { return $false }
        }
        if (-not (Test-EnvironmentNativeRotation $HostSample.Rows[$id].rot $JoinSample.Rows[$id].rot)) { return $false }
        if (-not (Test-EnvironmentSameParentAnchor $HostSample.Rows[$id] $JoinSample.Rows[$id])) { return $false }
    }
    foreach ($actor in $JoinSample.Inventory.Keys) {
        if (-not $HostSample.Inventory.ContainsKey($actor)) { return $false }
        foreach ($field in @('id','qty')) { if ($HostSample.Inventory[$actor][$field] -cne $JoinSample.Inventory[$actor][$field]) { return $false } }
        if(-not (Test-EnvironmentInventoryEquivalent $HostSample.Inventory[$actor].Rows $JoinSample.Inventory[$actor].Rows)){return $false}
    }
    return $true
}
function Get-EnvironmentRecipeUnits($Sample,$Identity) {
    [decimal]$units=0
    foreach ($row in $Sample.Rows.Values) {
        $same=$true
        foreach ($field in @('sid','type','quality','level','locked','manufacturer','material','grade')) { if ($row[$field] -cne $Identity[$field]) { $same=$false; break } }
        if ($same) { $units += [decimal]$row.qty }
    }
    foreach ($actor in $Sample.Inventory.Values) { $units += [decimal]$actor.qty }
    return $units
}
function Test-EnvironmentWorldConservation($Before,$After,$Pickup,[switch]$Consumed) {
    if (-not $Before.Rows.ContainsKey($Pickup.id)) { return $false }
    $source=$Before.Rows[$Pickup.id]
    if(-not $Consumed){
        if($Before.Rows.Count -ne $After.Rows.Count){return $false}
        if($source.groupPresent -cne '1' -and
            (-not (Test-EnvironmentStandaloneSourceProof $Before $Pickup.id '1') -or
             -not (Test-EnvironmentStandaloneSourceProof $After $Pickup.id '1'))){return $false}
    }elseif ($source.groupPresent -ceq '1') {
        if (-not $After.Rows.ContainsKey($Pickup.id) -or $Before.Rows.Count -ne $After.Rows.Count) { return $false }
        $empty=$After.Rows[$Pickup.id]
        if($source.groupOccupied -cne '1' -or $empty.groupPresent -cne '1' -or $empty.groupOccupied -cne '0' -or
            $source.native -ceq $empty.native -or -not (Test-EnvironmentSameGroupRoot $source $empty) -or
            [double]::Parse($empty.groupRespawn,[Globalization.CultureInfo]::InvariantCulture) -le
                [double]::Parse($After.Fields.clock,[Globalization.CultureInfo]::InvariantCulture)) { return $false }
    } else {
        if (-not (Test-EnvironmentPickupCandidate $source $Before.Fields) -or
            -not (Test-EnvironmentStandaloneSourceProof $Before $Pickup.id '1') -or
            -not (Test-EnvironmentStandaloneSourceProof $After $Pickup.id '0') -or
            $After.Rows.ContainsKey($Pickup.id) -or $After.Rows.Count -ne $Before.Rows.Count-1) { return $false }
        foreach ($row in $After.Rows.Values) {
            if ($row.hand -ceq $source.hand -or ($row.loadedPresent -ceq '1' -and
                $row.loadedSource -ceq $source.loadedSource -and $row.loadedInstance -ceq $source.loadedInstance -and
                $row.loadedZone -ceq $source.loadedZone)) { return $false }
        }
    }
    foreach($id in $Before.Rows.Keys){
        if($Consumed -and $id -ceq $Pickup.id){continue}
        if(-not $After.Rows.ContainsKey($id)){return $false}
        $a=$Before.Rows[$id];$b=$After.Rows[$id]
        foreach($field in @('native','sid','type','qty','condition','charges','pos','manufacturer','material','grade','level','quality','locked','floor','flags','owner','persistent','ownerSID','ownerStream','ownerKey','persistentSID','persistentStream','persistentKey','groupPresent','groupOccupied','groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot','groupRespawn','loadedPresent','loadedSource','loadedInstance','loadedZone','loadedKnown')){
            if($a[$field] -cne $b[$field]){return $false}
        }
        if(-not (Test-EnvironmentNativeRotation $a.rot $b.rot)){return $false}
        if(-not (Test-EnvironmentSameParentAnchor $a $b)){return $false}
        if($After.Fields.stage -in @('0','1') -and $a.hand -cne $b.hand){return $false}
    }
    return $true
}
function Test-EnvironmentPickupTransition($Before,$After,$Pickup) {
    if($Before.Inventory.Count -ne $After.Inventory.Count -or
        -not (Test-EnvironmentWorldConservation $Before $After $Pickup -Consumed)){return $false}
    $source=$Before.Rows[$Pickup.id]
    $recipient="$($Pickup.actorOwner)|$($Pickup.actorKey)"
    foreach ($actor in $Before.Inventory.Keys) {
        if (-not $After.Inventory.ContainsKey($actor) -or $Before.Inventory[$actor].id -cne $Pickup.id -or $After.Inventory[$actor].id -cne $Pickup.id) { return $false }
        [decimal]$delta=[decimal]$After.Inventory[$actor].qty-[decimal]$Before.Inventory[$actor].qty
        if($Before.Inventory[$actor].inventoryConserved -cne '1' -or $After.Inventory[$actor].inventoryConserved -cne '1'){return $false}
        if ($actor -ceq $recipient) {
            if ($delta -ne [decimal]$Pickup.qty -or -not (Test-EnvironmentInventoryPickup $Before.Inventory[$actor].Rows $After.Inventory[$actor].Rows $source ([decimal]$Pickup.qty))) { return $false }
        }elseif ($delta -ne 0 -or -not (Test-EnvironmentInventoryEquivalent $Before.Inventory[$actor].Rows $After.Inventory[$actor].Rows)) { return $false }
    }
    return ((Get-EnvironmentRecipeUnits $Before $source) -eq (Get-EnvironmentRecipeUnits $After $source))
}
# The packed deadline is followed by the exact immutable placement and an
# absent, zeroed 268-byte loaded-source descriptor. Undo and reapply the actual
# placement bytes, not a zero substitute or a quantized reconstruction.
function Get-EnvironmentEmptyRespawnFingerprint([string]$Native,[string]$From,[string]$To,[string]$Placement) {
    if($Native -cnotmatch '^[0-9a-fA-F]{8}$'){return $null}
    try{
        [byte[]]$placementBytes=Get-EnvironmentGroupPlacementBytes $Placement
        $bytes=@()
        foreach($text in @($From,$To)){
            $value=[single]::Parse($text,[Globalization.CultureInfo]::InvariantCulture)
            if([single]::IsNaN($value) -or [single]::IsInfinity($value) -or $value -lt 0 -or [double]$value*1000 -ge [long]::MaxValue){return $null}
            $rounded=[single]([Math]::Floor([double]$value*1000+0.5)/1000)
            $part=[BitConverter]::GetBytes($rounded)
            if(-not [BitConverter]::IsLittleEndian){[array]::Reverse($part)}
            $bytes+=,$part
        }
        if($From -ceq $To){return $Native.ToLowerInvariant()}
        [uint64]$h=[Convert]::ToUInt32($Native,16)
        for($i=0;$i -lt 268;$i++){$h=($h*[uint64]899433627) -band [uint64]4294967295}
        for($i=$placementBytes.Length-1;$i -ge 0;$i--){$h=(($h*[uint64]899433627) -band [uint64]4294967295) -bxor [uint64]$placementBytes[$i]}
        for($i=3;$i -ge 0;$i--){$h=(($h*[uint64]899433627) -band [uint64]4294967295) -bxor [uint64]$bytes[0][$i]}
        foreach($b in $bytes[1]){$h=(($h -bxor [uint64]$b)*[uint64]16777619) -band [uint64]4294967295}
        foreach($b in $placementBytes){$h=(($h -bxor [uint64]$b)*[uint64]16777619) -band [uint64]4294967295}
        for($i=0;$i -lt 268;$i++){$h=($h*[uint64]16777619) -band [uint64]4294967295}
        return $h.ToString('x8')
    }catch{return $null}
}
# Rebuild the consumed object from BEFORE, not from a claimed observed hash or
# a forecast catalogue. EnvironmentItems.h/Wire.h use pack(1): item=166,
# anchor=220, group=456, loaded=268 bytes. The child, owners and loaded suffix
# are zero; original parent/root/placement and actual future deadline survive.
function Get-EnvironmentHostEmptyFingerprint($Source,[string]$Respawn) {
    $stream=[IO.MemoryStream]::new();$writer=[IO.BinaryWriter]::new($stream)
    try{
        $writeText={
            param([string]$Text,[int]$Capacity)
            if($Text.Length -ge $Capacity){throw 'overlong native descriptor text'}
            foreach($c in $Text.ToCharArray()){
                if([int]$c -eq 0 -or [int]$c -gt 255){throw 'unrepresentable native descriptor byte'}
            }
            $bytes=[Text.Encoding]::GetEncoding(28591).GetBytes($Text)
            $writer.Write($bytes);$writer.Write([byte[]]::new($Capacity-$bytes.Length))
        }
        $writeFloat={
            param([string]$Text,[double]$Scale)
            $value=[single]::Parse($Text,[Globalization.CultureInfo]::InvariantCulture)
            if([single]::IsNaN($value) -or [single]::IsInfinity($value) -or
                [Math]::Abs([double]$value*$Scale) -ge [long]::MaxValue){throw 'invalid native fingerprint scalar'}
            [long]$quantized=[Math]::Round([double]$value*$Scale,0,[MidpointRounding]::AwayFromZero)
            $writer.Write([single]($quantized/$Scale))
        }
        $writer.Write([uint64]1);$writer.Write([byte[]]::new(166))
        foreach($v in $Source.groupPos.Split(',')){& $writeFloat $v 100}
        foreach($v in $Source.groupRot.Split(',')){& $writeFloat $v 10000}
        $writer.Write([byte[]]::new(20))
        & $writeText $Source.parentSID 48;& $writeText $Source.parent 128
        foreach($v in @($Source.parentPresent,$Source.parentType,$Source.parentOwner)+$Source.parentKey.Split(',')){
            $writer.Write([uint32]::Parse($v))
        }
        foreach($v in $Source.parentPos.Split(',')){& $writeFloat $v 100}
        $writer.Write([byte[]]::new(440))
        $writer.Write([uint32]1);$writer.Write([uint32]0)
        foreach($field in @('groupSID','groupSource','groupInstance')){& $writeText $Source[$field] 128}
        foreach($v in $Source.groupPos.Split(',')){& $writeFloat $v 100}
        foreach($v in $Source.groupRot.Split(',')){& $writeFloat $v 10000}
        & $writeFloat $Respawn 1000
        $writer.Write([byte[]](Get-EnvironmentGroupPlacementBytes $Source.groupPlacement))
        $writer.Write([byte[]]::new(268));$writer.Flush()
        if($stream.Length -ne 1606){throw 'incomplete packed consumed native object'}
        [uint64]$hash=2166136261
        foreach($b in $stream.ToArray()){
            $hash=(($hash -bxor [uint64]$b)*[uint64]16777619) -band [uint64]4294967295
        }
        return $hash.ToString('x8')
    }catch{return $null}
    finally{$writer.Dispose();$stream.Dispose()}
}
function Test-EnvironmentHostPendingEmptySource($Source,$Row,$Sample) {
    if($Source.groupPresent -cne '1' -or $Source.groupOccupied -cne '1' -or
        $Row.hostNativeEmpty -cne '1' -or $Row.nativeOperationPending -cne '1' -or
        $Row.groupPresent -cne '1' -or $Row.groupOccupied -cne '0' -or
        $Row.loadedPresent -cne '0' -or $Row.loadedKnown -cne '0' -or
        $Row.loadedSource -cne '' -or $Row.loadedInstance -cne '' -or $Row.loadedZone -cne '0,0' -or
        $Row.hostEmptyExpectedNative -cnotmatch '^[0-9a-f]{8}$' -or
        $Row.hostObservedNative -cnotmatch '^[0-9a-f]{8}$' -or
        $Row.hostObservedNative -cne $Row.native -or $Row.hostObservedRespawn -cne $Row.groupRespawn){return $false}
    foreach($field in @('parent','parentSID','parentPresent','parentType','parentOwner','parentKey','parentPos',
        'groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot')){
        if($Source[$field] -cne $Row[$field]){return $false}
    }
    foreach($field in @('loadedLocalSource','loadedLocalInstance')){
        if($Row.ContainsKey($field) -and $Row[$field] -cne ''){return $false}
    }
    foreach($field in @('loadedToken','loadedGeneration','loadedRevision','loadedOnGround')){
        if($Row.ContainsKey($field) -and $Row[$field] -cne '0'){return $false}
    }
    try{
        $deadline=[single]::Parse($Row.groupRespawn,[Globalization.CultureInfo]::InvariantCulture)
        $clock=[double]::Parse($Sample.Fields.clock,[Globalization.CultureInfo]::InvariantCulture)
        if([single]::IsNaN($deadline) -or [single]::IsInfinity($deadline) -or
            $clock -lt 0 -or $deadline -le 0 -or $deadline -le $clock){return $false}
    }catch{return $false}
    $expected=Get-EnvironmentHostEmptyFingerprint $Source $Row.groupRespawn
    return ($null -ne $expected -and $expected -ceq $Row.hostEmptyExpectedNative -and $expected -ceq $Row.native)
}
function Test-EnvironmentPendingEmptySource($Row,$Sample,$Source) {
    $complete=$Row.nativeOperationComplete -ceq '1'
    $queued=$Row.nativeOperationPending -ceq '1' -and -not $Row.ContainsKey('nativeOperationComplete')
    if(( -not $queued -and -not ($complete -and $Row.nativeOperationPending -ceq '0' -and
            $Sample.Fields.nativeOperationPending -ceq '0' -and $Sample.Fields.nativeOperationComplete -ceq '1')) -or
        $Row.emptyTransition -cne '1' -or
        $Row.groupPresent -cne '1' -or $Row.groupOccupied -cne '0' -or $Row.loadedPresent -cne '0' -or
        $Row.loadedSource -cne '' -or $Row.loadedInstance -cne '' -or $Row.loadedZone -cne '0,0' -or
        $Row.emptyExpectedNative -cnotmatch '^[0-9a-f]{8}$' -or $Row.emptyExpectedNative -cne $Row.native -or
        $Row.targetNative -cnotmatch '^[0-9a-f]{8}$'){return $false}
    try{
        $target=[single]::Parse($Row.targetRespawn,[Globalization.CultureInfo]::InvariantCulture)
        $clock=[double]::Parse($Sample.Fields.clock,[Globalization.CultureInfo]::InvariantCulture)
        if([single]::IsNaN($target) -or [single]::IsInfinity($target) -or $target -le $clock){return $false}
    }catch{return $false}
    if($complete){
        if($Row.groupRespawn -cne $Row.targetRespawn -or $Row.native -cne $Row.targetNative -or
            $Row.loadedKnown -cne '0'){return $false}
        foreach($field in @('parent','parentSID','parentPresent','parentType','parentOwner','parentKey','parentPos',
            'groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot')){
            if($Source[$field] -cne $Row[$field]){return $false}
        }
        foreach($field in @('loadedLocalSource','loadedLocalInstance')){
            if($Row.ContainsKey($field) -and $Row[$field] -cne ''){return $false}
        }
        foreach($field in @('loadedToken','loadedGeneration','loadedRevision','loadedOnGround')){
            if($Row.ContainsKey($field) -and $Row[$field] -cne '0'){return $false}
        }
        $expected=Get-EnvironmentHostEmptyFingerprint $Source $Row.targetRespawn
        return ($null -ne $expected -and $expected -ceq $Row.native -and $expected -ceq $Row.emptyExpectedNative)
    }
    $projected=Get-EnvironmentEmptyRespawnFingerprint $Row.native $Row.groupRespawn $Row.targetRespawn $Row.groupPlacement
    return ($null -ne $projected -and $projected -ceq $Row.targetNative)
}
# Comparison evidence is a copy, never a replacement for actual PendingSamples.
# The native producer proves the packed alias-copy hash; the oracle independently
# pins that assertion to BEFORE and validates every exposed actual native field.
function Get-EnvironmentPendingComparison($Before,$Pending) {
    $comparison=@{Fields=$Pending.Fields;Rows=@{};Inventory=$Pending.Inventory;Line=$Pending.Line}
    foreach($id in $Pending.Rows.Keys){
        $raw=$Pending.Rows[$id];$row=$raw.Clone()
        $aliasFields=@('baselineNative','baselineLoadedSource','baselineLoadedInstance','baselineLoadedZone')
        if($raw.loadedPresent -ceq '1'){
            if(-not $Before.Rows.ContainsKey($id)){return $null}
            $prior=$Before.Rows[$id]
            if($prior.loadedPresent -cne '1' -or $raw.groupPresent -cne '0' -or
                $raw.baselineNative -cnotmatch '^[0-9a-fA-F]{8}$' -or $raw.baselineNative -cne $prior.native -or
                $raw.baselineLoadedSource -cne $prior.loadedSource -or
                $raw.baselineLoadedInstance -cne $prior.loadedInstance -or
                $raw.baselineLoadedZone -cne $prior.loadedZone -or
                $raw.loadedSource -cne $raw.loadedLocalSource -or $raw.loadedInstance -cne $raw.loadedLocalInstance -or
                $raw.loadedZone -cne $prior.loadedZone -or
                $prior.loadedOnGround -cnotin @('0','1') -or $raw.loadedOnGround -cne $prior.loadedOnGround -or
                $raw.loadedGeneration -cne $Pending.Fields.identityGeneration -or
                [uint64]$raw.loadedRevision -lt [uint64]$prior.loadedRevision){return $null}
            foreach($field in @('hand','loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration')){
                if($raw[$field] -cne $prior[$field]){return $null}
            }
            $row.native=$raw.baselineNative
            $row.loadedSource=$raw.baselineLoadedSource
            $row.loadedInstance=$raw.baselineLoadedInstance
            $row.loadedZone=$raw.baselineLoadedZone
        }elseif(@($aliasFields|Where-Object {$raw.ContainsKey($_)}).Count){return $null}
        $comparison.Rows[$id]=$row
    }
    return $comparison
}
function Test-EnvironmentItemsNativePair {
    param([string[]]$HostLines,[string[]]$JoinLines,[switch]$Lifecycle,[switch]$JoinPickup)
    $hostEvidence=Get-EnvironmentNativeEvidence $HostLines 'HOST' -Lifecycle:$Lifecycle
    $joinEvidence=Get-EnvironmentNativeEvidence $JoinLines 'JOIN' -Lifecycle:$Lifecycle
    $errors=@($hostEvidence.Errors)+@($joinEvidence.Errors); $paired=@(); $candidates=@(); $usedHost=@{}; $pickup=$null; $baseline=$null;$postRespawn=$null;$postParent=$null
    if($JoinPickup){
        foreach($entry in @(@{Lines=$HostLines;Side='HOST';Evidence=$hostEvidence},@{Lines=$JoinLines;Side='JOIN';Evidence=$joinEvidence})){
            $visitSamples=@{};$index=0
            foreach($sample in $entry.Evidence.Samples){$index++;$visitSamples[[string]$index]=$sample}
            $errors+=@(Get-EnvironmentFullRoomVisitErrors $entry.Lines $entry.Side $visitSamples -Pickup)
            if($hostEvidence.PendingSamples.Count -or $joinEvidence.PendingSamples.Count){
                try{
                    $native=@($entry.Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT ROSTER .*phase=OBSERVER-START '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
                    $raw=@($entry.Lines|Where-Object {$_ -match 'SCENARIO ENVIRONMENT RAW-BEGIN '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
                    if($native.Count -ne 1 -or $raw.Count -lt 1 -or
                        $native[0].gen -cnotmatch '^[1-9][0-9]*$'){
                        throw 'handoff generation lacks its exact native ROSTER and RAW-BEGIN'
                    }
                    [void][uint32]::Parse($native[0].gen)
                    foreach($witness in $raw){
                        if($witness.side -cne $entry.Side -or $witness.identityGeneration -cne $native[0].gen -or
                            $witness.world -cne $native[0].world -or $witness.load -cne $native[0].load){
                            throw 'handoff RAW-BEGIN differs from actual native visit generation'
                        }
                    }
                    foreach($sample in @($entry.Evidence.Samples)+@($entry.Evidence.PendingSamples)){
                        if($sample.Fields.identityGeneration -cne $native[0].gen -or
                            $sample.Fields.world -cne $native[0].world -or $sample.Fields.load -cne $native[0].load){
                            throw 'handoff SAMPLE generation differs from actual native visit generation'
                        }
                    }
                }catch{$errors+="$($entry.Side): $($_.Exception.Message)"}
            }
        }
    }
    $requester=if ($JoinPickup) { $joinEvidence } else { $hostEvidence }
    $observer=if ($JoinPickup) { $hostEvidence } else { $joinEvidence }
    if ($requester.Pickups.Count -ne 1 -or $observer.Pickups.Count -ne 0) { $errors+='expected exactly one actual native pickup on the mode side only' }
    else {
        $pickup=$requester.Pickups[0].Fields
    }
    foreach ($joinSample in $joinEvidence.Samples) {
        foreach ($hostSample in $hostEvidence.Samples) {
            if ($usedHost.ContainsKey($hostSample.Line) -or -not (Test-EnvironmentSampleAgreement $hostSample $joinSample)) { continue }
            $candidates+=,@{Host=$hostSample;Join=$joinSample}
            $usedHost[$hostSample.Line]=$true; break
        }
    }
    if ($pickup) {
        foreach ($candidate in $candidates) {
            $h=$candidate.Host.Fields; $j=$candidate.Join.Fields
            $hostDelta=Get-EnvironmentTickDelta $h.tick $pickup.tick;$joinDelta=Get-EnvironmentTickDelta $j.tick $pickup.tick
            if ($j.stage -ne '0' -or $h.world -cne $pickup.world -or $h.region -cne $pickup.region -or $h.epoch -cne $pickup.epoch -or $hostDelta -gt 0 -or $joinDelta -gt 0 -or $hostDelta -eq -2147483648 -or $joinDelta -eq -2147483648) { continue }
            $source=if ($JoinPickup) { $candidate.Join } else { $candidate.Host }
            if ($source.Line -ge $requester.Pickups[0].Line -or $source.Fields.load -cne $pickup.load -or $source.Fields.scope -cne $pickup.scope -or $source.Fields.localId -cne $pickup.localId) { continue }
            $lowest=@($source.Rows.Values | Where-Object {
                Test-EnvironmentPickupCandidate $_ $source.Fields
            } | Sort-Object {[uint64]$_.id} | Select-Object -First 1)
            $recipient="$($pickup.actorOwner)|$($pickup.actorKey)"
            if ($lowest.Count -ne 1 -or $lowest[0].id -cne $pickup.id -or -not $source.Inventory.ContainsKey($recipient)) { continue }
            if ($source.Rows[$pickup.id].hand -cne $pickup.sourceHand -or $source.Rows[$pickup.id].qty -cne $pickup.qty -or $source.Inventory[$recipient].qty -cne $pickup.beforeUnits) { continue }
            if (@($source.Inventory.Values | Where-Object {$_.id -cne $pickup.id}).Count) { continue }
            if(@($candidate.Host.Inventory.Values|Where-Object {$_.inventoryConserved -cne '1'}).Count -or
                @($candidate.Join.Inventory.Values|Where-Object {$_.inventoryConserved -cne '1'}).Count){continue}
            $baseline=$candidate; break
        }
    }
    if (-not $baseline) { $errors+='no complete paired native BEFORE snapshot witnessing exact pickup source, recipient, and inventory' }
    else {
        # Every complete observation is independently checked, even if a peer
        # timestamp cannot pair it. Pairing must never filter world/inventory damage.
        foreach($entry in @(@{Evidence=$hostEvidence;Before=$baseline.Host},@{Evidence=$joinEvidence;Before=$baseline.Join})){
            $before=$entry.Before;$source=$before.Rows[$pickup.id];$recipient="$($pickup.actorOwner)|$($pickup.actorKey)"
            $observedRespawn=$null;$observedParent=$null
            foreach($sample in $entry.Evidence.Samples){
                if($sample.Inventory.Count -ne $before.Inventory.Count){$errors+='full native actor roster changed after baseline';continue}
                $completed=[uint32]$sample.Fields.epoch -gt [uint32]$pickup.epoch
                $delta=Get-EnvironmentTickDelta $sample.Fields.tick $pickup.tick
                if(($completed -and $delta -le 0) -or
                    ($sample.Fields.stage -ceq '0' -and ($delta -gt 0 -or $delta -eq -2147483648))){
                    $errors+='complete native observation has an invalid absolute pickup order'
                }
                foreach($field in @('world','region','room','roomSID','localId')){
                    if($sample.Fields[$field] -cne $before.Fields[$field]){$errors+="complete native observation changed baseline $field"}
                }
                if($sample.Fields.stage -in @('0','1')){
                    foreach($field in @('load','scope')){
                        if($sample.Fields[$field] -cne $before.Fields[$field]){$errors+="complete native observation changed pickup $field"}
                    }
                }
                if([uint32]$sample.Fields.epoch -lt [uint32]$pickup.epoch -or
                    ($sample.Fields.stage -ceq '0' -and $completed)){
                    $errors+='complete native observation has an invalid pickup epoch'
                }
                if(-not (Test-EnvironmentWorldConservation $before $sample $pickup -Consumed:$completed)){
                    $errors+='complete native world checkpoint source/recipe/quantity/appearance conservation failed'
                }
                if($completed -and $source.groupPresent -ceq '1' -and $sample.Rows.ContainsKey($pickup.id)){
                    $empty=$sample.Rows[$pickup.id]
                    if($null -eq $observedParent){$observedParent=$empty}
                    elseif(-not (Test-EnvironmentSameParentAnchor $observedParent $empty)){
                        $errors+='native empty group parent anchor drifted in an independent observation'
                    }
                    if($sample.Fields.stage -ceq '1'){
                        if($null -eq $observedRespawn){$observedRespawn=$empty.groupRespawn}
                        elseif($observedRespawn -cne $empty.groupRespawn){
                            $errors+='native group respawn deadline drifted in an independent observation'
                        }
                    }
                }
                foreach($actor in $before.Inventory.Keys){
                    if(-not $sample.Inventory.ContainsKey($actor)){$errors+='full native actor checkpoint disappeared after baseline';continue}
                    $current=$sample.Inventory[$actor];$previous=$before.Inventory[$actor]
                    if($current.id -cne $pickup.id -or
                        (Get-EnvironmentInventoryRecipeUnits $current.Rows $source) -ne [decimal]$current.qty){
                        $errors+='full inventory disagrees with selected-recipe summary';continue
                    }
                    $equivalent=Test-EnvironmentInventoryEquivalent $previous.Rows $current.Rows
                    if($actor -ceq $recipient){
                        if($sample.Fields.stage -ceq '0'){
                            if(-not $equivalent){$errors+='full native BEFORE inventory changed'}
                        }else{
                            $gained=Test-EnvironmentInventoryPickup $previous.Rows $current.Rows $source ([decimal]$pickup.qty)
                            if(($completed -and -not $gained) -or (-not $completed -and -not $equivalent -and -not $gained)){
                                $errors+='recipient full native inventory conservation failed'
                            }
                        }
                    }elseif(-not $equivalent){$errors+='nonrecipient full native inventory conservation failed'}
                    if(($completed -or $sample.Fields.stage -ceq '0') -and $current.inventoryConserved -cne '1'){
                        $errors+='native full inventory conservation assertion failed'
                    }
                }
            }
        }
        # HOST may observe genuine native consumption before production's next
        # completion poll publishes it. This is already full AFTER, not a JOIN
        # catalogue target or permission to reinterpret an incomplete raw sample.
        $hostPendingPrevious=$null;$hostPendingFirst=$null
        foreach($sample in $hostEvidence.PendingSamples){
            $before=$baseline.Host;$f=$sample.Fields;$source=$before.Rows[$pickup.id]
            if($Lifecycle -or -not $JoinPickup -or $source.groupPresent -cne '1' -or
                $source.groupOccupied -cne '1' -or $sample.Line -le $before.Line -or
                (Get-EnvironmentTickDelta $f.tick $before.Fields.tick) -le 0 -or
                [uint32]$f.t -le [uint32]$before.Fields.t -or
                (Get-EnvironmentTickDelta $f.tick $pickup.tick) -le 0 -or [uint32]$f.t -ge 60000){
                $errors+='HOST native before-publication observation lacks its original group pickup window'
            }
            foreach($field in @('world','load','scope','region','epoch','digest','room','roomSID','localId','actorCount','protected','identityGeneration')){
                if($f[$field] -cne $before.Fields[$field]){$errors+="HOST native pending changed original $field"}
            }
            if($f.nativeRequestOwner -cne $pickup.actorOwner -or
                $f.nativeRequestOwner -cne $baseline.Join.Fields.localId -or
                $f.nativeRequestOwner -ceq $before.Fields.localId){
                $errors+='HOST native pending request is not owned by the genuine JOIN pickup recipient'
            }
            if([double]::Parse($f.clock,[Globalization.CultureInfo]::InvariantCulture) -lt
                [double]::Parse($before.Fields.clock,[Globalization.CultureInfo]::InvariantCulture)){
                $errors+='HOST native pending clock regressed from its original physical source'
            }
            if($hostPendingPrevious){
                if((Get-EnvironmentTickDelta $f.tick $hostPendingPrevious.Fields.tick) -le 0 -or
                    [uint32]$f.t -le [uint32]$hostPendingPrevious.Fields.t){
                    $errors+='HOST native pending clock did not advance'
                }
                foreach($field in @('nativeRequestOwner','nativeRequestId')){
                    if($f[$field] -cne $hostPendingPrevious.Fields[$field]){$errors+="HOST native pending retained request drifted $field"}
                }
                if($sample.Rows.ContainsKey($pickup.id) -and $hostPendingPrevious.Rows.ContainsKey($pickup.id)){
                    foreach($field in @('native','groupRespawn','hostEmptyExpectedNative','hostObservedNative','hostObservedRespawn')){
                        if($sample.Rows[$pickup.id][$field] -cne $hostPendingPrevious.Rows[$pickup.id][$field]){
                            $errors+="HOST native pending consumed source drifted $field"
                        }
                    }
                }
            }
            if($null -eq $hostPendingFirst){$hostPendingFirst=$sample}
            $hostPendingPrevious=$sample
            $comparison=Get-EnvironmentPendingComparison $before $sample
            if($null -eq $comparison){
                $errors+='HOST native pending loaded baseline or actual native identity proof failed'
            }elseif(-not (Test-EnvironmentPickupTransition $before $comparison $pickup)){
                $errors+='HOST native pending is not a full conserved world and recipient inventory AFTER'
            }
            foreach($id in $sample.Rows.Keys){
                $row=$sample.Rows[$id]
                $proofFields=@('hostNativeEmpty','hostEmptyExpectedNative','hostObservedNative','hostObservedRespawn','nativeOperationPending')
                if(@($proofFields|Where-Object {$row.ContainsKey($_)}).Count -and
                    ($id -cne $pickup.id -or $row.groupPresent -cne '1' -or $row.groupOccupied -cne '0')){
                    $errors+='HOST native empty witness belongs to an unrelated or occupied source'
                }
                if($id -ceq $pickup.id){continue}
                if(-not $before.Rows.ContainsKey($id)){$errors+='HOST native pending introduced a physical row';continue}
                foreach($field in @('hand','loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration','loadedOnGround')){
                    if($row[$field] -cne $before.Rows[$id][$field]){$errors+="HOST native pending changed another source identity $field"}
                }
                if($row.loadedPresent -cne '1' -and $row.loadedRevision -cne $before.Rows[$id].loadedRevision){
                    $errors+='HOST native pending changed another native source revision'
                }
            }
            if(-not $sample.Rows.ContainsKey($pickup.id) -or
                -not (Test-EnvironmentHostPendingEmptySource $source $sample.Rows[$pickup.id] $sample)){
                $errors+='HOST native pending empty source lacks independent original-source reconstruction and actual future deadline'
            }
            foreach($actor in $sample.Inventory.Values){
                if($actor.id -cne $pickup.id -or $actor.inventoryConserved -cne '1' -or
                    (Get-EnvironmentInventoryRecipeUnits $actor.Rows $source) -ne [decimal]$actor.qty){
                    $errors+='HOST native pending full inventory disagrees with the conserved selected-recipe summary'
                }
            }
            # The first subsequent complete HOST checkpoint must really publish
            # this physical AFTER. No target epoch/digest is predicted here.
            $closures=@($hostEvidence.Samples|Where-Object {$_.Line -gt $sample.Line}|Select-Object -First 1)
            if($closures.Count -ne 1){$errors+='unclosed HOST native pending without a real complete HOST publication';continue}
            $closing=$closures[0]
            if($closing.Fields.stage -cne '1' -or [uint32]$closing.Fields.epoch -le [uint32]$before.Fields.epoch -or
                [uint32]$closing.Fields.t -ge 70000 -or (Get-EnvironmentTickDelta $closing.Fields.tick $f.tick) -le 0 -or
                [uint32]$closing.Fields.t -le [uint32]$f.t){
                $errors+='HOST native pending lacks a subsequent real newer-epoch HOST checkpoint in the original window'
            }
            foreach($field in @('world','load','scope','region','room','roomSID','localId','actorCount','protected','identityGeneration',
                'count','nativeCount','nativeDigest')){
                if($closing.Fields[$field] -cne $f[$field]){$errors+="HOST native publication differs from actual pending $field"}
            }
            if(-not (Test-EnvironmentPickupTransition $before $closing $pickup)){
                $errors+='HOST native pending publication is not a conserved complete AFTER'
            }
            if($closing.Rows.Count -ne $sample.Rows.Count -or $closing.Inventory.Count -ne $sample.Inventory.Count){
                $errors+='HOST native publication changed the full pending physical or actor membership'
            }
            foreach($id in $sample.Rows.Keys){
                if(-not $closing.Rows.ContainsKey($id)){$errors+='HOST native publication lost a pending physical row';continue}
                $a=$sample.Rows[$id];$b=$closing.Rows[$id]
                foreach($field in @('native','hand','sid','type','qty','condition','charges','pos','rot','manufacturer','material',
                    'grade','level','quality','locked','floor','flags','parent','parentSID','parentPresent','parentType','parentOwner','parentKey','parentPos',
                    'owner','persistent','ownerSID','ownerStream','ownerKey','persistentSID','persistentStream','persistentKey',
                    'groupPresent','groupOccupied','groupSID','groupSource','groupInstance','groupPlacement','groupPos','groupRot','groupRespawn',
                    'loadedPresent','loadedSource','loadedInstance','loadedZone','loadedKnown',
                    'loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration','loadedOnGround')){
                    if($a[$field] -cne $b[$field]){$errors+="HOST native publication differs from actual pending physical $field"}
                }
            }
            foreach($actor in $sample.Inventory.Keys){
                if(-not $closing.Inventory.ContainsKey($actor)){$errors+='HOST native publication lost a pending actor';continue}
                $a=$sample.Inventory[$actor];$b=$closing.Inventory[$actor]
                if($a.id -cne $b.id -or $a.qty -cne $b.qty -or
                    -not (Test-EnvironmentInventoryEquivalent $a.Rows $b.Rows)){
                    $errors+='HOST native publication changed a full pending actor inventory'
                }
            }
            if(@($hostEvidence.Samples|Where-Object {$_.Line -gt $hostPendingFirst.Line -and $_.Line -lt $sample.Line}).Count){
                $errors+='HOST native pending reopened after a complete published checkpoint'
            }
        }
        # Handoff evidence is not a CURRENT candidate. Validate every checkpoint,
        # including a lone unpaired one, against the original authenticated source.
        $pendingTarget=$null;$pendingAfter=$null;$pendingRespawn=$null;$pendingParent=$null;$pendingPrevious=$null;$pendingFirstLine=0
        $pendingNativeComplete=$false
        foreach($sample in $joinEvidence.PendingSamples){
            $before=$baseline.Join;$f=$sample.Fields;$source=$before.Rows[$pickup.id]
            if($Lifecycle -or -not $JoinPickup -or $sample.Line -le $requester.Pickups[0].Line -or
                $source.groupPresent -cne '1' -or $source.groupOccupied -cne '1'){
                $errors+='native pickup handoff lacks a supported original group source'
            }
            foreach($field in @('world','load','scope','region','epoch','digest','room','roomSID','localId','actorCount','protected','identityGeneration')){
                if($f[$field] -cne $before.Fields[$field]){$errors+="native pickup handoff changed original $field"}
            }
            if($sample.Line -le $before.Line -or (Get-EnvironmentTickDelta $f.tick $pickup.tick) -le 0 -or
                [uint32]$f.t -ge 60000 -or [uint32]$f.targetEpoch -le [uint32]$before.Fields.epoch){
                $errors+='native pickup handoff is outside its original absolute pickup window'
            }
            if($null -eq $pendingTarget){$pendingTarget=$f;$pendingFirstLine=$sample.Line}
            else{
                foreach($field in @('targetEpoch','targetDigest')){
                    if($f[$field] -cne $pendingTarget[$field]){$errors+="native pickup handoff drifted $field"}
                }
            }
            if($pendingPrevious -and ((Get-EnvironmentTickDelta $f.tick $pendingPrevious.tick) -le 0 -or
                [uint32]$f.t -le [uint32]$pendingPrevious.t)){$errors+='native pickup handoff clock did not advance'}
            $pendingPrevious=$f
            if($pendingAfter -and $sample.Line -ge $pendingAfter.Line){$errors+='native pickup handoff reopened after its complete target'}
            $comparison=Get-EnvironmentPendingComparison $before $sample
            if($null -eq $comparison){$errors+='pending loaded baseline evidence or actual native identity proof failed';continue}
            $worldBefore=Test-EnvironmentWorldConservation $before $comparison $pickup
            $worldAfter=Test-EnvironmentWorldConservation $before $comparison $pickup -Consumed
            if(-not $worldBefore -and -not $worldAfter){$errors+='pending native world checkpoint source/recipe/quantity/appearance conservation failed'}
            if($f.nativeOperationComplete -ceq '1'){$pendingNativeComplete=$true}
            elseif($pendingNativeComplete){$errors+='completed native pickup handoff regressed to an uncompleted source'}
            foreach($id in $before.Rows.Keys){
                if(-not $sample.Rows.ContainsKey($id) -or ($worldAfter -and $id -ceq $pickup.id)){continue}
                $identityFields=@('hand','loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration')
                if($sample.Rows[$id].loadedPresent -cne '1'){$identityFields+='loadedRevision'}
                foreach($field in $identityFields){
                    if($before.Rows[$id][$field] -cne $sample.Rows[$id][$field]){
                        $errors+="pending native baseline identity remap changed $field"
                    }
                }
            }
            if($worldAfter -and $sample.Rows.ContainsKey($pickup.id)){
                $empty=$sample.Rows[$pickup.id]
                if(-not (Test-EnvironmentPendingEmptySource $empty $sample $source)){$errors+='pending empty source lacks exact native-operation and respawn-only target proof'}
                if($null -eq $pendingRespawn){$pendingRespawn=$empty.groupRespawn;$pendingParent=$empty}
                else{
                    foreach($field in @('targetNative','targetRespawn')){
                        if($empty[$field] -cne $pendingParent[$field]){$errors+="pending native consumed source drifted $field"}
                    }
                    $completedNow=$empty.nativeOperationComplete -ceq '1' -and
                        $pendingParent.nativeOperationComplete -cne '1'
                    if(-not $completedNow){
                        foreach($field in @('native','groupRespawn')){
                            if($empty[$field] -cne $pendingParent[$field]){$errors+="pending native consumed source drifted $field"}
                        }
                    }
                    if(-not (Test-EnvironmentSameParentAnchor $pendingParent $empty)){$errors+='pending native consumed source parent drifted'}
                    if($completedNow){$pendingRespawn=$empty.groupRespawn;$pendingParent=$empty}
                }
            }
            foreach($id in $sample.Rows.Keys){
                $row=$sample.Rows[$id]
                if(@(@('emptyTransition','emptyExpectedNative','targetNative','targetRespawn','nativeOperationPending','nativeOperationComplete')|Where-Object {$row.ContainsKey($_)}).Count -and
                    (-not $worldAfter -or $id -cne $pickup.id)){
                    $errors+='pending empty transition proof belongs to an unrelated or occupied source'
                }
            }
            if($sample.Inventory.Count -ne $before.Inventory.Count){$errors+='pending native full actor roster changed'}
            foreach($actor in $before.Inventory.Keys){
                if(-not $sample.Inventory.ContainsKey($actor)){$errors+='pending native full actor checkpoint disappeared';continue}
                $previous=$before.Inventory[$actor];$current=$sample.Inventory[$actor]
                if($current.id -cne $pickup.id -or
                    (Get-EnvironmentInventoryRecipeUnits $current.Rows $source) -ne [decimal]$current.qty){
                    $errors+='pending full inventory disagrees with selected-recipe summary'
                }
                $equivalent=Test-EnvironmentInventoryEquivalent $previous.Rows $current.Rows
                $gained=$actor -ceq "$($pickup.actorOwner)|$($pickup.actorKey)" -and
                    (Test-EnvironmentInventoryPickup $previous.Rows $current.Rows $source ([decimal]$pickup.qty))
                if(-not $equivalent -and -not $gained){$errors+='pending full native recipient or nonrecipient inventory conservation failed'}
            }
            # The target must be a real complete paired HOST/JOIN checkpoint.
            $closures=@($candidates|Where-Object {
                $_.Join.Line -gt $sample.Line -and $_.Join.Fields.stage -in @('1','2') -and
                (Get-EnvironmentTickDelta $_.Join.Fields.tick $f.tick) -gt 0 -and
                (Get-EnvironmentTickDelta $_.Host.Fields.tick $pickup.tick) -gt 0 -and
                [uint32]$_.Join.Fields.t -lt 60000 -and [uint32]$_.Host.Fields.t -lt 70000 -and
                $_.Join.Fields.epoch -ceq $f.targetEpoch -and $_.Join.Fields.digest -ceq $f.targetDigest
            }|Select-Object -First 1)
            if($closures.Count -ne 1){$errors+='unclosed native pickup handoff without real complete paired target AFTER';continue}
            $closing=$closures[0].Join
            foreach($field in @('world','load','scope','region','room','roomSID','localId','actorCount','protected','identityGeneration')){
                if($closing.Fields[$field] -cne $before.Fields[$field]){$errors+="native pickup handoff target changed original $field"}
            }
            if(-not (Test-EnvironmentPickupTransition $before $closing $pickup) -or
                -not (Test-EnvironmentPickupTransition $baseline.Host $closures[0].Host $pickup)){
                $errors+='native pickup handoff target is not a conserved complete AFTER'
            }
            if($pendingParent -and ($closing.Rows[$pickup.id].native -cne $pendingParent.targetNative -or
                $closing.Rows[$pickup.id].groupRespawn -cne $pendingParent.targetRespawn -or
                -not (Test-EnvironmentSameParentAnchor $pendingParent $closing.Rows[$pickup.id]))){
                $errors+='native pickup handoff consumed source differs from its complete target'
            }
            $intervening=@($joinEvidence.Samples|Where-Object {$_.Line -gt $pendingFirstLine -and $_.Line -lt $closing.Line})
            if($intervening.Count){$errors+='native pickup handoff was interrupted by a complete non-target checkpoint'}
            $pendingAfter=$closing
        }
        foreach ($candidate in $candidates) {
            $h=$candidate.Host.Fields; $j=$candidate.Join.Fields; $stage=[int]$j.stage
            if ($stage -eq 0) {
                if ($candidate -ne $baseline) { continue }
            } else {
                if($pendingTarget -and ($j.epoch -cne $pendingTarget.targetEpoch -or $j.digest -cne $pendingTarget.targetDigest -or
                    [uint32]$j.t -ge 60000 -or [uint32]$h.t -ge 70000)){continue}
                if ($h.world -cne $pickup.world -or $h.region -cne $pickup.region -or
                    (Get-EnvironmentTickDelta $h.tick $pickup.tick) -le 0 -or (Get-EnvironmentTickDelta $j.tick $pickup.tick) -le 0 -or
                    [uint32]$h.epoch -le [uint32]$pickup.epoch) { continue }
                if ($h.localId -cne $baseline.Host.Fields.localId -or $j.localId -cne $baseline.Join.Fields.localId) { continue }
                if ($stage -eq 1 -and ($h.load -cne $baseline.Host.Fields.load -or $j.load -cne $baseline.Join.Fields.load -or $h.scope -cne $baseline.Host.Fields.scope -or $j.scope -cne $baseline.Join.Fields.scope)) { continue }
                if ($h.room -cne $baseline.Host.Fields.room -or $j.room -cne $baseline.Join.Fields.room -or
                    $h.roomSID -cne $baseline.Host.Fields.roomSID -or $j.roomSID -cne $baseline.Join.Fields.roomSID) { continue }
                if (-not (Test-EnvironmentPickupTransition $baseline.Host $candidate.Host $pickup) -or -not (Test-EnvironmentPickupTransition $baseline.Join $candidate.Join $pickup)) { $errors+='paired AFTER inventory recipient delta, actor set, or world-unit conservation failed'; continue }
                if($baseline.Host.Rows[$pickup.id].groupPresent -ceq '1' -and $stage -eq 1){
                    $deadline=$candidate.Host.Rows[$pickup.id].groupRespawn
                    if($null -eq $postRespawn){$postRespawn=$deadline}
                    elseif($postRespawn -cne $deadline){$errors+='native group respawn deadline drifted during paired stability window';continue}
                }
                if($baseline.Host.Rows[$pickup.id].groupPresent -ceq '1'){
                    $parent=$candidate.Host.Rows[$pickup.id]
                    if($null -eq $postParent){$postParent=$parent}
                    elseif(-not (Test-EnvironmentSameParentAnchor $postParent $parent)){$errors+='native empty group parent anchor drifted after pickup';continue}
                }
            }
            $paired+=,@{Stage=$stage;World=$j.world;HostLoad=$h.load;JoinLoad=$j.load;HostScope=$h.scope;JoinScope=$j.scope;Epoch=$j.epoch;Region=$j.region;HostLine=$candidate.Host.Line;JoinLine=$candidate.Join.Line;HostT=$h.t;JoinT=$j.t;NativeCount=$j.nativeCount}
        }
    }
    $post=@($paired | Where-Object {$_.Stage -eq 1} | Sort-Object {[long]$_.HostT})
    if ($post.Count -lt 8) { $errors+='fewer than eight distinct complete paired native AFTER snapshots proving actual pickup' }
    else {
        foreach($side in 'HostT','JoinT'){
            $times=@($post|ForEach-Object {[long]($_[$side])})
            if($times[-1]-$times[0] -lt 6000){$errors+="$side native AFTER interval is shorter than six seconds"}
            for($i=1;$i -lt $times.Count;$i++){
                if($times[$i]-$times[$i-1] -lt 1000){$errors+="$side native AFTER samples must be at least one second apart";break}
            }
        }
    }
    if ($Lifecycle) {
        foreach ($evidence in @($hostEvidence,$joinEvidence)) {
            foreach ($name in @('travel_away','native_region_unloaded','travel_return')) {
                if (@($evidence.Phases | Where-Object {$_.name -ceq $name -and $_.ok -eq '1'}).Count -lt 1) { $errors+="missing real lifecycle phase: $name" }
            }
        }
        if (@($joinEvidence.Phases | Where-Object {$_.name -ceq 'native_reconnect_requested' -and $_.ok -eq '1'}).Count -ne 1) { $errors+='missing actual JOIN reconnect invocation' }
        if (@($paired | Where-Object {$_.Stage -eq 3}).Count -lt 8) { $errors+='missing paired native region-reload proof' }
        if (@($paired | Where-Object {$_.Stage -eq 4}).Count -lt 8) { $errors+='missing paired native reconnect proof' }
        $before=@($paired | Where-Object {$_.Stage -eq 0} | Select-Object -First 1)
        if ($before.Count) {
            if (@($paired | Where-Object {$_.Stage -eq 3 -and ([uint32]$_.HostScope -gt [uint32]$before[0].HostScope) -and ([uint32]$_.JoinScope -gt [uint32]$before[0].JoinScope)}).Count -lt 8) { $errors+='missing fresh per-region scope after native unload/reload' }
            if (@($paired | Where-Object {$_.Stage -eq 4 -and $_.JoinLoad -cne $before[0].JoinLoad}).Count -lt 8) { $errors+='reconnect did not enter a fresh JOIN load generation' }
        }
    }
    return [pscustomobject]@{Passed=($errors.Count -eq 0);Errors=$errors;Pairs=$paired;HostSamples=$hostEvidence.Samples.Count;JoinSamples=$joinEvidence.Samples.Count}
}
function Test-EnvironmentItemsJoinPickupGate {
    param([string]$HostFile,[string]$JoinFile)
    if (-not (Test-Path -LiteralPath $HostFile) -or -not (Test-Path -LiteralPath $JoinFile)) {
        return (Add-GateResult -Name 'environment_items_join_pickup' -Status FAIL -Metrics @{} -Detail 'Both native logs are required')
    }
    $r=Test-EnvironmentItemsNativePair -HostLines @(Get-Content -LiteralPath $HostFile) -JoinLines @(Get-Content -LiteralPath $JoinFile) -JoinPickup
    return (Add-GateResult -Name 'environment_items_join_pickup' -Status $(if ($r.Passed) {'PASS'} else {'FAIL'}) -Metrics @{hostSamples=$r.HostSamples;joinSamples=$r.JoinSamples;pairs=$r.Pairs.Count;savedItemGroupProvenance='UNVERIFIED unless positive native rows exist'} -Detail ($r.Errors -join '; '))
}

# Distinct acceptance surface: physical loaded-room parity only. It neither
# replaces nor relaxes the sentinel, actual pickup, AFTER or lifecycle gates.
function Get-EnvironmentFullRoomEvidence([string[]]$Lines,[string]$Side,[switch]$Squin) {
    $samples=@{};$errors=@();$open=$null;$terminal=$null;$lastT=-1000L;$lastClock=-1.0;$lineNumber=0
    foreach($line in $Lines) {
        $lineNumber++
        if($line -notmatch 'SCENARIO ENVROOM (BEGIN|ITEM|GROUP|END|TERMINAL) '){continue}
        $kind=$Matches[1]
        try {
            $f=ConvertFrom-EnvironmentFields $line
            if($f.side -cne $Side){throw 'wrong physical room side'}
            if($terminal){throw 'physical room evidence after terminal'}
            if($kind -ceq 'TERMINAL'){
                if($open -or $f.pass -cne '1' -or $f.observeOnly -cne '1' -or
                    $f.pickupAcceptance -cne '0' -or $f.lifecycleAcceptance -cne '0' -or
                    $f.samples -cne '16' -or [int]$f.samples -ne $samples.Count){
                    throw 'missing/failed physical-only room terminal'
                }
                $terminal=$f;continue
            }
            if($f.seq -cnotmatch '^[1-9][0-9]*$'){throw 'invalid physical room sequence'}
            [void][uint32]::Parse($f.seq)
            if($kind -ceq 'BEGIN'){
                if($open -or $samples.ContainsKey($f.seq) -or [int]$f.seq -ne $samples.Count+1){throw 'overlapping/repeated/skipped physical room sequence'}
                foreach($field in @('world','load','gen','scope','epoch','count','actorCount')){
                    if($f[$field] -cnotmatch '^[1-9][0-9]*$'){throw "missing physical scope/count $field"}
                    [void][uint64]::Parse($f[$field])
                }
                foreach($field in @('t','managedCount','candidates','roots','unknown')){
                    if($f[$field] -cnotmatch '^(0|[1-9][0-9]*)$'){throw "invalid physical count/time $field"}
                    [void][uint32]::Parse($f[$field])
                }
                Assert-EnvironmentObservationClock $f $(if($samples.Count){$samples['1'].Fields.startTick}else{''})
                if($f.complete -cne '1' -or $f.observeOnly -cne '1' -or $f.removalAuthority -cne 'none' -or
                    $f.coverage -cne 'zone_global_union' -or $f.globalComplete -cne '1' -or
                    $f.region -cnotmatch '^-?[0-9]+,-?[0-9]+$' -or $f.floor -cnotmatch '^-?[0-9]+$' -or
                    $f.room -cnotmatch '^(?:[0-9a-f]{2})+$' -or $f.actor -cnotmatch '^(?:[0-9a-f]{2})+$' -or
                    $f.managedDigest -cnotmatch '^[0-9a-f]{8}$' -or
                    [uint32]$f.candidates -lt [uint32]$f.count -or [uint32]$f.unknown -gt [uint32]$f.count -or
                    [long]$f.t-$lastT -lt 1000){throw 'incomplete/invalid physical room scope'}
                if($Squin){
                    if($f.target -cne 'streamed_squin_merchant_room' -or $f.region -cne '18,35' -or
                        $f.targetPos -cne '-62176.2,368.1,16461.9' -or
                        -not (Test-EnvironmentFullHand $f.targetFixture) -or $f.targetFixture.Split(',')[0] -cne '0' -or
                        $f.anchorMatches -cne '1' -or $f.nativeHome -cne '1' -or
                        $f.streamedGroups -cnotmatch '^[1-9][0-9]*$'){
                        throw 'missing actual newly streamed Squin merchant-room target'
                    }
                    Assert-EnvironmentSquinAnchor $f.room $f.roomPos
                    Assert-EnvironmentSquinAnchor $f.targetAnchor $f.fixturePos $f.targetSID
                }else{
                    if($f.target -cne 'reported_hub_bar' -or $f.targetPos -cne '-51190,1581,2640' -or
                        -not (Test-EnvironmentFullHand $f.targetFixture) -or $f.targetFixture.Split(',')[0] -cne '0' -or
                        ($f.targetFixture.Split(',')[3] -ceq '0' -and $f.targetFixture.Split(',')[4] -ceq '0') -or $f.targetSID -cne '3472-otto.mod' -or
                        $f.targetAnchor -cnotmatch '^(?:[0-9a-f]{2})+$' -or
                        $f.anchorMatches -cne '1' -or $f.nativeHome -cne '1' -or
                        -not (Test-EnvironmentGroupNumberList $f.roomPos 3) -or
                        -not (Test-EnvironmentGroupNumberList $f.fixturePos 3)){
                        throw 'missing/ambiguous exact reported Hub-bar native anchor'
                    }
                    $fixturePos=@($f.fixturePos.Split(',')|ForEach-Object {
                        [double]::Parse($_,[Globalization.CultureInfo]::InvariantCulture)
                    })
                    if([Math]::Abs($fixturePos[0]+51177.2) -gt 0.2 -or [Math]::Abs($fixturePos[2]-2624.7) -gt 0.2 -or
                        [Math]::Abs($fixturePos[1]-1581) -gt 50){throw 'reported native table fixture moved outside its admitted position'}
                }
                if($f.rosterComplete -cne '1' -or $f.actors -cnotmatch '^(?:[0-9a-f]{48})+$' -or
                    $f.actors.Length -ne 48*[int]$f.actorCount -or $f.paired -cne '1' -or
                    $f.live -cne '1' -or $f.paused -cne '0'){
                    throw 'missing complete claimed roster or current paired native readiness'
                }
                if($Squin){Assert-EnvironmentSquinRoster $f.actors ([int]$f.actorCount)}
                foreach($field in @('clock','clockEnd','hourLength','speed')){
                    if(-not (Test-EnvironmentGroupNumberList $f[$field] 1)){throw "unreadable physical room native $field"}
                }
                $clock=[double]::Parse($f.clock,[Globalization.CultureInfo]::InvariantCulture)
                $clockEnd=[double]::Parse($f.clockEnd,[Globalization.CultureInfo]::InvariantCulture)
                if($clock -lt 0 -or $clock -lt $lastClock -or $clockEnd -lt $clock -or
                    [double]::Parse($f.hourLength,[Globalization.CultureInfo]::InvariantCulture) -le 0 -or
                    [double]::Parse($f.speed,[Globalization.CultureInfo]::InvariantCulture) -le 0){
                    throw 'invalid/regressing native physical room clock or stopped simulation'
                }
                if($samples.Count){
                    $prior=$samples['1'].Fields
                    foreach($field in @('world','load','gen','scope','epoch','region','room','roomPos','target','targetPos','targetFixture','targetSID','targetAnchor','fixturePos','actor','floor','actors','actorCount','hourLength')){
                        if($f[$field] -cne $prior[$field]){throw "physical room scope drift: $field"}
                    }
                }
                $open=@{Fields=$f;Items=@();Groups=@();Hands=@{};Sources=@{};Unknown=0;Streamed=0};continue
            }
            if(-not $open -or $f.seq -cne $open.Fields.seq){throw 'unpaired physical room row/closure'}
            if($kind -ceq 'ITEM'){
                if($f.ordinal -cne [string]($open.Items.Count+1) -or -not (Test-EnvironmentFullHand $f.hand) -or
                    $open.Hands.ContainsKey($f.hand) -or $f.physical -cne '1' -or $f.inventory -cne '0' -or
                    $f.equipped -cne '0' -or $f.onGround -cnotin @('0','1') -or
                    $f.provenance -cnotin @('unknown','saved','group') -or $f.state -cnotmatch '^(?:[0-9a-f]{2})+$'){
                    throw 'invalid/duplicate physical native item'
                }
                $open.Hands[$f.hand]=$true
                if($f.provenance -ceq 'unknown'){$open.Unknown++}
                $open.Items+=,"$($f.onGround)|$($f.state)";continue
            }
            if($kind -ceq 'GROUP'){
                if($f.ordinal -cne [string]($open.Groups.Count+1) -or $f.source -cnotmatch '^(?:[0-9a-f]{2})+$' -or
                    $f.state -cnotmatch '^(?:[0-9a-f]{2})+$' -or $f.occupied -cnotin @('0','1') -or
                    $open.Sources.ContainsKey($f.source)){throw 'invalid/duplicate native physical-room group'}
                $sourceReader=New-EnvironmentRoomReader $f.source
                try{$placement=Read-EnvironmentRoomGroupSource $sourceReader}finally{$sourceReader.Dispose()}
                if($placement -eq 1){$open.Streamed++}
                $open.Sources[$f.source]=$true
                $open.Groups+=,"$($f.source)|$($f.occupied)|$($f.state)";continue
            }
            foreach($field in @('count','roots','unknown')){
                if($f[$field] -cne $open.Fields[$field]){throw "partial physical room closure: $field"}
            }
            if($f.complete -cne '1' -or $f.censusClosed -cne '1' -or $f.generationClosed -cne '1' -or
                $f.globalClosed -cne '1' -or
                $f.scopeClosed -cne '1' -or $f.anchorClosed -cne '1' -or $f.rosterClosed -cne '1' -or
                $f.clockClosed -cne '1' -or $f.readinessClosed -cne '1' -or $open.Items.Count -ne [int]$f.count -or
                $open.Groups.Count -ne [int]$f.roots -or $open.Unknown -ne [int]$f.unknown){
                throw 'physical room second census/generation fence or full membership incomplete'
            }
            if($Squin -and $open.Streamed -ne [int]$open.Fields.streamedGroups){
                throw 'streamed template count lacks exact physical group-root placement evidence'
            }
            $samples[$f.seq]=$open;$lastT=[long]$open.Fields.t
            $lastClock=[double]::Parse($open.Fields.clockEnd,[Globalization.CultureInfo]::InvariantCulture);$open=$null
        }catch{$errors+="line ${lineNumber}: $($_.Exception.Message)"}
    }
    if($open){$errors+='unclosed physical room observation'}
    if(-not $terminal){$errors+='missing physical room terminal'}
    if($samples.Count -ne 16){$errors+='expected exactly sixteen complete physical room observations'}
    if($samples.Count -and $lastT-[long]$samples['1'].Fields.t -lt 15000){$errors+='physical room observation interval shorter than fifteen seconds'}
    return @{Samples=$samples;Errors=$errors}
}
# Decode only the explicit little-endian scalar schema emitted by groupRecipe,
# roomItemState/roomGroupState/roomGroupSource; never infer offsets from a SID.
function Read-EnvironmentRoomText($Reader,[int]$Capacity) {
    $length=$Reader.ReadUInt32()
    if($length -ge $Capacity -or $length -gt $Reader.BaseStream.Length-$Reader.BaseStream.Position){throw 'invalid physical state text length'}
    $bytes=$Reader.ReadBytes([int]$length)
    if($bytes -contains [byte]0){throw 'embedded physical state text terminator'}
}
function Read-EnvironmentRoomFloat($Reader) {
    $value=[double]$Reader.ReadSingle()
    if([double]::IsNaN($value) -or [double]::IsInfinity($value)){throw 'nonfinite physical state scalar'}
    return $value
}
function New-EnvironmentRoomReader([string]$Hex) {
    if($Hex -cnotmatch '^(?:[0-9a-f]{2})+$'){throw 'invalid native descriptor hex'}
    $bytes=[byte[]]::new($Hex.Length/2)
    for($i=0;$i -lt $bytes.Length;$i++){$bytes[$i]=[Convert]::ToByte($Hex.Substring(2*$i,2),16)}
    return [IO.BinaryReader]::new([IO.MemoryStream]::new($bytes,$false))
}
function Read-EnvironmentRoomGroupSource($Reader) {
    for($i=0;$i -lt 3;$i++){
        $start=$Reader.BaseStream.Position
        Read-EnvironmentRoomText $Reader 128
        if($Reader.BaseStream.Position-$start -le 4){throw 'empty physical group source identity'}
    }
    return (Read-EnvironmentGroupPlacement $Reader)
}
function Get-EnvironmentGroupPlacementBytes([string]$Hex) {
    if($Hex -cnotmatch '^[0-9a-f]{64}$'){throw 'missing exact factory placement bytes'}
    $reader=New-EnvironmentRoomReader $Hex
    try{
        [void](Read-EnvironmentGroupPlacement $reader)
        return ,$reader.BaseStream.ToArray()
    }finally{$reader.Dispose()}
}
function Read-EnvironmentGroupPlacement($Reader) {
    $mode=$Reader.ReadUInt32();$values=@()
    for($i=0;$i -lt 7;$i++){$values+=,(Read-EnvironmentRoomFloat $Reader)}
    if($mode -eq 0){
        $Reader.BaseStream.Position-=28
        if(@($Reader.ReadBytes(28)|Where-Object {$_ -ne 0}).Count){throw 'nonzero saved group placement payload'}
    }elseif($mode -eq 1){
        for($i=0;$i -lt 3;$i++){if([Math]::Abs($values[$i]) -gt [double][single]9.0e15){throw 'factory placement position outside native bounds'}}
        $norm=0.0;for($i=3;$i -lt 7;$i++){$norm+=$values[$i]*$values[$i]}
        if($norm -le 0.99 -or $norm -ge 1.01){throw 'invalid factory placement quaternion'}
    }else{throw 'invalid factory placement identity mode'}
    return $mode
}
function Assert-EnvironmentSquinAnchor([string]$Hex,[string]$Position,[string]$SID='') {
    if(-not (Test-EnvironmentGroupNumberList $Position 3)){throw 'invalid Squin native descriptor position'}
    $reader=New-EnvironmentRoomReader $Hex
    try{
        if($reader.ReadUInt32() -ne 1 -or $reader.ReadUInt32() -ne 0){throw 'Squin room/furnishing is not a native building descriptor'}
        $texts=@()
        foreach($capacity in @(128,48)){
            $length=$reader.ReadUInt32()
            if(-not $length -or $length -ge $capacity){throw 'missing stable Squin building UID/SID'}
            $bytes=$reader.ReadBytes([int]$length)
            if($bytes.Length -ne $length -or $bytes -contains [byte]0){throw 'truncated Squin building descriptor'}
            $texts+=,[Text.Encoding]::UTF8.GetString($bytes)
        }
        if($SID -cne '' -and $texts[1] -cne $SID){throw 'Squin furnishing SID disagrees with its stable descriptor'}
        for($i=0;$i -lt 6;$i++){if($reader.ReadUInt32() -ne 0){throw 'building descriptor carries actor identity'}}
        $parts=$Position.Split(',')
        for($i=0;$i -lt 3;$i++){
            $actual=Read-EnvironmentRoomFloat $reader
            $expected=[single]::Parse($parts[$i],[Globalization.CultureInfo]::InvariantCulture)
            if($actual -ne $expected){throw 'Squin stable descriptor pose disagrees with its native readback'}
        }
        if($reader.BaseStream.Position -ne $reader.BaseStream.Length){throw 'trailing Squin building descriptor bytes'}
    }finally{$reader.Dispose()}
}
function Assert-EnvironmentSquinRoster([string]$Hex,[int]$Count) {
    $reader=New-EnvironmentRoomReader $Hex
    try{
        $owners=@{};$keys=@{}
        for($i=0;$i -lt $Count;$i++){
            $owner=$reader.ReadUInt32();$words=@()
            for($j=0;$j -lt 5;$j++){$words+=,$reader.ReadUInt32()}
            $key=$words -join ','
            if($owner -ge 4 -or $words[0] -ne 1 -or (-not $words[3] -and -not $words[4]) -or $keys.ContainsKey($key)){
                throw 'invalid or duplicate Squin canonical claim roster'
            }
            $owners[[string]$owner]=$true;$keys[$key]=$true
        }
        if($owners.Count -ne 2 -or $reader.BaseStream.Position -ne $reader.BaseStream.Length){
            throw 'exactly two complete Squin claim owners required'
        }
    }finally{$reader.Dispose()}
}
function ConvertTo-EnvironmentUnitRotation([double[]]$Rotation) {
    if($Rotation.Count -ne 4){throw 'incomplete physical rotation'}
    $normSquared=0.0
    foreach($v in $Rotation){
        if([double]::IsNaN($v) -or [double]::IsInfinity($v)){throw 'nonfinite physical rotation'}
        $normSquared+=$v*$v
    }
    $norm=[Math]::Sqrt($normSquared)
    # Same binary32 arithmetic bound for raw native text and physical-room bytes.
    # Reject arbitrary rescaling/zero; normalization is not permission to hide it.
    if([Math]::Abs($norm-1.0) -gt 4.76837158203125e-7){throw 'invalid normalized physical rotation'}
    for($i=0;$i -lt 4;$i++){$Rotation[$i]/=$norm}
    return $Rotation
}
function Test-EnvironmentNativeRotation([string]$A,[string]$B) {
    try {
        $left=@();$right=@()
        foreach($v in $A.Split(',')){$left+=,[double]::Parse($v,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture)}
        foreach($v in $B.Split(',')){$right+=,[double]::Parse($v,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture)}
        return (Test-EnvironmentRoomRotation (ConvertTo-EnvironmentUnitRotation $left) (ConvertTo-EnvironmentUnitRotation $right))
    }catch{return $false}
}
function ConvertFrom-EnvironmentRoomState([string]$Value,[ValidateSet('Item','Group')][string]$Kind) {
    $parts=$Value.Split('|');$hex=$parts[-1]
    if($hex -cnotmatch '^(?:[0-9a-f]{2})+$'){throw 'invalid physical state hex'}
    $bytes=[byte[]]::new($hex.Length/2)
    for($i=0;$i -lt $bytes.Length;$i++){$bytes[$i]=[Convert]::ToByte($hex.Substring(2*$i,2),16)}
    $reader=[IO.BinaryReader]::new([IO.MemoryStream]::new($bytes,$false))
    try {
        if($Kind -ceq 'Item'){
            if($parts.Count -ne 2 -or $parts[0] -cnotin @('0','1')){throw 'invalid physical item prefix'}
            Read-EnvironmentRoomText $reader 48
            [void]$reader.ReadUInt32();[void]$reader.ReadUInt16();[void]$reader.ReadUInt16()
            if($reader.ReadByte() -gt 1){throw 'invalid physical item lock'}
            [void]$reader.ReadByte()
            Read-EnvironmentRoomText $reader 48;Read-EnvironmentRoomText $reader 48
        }else{
            if($parts.Count -ne 3 -or $parts[1] -cnotin @('0','1')){throw 'invalid physical group prefix'}
            # Group source is three bounded native strings, not an opaque token.
            $source=$parts[0]
            if($source -cnotmatch '^(?:[0-9a-f]{2})+$'){throw 'invalid physical group source'}
            $sourceBytes=[byte[]]::new($source.Length/2)
            for($i=0;$i -lt $sourceBytes.Length;$i++){$sourceBytes[$i]=[Convert]::ToByte($source.Substring(2*$i,2),16)}
            $sourceReader=[IO.BinaryReader]::new([IO.MemoryStream]::new($sourceBytes,$false))
            try {
                [void](Read-EnvironmentRoomGroupSource $sourceReader)
                if($sourceReader.BaseStream.Position -ne $sourceReader.BaseStream.Length){throw 'trailing physical group source bytes'}
            }finally{$sourceReader.Dispose()}
        }
        for($i=0;$i -lt 3;$i++){[void](Read-EnvironmentRoomFloat $reader)}
        $rotationOffset=[int]$reader.BaseStream.Position;$rotation=@()
        for($i=0;$i -lt 4;$i++){$rotation+=,(Read-EnvironmentRoomFloat $reader)}
        $rotation=ConvertTo-EnvironmentUnitRotation $rotation
        if($Kind -ceq 'Item'){
            [void]$reader.ReadInt32();[void]$reader.ReadUInt32()
            for($i=0;$i -lt 3;$i++){[void](Read-EnvironmentRoomFloat $reader)}
            $ground=$reader.ReadUInt32();$group=$reader.ReadUInt32()
            if([string]$ground -cne $parts[0] -or $group -gt 1){throw 'physical membership bits disagree'}
            for($i=0;$i -lt 4;$i++){
                if($reader.ReadUInt32() -gt 1){throw 'invalid physical anchor presence'}
                [void]$reader.ReadUInt32()
                Read-EnvironmentRoomText $reader 128;Read-EnvironmentRoomText $reader 48
                for($j=0;$j -lt 6;$j++){[void]$reader.ReadUInt32()}
                for($j=0;$j -lt 3;$j++){[void](Read-EnvironmentRoomFloat $reader)}
            }
            # Known group provenance appends source/instance/SID. Unknown sources
            # retain their complete row without that suffix; neither grants authority.
            if($reader.BaseStream.Position -lt $reader.BaseStream.Length){
                if($group -ne 1){throw 'source suffix on nongroup physical item'}
                [void](Read-EnvironmentRoomGroupSource $reader)
            }
        }else{
            [void](Read-EnvironmentRoomFloat $reader)
            if([string]$reader.ReadUInt32() -cne $parts[1]){throw 'physical group occupancy disagrees'}
        }
        if($reader.BaseStream.Position -ne $reader.BaseStream.Length){throw 'trailing physical state bytes'}
        $prefix=$parts[0..($parts.Count-2)] -join '|'
        return @{Key="$prefix|"+$hex.Remove(2*$rotationOffset,32);Rotation=$rotation}
    }finally{$reader.Dispose()}
}
function Test-EnvironmentRoomRotation($A,$B) {
    $minus=0.0;$plus=0.0
    for($i=0;$i -lt 4;$i++){$d=$A[$i]-$B[$i];$s=$A[$i]+$B[$i];$minus+=$d*$d;$plus+=$s*$s}
    # For u=2^-24, rounding a unit binary32 vector has L2 error <=u.
    # Renormalizing in double gives <=2u/(1-u) per vector, hence 4u/(1-u)
    # for a pair, plus 32 double epsilons. Chord avoids acos cancellation;
    # min(q-r,q+r) handles q/-q, including rotations near pi. Max angle <4.77e-7 rad.
    $bound=2.384185791015625e-7/(1.0-5.9604644775390625e-8)+7.105427357601002e-15
    return [Math]::Min($minus,$plus) -le $bound*$bound
}
function Find-EnvironmentRoomMatch([int]$Index,$Edges,$Matched,$Seen) {
    foreach($candidate in $Edges[$Index]){
        if($Seen[$candidate]){continue}
        $Seen[$candidate]=$true
        if(-not $Matched.ContainsKey($candidate) -or (Find-EnvironmentRoomMatch $Matched[$candidate] $Edges $Matched $Seen)){
            $Matched[$candidate]=$Index;return $true
        }
    }
    return $false
}
function Test-EnvironmentRoomMultiset([object[]]$A,[object[]]$B,[ValidateSet('Item','Group')][string]$Kind='Item') {
    if($A.Count -ne $B.Count){return $false}
    try {
        $left=@($A|ForEach-Object {ConvertFrom-EnvironmentRoomState $_ $Kind})
        $right=@($B|ForEach-Object {ConvertFrom-EnvironmentRoomState $_ $Kind})
    }catch{return $false}
    # Approximate rotations are not transitive: require a complete one-to-one
    # bipartite match, preserving duplicates and every exact nonrotation byte.
    $edges=@{};$matched=@{}
    for($i=0;$i -lt $left.Count;$i++){
        $edges[$i]=@()
        for($j=0;$j -lt $right.Count;$j++){
            if($left[$i].Key -ceq $right[$j].Key -and (Test-EnvironmentRoomRotation $left[$i].Rotation $right[$j].Rotation)){$edges[$i]+=,$j}
        }
    }
    for($i=0;$i -lt $left.Count;$i++){
        if(-not (Find-EnvironmentRoomMatch $i $edges $matched ([bool[]]::new($right.Count)))){return $false}
    }
    return $true
}
# Visit is an opt-in precursor, not a replacement for physical parity. Local
# native room witnesses are checked on BOTH logs; they are not a network ACK.
function Get-EnvironmentFullRoomVisitErrors($Lines,[string]$Side,$Samples,[switch]$Pickup) {
    $errors=@()
    try {
        # Binding/path diagnostics carry no peer identity and are not visit proof.
        # Every proof-bearing record still requires the exact expected side.
        $events=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT (ORDER|ENTRY|READY|TERMINAL|ROSTER|ACTOR) '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        if(@($events|Where-Object {$_.side -cne $Side}).Count){throw 'wrong normal visit evidence side'}
        $ready=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT READY '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        $orders=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT ORDER '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        $entries=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT ENTRY '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        $terminal=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT TERMINAL '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        $roster=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT ROSTER .*phase=OBSERVER-START '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        $actors=@($Lines|Where-Object {$_ -match 'SCENARIO ENVVISIT ACTOR .*phase=OBSERVER-START '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
        if($ready.Count -ne 1 -or $orders.Count -ne 2 -or $entries.Count -ne 1 -or
            $terminal.Count -ne 1 -or $roster.Count -ne 1 -or
            ((-not $Pickup -and $Samples.Count -ne 16) -or ($Pickup -and $Samples.Count -lt 9))){
            throw 'exactly two native orders, one witnessed ENTRY, complete native room READY, observer start and successful visit terminal required on each world'
        }
        $r=$ready[0];$o=$orders[0];$entry=$entries[0];$roomOrder=$orders[1]
        $end=$terminal[0];$native=$roster[0];$first=$Samples['1'].Fields
        if($o.stage -cne 'ENTRY' -or $roomOrder.stage -cne 'ROOM'){throw 'native movement stages must be ENTRY then ROOM'}
        $positions=@{ENTRY=-1;ROSTER=-1;READY=-1;BEGIN=-1;END=-1;INNER=-1;TERMINAL=-1}
        $orderPositions=@()
        $actorPositions=@()
        for($n=0;$n -lt $Lines.Count;$n++){
            $line=$Lines[$n]
            if($line -match 'SCENARIO ENVVISIT ORDER '){$orderPositions+=,$n}
            elseif($line -match 'SCENARIO ENVVISIT (ENTRY|READY|TERMINAL) '){$positions[$Matches[1]]=$n}
            elseif($line -match 'SCENARIO ENVVISIT ROSTER .*phase=OBSERVER-START '){$positions.ROSTER=$n}
            elseif($line -match 'SCENARIO ENVVISIT ACTOR .*phase=OBSERVER-START '){$actorPositions+=,$n}
            elseif($Pickup -and $line -match 'SCENARIO ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE|PICKUP) '){
                if($positions.BEGIN -lt 0){$positions.BEGIN=$n}
                $positions.END=$n
            }
            elseif($Pickup -and $line -match 'SCENARIO ENVIRONMENT TERMINAL '){$positions.INNER=$n}
            elseif($line -match 'SCENARIO ENVROOM BEGIN '){if($positions.BEGIN -lt 0){$positions.BEGIN=$n}}
            elseif($line -match 'SCENARIO ENVROOM END '){$positions.END=$n}
            elseif($line -match 'SCENARIO ENVROOM TERMINAL '){$positions.INNER=$n}
        }
        $arrivalOrdered=if($Pickup){
            $positions.READY -gt $orderPositions[1] -and $positions.ROSTER -gt $positions.READY -and
                $actorPositions.Count -gt 0 -and $actorPositions[0] -gt $positions.ROSTER -and
                $positions.BEGIN -gt $actorPositions[-1]
        }else{
            $positions.ROSTER -gt $orderPositions[1] -and $actorPositions.Count -gt 0 -and
                $actorPositions[0] -gt $positions.ROSTER -and $positions.READY -gt $actorPositions[-1] -and
                $positions.BEGIN -gt $positions.READY
        }
        if($positions.ENTRY -le $orderPositions[0] -or $orderPositions[1] -le $positions.ENTRY -or -not $arrivalOrdered -or
            $positions.END -lt $positions.BEGIN -or $positions.INNER -le $positions.END -or
            $positions.TERMINAL -le $positions.INNER){
            throw 'normal movement, complete indoor roster, READY and both observer terminals are out of order'
        }
        $room='0,2069,11111,95,2594726656'
        if($r.t -cnotmatch '^(0|[1-9][0-9]*)$' -or [uint32]$r.t -ge 40000 -or
            $r.startTick -cnotmatch '^[1-9][0-9]*$' -or $r.tick -cnotmatch '^(0|[1-9][0-9]*)$'){
            throw 'missing real bounded normal-visit elapsed time or original start tick'
        }
        $nativeElapsed=([uint64][uint32]$r.tick+4294967296-[uint64][uint32]$r.startTick)%4294967296
        if($nativeElapsed -lt [uint32]$r.t -or $nativeElapsed -gt [uint32]$r.t+1000){throw 'normal visit timestamps do not retain the native absolute origin'}
        # File order alone cannot turn stale or rebased native stages into a route.
        $timeline=if($Pickup){@($o,$entry,$roomOrder,$r,$native)}else{@($o,$entry,$roomOrder,$native,$r)}
        [uint64]$lastElapsed=0;[uint32]$lastTime=0
        foreach($event in $timeline){
            if($event.t -cnotmatch '^(0|[1-9][0-9]*)$' -or
                $event.tick -cnotmatch '^(0|[1-9][0-9]*)$' -or $event.startTick -cne $r.startTick){
                throw 'missing native route time, tick or unchanged original start tick'
            }
            foreach($field in @('world','load','gen')){
                if($event[$field] -cnotmatch '^[1-9][0-9]*$' -or $event[$field] -cne $r[$field]){
                    throw "native route changed world/load/generation: $field"
                }
                if($field -ceq 'world'){[void][uint64]::Parse($event[$field])}else{[void][uint32]::Parse($event[$field])}
            }
            [uint32]$time=[uint32]::Parse($event.t)
            $elapsed=([uint64][uint32]::Parse($event.tick)+4294967296-[uint64][uint32]::Parse($event.startTick))%4294967296
            if($time -lt $lastTime -or $elapsed -lt $lastElapsed -or
                $elapsed -lt $time -or $elapsed -gt [uint64]$time+1000){
                throw 'native route timestamps are reordered or rebased from the original absolute origin'
            }
            $lastTime=$time;$lastElapsed=$elapsed
        }
        foreach($event in @($o,$entry,$roomOrder)){
            if([uint32]$event.t -ge 40000){throw 'combined native ENTRY and ROOM route exceeded the original forty-second deadline'}
        }
        foreach($field in @('world','load','gen')){
            if(((-not $Pickup -or $field -cne 'gen') -and $r[$field] -cne $first[$field]) -or
                $native[$field] -cne $r[$field]){throw "normal visit from another native scope: $field"}
        }
        foreach($field in @('rosterComplete','localNativeRoom','pairedWorld','submitted')){
            if($r[$field] -cne '1'){throw "missing normal native visit proof: $field"}
        }
        if($r.attempts -cne '2'){throw 'native READY requires both ENTRY and ROOM submissions'}
        if($r.runtimePeerRoomAck -cne '0' -or $r.pickupAcceptance -cne '0' -or $r.acceptance -cne 'pending' -or
            $r.room -cne $room -or $native.room -cne $room -or $native.complete -cne '1' -or
            $native.pairedWorld -cne '1' -or ((-not $Pickup) -and $native.t -cne $r.t) -or $native.startTick -cne $r.startTick -or
            $r.count -cne $first.actorCount -or $r.inside -cne $r.count -or $native.count -cne $r.count -or
            $native.inside -cne $r.count -or $r.participants -cne '2' -or $native.participants -cne '2' -or
            $actors.Count -ne [int]$r.count){throw 'partial or different complete native indoor roster'}
        $encoded='';$keys=@{};$hands=@{};$owners=@{};$recipient=$false
        for($i=0;$i -lt $actors.Count;$i++){
            $a=$actors[$i]
            if($a.ordinal -cne [string]($i+1) -or $a.t -cne $native.t -or $a.owner -cnotmatch '^[0-3]$' -or
                -not (Test-EnvironmentFullHand $a.local) -or -not (Test-EnvironmentFullHand $a.canonical) -or
                $a.local.Split(',')[0] -cne '1' -or $a.canonical.Split(',')[0] -cne '1' -or
                $a.inside -cne $room -or $a.exactRoom -cne '1' -or $a.live -cne '1' -or $a.claimed -cne '1' -or
                -not (Test-EnvironmentGroupNumberList $a.pos 3) -or $keys.ContainsKey($a.canonical) -or $hands.ContainsKey($a.local)){
                throw 'missing, duplicate or non-indoor native claimed actor'
            }
            $keys[$a.canonical]=$true;$hands[$a.local]=$true;$owners[$a.owner]=$true
            if($a.owner -ceq $o.owner -and $a.local -ceq $o.actor){$recipient=$true}
            foreach($word in @($a.owner)+@($a.canonical.Split(','))){
                $encoded += [BitConverter]::ToString([BitConverter]::GetBytes([uint32]$word)).Replace('-','').ToLowerInvariant()
            }
        }
        if($owners.Count -ne 2 -or -not $owners.ContainsKey('0') -or -not $recipient -or
            ($Side -ceq 'HOST' -and $o.owner -cne '0') -or
            ($Side -ceq 'JOIN' -and $o.owner -cnotmatch '^[1-3]$')){
            throw 'normal movement is not owned by the local HOST/JOIN participant in the complete host-plus-join roster'
        }
        for($i=0;$i -lt $orders.Count;$i++){
            $order=$orders[$i]
            if(-not (Test-EnvironmentFullHand $order.table) -or $order.table.Split(',')[0] -cne '0' -or
                ($order.table.Split(',')[3] -ceq '0' -and $order.table.Split(',')[4] -ceq '0') -or
                $order.table -cne $o.table -or $order.room -cne $room -or
                $order.owner -cne $o.owner -or $order.actor -cne $o.actor -or
                $order.nativePlayerOrder -cne '1' -or $order.exactQueuedOrder -cne '1' -or $order.shift -cne '0' -or $order.attempts -cne [string]($i+1) -or
                $order.submitted -cne '1' -or $order.arrivalAcceptance -cne '0' -or $order.pickupAcceptance -cne '0' -or
                -not (Test-EnvironmentGroupNumberList $order.waypoint 3) -or
                -not (Test-EnvironmentFullHand $order.door) -or $order.door.Split(',')[0] -cne '0' -or
                ($order.door.Split(',')[3] -ceq '0' -and $order.door.Split(',')[4] -ceq '0') -or
                $order.door -cne $o.door){
                throw 'two-stage normal native movement submission or pinned door identity is unproven'
            }
        }
        if($o.nativeDoorOutside -cne '1' -or $entry.nativeDoorOutside -cne '1' -or
            $entry.nativeLocationReached -cne '1' -or $entry.nativeControllerReached -cnotmatch '^[01]$' -or $entry.reached -cne '1' -or
            $entry.owner -cne $o.owner -or $entry.actor -cne $o.actor -or $entry.room -cne $room -or
            $entry.door -cne $o.door -or $entry.waypoint -cne $o.waypoint -or
            -not (Test-EnvironmentGroupNumberList $entry.pos 3)){
            throw 'native door-outside ENTRY arrival witness is missing or changed'
        }
        $point=$o.waypoint.Split(',');$feet=$entry.pos.Split(',');[double]$horizontalSquared=0
        foreach($axis in @(0,2)){
            $delta=[double]::Parse($point[$axis],[Globalization.CultureInfo]::InvariantCulture)-
                [double]::Parse($feet[$axis],[Globalization.CultureInfo]::InvariantCulture)
            $horizontalSquared+=$delta*$delta
        }
        $vertical=[Math]::Abs([double]::Parse($point[1],[Globalization.CultureInfo]::InvariantCulture)-
            [double]::Parse($feet[1],[Globalization.CultureInfo]::InvariantCulture))
        if($horizontalSquared -ge 144 -or $vertical -ge 20){throw 'actual native ENTRY feet are outside the strict native GOAP location bounds'}
        foreach($sample in $Samples.Values){
            Assert-EnvironmentObservationClock $sample.Fields $r.startTick
            if(-not $Pickup -and $sample.Fields.targetFixture -cne $o.table){
                throw 'physical observation changed the exact native table used for the ordinary visit'
            }
            $sameRoster=if($Pickup){
                $sample.Inventory.Count -eq $actors.Count -and
                    @($actors|Where-Object {-not $sample.Inventory.ContainsKey("$($_.owner)|$($_.canonical)")}).Count -eq 0
            }else{$sample.Fields.actors -ceq $encoded}
            if(-not $sameRoster -or [uint32]$sample.Fields.t -lt [uint32]$native.t -or
                ($Pickup -and ($sample.Fields.world -cne $r.world -or $sample.Fields.load -cne $r.load))){
                throw 'physical observation lacks its same complete native entered-room roster'
            }
        }
        foreach($line in $Lines){
            if($line -match 'SCENARIO (?:ENVIRONMENT (?:SAMPLE|PICKUP)|ENVROOM BEGIN) '){
                Assert-EnvironmentObservationClock (ConvertFrom-EnvironmentFields $line) $r.startTick
            }
        }
        if($Pickup){
            $inner=@($Lines|Where-Object {$_ -match 'SCENARIO ENVIRONMENT TERMINAL '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
            if($inner.Count -ne 1 -or $inner[0].side -cne $Side -or $inner[0].pass -cne '1' -or
                $inner[0].failed -cne '0' -or $inner[0].t -cnotmatch '^(0|[1-9][0-9]*)$' -or
                [uint32]$inner[0].t -lt [uint32]$Samples[[string]$Samples.Count].Fields.t -or
                [uint32]$end.t -lt [uint32]$inner[0].t){throw 'normal visit lacks the actual successful pickup observer result'}
            $rawCount=0
            foreach($line in $Lines){
                if($line -match 'SCENARIO ENVIRONMENT RAW-BEGIN '){
                    $rawCount++
                    $raw=ConvertFrom-EnvironmentFields $line
                    if($raw.side -cne $Side -or $raw.world -cne $r.world -or $raw.load -cne $r.load -or
                        $raw.identityGeneration -cne $r.gen){throw 'pickup observer changed native world/load/generation'}
                }
            }
            if(-not $rawCount){throw 'missing native pickup generation witness'}
        }
        if($end.pass -cne '1' -or $end.attempts -cne '2' -or $end.submitted -cne '1' -or
            $end.observerStarted -cne '1' -or $end.observerPass -cne '1' -or
            $end.pickupAcceptance -cne $(if($Pickup){'1'}else{'0'}) -or
            $end.t -cnotmatch '^(0|[1-9][0-9]*)$' -or
            [uint32]$end.t -lt [uint32]$Samples[$(if($Pickup){[string]$Samples.Count}else{'16'})].Fields.t -or
            [uint32]$end.t -ge 90000){
            throw 'normal visit masked an incomplete or failed original physical observer'
        }
    }catch{$errors+="${Side}: $($_.Exception.Message)"}
    return $errors
}
function Get-EnvironmentFullRoomReleaseErrors([string[]]$HostLines,[string[]]$JoinLines,$HostSamples,$JoinSamples) {
    try{
        if(-not $HostSamples.ContainsKey('1') -or -not $JoinSamples.ContainsKey('1')){
            throw 'bootstrap release requires current physical observations on both worlds'
        }
        $load=$HostSamples['1'].Fields.load
        $evidence=@{}
        foreach($side in @('HOST','JOIN')){
            $lines=if($side -ceq 'HOST'){$HostLines}else{$JoinLines}
            $events=@();$observations=@()
            for($n=0;$n -lt $lines.Count;$n++){
                $line=$lines[$n];$kind=$null
                if($side -ceq 'HOST' -and $line -match '\[boot\] READY<-join id=[1-9][0-9]* loadId=[1-9][0-9]*(?:\s|$)'){$kind='RECEIVED'}
                elseif($side -ceq 'JOIN' -and $line -match '\[boot\] READY->host loadId=[1-9][0-9]* completed-world-live procedural-regions-reconciled(?:\s|$)'){$kind='SENT'}
                elseif($side -ceq 'HOST' -and $line -match '\[boot\] HOST (PAUSED|RESUMED) while join loads \(consensus speed unchanged\)'){
                    $kind=$Matches[1]
                }elseif($line -match 'SCENARIO ENVROOM BEGIN '){$kind='OBSERVATION'}
                if(-not $kind){continue}
                if($line -cnotmatch '^\[(?<clock>[0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3})\]'){
                    throw "$side native bootstrap/physical observation lacks its real log timestamp"
                }
                $time=[TimeSpan]::ParseExact($Matches.clock,'hh\:mm\:ss\.fff',[Globalization.CultureInfo]::InvariantCulture).TotalMilliseconds
                $event=@{Kind=$kind;Index=$n;Time=$time;Fields=(ConvertFrom-EnvironmentFields $line)}
                if($kind -ceq 'OBSERVATION'){$observations+=,$event}else{$events+=,$event}
            }
            if($observations.Count -ne 16){throw "$side requires sixteen timestamped observations after bootstrap release"}
            $evidence[$side]=@{Events=$events;Observations=$observations}
        }
        $hostProof=$evidence.HOST;$joinProof=$evidence.JOIN
        $sent=@($joinProof.Events|Where-Object {$_.Kind -ceq 'SENT' -and $_.Index -lt $joinProof.Observations[0].Index})
        $received=@($hostProof.Events|Where-Object {$_.Kind -ceq 'RECEIVED' -and $_.Index -lt $hostProof.Observations[0].Index})
        if(-not $sent.Count -or -not $received.Count){throw 'missing actual current-load JOIN READY send or HOST READY receipt'}
        $send=$sent[-1];$receive=$received[-1]
        if($send.Fields.loadId -cne $load -or $receive.Fields.loadId -cne $load){
            throw 'latest actual JOIN READY and HOST receipt must cover the observed load'
        }
        $release=@($hostProof.Events|Where-Object {$_.Kind -ceq 'RESUMED' -and $_.Index -gt $receive.Index -and $_.Index -lt $hostProof.Observations[0].Index})
        if(-not $release.Count){throw 'HOST bootstrap pause did not actually release after current-load READY'}
        $resumed=$release[-1]
        if(@($hostProof.Events|Where-Object {$_.Kind -ceq 'PAUSED' -and $_.Index -gt $receive.Index}).Count){
            throw 'HOST bootstrap pause was reacquired after current-load READY'
        }
        # Both logs use the same wall clock; signed day-relative times retain
        # midnight rollover without treating stale timestamps as later release.
        $origin=$hostProof.Observations[0].Time
        foreach($event in @($send,$receive,$resumed)+$hostProof.Observations+$joinProof.Observations){
            $event.Relative=(($event.Time-$origin+129600000)%86400000)-43200000
        }
        if($send.Relative -gt $receive.Relative -or $receive.Relative -gt $resumed.Relative){
            throw 'actual JOIN READY, HOST receipt and bootstrap release timestamps are out of order'
        }
        foreach($observation in @($hostProof.Observations)+@($joinProof.Observations)){
            if($observation.Relative -lt $resumed.Relative){throw 'physical observation preceded actual HOST bootstrap release'}
            if($observation.Fields.load -cne $load){throw 'bootstrap release does not cover the physical observation load'}
        }
    }catch{return @("bootstrap: $($_.Exception.Message)")}
    return @()
}
function Test-EnvironmentFullRoomPair {
    param([string[]]$HostLines,[string[]]$JoinLines,[switch]$Visit,[switch]$Squin)
    $h=Get-EnvironmentFullRoomEvidence $HostLines HOST -Squin:$Squin;$j=Get-EnvironmentFullRoomEvidence $JoinLines JOIN -Squin:$Squin
    $errors=@($h.Errors)+@($j.Errors);$pairs=0
    $errors+=@(Get-EnvironmentFullRoomReleaseErrors $HostLines $JoinLines $h.Samples $j.Samples)
    if($Squin -and $Visit){
        $errors+=@(Get-EnvironmentSquinVisitErrors $HostLines HOST $h.Samples)
        $errors+=@(Get-EnvironmentSquinVisitErrors $JoinLines JOIN $j.Samples)
    }elseif($Visit){
        $errors+=@(Get-EnvironmentFullRoomVisitErrors $HostLines HOST $h.Samples)
        $errors+=@(Get-EnvironmentFullRoomVisitErrors $JoinLines JOIN $j.Samples)
    }
    if($h.Samples.Count -ne $j.Samples.Count){$errors+='physical room observation counts differ'}
    foreach($seq in $h.Samples.Keys){
        if(-not $j.Samples.ContainsKey($seq)){$errors+="missing paired physical room sequence $seq";continue}
        $a=$h.Samples[$seq];$b=$j.Samples[$seq];$same=$true
        foreach($field in @('world','load','epoch','region','room','roomPos','target','targetPos','targetFixture','targetSID','targetAnchor','fixturePos','actor','floor','actors','actorCount','hourLength','managedCount','managedDigest','count','roots')){
            if($Squin -and $field -ceq 'targetFixture'){continue} # Native hands are local incarnations, not shared building identity.
            if($a.Fields[$field] -cne $b.Fields[$field]){$errors+="physical room sequence $seq differs: $field";$same=$false}
        }
        if([Math]::Abs((Get-EnvironmentTickDelta $a.Fields.tick $b.Fields.tick)) -gt 1500){$errors+="physical room sequence $seq observation skew";$same=$false}
        if(-not (Test-EnvironmentRoomMultiset $a.Items $b.Items)){
            $errors+="physical room sequence $seq native prop recipe/state/multiplicity mismatch (managed agreement is insufficient)";$same=$false
        }
        if(-not (Test-EnvironmentRoomMultiset $a.Groups $b.Groups Group)){
            $errors+="physical room sequence $seq native occupied/empty group mismatch";$same=$false
        }
        if($same){$pairs++}
    }
    if($pairs -ne 16){$errors+='expected exactly sixteen paired complete native physical-room comparisons'}
    return [pscustomobject]@{Passed=($errors.Count -eq 0);Errors=$errors;Pairs=$pairs;HostSamples=$h.Samples.Count;JoinSamples=$j.Samples.Count}
}
function Test-EnvironmentFullRoomGate {
    param([string]$HostFile,[string]$JoinFile,[switch]$Visit,[switch]$Squin)
    $name=if($Squin){if($Visit){'environment_items_squin_full_room_visit'}else{'environment_items_squin_full_room'}}elseif($Visit){'environment_items_full_room_visit'}else{'environment_items_full_room'}
    if(-not (Test-Path -LiteralPath $HostFile) -or -not (Test-Path -LiteralPath $JoinFile)){
        return (Add-GateResult -Name $name -Status FAIL -Metrics @{} -Detail 'Both physical-room native logs are required')
    }
    $r=Test-EnvironmentFullRoomPair -HostLines @(Get-Content -LiteralPath $HostFile) -JoinLines @(Get-Content -LiteralPath $JoinFile) -Visit:$Visit -Squin:$Squin
    return (Add-GateResult -Name $name -Status $(if($r.Passed){'PASS'}else{'FAIL'}) -Metrics @{
        hostSamples=$r.HostSamples;joinSamples=$r.JoinSamples;pairs=$r.Pairs
        coverage=$(if($Squin){'independent native global/zone physical registry; real streamed Squin18,35 persistent merchant-room descriptor; every prop and occupied/empty group with exact factory placement'}else{'independent global native Item registry union loaded-zone items in exact reported Hub-bar parent, all floors; occupied and empty roots use restored native room'})
        mutationAuthority='none';pickupAcceptance=$false;lifecycleAcceptance=$false
        normalNativeVisitRequired=[bool]$Visit;runtimePeerRoomAcknowledgement=$false
    } -Detail ($r.Errors -join '; '))
}
function Get-EnvironmentSquinVisitErrors($Lines,[string]$Side,$Samples) {
    $errors=@()
    try{
        if($Samples.Count -ne 16){throw 'Squin journey requires sixteen complete physical observations'}
        $first=$Samples['1'].Fields;$events=@();$lineNumber=0;$begin=-1;$inner=-1
        foreach($line in $Lines){
            $lineNumber++
            if($line -match 'SCENARIO ENVROOM BEGIN ' -and $begin -lt 0){$begin=$lineNumber}
            if($line -match 'SCENARIO ENVROOM TERMINAL '){$inner=$lineNumber}
            if($line -notmatch 'SCENARIO ENVSQUIN ([A-Z]+) '){continue}
            $kind=$Matches[1];$f=ConvertFrom-EnvironmentFields $line
            if($kind -cnotin @('START','ACTOR','ORDER','ARRIVED','ENTRY','READY','TERMINAL') -or $f.side -cne $Side){
                throw 'wrong or unknown native Squin journey event'
            }
            foreach($field in @('world','load','gen','startTick')){
                if($f[$field] -cne $first[$field]){throw "Squin movement/physical scope differs: $field"}
            }
            Assert-EnvironmentObservationClock $f $first.startTick
            if($f.count -cne $first.actorCount -or $f.localOwner -cnotmatch '^[0-3]$' -or
                $f.t -cnotmatch '^(0|[1-9][0-9]*)$' -or [uint32]$f.t -ge 240000){throw 'invalid native Squin journey scope/deadline'}
            $f['_kind']=$kind;$f['_line']=$lineNumber;$events+=,$f
        }
        $singles=@{}
        foreach($kind in @('START','ARRIVED','ENTRY','READY','TERMINAL')){
            $rows=@($events|Where-Object {$_._kind -ceq $kind})
            if($rows.Count -ne 1){throw "exactly one native Squin $kind event required"}
            $singles[$kind]=$rows[0]
        }
        $start=$singles.START;$arrived=$singles.ARRIVED;$entry=$singles.ENTRY
        $ready=$singles.READY;$terminal=$singles.TERMINAL
        if($start.initialRegion -cne '20,32' -or $start.destination -cne '-62176.2,368.1,16461.9' -or
            $start.nativeMovementOnly -cne '1' -or $arrived.region -cne '18,35' -or
            $arrived.nativeLocationReached -cne '1' -or $arrived.nativeOrdersEmpty -cne '1' -or
            $entry.nativeLocationReached -cne '1' -or $entry.nativeOrdersEmpty -cne '1' -or
            $ready.region -cne '18,35' -or $ready.allNativeInside -cne '1' -or $ready.rosterComplete -cne '1' -or
            $ready.pairedWorld -cne '1' -or -not (Test-EnvironmentFullHand $ready.room) -or
            $ready.nativeLocationReached -cne '1' -or $ready.nativeOrdersEmpty -cne '1' -or
            $terminal.pass -cne '1' -or $terminal.observerStarted -cne '1' -or
            $terminal.observerPass -cne '1' -or $terminal.nativeMovementOnly -cne '1' -or
            $start._line -ge $arrived._line -or $arrived._line -ge $entry._line -or
            $entry._line -ge $ready._line -or $ready._line -ge $begin -or $inner -ge $terminal._line -or
            $inner -lt $begin -or [uint32]$terminal.t -lt [uint32]$Samples['16'].Fields.t){
            throw 'Squin journey must naturally travel Hub to Squin, enter its native room, then finish the physical observer'
        }
        $expected=@{};$reader=New-EnvironmentRoomReader $first.actors
        try{
            for($i=0;$i -lt [int]$first.actorCount;$i++){
                $owner=$reader.ReadUInt32();$words=@()
                for($j=0;$j -lt 5;$j++){$words+=,$reader.ReadUInt32()}
                $expected[$words -join ',']=[string]$owner
            }
        }finally{$reader.Dispose()}
        foreach($event in $events){if($event.localOwner -cne $start.localOwner){throw 'native movement owner changed'}}
        foreach($phase in @('START','ARRIVED','READY')){
            $actors=@($events|Where-Object {$_._kind -ceq 'ACTOR' -and $_.phase -ceq $phase});$seen=@{}
            if($actors.Count -ne $expected.Count){throw "partial native Squin $phase roster"}
            foreach($actor in $actors){
                if(-not $expected.ContainsKey($actor.actor) -or $expected[$actor.actor] -cne $actor.owner -or
                    $seen.ContainsKey($actor.actor) -or $actor.live -cne '1' -or $actor.claimed -cne '1' -or
                    -not (Test-EnvironmentFullHand $actor.local) -or -not (Test-EnvironmentGroupNumberList $actor.pos 3) -or
                    $actor.region -cne $(if($phase -ceq 'START'){'20,32'}else{'18,35'}) -or
                    ($phase -ceq 'READY' -and $actor.inside -cne $ready.room)){throw "invalid native Squin $phase actor witness"}
                $seen[$actor.actor]=$true
                if($phase -ceq 'ARRIVED' -and $actor.owner -ceq $start.localOwner){
                    $p=@($actor.pos.Split(',')|ForEach-Object {[double]::Parse($_,[Globalization.CultureInfo]::InvariantCulture)})
                    if([Math]::Pow($p[0]+62176.2,2)+[Math]::Pow($p[2]-16461.9,2) -ge 144 -or
                        [Math]::Abs($p[1]-368.1) -ge 20){throw 'native Squin arrival is not at the actual commanded destination'}
                }
            }
        }
        $localKeys=@($expected.Keys|Where-Object {$expected[$_] -ceq $start.localOwner})
        if(-not $localKeys.Count){throw 'native Squin journey lacks its local claimed actor'}
        $allOrders=@($events|Where-Object {$_._kind -ceq 'ORDER'})
        if($allOrders.Count -ne 3*$localKeys.Count){throw 'exactly one native order per local actor per travel/entry/room stage required'}
        foreach($phase in @('TRAVEL','ENTRY','ROOM')){
            $orders=@($allOrders|Where-Object {$_.stage -ceq $phase})
            if($orders.Count -ne $localKeys.Count){throw "missing native Squin $phase orders"}
            foreach($key in $localKeys){
                $ordersForActor=@($orders|Where-Object {$_.actor -ceq $key})
                if($ordersForActor.Count -ne 1){throw 'duplicate/missing actor native movement stage'}
                $order=$ordersForActor[0]
                if($order.owner -cne $start.localOwner -or $order.nativePlayerOrder -cne '1' -or $order.exactQueuedOrder -cne '1' -or
                    $order.submitted -cne '1' -or $order.attempts -cne '1' -or
                    -not (Test-EnvironmentGroupNumberList $order.waypoint 3)){throw 'unsubmitted/retried/fabricated Squin movement'}
                $lower=if($phase -ceq 'TRAVEL'){$start._line}elseif($phase -ceq 'ENTRY'){$arrived._line}else{$entry._line}
                $upper=if($phase -ceq 'TRAVEL'){$arrived._line}elseif($phase -ceq 'ENTRY'){$entry._line}else{$ready._line}
                if($order._line -le $lower -or $order._line -ge $upper){throw 'native Squin movement stages out of order'}
                if($phase -ceq 'TRAVEL'){
                    $parts=$order.waypoint.Split(',');$target=@(-62176.2,368.1,16461.9)
                    for($i=0;$i -lt 3;$i++){
                        if([single]::Parse($parts[$i],[Globalization.CultureInfo]::InvariantCulture) -ne [single]$target[$i]){
                            throw 'Squin travel order does not use the user-observed real ground destination'
                        }
                    }
                }elseif($order.room -cne $ready.room){throw 'native Squin door/room parent changed'}
            }
        }
    }catch{$errors+="${Side}: $($_.Exception.Message)"}
    return $errors
}
