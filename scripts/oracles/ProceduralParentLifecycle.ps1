# Diagnostic identity evidence only. Native handles and factory observations are
# process-local bindings, never global lifetime IDs or permission to mutate.
function Test-ParentLifecycleHand([string]$Text) {
    if($Text -cnotmatch '^\d+\.\d+\.\d+\.\d+\.\d+$'){return $false}
    $nonzero=$false
    foreach($part in $Text.Split('.')){
        $v=[UInt32]0
        if(-not [UInt32]::TryParse($part,[ref]$v)){return $false}
        if($v -ne 0){$nonzero=$true}
    }
    return $nonzero
}
function Test-ParentLifecycleBytes($Fields,[string]$Stem,[int]$Bound,[bool]$Nonempty,[switch]$Source) {
    $suffixes=if($Source){@('Length','Flags','Copied','Hex')}else{@('Length','Truncated','Hex')}
    foreach($suffix in $suffixes){if(-not $Fields.ContainsKey($Stem+$suffix)){return $false}}
    $length=[UInt64]0
    if(-not [UInt64]::TryParse([string]$Fields[($Stem+'Length')],[ref]$length)){return $false}
    $hex=[string]$Fields[($Stem+'Hex')]
    if($hex -cnotmatch '^(?:[0-9a-f]{2})*$' -or $length -ne $hex.Length/2 -or ($Nonempty -and $length -eq 0)){return $false}
    if($Source){
        $copied=[UInt64]0
        return ($Fields[($Stem+'Flags')] -ceq '3' -and $length -le $Bound -and
            [UInt64]::TryParse([string]$Fields[($Stem+'Copied')],[ref]$copied) -and $copied -eq $length)
    }
    return ($Fields[($Stem+'Truncated')] -ceq '0' -and $length -lt $Bound)
}
function Get-ParentLifecycleRowKey($Fields) {
    return (@('world','load','census','region','epoch','hand')|ForEach-Object {[string]$Fields[$_]}) -join '/'
}
function Get-ParentLifecycleLiteralHex([string]$Text) {
    return [BitConverter]::ToString([Text.Encoding]::UTF8.GetBytes($Text)).Replace('-','').ToLowerInvariant()
}
function Test-ParentLifecyclePointer([string]$Text) {
    $value=[UInt64]0
    return ($Text -cmatch '^[0-9A-Fa-f]{1,16}$' -and
        [UInt64]::TryParse($Text,[Globalization.NumberStyles]::HexNumber,[Globalization.CultureInfo]::InvariantCulture,[ref]$value) -and $value -ne 0)
}
function Assert-ParentLifecycleBirth($Source,$Child,[string]$ExpectedId,[string]$Kind) {
    $flags=[UInt32]0
    if($Source.handRead -cne '1' -or $Source.sid -cne $Child.sid -or $Source.function -cne $Child.function -or
        $Source.sourceReadFlags -cne '15' -or -not [UInt32]::TryParse([string]$Source.saveFlags,[ref]$flags) -or
        ($flags -band 1) -ne 1 -or $Source.sourceState -cne '1' -or $Source.sourceInstance -cne '1' -or
        $Source.sourceContainer -cne '1' -or $Source.sourceBase -cne '1' -or
        -not (Test-ParentLifecycleBytes $Source sourceName 160 $true -Source) -or
        -not (Test-ParentLifecycleBytes $Source sourceBaseSid 48 $true -Source) -or
        -not (Test-ParentLifecycleBytes $Source sourceInstanceId 160 $true -Source) -or
        -not (Test-ParentLifecycleBytes $Source sourceRefId 48 $true -Source) -or
        $Source.sourceBaseSidHex -cne (Get-ParentLifecycleLiteralHex $Child.sid) -or
        $Source.sourceRefIdHex -cne (Get-ParentLifecycleLiteralHex $Child.sid) -or
        $Source.sourceInstanceIdHex -cne $ExpectedId){throw "$Kind incomplete or mismatched positive native source birth"}
    if($Kind -ceq 'initial' -and ($Source.origin -cne '1' -or ($flags -band 3) -ne 3 -or
        $Source.sourceBaseDatafile -cne '1' -or
        $Source.refmask -cne '4' -or $Source.scopeGenerated -cne '1' -or
        $Source.scopeBedsOnly -cne '1' -or $Source.scopeSource -cne '2' -or
        $Source.scopeGeneration -cne $Child.sourceGeneration)){throw 'initial source lacks positive generated origin'}
    if($Kind -ceq 'saved' -and $Source.origin -cne '0'){throw 'saved reload birth has wrong origin'}
}
function Get-ParentLifecycleBirthPrefix($Evidence,$Child,$Census) {
    $generation=[UInt32]0;$samples=[UInt32]0
    if(-not $Child.ContainsKey('sourceGeneration') -or -not $Child.ContainsKey('sourceBirthSamples') -or
        -not [UInt32]::TryParse([string]$Child.sourceGeneration,[ref]$generation) -or $generation -eq 0 -or
        -not [UInt32]::TryParse([string]$Child.sourceBirthSamples,[ref]$samples) -or $samples -ge 128){
        throw 'missing/invalid native generation anchor or saturated source birth counter'
    }
    if($Evidence.SourceGeneration -eq 0){$Evidence.SourceGeneration=$generation}
    elseif($Evidence.SourceGeneration -ne $generation){throw 'native source generation changed within role lifecycle'}
    $prefix=@($Evidence.Births|Where-Object {$_.Line -lt $Census.Start -and $_.Fields.generation -ceq [string]$generation})
    if($prefix.Count -ne $samples){throw 'incomplete current-generation source birth prefix'}
    foreach($row in $prefix){
        $f=$row.Fields
        if($f.handRead -cne '1' -or -not (Test-ParentLifecycleHand $f.hand)){throw 'ambiguous unreadable hand in current-generation source history'}
    }
    return ,$prefix
}
function Get-ParentLifecycleOrigin($Evidence,$Phase,$Child) {
    $key=Get-ParentLifecycleRowKey $Child
    $rows=@($Evidence.Origins|Where-Object {$_.Line -gt $Phase.Census.End -and $_.Line -lt $Phase.Line -and
        (Get-ParentLifecycleRowKey $_.Fields) -ceq $key})
    if($rows.Count -ne 1){throw "$($Child.hand) missing/ambiguous current scenario origin"}
    $o=$rows[0].Fields
    foreach($name in @('role','world','load','census','region','epoch','hand','sid','function')){
        if($o[$name] -cne $Child[$name]){throw "$($Child.hand) scenario origin scope mismatch $name"}
    }
    if($o.source -cne 'native_member_alias' -or $o.ownership -cne 'UNPROVEN' -or $o.mutationPermission -cne '0'){
        throw "$($Child.hand) invalid scenario origin provenance"
    }
    return $o
}
function Assert-ParentLifecycleSaveIdentity($Fields,$Initial,[string]$Uid,[string]$Phase) {
    foreach($name in @('read','current','parentRead','parentCurrent','insideMatches')){
        if($Fields[$name] -cne '1'){throw "saved alias $Phase unreadable $name"}
    }
    foreach($stem in @('sid','uid','layout','parentSid','parentUid','parentLayout')){
        $bound=if($stem -in @('uid','parentUid')){80}else{48}
        $nonempty=$stem -in @('sid','parentSid','parentUid','layout')
        if(-not (Test-ParentLifecycleBytes $Fields $stem $bound $nonempty -Source)){throw "saved alias $Phase partial $stem"}
    }
    if($Fields.hand -cne $Initial.Hand -or $Fields.function -cne $Initial.Descriptor.function -or
        $Fields.sidHex -cne (Get-ParentLifecycleLiteralHex $Initial.Descriptor.sid) -or
        $Fields.uidHex -cne $Uid -or $Fields.layoutHex -cne $Initial.Identity.layoutHex -or
        $Fields.parentHand -cne $Initial.ParentHand -or
        $Fields.parentSidHex -cne $Initial.Parent.parentSidHex -or
        $Fields.parentUidHex -cne $Initial.Parent.parentUidHex -or
        $Fields.parentLayoutHex -cne $Initial.Parent.parentLayoutHex){throw "saved alias $Phase differs from original member/parent"}
    foreach($name in @('base','mod','modified','parentBase','parentMod','parentModified')){
        $value=[Int32]0
        if($Fields[$name] -cnotmatch '^-?\d+$' -or -not [Int32]::TryParse([string]$Fields[$name],[ref]$value)){
            throw "saved alias $Phase invalid signed $name"
        }
    }
}
function Assert-ParentLifecycleSavedAlias($Evidence,$FirstPhase,$Initial,$Census,$Receipt,$Child,$Parent,$Birth) {
    $generation=$Initial.Identity.sourceGeneration;$hand=$Initial.Hand;$saved=$Child.uidHex
    if($Child.sourceGeneration -cne $generation -or $Birth.Fields.generation -cne $generation -or
        $Child.sid -cne $Initial.Descriptor.sid -or $Child.function -cne $Initial.Descriptor.function -or
        $Parent.parentHand -cne $Initial.ParentHand -or $Parent.parentInsideHand -cne $Initial.ParentHand -or
        $Parent.parentSidHex -cne $Initial.Parent.parentSidHex -or
        $Parent.parentUidHex -cne $Initial.Parent.parentUidHex -or
        $Parent.parentLayoutHex -cne $Initial.Parent.parentLayoutHex -or
        $Parent.parentOwnerPlayer -cne $Initial.Parent.parentOwnerPlayer){throw "$hand saved alias changed source or parent"}
    $initialOrigin=Get-ParentLifecycleOrigin $Evidence $FirstPhase $Initial.Identity
    $currentPhase=$Evidence.Phases.reentered
    $origin=Get-ParentLifecycleOrigin $Evidence $currentPhase $Child
    foreach($o in @($initialOrigin,$origin)){
        if($o.generation -cne $generation -or $o.canonical -cne '1' -or
            $o.sourceNameHex -cne $Initial.Birth.Fields.sourceNameHex -or
            $o.originLayoutHex -cne $Initial.Identity.layoutHex -or
            $o.originParentSidHex -cne $Initial.Parent.parentSidHex -or
            $o.originParentUidHex -cne $Initial.Parent.parentUidHex){throw "$hand conflicting scenario source origin"}
    }
    if($initialOrigin.savedAlias -cne '0' -or $initialOrigin.savedReload -cne '0' -or
        $initialOrigin.savedUidHex -cne '' -or $origin.savedAlias -cne '1' -or
        $origin.savedReload -cne '1' -or $origin.savedUidHex -cne $saved){throw "$hand missing literal scenario saved alias"}
    $entries=@($Evidence.Saves|Where-Object {$_.Line -gt $FirstPhase.Census.End -and $_.Line -lt $Census.Start -and
        $_.Fields.phase -ceq 'entry' -and $_.Fields.generation -ceq $generation -and $_.Fields.hand -ceq $hand})
    if($entries.Count -ne 1){throw "$hand missing/ambiguous exact member save entry"}
    $entry=$entries[0];$sample=[UInt32]0;$thread=[UInt32]0
    if(-not [UInt32]::TryParse([string]$entry.Fields.sample,[ref]$sample) -or $sample -eq 0 -or
        -not [UInt32]::TryParse([string]$entry.Fields.thread,[ref]$thread) -or $thread -eq 0){throw "$hand invalid save sample/thread"}
    Assert-ParentLifecycleSaveIdentity $entry.Fields $Initial '' 'entry'
    if($entry.Fields.base -cne $Initial.Identity.baseIndex -or $entry.Fields.mod -cne $Initial.Identity.modIndex -or
        $entry.Fields.modified -cne $Initial.Identity.modified){throw "$hand save entry changed original instance encoding"}
    $returns=@($Evidence.Saves|Where-Object {$_.Line -gt $entry.Line -and $_.Line -lt $Census.Start -and
        $_.Fields.phase -ceq 'return' -and $_.Fields.generation -ceq $generation -and
        $_.Fields.sample -ceq $entry.Fields.sample -and $_.Fields.thread -ceq $entry.Fields.thread -and $_.Fields.hand -ceq $hand})
    if($returns.Count -ne 1){throw "$hand missing/ambiguous exact member save return"}
    $returned=$returns[0];Assert-ParentLifecycleSaveIdentity $returned.Fields $Initial $saved 'return'
    foreach($name in @('parentHand','parentSidHex','parentUidHex','parentLayoutHex','parentBase','parentMod','parentModified')){
        if($returned.Fields[$name] -cne $entry.Fields[$name]){throw "$hand save parent changed during member call"}
    }
    $edges=@($Evidence.SaveEdges|Where-Object {$_.Line -gt $returned.Line -and $_.Line -lt $Census.Start -and
        $_.Fields.generation -ceq $generation -and $_.Fields.sample -ceq $entry.Fields.sample -and
        $_.Fields.thread -ceq $entry.Fields.thread})
    if($edges.Count -ne 1){throw "$hand missing/ambiguous member save edge"}
    $edge=$edges[0];$ef=$edge.Fields
    $member=$Initial.Identity.identityAddress
    if(-not (Test-ParentLifecyclePointer $member)){throw "$hand missing original instanceID member address"}
    $ctors=@($Evidence.Constructors|Where-Object {$_.Line -gt $entry.Line -and $_.Line -lt $returned.Line -and
        $_.Fields.generation -ceq $generation -and $_.Fields.thread -ceq $entry.Fields.thread -and $_.Fields.idArg -ceq $member})
    if($ctors.Count -ne 1){throw "$hand missing/ambiguous exact owning member constructor"}
    $ctor=$ctors[0].Fields;$ctorSample=[UInt32]0
    if(-not [UInt32]::TryParse([string]$ctor.sample,[ref]$ctorSample) -or $ctorSample -eq 0 -or
        -not (Test-ParentLifecyclePointer $ctor.caller) -or -not (Test-ParentLifecyclePointer $ctor.imageBase) -or
        [Convert]::ToUInt64($ctor.caller,16)-[Convert]::ToUInt64($ctor.imageBase,16) -ne 0x551A5F -or
        -not (Test-ParentLifecyclePointer $ctor.receiver) -or $ctor.receiver -cne $ctor.result -or
        $ctor.resultMatches -cne '1' -or -not (Test-ParentLifecyclePointer $ctor.sourceArg) -or
        -not (Test-ParentLifecyclePointer $ctor.baseArg) -or -not (Test-ParentLifecyclePointer $ctor.collectionArg) -or
        -not (Test-ParentLifecyclePointer $ctor.stateInstancePtr) -or $ctor.entryFlags -cne '15' -or
        $ctor.returnFlags -cne '31' -or $ctor.stateSourceMatchesArg -cne '1' -or
        $ctor.suppliedCollectionReadFlags -cne '3' -or $ctor.suppliedCollectionType -cne '30' -or
        $ctor.suppliedCollectionSourceRelationFlags -cne '1' -or $ctor.suppliedCollectionSourceMatchesArg -cne '1' -or
        -not (Test-ParentLifecycleBytes $ctor suppliedCollectionSid 160 $true -Source) -or
        $ctor.suppliedCollectionSidHex -cne '302d6275696c64696e676c697374'){
        throw "$hand constructor is not the exact positive native member call"
    }
    foreach($stem in @('sourceName','baseSid','entryUid','returnUid','stateUid')){
        $nonempty=$stem -cne 'entryUid'
        if(-not (Test-ParentLifecycleBytes $ctor $stem 160 $nonempty -Source)){throw "$hand incomplete constructor $stem"}
    }
    if($ctor.baseSidHex -cne (Get-ParentLifecycleLiteralHex $Child.sid) -or $ctor.entryUidHex -cne '' -or
        $ctor.returnUidHex -cne $saved -or $ctor.stateUidHex -cne $saved){throw "$hand constructor saved UID/SID mismatch"}
    foreach($name in @('normalReturn','outputMatches','sourceMatches','collectionPresent','state','instance','container','saveContainerMatchesState')){
        if($ef[$name] -cne '1'){throw "$hand incomplete member save edge $name"}
    }
    if($ef.generationAfter -cne $generation -or $ef.readFlags -cne '3' -or
        -not (Test-ParentLifecycleBytes $ef sourceName 160 $true -Source) -or
        -not (Test-ParentLifecycleBytes $ef savedUid 160 $true -Source) -or
        $ef.savedUidHex -cne $saved -or $ef.sourceNameHex -cne $ctor.sourceNameHex -or
        $ef.sourceStatePtr -cne $ctor.receiver -or $ef.sourceInstancePtr -cne $ctor.stateInstancePtr -or
        $ef.suppliedCollectionPtr -cne $ctor.collectionArg -or
        $ef.suppliedCollectionReadFlags -cne $ctor.suppliedCollectionReadFlags -or
        $ef.suppliedCollectionType -cne $ctor.suppliedCollectionType -or
        $ef.suppliedCollectionSourceRelationFlags -cne $ctor.suppliedCollectionSourceRelationFlags -or
        $ef.suppliedCollectionSourceMatchesArg -cne '1' -or
        -not (Test-ParentLifecycleBytes $ef suppliedCollectionSid 160 $true -Source) -or
        $ef.suppliedCollectionSidHex -cne $ctor.suppliedCollectionSidHex){throw "$hand saved UID/source/constructor edge mismatch"}
    $loads=@($Evidence.Loads|Where-Object {$_.Line -gt $edge.Line -and $_.Line -lt $Census.Start -and
        $_.Fields.generation -ceq $generation -and $_.Fields.stateUidHex -ceq $saved -and
        $_.Fields.baseSidHex -ceq (Get-ParentLifecycleLiteralHex $Child.sid) -and $_.Fields.zoneRegion -ceq '25,34'})
    if($loads.Count -ne 1){throw "$hand missing/ambiguous saved UID native reload"}
    $load=$loads[0].Fields;$readFlags=[UInt32]0;$zoneFlags=[UInt32]0;$loadSample=[UInt32]0
    if(-not [UInt32]::TryParse([string]$load.readFlags,[ref]$readFlags) -or ($readFlags -band 31) -ne 31 -or
        -not [UInt32]::TryParse([string]$load.zoneRegionFlags,[ref]$zoneFlags) -or ($zoneFlags -band 15) -ne 15 -or
        -not [UInt32]::TryParse([string]$load.sample,[ref]$loadSample) -or $loadSample -eq 0 -or
        $load.groupType -cne '4' -or $load.objectDatasMatchesSource -cne '1' -or
        -not (Test-ParentLifecyclePointer $load.receiver) -or -not (Test-ParentLifecyclePointer $load.state) -or
        -not (Test-ParentLifecyclePointer $load.source) -or -not (Test-ParentLifecyclePointer $load.instance) -or
        $load.objectDatas -cne $load.source){throw "$hand incomplete native loaded state"}
    foreach($stem in @('dataFile','sourceName','stateUid','baseSid','refId')){
        if(-not (Test-ParentLifecycleBytes $load $stem 160 $true -Source)){throw "$hand incomplete loaded source $stem"}
    }
    if($load.stateUidHex -cne $saved -or $load.baseSidHex -cne (Get-ParentLifecycleLiteralHex $Child.sid) -or
        $load.refIdHex -cne $load.baseSidHex -or $load.dataFileHex -cne $load.sourceNameHex -or
        $Birth.Line -lt $loads[0].Line-3 -or $Birth.Line -gt $loads[0].Line -or
        $Birth.Fields.sourceNameHex -cne $load.sourceNameHex){throw "$hand saved factory birth does not match loaded state"}
}
function Get-ParentLifecycleCandidates($Evidence,$Census,$Receipt,[int]$AfterAbsence=0,$FirstPhase=$null) {
    $region=$Census.Regions['25,34'];$map=New-Object 'System.Collections.Generic.Dictionary[string,object]' -ArgumentList ([StringComparer]::Ordinal)
    foreach($hand in $region.Preserved.Keys){
        $child=$region.Preserved[$hand]
        if(-not (($child.sid -ceq '3460-otto.mod' -and $child.function -ceq '6') -or
            ($child.sid -ceq '64614-rebirth.mod' -and $child.function -ceq '25'))){continue}
        $key=Get-ParentLifecycleRowKey $child
        $bindings=@($Evidence.Metadata|Where-Object {$_.Line -gt $Census.Start -and $_.Line -lt $Census.End -and (Get-ParentLifecycleRowKey $_.Fields) -ceq $key})
        $parents=@($bindings|Where-Object {$_.Kind -ceq 'PARENT_ID'})
        $children=@($bindings|Where-Object {$_.Kind -ceq 'PERSISTENT_ID'})
        if($children.Count -ne 1){throw "$($Receipt.role) $($Receipt.phase) $hand missing/duplicate exact current child binding"}
        $physical=@($Evidence.Physical|Where-Object {(Get-ParentLifecycleRowKey $_.Fields) -ceq $key})
        $ends=@($Evidence.RegionEnds|Where-Object {$_.Line -gt $Census.Start -and $_.Line -lt $Census.End -and
            $_.Fields.world -ceq $child.world -and $_.Fields.load -ceq $child.load -and $_.Fields.census -ceq $child.census -and
            $_.Fields.region -ceq $child.region -and $_.Fields.epoch -ceq $child.epoch})
        if($physical.Count -ne 1 -or $ends.Count -ne 1 -or $children[0].Line -le $physical[0].Line -or
            $children[0].Line -ge $ends[0].Line){throw "reordered/out-of-region current child metadata $hand"}
        $ch=$children[0].Fields
        foreach($name in @('role','world','load','census','region','epoch','hand','sid','function','source')){
            $want=if($name -ceq 'source'){'native'}else{$child[$name]}
            if(-not $ch.ContainsKey($name) -or $ch[$name] -cne $want){throw "inconsistent current child $name binding for $hand"}
        }
        if($ch.identityRead -cne '1' -or -not (Test-ParentLifecycleBytes $ch uid 80 $false) -or
            -not (Test-ParentLifecycleHand $hand)){throw "unreadable/partial child identity $hand"}
        $saved=[UInt64]$ch.uidLength -gt 0;$prior=$null;$priorKey=$null
        if($FirstPhase){
            foreach($item in $FirstPhase.Candidates.GetEnumerator()){
                if($item.Value.Hand -ceq $hand){if($prior){throw "ambiguous original cohort hand $hand"};$prior=$item.Value;$priorKey=$item.Key}
            }
        }
        if($saved -and !$prior){
            # A noncohort saved row needs no parent read. A current origin claim
            # matching an original key cannot be silently excluded after hand reuse.
            if($FirstPhase){
                $claims=@($Evidence.Origins|Where-Object {$_.Line -gt $Census.End -and $_.Line -lt $Evidence.Phases.reentered.Line -and
                    $_.Fields.role -ceq $Receipt.role -and (Get-ParentLifecycleRowKey $_.Fields) -ceq $key})
                foreach($claim in $claims){foreach($item in $FirstPhase.Candidates.Values){
                    if($claim.Fields.sourceNameHex -ceq $item.Birth.Fields.sourceNameHex -and
                        $claim.Fields.originLayoutHex -ceq $item.Identity.layoutHex -and
                        $claim.Fields.originParentSidHex -ceq $item.Parent.parentSidHex -and
                        $claim.Fields.originParentUidHex -ceq $item.Parent.parentUidHex -and
                        $claim.Fields.sid -ceq $item.Descriptor.sid -and $claim.Fields.function -ceq $item.Descriptor.function){
                        throw "current original cohort $hand changed local full hand without supported binding"
                    }
                }}
            }
            continue
        }
        if($parents.Count -ne 1){throw "$($Receipt.role) $($Receipt.phase) $hand missing/duplicate exact current parent binding"}
        $p=$parents[0].Fields
        if($parents[0].Line -le $children[0].Line -or $parents[0].Line -ge $ends[0].Line -or
            -not (Test-ParentLifecycleBytes $ch layout 48 (-not $saved))){throw "partial/reordered current candidate metadata $hand"}
        foreach($name in @('role','world','load','census','region','epoch','hand','sid','function','source')){
            $want=if($name -ceq 'source'){'native'}else{$child[$name]}
            if(-not $p.ContainsKey($name) -or $p[$name] -cne $want){throw "inconsistent current parent $name binding for $hand"}
        }
        foreach($flag in @('parentTrace','parentExists','parentRead','parentHandRead','parentCurrent','parentInsideRead','parentInsideMatches','parentPositionFinite')){
            if(-not $p.ContainsKey($flag) -or $p[$flag] -cne '1'){throw "unreadable/null parent $flag for $hand"}
        }
        if(-not (Test-ParentLifecycleHand $p.parentHand) -or -not (Test-ParentLifecycleHand $p.parentInsideHand) -or
            $p.parentHand -cne $p.parentInsideHand -or -not (Test-ParentLifecycleBytes $p parentSid 48 $true) -or
            -not (Test-ParentLifecycleBytes $p parentUid 80 $true) -or -not (Test-ParentLifecycleBytes $p parentLayout 48 $false) -or
            $p.parentOwnerPlayer -cnotmatch '^[01]$'){throw "invalid parent instance metadata $hand"}
        foreach($f in @($ch,$p)){
            $numbers=if($f -eq $ch){@('baseIndex','modIndex','modified')}else{@('parentBase','parentMod','parentModified')}
            foreach($name in $numbers){
                $v=[Int32]0
                if(-not $f.ContainsKey($name) -or $f[$name] -cnotmatch '^-?\d+$' -or -not [Int32]::TryParse([string]$f[$name],[ref]$v)){throw "invalid signed namespace $name"}
            }
        }
        $position=ConvertTo-ProceduralPosition $p.parentPos
        $prefix=Get-ParentLifecycleBirthPrefix $Evidence $ch $Census
        # Match all five local hand fields before validating SID/function so a
        # competing same-hand birth cannot be hidden by its different template.
        $births=@($prefix|Where-Object {$_.Fields.hand -ceq $hand})
        # An exact hand can be reused only with an unambiguous new factory birth
        # AFTER certified absence. Old births remain available for retained paths.
        $newBirths=@($births|Where-Object {$_.Line -gt $AfterAbsence})
        if($AfterAbsence -gt 0 -and $newBirths.Count -gt 0){$births=$newBirths}
        if($births.Count -ne 1){throw "$hand missing/ambiguous exact-hand factory source observation"}
        $src=$births[0].Fields
        if($src.sid -cne $child.sid -or $src.function -cne $child.function){throw "$hand mismatched exact-hand factory SID/function"}
        Assert-ParentLifecycleBirth $src $ch $(if($saved){$ch.uidHex}else{$ch.layoutHex}) $(if($saved){'saved'}else{'initial'})
        if($saved){
            if($births[0].Line -le $AfterAbsence){throw "saved cohort $hand lacks post-absence native birth"}
            Assert-ParentLifecycleSavedAlias $Evidence $FirstPhase $prior $Census $Receipt $ch $p $births[0]
            $candidate=$priorKey
        }else{
            $values=@('25,34',$p.parentSidHex,$p.parentUidHex,$src.sourceNameHex,$src.sourceInstanceIdHex,$child.sid,$child.function)
            $candidate=ConvertTo-Json -InputObject $values -Compress
        }
        if($map.ContainsKey($candidate)){throw "ambiguous duplicate candidate multiplicity $candidate"}
        $map.Add($candidate,@{Hand=$hand;ParentHand=$p.parentHand;Descriptor=$child;Parent=$p;Position=$position;Birth=$births[0];Identity=$ch})
    }
    if($map.Count -eq 0 -or $map.Count -ne [UInt32]$Receipt.subset){throw "$($Receipt.role) $($Receipt.phase) lacks positive exact dynamic candidate population"}
    return ,$map
}
function Get-ParentLifecycleEvidence([string[]]$Lines,[string]$Role) {
    $native=Get-ProceduralNativeEvidence $Lines $Role
    $phases=@{};$metadata=@();$births=@();$physical=@();$regionEnds=@();$origins=@();$saves=@();$ctors=@();$edges=@();$loads=@();$lastPhaseLine=0;$lastTime=[UInt64]0;$world='';$load=''
    $order=@('first_entry','absent','reentered');$limits=@(100000,220000,330000);$ordinal=0
    for($i=0;$i -lt $Lines.Count;$i++){
        $line=$Lines[$i];$lineNumber=$i+1
        if($line -match '\[procworld\] (PARENT_ID_ERROR|SUBSET_BIRTH_FORMAT_ERROR|SAVE_ID_FORMAT_ERROR|SAVE_SOURCE_CTOR_FORMAT_ERROR|SAVE_EDGE_FORMAT_ERROR|LOAD_INSTANCE_SOURCE_FORMAT_ERROR)\b'){throw "$Role native metadata formatter failure"}
        if($line -match '\[procworld\] (PRESERVED|REGIONEND) '){
            $kind=$Matches[1];$row=@{Fields=(ConvertFrom-ProceduralEvidenceFields $line);Line=$lineNumber}
            if($kind -ceq 'PRESERVED'){$physical+=$row}else{$regionEnds+=$row}
        }
        if($line -match '\[procworld\] (PARENT_ID|PERSISTENT_ID|SUBSET_BIRTH) '){
            $kind=$Matches[1];$f=ConvertFrom-ProceduralEvidenceFields $line
            $row=@{Kind=$kind;Fields=$f;Line=$lineNumber}
            if($kind -ceq 'SUBSET_BIRTH'){$births+=$row}else{$metadata+=$row}
        }
        if($line -match '\[procworld\] (SAVE_ID|SAVE_SOURCE_CTOR|SAVE_EDGE|LOAD_INSTANCE_SOURCE) '){
            $kind=$Matches[1];$row=@{Kind=$kind;Fields=(ConvertFrom-ProceduralEvidenceFields $line);Line=$lineNumber}
            switch($kind){'SAVE_ID'{$saves+=$row};'SAVE_SOURCE_CTOR'{$ctors+=$row};'SAVE_EDGE'{$edges+=$row};'LOAD_INSTANCE_SOURCE'{$loads+=$row}}
        }
        if($line -match 'SCENARIO PARENTORIGIN '){$origins+=@{Fields=(ConvertFrom-ProceduralEvidenceFields $line);Line=$lineNumber}}
        if($line -notmatch 'SCENARIO PARENTLIFE '){continue}
        $f=ConvertFrom-ProceduralEvidenceFields $line
        foreach($key in @('role','phase','ok','world','load','census','region','epoch','subset','t','source')){
            if(-not $f.ContainsKey($key)){throw "$Role missing phase $key"}
        }
        if($ordinal -ge 3 -or $f.phase -cne $order[$ordinal] -or $f.role -cne $Role -or $f.ok -cne '1' -or
            $f.source -cne 'native' -or $f.region -cne '25,34'){throw "$Role duplicate/reordered/failed phase receipt"}
        foreach($key in @('world','load','census','epoch','subset','t')){if($f[$key] -cnotmatch '^\d+$'){throw "$Role invalid phase $key"}}
        $w=[UInt64]::Parse($f.world);$l=[UInt32]::Parse($f.load);$id=[UInt64]::Parse($f.census)
        $epoch=[UInt32]::Parse($f.epoch);[void][UInt32]::Parse($f.subset);$clock=[UInt64]::Parse($f.t)
        $minimum=@(10000,100000,220000)
        if($w -eq 0 -or $l -eq 0 -or $id -eq 0 -or $clock -lt $minimum[$ordinal] -or $clock -gt $limits[$ordinal] -or
            ($ordinal -gt 0 -and ($clock -le $lastTime -or $f.world -cne $world -or $f.load -cne $load))){throw "$Role phase deadline/order/world/load mismatch"}
        # History is appended in native line order; sorting hashtable rows by a
        # named property can reorder numeric starts (3 after15) under PS5.1.
        $current=@($native.History|Where-Object {$_.Start -lt $lineNumber})
        if($current.Count -eq 0){throw "$Role receipt without native census"}
        $c=$current[-1]
        if(-not $c.Ended -or -not $c.Valid -or $c.End -ge $lineNumber -or $c.Start -le $lastPhaseLine -or
            $c.Fields.world -cne $f.world -or $c.Fields.load -cne $f.load -or $c.Fields.census -cne $f.census -or
            $c.Regions.Count -eq 0){
            $nativeErrors=@($native.Errors)
            foreach($r in $c.Regions.Values){$nativeErrors+=@($r.Errors)}
            throw "$Role $($f.phase) phase does not bind exact current complete nonempty registry (receipt=$($f.census), current=$($c.Fields.census), start=$($c.Start), end=$($c.End), ended=$($c.Ended), valid=$($c.Valid), regions=$($c.Regions.Count)); native: $($nativeErrors -join '; ')"
        }
        if($f.phase -ceq 'absent'){
            if($c.Regions.ContainsKey('25,34') -or $epoch -ne 0 -or $f.subset -cne '0'){throw "$Role target not truly absent from active registry"}
        }else{
            if(-not $c.Regions.ContainsKey('25,34') -or $epoch -eq 0 -or $c.Regions['25,34'].Fields.epoch -cne $f.epoch){throw "$Role present phase wrong current epoch"}
            if($ordinal -eq 2 -and $epoch -le [UInt32]$phases.first_entry.Receipt.epoch){throw "$Role reentry epoch did not progress"}
        }
        $phases[$f.phase]=@{Receipt=$f;Census=$c;Line=$lineNumber}
        $lastPhaseLine=$lineNumber;$lastTime=$clock;$world=$f.world;$load=$f.load;++$ordinal
    }
    if($ordinal -ne 3){throw "$Role missing ordered first_entry/absent/reentered receipts"}
    $e=@{Native=$native;Phases=$phases;Metadata=$metadata;Births=$births;Physical=$physical;RegionEnds=$regionEnds;Origins=$origins;Saves=$saves;Constructors=$ctors;SaveEdges=$edges;Loads=$loads;SourceGeneration=[UInt32]0}
    foreach($name in @('first_entry','reentered')){
        $after=if($name -ceq 'reentered'){$phases.absent.Line}else{0}
        $initial=if($name -ceq 'reentered'){$phases.first_entry}else{$null}
        $phases[$name].Candidates=Get-ParentLifecycleCandidates $e $phases[$name].Census $phases[$name].Receipt $after $initial
    }
    return $e
}
function Get-ParentLifecycleCandidateDifferences($Left,$Right,[string]$Label) {
    foreach($key in $Left.Keys){
        if(-not $Right.ContainsKey($key)){"$Label missing candidate $key";continue}
        $a=$Left[$key];$b=$Right[$key]
        foreach($field in @(Get-ProceduralDescriptorDifferences $a.Descriptor $b.Descriptor)){"$Label child descriptor differs in $field"}
        if($a.Parent.parentOwnerPlayer -cne $b.Parent.parentOwnerPlayer -or -not (Test-ProceduralPositionParity $a.Position $b.Position)){"$Label parent physical descriptor differs"}
    }
    foreach($key in $Right.Keys){if(-not $Left.ContainsKey($key)){"$Label extra candidate $key"}}
}
function Test-ProceduralParentLifecycle {
    param([string[]]$HostLines,[string[]]$JoinLines,[string]$HostFile,[string]$JoinFile)
    if($HostFile){$HostLines=@(Get-Content -LiteralPath $HostFile -Encoding UTF8)}
    if($JoinFile){$JoinLines=@(Get-Content -LiteralPath $JoinFile -Encoding UTF8)}
    $why=@();$roles=@{};$retained=0;$recreated=0;$comparisons=@();$proved=$false
    try{
        $roles.HOST=Get-ParentLifecycleEvidence $HostLines HOST
        $roles.JOIN=Get-ParentLifecycleEvidence $JoinLines JOIN
        foreach($name in @('first_entry','reentered')){
            $h=$roles.HOST.Phases[$name];$j=$roles.JOIN.Phases[$name]
            $diff=@(Get-ProceduralCrossProcessSetDifferences $h.Census.Regions['25,34'] $j.Census.Regions['25,34'] "$name cross-peer")
            $diff+=@(Get-ParentLifecycleCandidateDifferences $h.Candidates $j.Candidates "$name cross-peer")
            if($diff.Count){throw ($diff -join '; ')}
            $comparisons+=@{phase=$name;hostCensus=$h.Receipt.census;joinCensus=$j.Receipt.census;count=$h.Candidates.Count}
        }
        foreach($role in @('HOST','JOIN')){
            $e=$roles[$role];$first=$e.Phases.first_entry;$again=$e.Phases.reentered
            $diff=@(Get-ParentLifecycleCandidateDifferences $first.Candidates $again.Candidates "$role lifecycle")
            $diff+=@(Get-ProceduralCrossProcessSetDifferences $first.Census.Regions['25,34'] $again.Census.Regions['25,34'] "$role lifecycle")
            if($diff.Count){throw ($diff -join '; ')}
            foreach($key in $first.Candidates.Keys){
                $a=$first.Candidates[$key];$b=$again.Candidates[$key]
                if($b.Birth.Line -gt $e.Phases.absent.Line -and $b.Birth.Line -lt $again.Census.Start){++$recreated}
                elseif($a.Hand -ceq $b.Hand -and $a.ParentHand -ceq $b.ParentHand -and $a.Birth.Line -eq $b.Birth.Line){++$retained}
                else{throw "$role candidate changed local binding without certified new exact-hand birth"}
            }
        }
        $proved=$true
    }catch{$why+=$_.Exception.Message}
    return (Add-GateResult -Name procedural_parent_identity_lifecycle -Status $(if($proved){'PASS'}else{'FAIL'}) -Metrics @{
        target='25,34';observedCurrentCandidateParity=$proved;certifiedRegistryAbsence=$proved;retained=$retained;recreated=$recreated;
        comparisons=$comparisons;globalLifetimeCertified=$false;safeMutationCertified=$false
    } -Detail $(if($proved){'Positive dynamic parent/source candidates and full native descriptors match through certified absence/reentry; retained and new-birth paths are local observations only.'}else{$why -join '; '}))
}
