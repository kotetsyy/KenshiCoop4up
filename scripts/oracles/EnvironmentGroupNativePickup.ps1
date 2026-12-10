# SDK-only native pickup evidence. These are independent HOST/JOIN proofs;
# matching source bytes across processes are never a network acceptance claim.
function Assert-GroupPickupFields($Fields,[string]$Schema) {
    $keys=$Schema.Split(' ')
    if($Fields.Keys.Count -ne $keys.Count){throw 'missing, duplicate, or unknown pickup field'}
    foreach($key in $keys){if(-not $Fields.ContainsKey($key)){throw "missing pickup $key"}}
}
function Get-GroupPickupUInt([string]$Value,[uint64]$Max=4294967295L) {
    [uint64]$number=0
    if($Value -cnotmatch '^(0|[1-9][0-9]*)$' -or
        -not [uint64]::TryParse($Value,[ref]$number) -or $number -gt $Max){throw "invalid pickup integer $Value"}
    return $number
}
function Assert-GroupPickupHand([string]$Value,[bool]$Resolvable=$false) {
    if($Value -cnotmatch '^[0-9]+(?:\.[0-9]+){4}$'){throw 'invalid pickup hand'}
    $parts=$Value.Split('.');foreach($part in $parts){[void](Get-GroupPickupUInt $part)}
    if($Resolvable -and $parts[3] -eq '0' -and $parts[4] -eq '0'){throw 'unresolvable pickup hand'}
}
function Assert-GroupPickupHex([string]$Value,[bool]$AllowDash=$false,[bool]$AllowZero=$false) {
    if($AllowDash -and $Value -ceq '-'){return}
    if($Value -cnotmatch '^(?:[0-9a-f]{2})+$' -or (!$AllowZero -and $Value -cnotmatch '[1-9a-f]')){throw 'invalid pickup canonical hex'}
}
function Get-GroupPickupFloat([string]$Value) {
    [double]$number=0
    if($Value -cnotmatch '^-?[0-9]+(?:\.[0-9]+)?(?:e[+-]?[0-9]+)?$' -or
        -not [double]::TryParse($Value,[Globalization.NumberStyles]::Float,
            [Globalization.CultureInfo]::InvariantCulture,[ref]$number) -or
        [double]::IsNaN($number) -or [double]::IsInfinity($number)){throw "invalid pickup native clock $Value"}
    return $number
}
function Get-GroupPickupRecipeParts([string]$Hex) {
    Assert-GroupPickupHex $Hex
    $bytes=New-Object byte[] ($Hex.Length/2)
    for($i=0;$i -lt $bytes.Length;$i++){$bytes[$i]=[Convert]::ToByte($Hex.Substring($i*2,2),16)}
    if($bytes.Length -lt 12){throw 'truncated pickup recipe'}
    $length=[BitConverter]::ToUInt32($bytes,0)
    $offset=4+[int]$length+4
    if($length -eq 0 -or $offset+2 -gt $bytes.Length){throw 'invalid pickup recipe length'}
    $qty=[BitConverter]::ToUInt16($bytes,$offset)
    $bytes[$offset]=0;$bytes[$offset+1]=0
    return @{Key=([BitConverter]::ToString($bytes)).Replace('-','').ToLowerInvariant();Qty=[uint64]$qty}
}
function Compare-GroupPickupInventory($Base,$After,[string]$Target,[uint64]$Qty,[string]$Recipient,[string]$OutputHand) {
    if($Base.Actors.Count -ne $After.Actors.Count){throw 'actor census changed'}
    for($i=0;$i -lt $Base.Actors.Count;$i++){
        $a=$Base.Actors[$i];$b=$After.Actors[$i]
        foreach($field in 'idx','owner','key','hand','count'){
            if($field -ne 'count' -and $a[$field] -cne $b[$field]){throw "actor $field changed"}
        }
        $expected=[uint64]$a.targetUnits+$(if($a.hand -ceq $Recipient){$Qty}else{0})
        if([uint64]$b.targetUnits -ne $expected){throw 'exact actor target quantity conservation failed'}
        $oldItems=@($Base.Items|Where-Object {$_.actor -ceq $a.idx})
        $newItems=@($After.Items|Where-Object {$_.actor -ceq $b.idx})
        $added=if($a.hand -ceq $Recipient){1}else{0}
        if($newItems.Count -ne $oldItems.Count+$added){throw 'actor inventory physical row count changed'}
        foreach($old in $oldItems){
            $matches=@($newItems|Where-Object {$_.hand -ceq $old.hand})
            if($matches.Count -ne 1 -or $matches[0].item -cne $old.item -or
                $matches[0].qty -cne $old.qty -or $matches[0].detail -cne $old.detail){
                throw 'pre-existing actor inventory item was lost or replaced'
            }
        }
        $new=@($newItems|Where-Object {$_.hand -cnotin @($oldItems.hand)})
        if($new.Count -ne $added){throw 'duplicate or replacement actor inventory item'}
        if($added -eq 1 -and ($new[0].hand -cne $OutputHand -or $new[0].item -cne $Target -or
            [uint64]$new[0].qty -ne $Qty)){throw 'public pickup output differs from exact new target unit'}
        if($added -eq 0 -and $new.Count){throw 'nonrecipient actor inventory changed'}
    }
}
function Assert-GroupPickupStream([string[]]$Lines,[string]$Role,[bool]$Native=$false,$Previous=$null) {
    $prefix=if($Native){'ENVGROUP_NATIVE_TRYADD'}else{'ENVGROUP_PICKUP'}
    foreach($line in $Lines){
        if($line -match 'SCENARIO ENVGROUP_PICKUP FAIL' -or $line -match 'SCENARIO RESULT FAIL'){
            throw "$Role native pickup scenario failure: $line"
        }
    }
    $schemas=@{
        BEGIN='role seq phase ms world load gen clock ground roots actors target hand item qty recipient complete paired live paused'
        GROUND='role seq idx hand source state item qty physical parent owner persistent'
        ROOT='role seq idx source present hand rootPose respawn recipe pose values parent owner persistent'
        ACTOR='role seq idx owner key hand targetUnits count'
        ITEM='role seq actor idx hand item qty detail'
        END='role seq ground roots actors items digest complete'
        PICKUP='role ms source hand actor before out ok'
        ATTEMPT='role ms source hand actor before qty called fault nativeReturn sourceReadable occupied respawn actorUnitsReadable actorUnits originalInActor originalHand oldChildResolves sourceReferenceReadable oldChildReferencesSource targetReadSafe targetMutationSafe'
        TERMINAL='role pass sdkOnly networkAcceptance samples'
    }
    $batch=$null;$baseline=$null;$pickup=$null;$lastMs=0L;$firstAfter=0L;$samples=0;$seq=0;$terminal=$false;$postRespawn=$null;$lastBatch=$null
    foreach($line in $Lines) {
        if($line -notmatch "SCENARIO $prefix"){continue}
        if($terminal){throw 'pickup evidence follows terminal'}
        if($line -cnotmatch "SCENARIO $prefix (?<kind>BEGIN|GROUND|ROOT|ACTOR|ITEM|END|$(if($Native){'ATTEMPT'}else{'PICKUP|TERMINAL'})) (?<payload>.+)`$"){
            throw 'malformed pickup evidence record'
        }
        $kind=$Matches.kind;$payload=$Matches.payload
        if([regex]::Replace($payload,'[A-Za-z][A-Za-z0-9]*=[^\s=]+','').Trim()){
            throw 'malformed pickup field syntax'
        }
        $f=ConvertFrom-EnvironmentFields $payload
        Assert-GroupPickupFields $f $schemas[$kind]
        if($f.role -cne $Role){throw 'wrong pickup side role'}
        foreach($key in 'seq','idx','ground','roots','actors','items','qty','targetUnits','count','before','samples','gen','load','actorUnits'){
            if($f.ContainsKey($key)){[void](Get-GroupPickupUInt $f[$key])}
        }
        if($kind -eq 'ACTOR'){[void](Get-GroupPickupUInt $f.owner)}
        if($kind -eq 'ITEM'){[void](Get-GroupPickupUInt $f.actor)}
        foreach($key in 'ms','world'){
            if($f.ContainsKey($key)){[void](Get-GroupPickupUInt $f[$key] ([uint64]::MaxValue))}
        }
        foreach($key in 'complete','paired','live','paused','present','physical','ok','pass','sdkOnly','networkAcceptance','called','fault','nativeReturn','sourceReadable','occupied','actorUnitsReadable','originalInActor','oldChildResolves','sourceReferenceReadable','oldChildReferencesSource','targetReadSafe','targetMutationSafe'){
            if($f.ContainsKey($key) -and $f[$key] -cnotmatch '^[01]$'){throw 'invalid pickup boolean'}
        }
        foreach($key in 'hand','parent','owner','persistent','key','recipient','actor','out','originalHand'){
            if($f.ContainsKey($key) -and $key -notin @('owner','actor')){Assert-GroupPickupHand $f[$key]}
        }
        foreach($key in 'target','item','state','rootPose','recipe','pose','values','detail'){
            if($f.ContainsKey($key)){Assert-GroupPickupHex $f[$key] ($key -in @('recipe','pose','values')) ($key -eq 'detail')}
        }
        $rowPayload=$null
        if($kind -in @('GROUND','ROOT','ACTOR','ITEM')){
            if($payload -cnotmatch '^role=(?:HOST|JOIN) seq=[0-9]+ (?<row>.+)$'){
                throw 'malformed pickup row prefix'
            }
            $rowPayload=$Matches.row
        }
        switch($kind) {
            BEGIN {
                if($null -ne $batch -or [long]$f.seq -ne $seq+1 -or $f.complete -cne '1' -or
                    $f.paired -cne '1' -or $f.live -cne '1' -or $f.paused -cne '0' -or
                    $f.world -ceq '0' -or $f.load -ceq '0' -or $f.gen -ceq '0' -or
                    $f.ground -ceq '0' -or $f.roots -ceq '0' -or $f.actors -ceq '0'){
                    throw 'incomplete or duplicate pickup census'
                }
                if(($null -eq $baseline -and $f.phase -cne 'baseline') -or
                    ($null -ne $baseline -and ($null -eq $pickup -or $f.phase -cne 'after'))){
                    throw 'pickup phase or order invalid'
                }
                if([long]$f.ms -le $lastMs -or ($samples -gt 0 -and [long]$f.ms-$lastMs -lt 1000)){
                    throw 'pickup readbacks must be at least one real second apart'
                }
                $lastMs=[long]$f.ms;[void](Get-GroupPickupFloat $f.clock)
                Assert-GroupPickupHand $f.hand $true;Assert-GroupPickupHand $f.recipient $true
                if($null -ne $baseline){
                    foreach($key in 'world','load','gen','target','hand','item','qty','recipient','roots','actors'){
                        if($f[$key] -cne $baseline.Begin[$key]){throw "pickup $key drift"}
                    }
                    if([long]$f.ms -le [long]$pickup.ms){throw 'pickup readback predates native invocation'}
                } elseif($Native) {
                    if($null -eq $Previous -or [long]$f.ms -le [long]$Previous.Begin.ms){throw 'second baseline predates first path'}
                    foreach($key in 'world','load','gen','recipient','roots','actors','ground'){
                        if($f[$key] -cne $Previous.Begin[$key]){throw "second baseline $key differs from settled first path"}
                    }
                    if($f.target -ceq $Previous.Begin.target){throw 'second path reused first source'}
                }
                $seq=[long]$f.seq
                $batch=@{Begin=$f;Ground=@();Roots=@();Actors=@();Items=@();Payloads=@()}
            }
            GROUND {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or
                    [long]$f.idx -ne $batch.Ground.Count+1 -or $batch.Roots.Count -gt 0){throw 'pickup ground census order invalid'}
                Assert-GroupPickupHand $f.hand $true;Assert-GroupPickupHand $f.parent
                Assert-GroupPickupHand $f.owner;Assert-GroupPickupHand $f.persistent
                if($f.source -cne '-'){Assert-GroupPickupHex $f.source}
                if($f.qty -ceq '0' -or $f.state -ceq '-') {throw 'incomplete physical item'}
                if(@($batch.Ground|Where-Object {$_.hand -ceq $f.hand}).Count){throw 'duplicate native ground physical hand'}
                $batch.Ground+=,$f;$batch.Payloads+=,$rowPayload
            }
            ROOT {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or
                    [long]$f.idx -ne $batch.Roots.Count+1 -or $batch.Ground.Count -ne [long]$batch.Begin.ground -or
                    $batch.Actors.Count -gt 0){throw 'pickup root census order invalid'}
                Assert-GroupPickupHand $f.hand;Assert-GroupPickupHand $f.parent
                Assert-GroupPickupHand $f.owner;Assert-GroupPickupHand $f.persistent
                Assert-GroupPickupHex $f.source
                if(@($batch.Roots|Where-Object {$_.source -ceq $f.source}).Count){throw 'duplicate native root source'}
                if($f.present -ceq '1'){
                    Assert-GroupPickupHand $f.hand $true
                    foreach($key in 'recipe','pose','values'){if($f[$key] -ceq '-'){throw 'incomplete native child'}}
                } elseif($f.hand -cne '0.0.0.0.0' -or $f.recipe -cne '-' -or $f.pose -cne '-' -or
                    $f.values -cne '-' -or $f.parent -cne '0.0.0.0.0' -or $f.owner -cne '0.0.0.0.0' -or
                    $f.persistent -cne '0.0.0.0.0'){throw 'native empty root contains child state'}
                [void](Get-GroupPickupFloat $f.respawn)
                $batch.Roots+=,$f;$batch.Payloads+=,$rowPayload
            }
            ACTOR {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or
                    [long]$f.idx -ne $batch.Actors.Count+1 -or $batch.Roots.Count -ne [long]$batch.Begin.roots){
                    throw 'pickup actor census order invalid'
                }
                Assert-GroupPickupHand $f.hand $true;Assert-GroupPickupHand $f.key $true
                $batch.Actors+=,$f;$batch.Payloads+=,$rowPayload
            }
            ITEM {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or $batch.Actors.Count -eq 0 -or
                    $f.actor -cne $batch.Actors[-1].idx -or
                    [long]$f.idx -ne @($batch.Items|Where-Object {$_.actor -ceq $f.actor}).Count+1 -or $f.qty -ceq '0'){
                    throw 'pickup inventory item order invalid'
                }
                Assert-GroupPickupHand $f.hand $true
                if(@($batch.Items|Where-Object {$_.hand -ceq $f.hand}).Count){throw 'duplicate actor inventory physical hand'}
                $batch.Items+=,$f;$batch.Payloads+=,$rowPayload
            }
            END {
                if($null -eq $batch -or [long]$f.seq -ne $seq -or $f.complete -cne '1' -or
                    [long]$f.ground -ne $batch.Ground.Count -or [long]$f.roots -ne $batch.Roots.Count -or
                    [long]$f.actors -ne $batch.Actors.Count -or [long]$f.items -ne $batch.Items.Count -or
                    $f.ground -cne $batch.Begin.ground -or $f.roots -cne $batch.Begin.roots -or
                    $f.actors -cne $batch.Begin.actors){throw 'incomplete pickup census closure'}
                if($f.digest -cne (Get-EnvironmentGroupDigest (($batch.Payloads -join '|')+'|'))){
                    throw 'pickup full census digest mismatch'
                }
                foreach($root in $batch.Roots){
                    $members=@($batch.Ground|Where-Object {$_.source -ceq $root.source})
                    if($members.Count -ne $(if($root.present -ceq '1'){1}else{0}) -or
                        ($root.present -ceq '1' -and $members[0].hand -cne $root.hand)){
                        throw 'native root and complete physical membership disagree'
                    }
                    if($root.present -ceq '1'){
                        $recipe=Get-GroupPickupRecipeParts $root.recipe
                        if($recipe.Key -cne $members[0].item -or $recipe.Qty -ne [uint64]$members[0].qty -or
                            $members[0].physical -cne '1'){throw 'native child recipe differs from physical member'}
                        foreach($key in 'parent','owner','persistent'){
                            if($root[$key] -cne $members[0][$key]){throw 'native child owner differs from physical member'}
                        }
                    }
                }
                foreach($row in $batch.Ground){
                    if($row.source -cne '-' -and @($batch.Roots|Where-Object {$_.source -ceq $row.source}).Count -ne 1){
                        throw 'physical group child lacks exact native root'
                    }
                }
                for($i=0;$i -lt $batch.Actors.Count;$i++){
                    $actor=$batch.Actors[$i]
                    if(@($batch.Items|Where-Object {$_.actor -ceq $actor.idx}).Count -ne [long]$actor.count){
                        throw 'incomplete actor inventory rows'
                    }
                    [uint64]$sum=0
                    foreach($item in $batch.Items){if($item.actor -ceq $actor.idx -and $item.item -ceq $batch.Begin.item){$sum+=[uint64]$item.qty}}
                    if($sum -ne [uint64]$actor.targetUnits){throw 'target inventory units disagree with full inventory rows'}
                }
                $targetGround=@($batch.Ground|Where-Object {$_.source -ceq $batch.Begin.target})
                $targetRoot=@($batch.Roots|Where-Object {$_.source -ceq $batch.Begin.target})
                if($targetRoot.Count -ne 1){throw 'selected native root missing or duplicated'}
                if($null -eq $baseline){
                    if($targetGround.Count -ne 1 -or $targetGround[0].hand -cne $batch.Begin.hand -or
                        $targetGround[0].item -cne $batch.Begin.item -or
                        $targetGround[0].qty -cne $batch.Begin.qty -or $targetGround[0].physical -cne '1' -or
                        $targetRoot[0].present -cne '1' -or $targetRoot[0].hand -cne $batch.Begin.hand){
                        throw 'baseline is not original physical group child'
                    }
                    $parts=Get-GroupPickupRecipeParts $targetRoot[0].recipe
                    if($parts.Key -cne $batch.Begin.item -or $parts.Qty -ne [uint64]$batch.Begin.qty){
                        throw 'native child recipe differs from selected physical item'
                    }
                    foreach($key in 'parent','owner','persistent'){
                        if($targetRoot[0][$key] -cne $targetGround[0][$key]){throw 'native child ownership differs from physical item'}
                    }
                    if(@($batch.Actors|Where-Object {$_.hand -ceq $batch.Begin.recipient}).Count -ne 1){
                        throw 'owned recipient absent from actor census'
                    }
                    if(@($batch.Ground|Where-Object {$_.source -ceq '-'}).Count -lt 1){
                        throw 'protected unmanaged original object missing'
                    }
                    if($Native){
                        foreach($key in 'Ground','Roots','Items'){
                            $a=@($Previous[$key]);$b=@($batch[$key])
                            if($a.Count -ne $b.Count){throw "second baseline $key changed from settled first path"}
                            for($i=0;$i -lt $a.Count;$i++){
                                foreach($field in $a[$i].Keys){
                                    if($field -notin @('seq','role') -and $a[$i][$field] -cne $b[$i][$field]){
                                        throw "second baseline $key changed from settled first path"
                                    }
                                }
                            }
                        }
                        for($i=0;$i -lt $batch.Actors.Count;$i++){
                            foreach($field in 'idx','owner','key','hand','count'){
                                if($Previous.Actors[$i][$field] -cne $batch.Actors[$i][$field]){
                                    throw 'second baseline actor changed from settled first path'
                                }
                            }
                        }
                    }
                    $baseline=$batch
                }else{
                    if($targetGround.Count -ne 0 -or $targetRoot[0].present -cne '0' -or
                        $targetRoot[0].rootPose -cne (@($baseline.Roots|Where-Object {$_.source -ceq $batch.Begin.target})[0].rootPose) -or
                        (Get-GroupPickupFloat $targetRoot[0].respawn) -le (Get-GroupPickupFloat $batch.Begin.clock)){
                        throw 'native source still occupied, changed pose, or lacks future respawn clock'
                    }
                    if($Native -and (Get-GroupPickupFloat $targetRoot[0].respawn) -ne (Get-GroupPickupFloat $pickup.respawn)){
                        throw 'native tryAdd respawn differs from complete source readback'
                    }
                    if($null -eq $postRespawn){$postRespawn=$targetRoot[0].respawn}
                    elseif($postRespawn -cne $targetRoot[0].respawn){throw 'native respawn clock changed during stability window'}
                    $oldGround=@($baseline.Ground|Where-Object {$_.source -cne $baseline.Begin.target}|ForEach-Object {"$($_.hand):$($_.source):$($_.state):$($_.item):$($_.qty):$($_.physical):$($_.parent):$($_.owner):$($_.persistent)"}|Sort-Object)
                    $newGround=@($batch.Ground|ForEach-Object {"$($_.hand):$($_.source):$($_.state):$($_.item):$($_.qty):$($_.physical):$($_.parent):$($_.owner):$($_.persistent)"}|Sort-Object)
                    if($oldGround.Count -ne $newGround.Count){throw 'full physical census count or replacement changed'}
                    for($i=0;$i -lt $oldGround.Count;$i++){if($oldGround[$i] -cne $newGround[$i]){throw 'protected physical object changed'}}
                    $oldRoots=@($baseline.Roots|Where-Object {$_.source -cne $baseline.Begin.target})
                    $newRoots=@($batch.Roots|Where-Object {$_.source -cne $batch.Begin.target})
                    if($oldRoots.Count -ne $newRoots.Count){throw 'other native root count changed'}
                    for($i=0;$i -lt $oldRoots.Count;$i++){
                        foreach($key in 'source','present','hand','rootPose','respawn','recipe','pose','values','parent','owner','persistent'){
                            if($oldRoots[$i][$key] -cne $newRoots[$i][$key]){throw "other native root $key changed"}
                        }
                    }
                    $output=if($Native){$pickup.originalHand}else{$pickup.out}
                    Compare-GroupPickupInventory $baseline $batch $batch.Begin.item ([uint64]$batch.Begin.qty) $batch.Begin.recipient $output
                    $recipientRow=@($batch.Actors|Where-Object {$_.hand -ceq $batch.Begin.recipient})[0]
                    if(@($batch.Items|Where-Object {
                        $_.actor -ceq $recipientRow.idx -and $_.hand -ceq $output -and
                        $_.item -ceq $batch.Begin.item
                    }).Count -lt 1){throw 'public pickup output missing from owned target inventory'}
                    if($samples -eq 0){$firstAfter=[long]$batch.Begin.ms}
                    ++$samples
                }
                $lastBatch=$batch;$batch=$null
            }
            PICKUP {
                if($null -ne $batch -or $null -eq $baseline -or $null -ne $pickup -or $samples -ne 0 -or
                    $f.source -cne $baseline.Begin.target -or $f.hand -cne $baseline.Begin.hand -or
                    $f.actor -cne $baseline.Begin.recipient -or $f.ok -cne '1' -or [long]$f.ms -lt $lastMs){
                    throw 'pickup invocation is missing, duplicated, or has wrong native source'
                }
                Assert-GroupPickupHand $f.out $true
                Assert-GroupPickupHand $f.actor $true
                $recipient=@($baseline.Actors|Where-Object {$_.hand -ceq $f.actor})[0]
                if($f.before -cne $recipient.targetUnits){throw 'pickup before quantity differs from full inventory'}
                $pickup=$f
            }
            ATTEMPT {
                if(-not $Native -or $null -ne $batch -or $null -eq $baseline -or $null -ne $pickup -or $samples -ne 0 -or
                    $f.source -cne $baseline.Begin.target -or $f.hand -cne $baseline.Begin.hand -or
                    $f.actor -cne $baseline.Begin.recipient -or $f.qty -cne $baseline.Begin.qty -or
                    [long]$f.ms -lt $lastMs){throw 'native tryAdd attempt missing, duplicated, or wrong source'}
                Assert-GroupPickupHex $f.source
                Assert-GroupPickupHand $f.actor $true
                Assert-GroupPickupHand $f.originalHand $true
                [void](Get-GroupPickupFloat $f.respawn)
                $recipient=@($baseline.Actors|Where-Object {$_.hand -ceq $f.actor})[0]
                if($f.before -cne $recipient.targetUnits -or $f.called -cne '1' -or $f.fault -cne '0' -or
                    $f.nativeReturn -cne '1' -or $f.sourceReadable -cne '1' -or $f.occupied -cne '0' -or
                    (Get-GroupPickupFloat $f.respawn) -le (Get-GroupPickupFloat $baseline.Begin.clock) -or
                    $f.actorUnitsReadable -cne '1' -or [uint64]$f.actorUnits -ne ([uint64]$f.before+[uint64]$f.qty) -or
                    $f.originalInActor -cne '1' -or $f.sourceReferenceReadable -cne '1' -or
                    $f.oldChildReferencesSource -cne '0' -or $f.targetReadSafe -cne '0' -or
                    $f.targetMutationSafe -cne '0'){
                    throw 'native tryAdd immediate transition lacks safe original item and empty source proof'
                }
                $pickup=$f
            }
            TERMINAL {
                if($null -ne $batch -or $null -eq $pickup -or $f.pass -cne '1' -or
                    $f.sdkOnly -cne '1' -or $f.networkAcceptance -cne '0' -or
                    [long]$f.samples -ne $samples -or $samples -lt 8 -or $lastMs-$firstAfter -lt 6000){
                    throw 'native pickup SDK result lacks eight complete readbacks over six seconds'
                }
                $terminal=$true
            }
        }
    }
    if($Native){
        if($null -ne $batch -or $null -eq $pickup -or $samples -lt 8 -or $lastMs-$firstAfter -lt 6000){
            throw 'native tryAdd lacks eight complete readbacks over six seconds'
        }
    } elseif(-not $terminal){throw 'missing native pickup SDK terminal'}
    return @{Samples=$samples;Ground=[long]$baseline.Begin.ground;Roots=[long]$baseline.Begin.roots;Last=$lastBatch}
}
function Assert-GroupPickupSide([string[]]$Lines,[string]$Role) {
    $stage=0;$terminal=$null
    foreach($line in $Lines){
        if($line -match 'SCENARIO ENVGROUP_PICKUP FAIL' -or $line -match 'SCENARIO RESULT FAIL'){
            throw "$Role native pickup scenario failure: $line"
        }
        if($line -cnotmatch 'SCENARIO (ENVGROUP_PICKUP|ENVGROUP_NATIVE_TRYADD)'){continue}
        $native=$Matches[1] -ceq 'ENVGROUP_NATIVE_TRYADD'
        if($stage -eq 2){throw 'pickup evidence follows terminal'}
        if($native){
            $stage=1
        } elseif($line -match 'SCENARIO ENVGROUP_PICKUP TERMINAL '){
            if($stage -ne 1 -or $null -ne $terminal){throw 'terminal precedes complete native tryAdd path'}
            $terminal=$line;$stage=2
        } elseif($stage -ne 0){throw 'first pickup evidence follows native tryAdd'}
    }
    if($stage -ne 2){throw 'missing native tryAdd path or final terminal'}
    $first=Assert-GroupPickupStream $Lines $Role
    $second=Assert-GroupPickupStream $Lines $Role $true $first.Last
    return @{Samples=$first.Samples;NativeSamples=$second.Samples;Ground=$first.Ground;Roots=$first.Roots}
}
function Test-EnvironmentGroupNativePickupPair {
    param([string[]]$HostLines,[string[]]$JoinLines)
    $errors=@();$sides=@{}
    foreach($role in 'HOST','JOIN'){
        try{
            $lines=if($role -eq 'HOST'){$HostLines}else{$JoinLines}
            $sides[$role]=Assert-GroupPickupSide $lines $role
        }
        catch{$errors+="$role`: $($_.Exception.Message)"}
    }
    return @{Passed=($errors.Count -eq 0);Errors=$errors;Sides=$sides;SdkOnly=$true;NetworkAcceptance=$false}
}
function Test-EnvironmentGroupNativePickup {
    param([string]$HostFile,[string]$JoinFile)
    if(-not (Test-Path -LiteralPath $HostFile) -or -not (Test-Path -LiteralPath $JoinFile)){
        return (Add-GateResult -Name 'environment_group_native_pickup' -Status FAIL -Detail 'Both native SDK logs are required; no network acceptance')
    }
    $result=Test-EnvironmentGroupNativePickupPair -HostLines @(Get-Content -LiteralPath $HostFile) -JoinLines @(Get-Content -LiteralPath $JoinFile)
    return (Add-GateResult -Name 'environment_group_native_pickup' -Status $(if($result.Passed){'PASS'}else{'FAIL'}) -Metrics @{
        sdkOnly=$true;networkAcceptance=$false;sides=$result.Sides
    } -Detail $(if($result.Passed){'Separate genuine native SDK pickup proof; network acceptance unproven'}else{$result.Errors -join '; '}))
}
