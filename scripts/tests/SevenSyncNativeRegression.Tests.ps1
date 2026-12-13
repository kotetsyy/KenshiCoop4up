$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../oracles/EnvironmentItems.ps1')
# Synthetic consumer regressions prove oracle discrimination, never native gameplay.
function New-EnvironmentEvidence([string]$Side,[string]$PickupSide='HOST',[switch]$Lifecycle,[switch]$NoOp,[switch]$HomeAnchor,[uint32]$HostOwner=0,[uint32]$JoinOwner=1,[switch]$Standalone,[uint32]$VisitMs=0,[switch]$ZeroRecipient,[switch]$Repack,[uint32]$StartTick=100,[int]$LocalOffset=0,[string]$GroupPlacement=('00'*32)){
    $load=if($Side -eq 'HOST'){3}else{7}
    $scope=if($Side -eq 'HOST'){2}else{4}
    $hand=if($Side -eq 'HOST'){'4,2,3,4,5'}else{'4,20,30,40,50'}
    $localId=if($Side -eq 'HOST'){$HostOwner}else{$JoinOwner}
    $recipient=if($PickupSide -eq 'HOST'){$HostOwner}else{$JoinOwner}
    $recipientKey=if($PickupSide -eq 'HOST'){'1,1,11,1,101'}else{'1,2,22,2,202'}
    if($PickupSide -ceq 'JOIN' -and -not $Lifecycle){
        $VisitMs=[Math]::Max(200,$VisitMs)
        $localActor=if($Side -ceq 'HOST'){'1,1,11,1,101'}else{'1,2,22,2,202'}
        $tick=([uint64]$StartTick+$VisitMs+$LocalOffset)%4294967296;$entryMs=[uint32](($VisitMs+$LocalOffset)/2);$entryTick=([uint64]$StartTick+$entryMs)%4294967296
        $visitScope="startTick=$StartTick world=99 load=$load gen=1"
        $door='0,2069,11111,96,2594726657'
        "SCENARIO ENVVISIT ORDER side=$Side stage=ENTRY t=0 tick=$StartTick $visitScope owner=$localId actor=$localActor table=0,2069,11111,502,3265991168 room=0,2069,11111,95,2594726656 door=$door waypoint=-51180,1581,2620 nativeDoorOutside=1 nativePlayerOrder=1 exactQueuedOrder=1 shift=0 attempts=1 submitted=1 arrivalAcceptance=0 pickupAcceptance=0"
        "SCENARIO ENVVISIT ENTRY side=$Side t=$entryMs tick=$entryTick $visitScope owner=$localId actor=$localActor room=0,2069,11111,95,2594726656 door=$door waypoint=-51180,1581,2620 pos=-51185,1573,2627 nativeDoorOutside=1 nativeLocationReached=1 nativeControllerReached=0 reached=1"
        "SCENARIO ENVVISIT ORDER side=$Side stage=ROOM t=$entryMs tick=$entryTick $visitScope owner=$localId actor=$localActor table=0,2069,11111,502,3265991168 room=0,2069,11111,95,2594726656 door=$door waypoint=-51177,1581,2625 nativePlayerOrder=1 exactQueuedOrder=1 shift=0 attempts=2 submitted=1 arrivalAcceptance=0 pickupAcceptance=0"
        "SCENARIO ENVVISIT READY side=$Side t=$($VisitMs+$LocalOffset) tick=$tick $visitScope count=3 inside=3 participants=2 room=0,2069,11111,95,2594726656 rosterComplete=1 localNativeRoom=1 runtimePeerRoomAck=0 pairedWorld=1 attempts=2 submitted=1 pickupAcceptance=0 acceptance=pending"
        "SCENARIO ENVVISIT ROSTER side=$Side phase=OBSERVER-START t=$($VisitMs+$LocalOffset) tick=$tick startTick=$StartTick world=99 load=$load gen=1 count=3 inside=3 participants=2 complete=1 room=0,2069,11111,95,2594726656 pairedWorld=1 pickupAcceptance=0"
        $ordinal=0
        foreach($actor in @(@($HostOwner,'1,1,11,1,101'),@($JoinOwner,'1,2,22,2,202'),@($JoinOwner,'1,3,33,3,303'))){
            $ordinal++
            "SCENARIO ENVVISIT ACTOR side=$Side phase=OBSERVER-START t=$($VisitMs+$LocalOffset) ordinal=$ordinal owner=$($actor[0]) local=$($actor[1]) canonical=$($actor[1]) inside=0,2069,11111,95,2594726656 pos=-51177,1581,2625 exactRoom=1 live=1 claimed=1"
        }
        "SCENARIO ENVIRONMENT RAW-BEGIN side=$Side world=99 load=$load identityGeneration=1"
    }
    $baseMetadata="bound=1 sid='food' type=4 condition=1 charges=0/0 manufacturer='' material='' grade=255 level=255 quality=1 locked=0 pos=1,2,3 rot=1,0,0,0 floor=0 flags=1 parent='' parentSID='' parentPresent=0 parentType=0 parentOwner=0 parentKey=0,0,0,0,0 parentPos=0,0,0 owner='' persistent='' ownerSID='' ownerStream=0 ownerKey=0,0,0,0,0 persistentSID='' persistentStream=0 persistentKey=0,0,0,0,0"
    $metadata="$baseMetadata groupPresent=0 groupOccupied=0 groupSID='' groupSource='' groupInstance='' groupPlacement='$('00'*32)' groupPos=0,0,0 groupRot=0,0,0,0 groupRespawn=0"
    $occupied="$baseMetadata groupPresent=1 groupOccupied=1 groupSID='group_a' groupSource='source_a' groupInstance='instance_a' groupPlacement='$GroupPlacement' groupPos=1,2,3 groupRot=1,0,0,0 groupRespawn=0".Replace("parent='' parentSID='' parentPresent=0","parent='reported-bar' parentSID='bar-building' parentPresent=1")
    $emptyParent=if($HomeAnchor){"parent='home-instance' parentSID='home-building' parentPresent=1 parentType=0 parentOwner=0 parentKey=0,0,0,0,0 parentPos=4,5,6"}else{"parent='' parentSID='' parentPresent=0 parentType=0 parentOwner=0 parentKey=0,0,0,0,0 parentPos=0,0,0"}
    $empty="bound=1 sid='' type=0 condition=0 charges=0/0 manufacturer='' material='' grade=0 level=0 quality=0 locked=0 pos=1,2,3 rot=1,0,0,0 floor=0 flags=0 $emptyParent owner='' persistent='' ownerSID='' ownerStream=0 ownerKey=0,0,0,0,0 persistentSID='' persistentStream=0 persistentKey=0,0,0,0,0 groupPresent=1 groupOccupied=0 groupSID='group_a' groupSource='source_a' groupInstance='instance_a' groupPlacement='$GroupPlacement' groupPos=1,2,3 groupRot=1,0,0,0 groupRespawn=100"
    $empty+=" loadedPresent=0 loadedSource='' loadedInstance='' loadedZone=0,0 loadedKnown=0"
    if($Standalone){
        $occupied=$metadata.Replace("parent='' parentSID='' parentPresent=0","parent='reported-bar' parentSID='bar-building' parentPresent=1")
        $occupied+=" loadedPresent=1 loadedSource='zone.22.32.zone' loadedInstance='saved-prop' loadedZone=22,32 loadedKnown=1 loadedLocalSource='zone.22.32.zone' loadedLocalInstance='$Side-saved-uid' loadedToken=55 loadedGeneration=1 loadedRevision=7"
    }
    $stages=@(0,1);if($Lifecycle){$stages+=3,4}
    foreach($stage in $stages){
        if($stage -eq 1 -and $Side -eq $PickupSide){
            $beforeUnits=if($ZeroRecipient){0}else{3}
            $pickupTime=10000+$VisitMs+$LocalOffset;$pickupTick=([uint64]$StartTick+$pickupTime)%4294967296
            "SCENARIO ENVIRONMENT PICKUP side=$Side t=$pickupTime tick=$pickupTick startTick=$StartTick world=99 load=$load scope=$scope region=22,32 epoch=5 id=42 sourceHand=$hand actorOwner=$recipient actorKey=$recipientKey qty=2 beforeUnits=$beforeUnits nativeSubmitted=1 localId=$localId"
        }
        if($stage -eq 3){$scope+=1}
        if($stage -eq 4 -and $Side -eq 'JOIN'){$load+=1}
        $count=if($stage -eq 0){1}else{8}
        for($i=0;$i -lt $count;$i++){
            $t=$VisitMs+$LocalOffset+$(if($stage -eq 0){5000}elseif($stage -eq 3){82000+$i*1000}elseif($stage -eq 4){150000+$i*1000}else{12000+$i*1000})
            $epoch=if($stage -eq 0 -or $NoOp){5}else{6}
            $key="side=$Side stage=$stage t=$t world=99 load=$load scope=$scope region=22,32 epoch=$epoch"
            if($stage -eq 0 -or $NoOp){"SCENARIO ENVIRONMENT ITEM $key id=42 native=1234abcd hand=$hand qty=2 $occupied"}
            elseif(-not $Standalone){"SCENARIO ENVIRONMENT ITEM $key id=42 native=9abcdef0 hand=0,0,0,0,0 qty=0 $empty"}
            "SCENARIO ENVIRONMENT ITEM $key id=43 native=5678abcd hand=4,3,4,5,6 qty=3 $metadata"
            foreach($actor in @(@($HostOwner,'1,1,11,1,101'),@($JoinOwner,'1,2,22,2,202'),@($JoinOwner,'1,3,33,3,303'))){
                $units=if($actor[1] -eq $recipientKey){if($ZeroRecipient){0}else{3}}elseif($actor[0] -eq $HostOwner){7}else{11}
                if($stage -gt 0 -and -not $NoOp -and $actor[1] -eq $recipientKey){$units+=2}
                $actorScope="$key id=42 actorOwner=$($actor[0]) actorKey=$($actor[1])"
                $entries=@()
                if($units -gt 0){$entries+=,@('food',$units,0,0,255)}
                if(-not $ZeroRecipient -or $actor[1] -ne $recipientKey){
                    $entries+=,@('kit',1,0,1,95)
                    $bagA=$entries.Count+1;$entries+=,@('bag',1,0,0,255)
                    $entries+=,@('copper',2,$bagA,0,255)
                    $bagB=$entries.Count+1;$entries+=,@('bag',1,0,0,255)
                    $entries+=,@('iron',3,$bagB,0,255)
                }
                if($Repack -and $stage -gt 0){
                    $entries[0][1]=[int]$entries[0][1]-1
                    $entries+=,@('food',1,0,0,255)
                    [array]::Reverse($entries)
                    foreach($entry in $entries){
                        if([int]$entry[2] -gt 0){$entry[2]=$entries.Count-[int]$entry[2]+1}
                    }
                }
                $ordinal=0
                foreach($entry in $entries){
                    $ordinal++
                    $nativeId=1000+[int]$actor[1].Split(',')[1]*100+$ordinal
                    $nativeWorld=if($Side -ceq 'HOST'){10}else{20}
                    "SCENARIO ENVIRONMENT INVROW $actorScope ordinal=$ordinal parentIdx=$($entry[2]) hand=4,0,0,$nativeWorld,$nativeId sid='$($entry[0])' type=4 qty=$($entry[1]) quality=1 level=$($entry[4]) equipped=$($entry[3]) slot=0 locked=0 section=0 manufacturer='' material=''"
                }
                "SCENARIO ENVIRONMENT INVENTORY $actorScope qty=$units complete=1 inventoryCount=$($entries.Count) inventoryComplete=1 inventoryConserved=1"
            }
            $n=if($Standalone -and $stage -gt 0 -and -not $NoOp){1}else{2}
            $instances=if($stage -eq 0 -or $NoOp){1}else{0}
            $sourceProof=if($Standalone){" selectedId=42 sourceKind=standalone sourceInstances=$instances sourceCensus=1"}else{''}
            $sampleTick=([uint64]$StartTick+$t)%4294967296
            "SCENARIO ENVIRONMENT SAMPLE $key tick=$sampleTick startTick=$StartTick room='reported-bar' roomSID='bar-building' count=$n nativeCount=$n digest=1234abcd nativeDigest=1234abcd ready=1 protected=1 preserved=1 localId=$localId actorCount=3 rosterComplete=1 clock=10$sourceProof"
        }
    }
    if($PickupSide -ceq 'JOIN' -and -not $Lifecycle){
        $terminalTime=if($Side -ceq 'HOST'){70000}else{60000}
        "SCENARIO ENVIRONMENT TERMINAL side=$Side t=$terminalTime pass=1 failed=0"
        "SCENARIO ENVVISIT TERMINAL side=$Side pass=1 t=$terminalTime attempts=2 submitted=1 observerStarted=1 observerPass=1 pickupAcceptance=1"
    }
    if($Lifecycle){
        foreach($name in @('travel_away','native_region_unloaded','travel_return')){"SCENARIO ENVIRONMENT PHASE side=$Side name=$name ok=1"}
        if($Side -eq 'JOIN'){'SCENARIO ENVIRONMENT PHASE side=JOIN name=native_reconnect_requested ok=1'}
    }
}
function Assert-EnvironmentGate($H,$J,[bool]$Expected,[string]$Case,[switch]$JoinPickup,[switch]$Lifecycle){
    $r=Test-EnvironmentItemsNativePair -HostLines $H -JoinLines $J -JoinPickup:$JoinPickup -Lifecycle:$Lifecycle
    if($r.Passed -ne $Expected){throw "$Case expected $Expected; errors: $($r.Errors -join '; ')"}
}
# Pending checkpoints deliberately keep the last applied epoch/digest; only the
# selected native slot and recipient may independently have reached AFTER.
function New-EnvironmentHandoffCheckpoint([string[]]$Lines,[int]$Time=11000,[switch]$WorldBefore,[switch]$InventoryBefore){
    $checkpoint=@()
    $first=@($Lines|Where-Object {$_ -match ' ENVIRONMENT SAMPLE .*stage=1 '}|Select-Object -First 1)
    $firstFields=ConvertFrom-EnvironmentFields $first[0]
    $firstTime=$firstFields.t
    foreach($line in $Lines){
        if($line -notmatch " ENVIRONMENT (ITEM|INVROW|INVENTORY|SAMPLE) .*stage=1 t=$firstTime "){continue}
        $kind=$Matches[1]
        $row=$line
        if(($WorldBefore -and $kind -ceq 'ITEM') -or ($InventoryBefore -and $kind -in @('INVROW','INVENTORY'))){
            $identity=if($kind -ceq 'ITEM'){($line -split ' id=',2)[1].Split(' ')[0]}else{($line -split ' actorKey=',2)[1].Split(' ')[0]}
            $row=@($Lines|Where-Object {
                $_ -match " ENVIRONMENT $kind .*stage=0 " -and
                $(if($kind -ceq 'ITEM'){$_ -match " id=$identity "}else{$_ -match " actorKey=$identity "}) -and
                $(if($kind -ceq 'INVROW'){$ordinal=($line -split ' ordinal=',2)[1].Split(' ')[0];$_ -match " ordinal=$ordinal "}else{$true})
            })[0]
        }
        $row=[regex]::Replace($row,'stage=[01] t=[0-9]+',"stage=1 t=$Time")
        $row=$row.Replace('epoch=6','epoch=5').Replace('bound=1','bound=0')
        if($kind -ceq 'ITEM'){
            $native=ConvertFrom-EnvironmentFields $row
            $interaction=if($native.groupPresent -ceq '1' -and $native.groupOccupied -ceq '0'){0}else{-1}
            $row+=" interaction=$interaction"
            if($native.groupPresent -ceq '1' -and $native.groupOccupied -ceq '0'){
                $row+=" emptyTransition=1 emptyExpectedNative=$($native.native) targetNative=$($native.native) targetRespawn=$($native.groupRespawn) nativeOperationPending=1"
            }
        }
        if($kind -ceq 'SAMPLE'){
            $tick=([uint64][uint32]$firstFields.startTick+$Time)%4294967296
            $row=[regex]::Replace($row,'tick=[0-9]+',"tick=$tick")
            $row=$row.Replace('ready=1','ready=0')+' pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=6 targetDigest=1234abcd'
        }
        $checkpoint+=,$row
    }
    return $checkpoint
}
function Add-EnvironmentHandoffCheckpoint([string[]]$Lines,[string[]]$Checkpoint){
    $inserted=$false
    foreach($line in $Lines){
        if(-not $inserted -and $line -match ' ENVIRONMENT ITEM .*stage=1 .*id=42 '){$Checkpoint;$inserted=$true}
        $line
    }
}
$h=@(New-EnvironmentEvidence HOST);$j=@(New-EnvironmentEvidence JOIN)
Assert-EnvironmentGate $h $j $true 'complete paired actual HOST pickup and conservation'
# Saved sources carry all 32 zero bytes even on non-group ITEM rows. Factory
# identity is mode=1, position=(1,2,3), quaternion=(1,0,0,0), all little endian.
# The second valid key changes only the lowest raw bit of x, below pose rounding.
$savedPlacement='00'*32
$factoryPlacement='010000000000803f00000040000040400000803f000000000000000000000000'
$factoryPlacementNext='010000000100803f00000040000040400000803f000000000000000000000000'
foreach($selector in @(' ITEM .*stage=0 .*id=42 ',' ITEM .*stage=1 .*id=42 ',' ITEM .*id=43 ')){
    $badH=@($h|ForEach-Object {if($_ -match $selector){[regex]::Replace($_," groupPlacement='[^']*'",'')}else{$_}})
    $badJ=@($j|ForEach-Object {if($_ -match $selector){[regex]::Replace($_," groupPlacement='[^']*'",'')}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "every occupied, empty and standalone ITEM requires placement: $selector"
}
foreach($placement in @(
    '',('00'*31),('00'*33),('0g'*32),$factoryPlacement.ToUpperInvariant(),
    ('02000000'+'00'*28),('00000000'+'0000803f'+'00'*24),
    '010000000000c07f00000040000040400000803f000000000000000000000000',
    ('01000000'+'00'*28)
)){
    $badH=@($h|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace("groupPlacement='$savedPlacement'","groupPlacement='$placement'")}else{$_}})
    $badJ=@($j|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace("groupPlacement='$savedPlacement'","groupPlacement='$placement'")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false 'paired placement rejects absent bytes, wrong width, nonhex, noncanonical case, unknown mode, dirty saved payload, nonfinite position and invalid quaternion'
}
$factoryH=@(New-EnvironmentEvidence HOST -GroupPlacement $factoryPlacement)
$factoryJ=@(New-EnvironmentEvidence JOIN -GroupPlacement $factoryPlacement)
Assert-EnvironmentGate $factoryH $factoryJ $true 'present factory source retains its exact placement through native empty target'
foreach($selector in @(' ITEM .*stage=0 .*id=42 ',' ITEM .*stage=1 .*id=42 ')){
    $badH=@($factoryH|ForEach-Object {if($_ -match $selector){$_.Replace($factoryPlacement,$factoryPlacementNext)}else{$_}})
    $badJ=@($factoryJ|ForEach-Object {if($_ -match $selector){$_.Replace($factoryPlacement,$factoryPlacementNext)}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false 'even paired source or empty target cannot change one immutable placement bit'
}
Assert-EnvironmentGate $factoryH @($factoryJ|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace($factoryPlacement,$factoryPlacementNext)}else{$_}}) $false 'factory placement is exact peer identity, not rounded physical pose'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace("groupPlacement='$savedPlacement'","groupPlacement='$factoryPlacement'")}else{$_}}) $false 'a standalone saved item cannot claim present-mode group placement'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST -StartTick 71502640 -LocalOffset 15297) @(New-EnvironmentEvidence JOIN -StartTick 71508515 -LocalOffset 9406) $true 'actual HOST 71522937 and JOIN 71522921 ticks pair despite local BEFORE times 20297 and 14406'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST -StartTick 4294960000) @(New-EnvironmentEvidence JOIN -StartTick 4294954109 -LocalOffset 5891) $true 'absolute pairing and pickup order survive uint32 rollover with different process origins'
Assert-EnvironmentGate $h @(New-EnvironmentEvidence JOIN -StartTick 1600) $true 'absolute observation skew accepts exactly fifteen hundred milliseconds'
Assert-EnvironmentGate $h @(New-EnvironmentEvidence JOIN -StartTick 1601) $false 'absolute observation skew never widens beyond fifteen hundred milliseconds'
Assert-EnvironmentGate $h @(New-EnvironmentEvidence JOIN -StartTick 2147483748) $false 'half-cycle ambiguous absolute ticks cannot pair'
foreach($kind in @('SAMPLE','PICKUP')){
    foreach($field in @('tick','startTick')){
        Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match " ENVIRONMENT $kind "){[regex]::Replace($_," $field=[0-9]+",'')}else{$_}}) $j $false "$kind requires $field with no legacy elapsed fallback"
        foreach($value in @('-1','4294967296','not-a-tick')){
            Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match " ENVIRONMENT $kind "){[regex]::Replace($_," $field=[0-9]+"," $field=$value")}else{$_}}) $j $false "$kind rejects invalid $field $value"
        }
    }
}
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE '){[regex]::Replace($_,' tick=([0-9]+)',{param($m) " tick=$([long]$m.Groups[1].Value+1000)"})}else{$_}}) $true 'native frame evidence may arrive exactly one second after its local elapsed frame'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE '){[regex]::Replace($_,' tick=([0-9]+)',{param($m) " tick=$([long]$m.Groups[1].Value+1001)"})}else{$_}}) $false 'native frame evidence delay cannot exceed one second'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE '){[regex]::Replace($_,' tick=([0-9]+)',{param($m) " tick=$([long]$m.Groups[1].Value-1)"})}else{$_}}) $false 'absolute native time cannot precede its local frame elapsed time'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE .*stage=1 '){[regex]::Replace($_.Replace('startTick=100','startTick=200'),' tick=([0-9]+)',{param($m) " tick=$([long]$m.Groups[1].Value+100)"})}else{$_}}) $false 'observation origin cannot be rebased after the admitted BEFORE'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST -HomeAnchor) @(New-EnvironmentEvidence JOIN -HomeAnchor) $true 'empty native group retains nonzero home-building parent independently of occupied child parent'
$homeH=@(New-EnvironmentEvidence HOST -HomeAnchor);$homeJ=@(New-EnvironmentEvidence JOIN -HomeAnchor)
Assert-EnvironmentGate $homeH @($homeJ|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('parentPos=4,5,6','parentPos=4,5,7')}else{$_}}) $false 'empty home parent coordinates must agree across peers'
Assert-EnvironmentGate @($homeH|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*t=19000 .*id=42 '){$_.Replace("parentSID='home-building'","parentSID='other-building'")}else{$_}}) @($homeJ|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*t=19000 .*id=42 '){$_.Replace("parentSID='home-building'","parentSID='other-building'")}else{$_}}) $false 'paired empty home parent identity must remain stable across observations'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST -HostOwner 7 -JoinOwner 13) @(New-EnvironmentEvidence JOIN -HostOwner 7 -JoinOwner 13) $true 'side ownership is witnessed, never assumed to be zero and one'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST JOIN -JoinOwner 3) @(New-EnvironmentEvidence JOIN JOIN -JoinOwner 3) $true 'JOIN recipient uses its actual current runtime slot rather than assuming slot one' -JoinPickup
Assert-EnvironmentGate @($h|ForEach-Object {$_.Replace('id=42 ','id=4294967296 ').Replace('id=43 ','id=4294967297 ')}) @($j|ForEach-Object {$_.Replace('id=42 ','id=4294967296 ').Replace('id=43 ','id=4294967297 ')}) $true 'environment network IDs retain all 64 bits'
$zeroH=@(New-EnvironmentEvidence HOST -ZeroRecipient)
$zeroJ=@(New-EnvironmentEvidence JOIN -ZeroRecipient)
Assert-EnvironmentGate $zeroH $zeroJ $true 'zero initial recipient inventory is a real complete count'
$hj=@(New-EnvironmentEvidence HOST JOIN);$jj=@(New-EnvironmentEvidence JOIN JOIN)
Assert-EnvironmentGate $hj $jj $true 'complete paired actual JOIN pickup and conservation' -JoinPickup
function New-EnvironmentHandoffEvidence([string]$Side,[string]$PickupSide='JOIN',[uint32]$StartTick=100){
    New-EnvironmentEvidence $Side $PickupSide -HomeAnchor -StartTick $StartTick|ForEach-Object {
        if($_ -match ' ENVIRONMENT SAMPLE '){$_+' identityGeneration=1'}else{$_}
    }
}
$handoffHost=@(New-EnvironmentHandoffEvidence HOST)
$handoffCurrent=@(New-EnvironmentHandoffEvidence JOIN)
# HOST pre-publication is full native AFTER with no catalogue target. Native256
# HOST row3997 supplied this root/parent/deadline and old packed hash fc872d35.
# Inserting the saved placement's 32 zero bytes before the zero loaded suffix
# multiplies that hash by 16777619^32 modulo 2^32: c951ebb5. This is a new-layout
# golden, not a claim that the failed historical run passed or an oracle result.
function New-EnvironmentHostNativeEvidence([string]$Side){
    New-EnvironmentHandoffEvidence $Side|ForEach-Object {
        $row=$_.Replace('region=22,32','region=20,32')
        if($row -match ' ENVIRONMENT ITEM .*id=42 '){
            $row=$row.Replace("groupSID='group_a'","groupSID='12608-nodes_otto.mod'").
                Replace("groupSource='source_a'","groupSource='zone.20.32.zone'").
                Replace("groupInstance='instance_a'","groupInstance='111594-zone20.32-INGAME'").
                Replace('groupPos=1,2,3','groupPos=-51176.6719,47.9729004,2719.91797').
                Replace('groupRot=1,0,0,0','groupRot=0.999657094,-0.00353095168,-0.0087910844,-0.0244173594').
                Replace("parent='reported-bar'","parent='4933-Newwworld-INGAME'").
                Replace("parent='home-instance'","parent='4933-Newwworld-INGAME'").
                Replace("parentSID='bar-building'","parentSID='3384-TwoStorey.mod'").
                Replace("parentSID='home-building'","parentSID='3384-TwoStorey.mod'").
                Replace('parentPos=0,0,0','parentPos=-51181.1328,1576.15125,2638.97046').
                Replace('parentPos=4,5,6','parentPos=-51181.1328,1576.15125,2638.97046')
            if($row -match 'groupOccupied=0 '){
                $row=$row.Replace('native=9abcdef0','native=c951ebb5').
                    Replace(' pos=1,2,3 ',' pos=-51176.6719,47.9729004,2719.91797 ').
                    Replace(' rot=1,0,0,0 ',' rot=0.999657094,-0.00353095168,-0.0087910844,-0.0244173594 ').
                    Replace('groupRespawn=100','groupRespawn=71.4671631')
            }
        }
        if($row -match ' ENVIRONMENT SAMPLE '){
            $row=$row.Replace("room='reported-bar'","room='4933-Newwworld-INGAME'").
                Replace("roomSID='bar-building'","roomSID='3384-TwoStorey.mod'")
        }
        $row
    }
}
function New-EnvironmentHostNativeCheckpoint([string[]]$Lines,[int]$Time=11000,[switch]$WorldBefore,[switch]$InventoryBefore){
    New-EnvironmentHandoffCheckpoint $Lines -Time $Time -WorldBefore:$WorldBefore -InventoryBefore:$InventoryBefore|ForEach-Object {
        $row=$_
        if($row -match ' ENVIRONMENT ITEM '){
            $row=[regex]::Replace($row,' (emptyTransition|emptyExpectedNative|targetNative|targetRespawn|nativeOperationPending)=[^ ]+','')
            $row=$row.Replace('interaction=-1','interaction=1')
            if($row -match ' id=42 .*groupOccupied=0 '){
                $row+=' hostNativeEmpty=1 hostEmptyExpectedNative=c951ebb5 hostObservedNative=c951ebb5 hostObservedRespawn=71.4671631 nativeOperationPending=1'
            }
        }
        if($row -match ' ENVIRONMENT SAMPLE '){
            $row=$row.Replace('handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=6 targetDigest=1234abcd',
                'handoffBasis=host_native_before_publish interactionPolicy=host_authority hostNativePending=1 nativeOperationPending=1 nativeRequestOwner=1 nativeRequestId=27')
        }
        $row
    }
}
$nativePendingHost=@(New-EnvironmentHostNativeEvidence HOST)
$nativePendingJoin=@(New-EnvironmentHostNativeEvidence JOIN)
$hostNativePending=@(New-EnvironmentHostNativeCheckpoint $nativePendingHost)
$hostNativeLines=@(Add-EnvironmentHandoffCheckpoint $nativePendingHost $hostNativePending)
Assert-EnvironmentGate $hostNativeLines $nativePendingJoin $true 'lone unpaired HOST native AFTER closes only at the actual newer HOST publication and ordinary final paired conservation' -JoinPickup
$hostNativeEvidence=Get-EnvironmentNativeEvidence $hostNativeLines HOST
if($hostNativeEvidence.PendingSamples.Count -ne 1 -or $hostNativeEvidence.Samples.Count -ne 9 -or
    $hostNativeEvidence.PendingSamples[0].Rows['42'].native -cne 'c951ebb5'){
    throw 'HOST native pending rows must retain their literal raw hash separately, never add a READY/post sample'
}
# Independently insert the nonzero factory bytes into the old native256 hash:
# undo 268 zero bytes with FNV inverse 899433627, append placement32, then
# append loaded268. This yields f1c151d4, distinct from saved c951ebb5.
$factoryNativeHost=@($nativePendingHost|ForEach-Object {
    if($_ -match ' ITEM .*id=42 '){$_.Replace($savedPlacement,$factoryPlacement).Replace('c951ebb5','f1c151d4')}else{$_}
})
$factoryNativeJoin=@($nativePendingJoin|ForEach-Object {
    if($_ -match ' ITEM .*id=42 '){$_.Replace($savedPlacement,$factoryPlacement).Replace('c951ebb5','f1c151d4')}else{$_}
})
$factoryNativePending=@(New-EnvironmentHostNativeCheckpoint $factoryNativeHost|ForEach-Object {$_.Replace('c951ebb5','f1c151d4')})
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $factoryNativeHost $factoryNativePending) $factoryNativeJoin $true 'HOST independent EMPTY reconstruction preserves nonzero immutable factory placement bytes' -JoinPickup
$factoryNativeForgedH=@($factoryNativeHost|ForEach-Object {$_.Replace('f1c151d4','c951ebb5')})
$factoryNativeForgedJ=@($factoryNativeJoin|ForEach-Object {$_.Replace('f1c151d4','c951ebb5')})
$factoryNativeForgedPending=@($factoryNativePending|ForEach-Object {$_.Replace('f1c151d4','c951ebb5')})
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $factoryNativeForgedH $factoryNativeForgedPending) $factoryNativeForgedJ $false 'agreement on a saved-layout hash cannot erase nonzero placement from native reconstruction' -JoinPickup
foreach($placement in @($factoryPlacementNext,'00','')){
    $bad=@($factoryNativePending|ForEach-Object {
        if($_ -match ' ITEM .*id=42 '){
            if($placement -ceq ''){[regex]::Replace($_," groupPlacement='[^']*'",'')}else{$_.Replace($factoryPlacement,$placement)}
        }else{$_}
    })
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $factoryNativeHost $bad) $factoryNativeJoin $false 'unpaired HOST pending cannot change, corrupt or omit factory placement' -JoinPickup
}
$hostNativeSecond=@(New-EnvironmentHostNativeCheckpoint $nativePendingHost -Time 11500)
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost ($hostNativePending+$hostNativeSecond)) $nativePendingJoin $true 'multiple HOST pending observations retain one native operation and physical AFTER without a target forecast' -JoinPickup
foreach($field in @('pending','authority','handoffBasis','interactionPolicy','hostNativePending','nativeOperationPending','nativeRequestOwner','nativeRequestId','identityGeneration')){
    $bad=@($hostNativePending|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false "HOST pending requires its exact SAMPLE $field" -JoinPickup
}
foreach($field in @('hostNativeEmpty','hostEmptyExpectedNative','hostObservedNative','hostObservedRespawn','nativeOperationPending')){
    $bad=@($hostNativePending|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=42 '){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false "HOST pending requires its exact selected EMPTY $field" -JoinPickup
}
foreach($change in @(
    @('nativeRequestOwner=1','nativeRequestOwner=0'),@('nativeRequestOwner=1','nativeRequestOwner=2'),
    @('nativeRequestId=27','nativeRequestId=0'),@('nativeRequestId=27','nativeRequestId=4294967296'),
    @('nativeOperationPending=1','nativeOperationPending=0'),@('hostNativePending=1','hostNativePending=0'),
    @('hostNativeEmpty=1','hostNativeEmpty=0'),@('interactionPolicy=host_authority','interactionPolicy=blocked'),
    @('ready=0','ready=1'),@('bound=0','bound=1'),@('stage=1','stage=2'),@('scope=2','scope=3'),
    @('world=99','world=98'),@('identityGeneration=1','identityGeneration=2'),
    @('hostObservedNative=c951ebb5','hostObservedNative=deadbeef'),
    @('hostEmptyExpectedNative=c951ebb5','hostEmptyExpectedNative=deadbeef'),
    @('hostObservedRespawn=71.4671631','hostObservedRespawn=72'),
    @('groupRespawn=71.4671631','groupRespawn=0'),@('groupRespawn=71.4671631','groupRespawn=9'),
    @('groupRespawn=71.4671631','groupRespawn=72')
)){
    $bad=@($hostNativePending|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false "HOST pending rejects missing authority or inconsistent raw witness $($change[0])" -JoinPickup
}
foreach($claim in @('targetEpoch=6','targetDigest=1234abcd','interactionsBlocked=1','granted=1','grantCheckpoint=27')){
    $bad=@($hostNativePending|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){$_+" $claim"}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false 'HOST native observation cannot forecast a target, force a block, or fabricate an inventory grant' -JoinPickup
}
foreach($claim in @('hostNativeEmpty=1','hostEmptyExpectedNative=c951ebb5','hostObservedNative=c951ebb5','hostObservedRespawn=71.4671631','nativeOperationPending=1')){
    $bad=@($hostNativePending|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=43 '){$_+" $claim"}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false 'HOST selected EMPTY fields cannot appear on an unrelated occupied row' -JoinPickup
}
foreach($kind in @('ITEM','INVROW','INVENTORY')){
    $bad=@($hostNativePending|Where-Object {$_ -notmatch " ENVIRONMENT $kind "})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false "HOST pending cannot excuse incomplete full $kind capture" -JoinPickup
}
foreach($change in @(
    @(' ITEM .*id=43 ','hand=4,3,4,5,6','hand=4,3,4,5,7'),
    @(' ITEM .*id=43 ','qty=3','qty=4'),@(' ITEM .*id=43 ','floor=0','floor=1'),
    @(' ITEM .*id=43 ',' pos=1,2,3 ',' pos=1,2,4 '),
    @(' ITEM .*id=42 ','parentPos=-51181.1328,1576.15125,2638.97046','parentPos=-51181.1328,1576.15125,2638.971'),
    @(' ITEM .*id=42 ',"groupInstance='111594-zone20.32-INGAME'","groupInstance='other'"),
    @(' INVROW .*actorKey=1,2,22,2,202 .*sid=''food'' ','qty=5','qty=6'),
    @(' INVROW .*actorKey=1,3,33,3,303 .*sid=''iron'' ','qty=3','qty=2')
)){
    $bad=@($hostNativePending|ForEach-Object {if($_ -match $change[0]){$_.Replace($change[1],$change[2])}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false 'a lone HOST pending checkpoint independently rejects world, parent/root or any actor inventory damage' -JoinPickup
}
foreach($worldBefore in @($false,$true)){
    foreach($inventoryBefore in @($false,$true)){
        if(-not $worldBefore -and -not $inventoryBefore){continue}
        $bad=@(New-EnvironmentHostNativeCheckpoint $nativePendingHost -WorldBefore:$worldBefore -InventoryBefore:$inventoryBefore)
        Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false 'unlike JOIN handoff, HOST native witness requires both complete source consumption and complete recipient gain' -JoinPickup
    }
}
$hostNativeWrongRequest=@($hostNativeSecond|ForEach-Object {$_.Replace('nativeRequestId=27','nativeRequestId=28')})
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost ($hostNativePending+$hostNativeWrongRequest)) $nativePendingJoin $false 'HOST retained request cannot change between native pending checkpoints' -JoinPickup
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost ($hostNativeSecond+$hostNativePending)) $nativePendingJoin $false 'HOST native pending cannot reorder or backdate raw observations' -JoinPickup
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost @(New-EnvironmentHostNativeCheckpoint $nativePendingHost -Time 9000)) $nativePendingJoin $false 'HOST native pending absolute tick must follow the genuine JOIN pickup' -JoinPickup
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost @(New-EnvironmentHostNativeCheckpoint $nativePendingHost -Time 60000)) $nativePendingJoin $false 'HOST native pending cannot extend the original sixty-second window' -JoinPickup
Assert-EnvironmentGate @($hostNativeLines|Where-Object {$_ -notmatch ' ENVIRONMENT (ITEM|INVROW|INVENTORY|SAMPLE) .*epoch=6 '}) $nativePendingJoin $false 'HOST pending without later real complete publication never closes' -JoinPickup
foreach($change in @(@('native=c951ebb5','native=deadbeef'),@('groupRespawn=71.4671631','groupRespawn=72'))){
    $differentH=@($nativePendingHost|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*stage=1 .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    $differentJ=@($nativePendingJoin|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*stage=1 .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $differentH $hostNativePending) $differentJ $false 'eight agreeing newer pairs cannot replace the exact actual HOST pending native hash and deadline' -JoinPickup
}
Assert-EnvironmentGate $hostNativeLines @($nativePendingJoin|Where-Object {$_ -notmatch 'stage=1 t=19200 '}) $false 'HOST native pending supplies none of the eight required ordinary paired AFTER samples' -JoinPickup
foreach($deadline in @('0','9')){
    $forgedHash=Get-EnvironmentEmptyRespawnFingerprint 'c951ebb5' '71.4671631' $deadline ('00'*32)
    $bad=@($hostNativePending|ForEach-Object {
        if($_ -match ' ENVIRONMENT ITEM .*id=42 '){$_.Replace('c951ebb5',$forgedHash).Replace('71.4671631',$deadline)}else{$_}
    })
    Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $nativePendingHost $bad) $nativePendingJoin $false 'even internally matching raw/expected/observed hashes cannot admit a zero or past native deadline' -JoinPickup
}
$forgedNativeHost=@($hostNativeLines|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*stage=1 .*id=42 '){$_.Replace('c951ebb5','deadbeef')}else{$_}})
$forgedNativeJoin=@($nativePendingJoin|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*stage=1 .*id=42 '){$_.Replace('c951ebb5','deadbeef')}else{$_}})
Assert-EnvironmentGate $forgedNativeHost $forgedNativeJoin $false 'consistently forged raw/expected/observed/published hashes still fail independent original-source EMPTY reconstruction' -JoinPickup
Assert-EnvironmentGate $hostNativeLines $nativePendingJoin $false 'HOST native before-publication schema is exclusive to actual JOIN pickup mode'
Assert-EnvironmentGate $nativePendingHost @(Add-EnvironmentHandoffCheckpoint $nativePendingJoin @($hostNativePending|ForEach-Object {$_.Replace('side=HOST','side=JOIN')})) $false 'HOST native witness on JOIN never bypasses strict JOIN target rules' -JoinPickup
Assert-EnvironmentGate @($hostNativeLines|ForEach-Object {$_;if($_ -match ' SAMPLE .*hostNativePending=1'){'SCENARIO ENVIRONMENT FIXTURE-REJECT side=HOST t=11000 terminal=0 reason=native_capture_failed'}}) $nativePendingJoin $false 'HOST pending never removes or rewrites an actual capture rejection' -JoinPickup
$pending=@(New-EnvironmentHandoffCheckpoint $handoffCurrent)
$pendingJoin=@(Add-EnvironmentHandoffCheckpoint $handoffCurrent $pending)
Assert-EnvironmentGate $handoffHost $pendingJoin $true 'strict pending native AFTER checkpoint closes in the actual target without claiming READY' -JoinPickup
foreach($repeatSide in @('HOST','JOIN')){
    $repeatH=@($handoffHost|ForEach-Object {$_;if($repeatSide -ceq 'HOST' -and $_ -match 'SCENARIO ENVIRONMENT RAW-BEGIN '){$_;$_}})
    $repeatJ=@($pendingJoin|ForEach-Object {$_;if($repeatSide -ceq 'JOIN' -and $_ -match 'SCENARIO ENVIRONMENT RAW-BEGIN '){$_;$_}})
    Assert-EnvironmentGate $repeatH $repeatJ $true "periodic $repeatSide raw censuses preserve the actual native visit generation" -JoinPickup
    foreach($field in @(@('identityGeneration=1','identityGeneration=2'),@('world=99','world=98'),@('load=','load=9'),@("side=$repeatSide","side=WRONG"))){
        $badH=@($handoffHost|ForEach-Object {$_;if($repeatSide -ceq 'HOST' -and $_ -match 'SCENARIO ENVIRONMENT RAW-BEGIN '){$_.Replace($field[0],$field[1])}})
        $badJ=@($pendingJoin|ForEach-Object {$_;if($repeatSide -ceq 'JOIN' -and $_ -match 'SCENARIO ENVIRONMENT RAW-BEGIN '){$_.Replace($field[0],$field[1])}})
        Assert-EnvironmentGate $badH $badJ $false "every repeated $repeatSide raw census must retain admitted $($field[0])" -JoinPickup
    }
}
# Actual155's old native queue/target hashes a93758ae/97220ecb become
# c41947ae/e7a5504b after multiplication by 16777619^32 modulo 2^32.
# Quantize each deadline as float32(round-half-up(float32(value)*1000)/1000).
# FNV-1a projection reverses the zero loaded268, exact placement32, then old
# deadline4 bytes; append the new deadline, placement and loaded suffix again.
# These literal goldens are derived independently, never from the oracle.
if((Get-EnvironmentEmptyRespawnFingerprint 'c41947ae' '64.4427338' '61.4381638' ('00'*32)) -cne 'e7a5504b' -or
    (Get-EnvironmentEmptyRespawnFingerprint 'e7a5504b' '61.4381638' '64.4427338' ('00'*32)) -cne 'c41947ae'){
    throw 'native empty-source fingerprint must preserve every byte except the observed respawn deadline'
}
# The same insertion with nonzero factory placement yields native155 queue
# 9bdbd9af and target 2a82106a. Reversing an assumed zero placement instead of
# the exact 32 bytes must fail this bidirectional deadline-only projection.
if((Get-EnvironmentEmptyRespawnFingerprint '9bdbd9af' '64.4427338' '61.4381638' $factoryPlacement) -cne '2a82106a' -or
    (Get-EnvironmentEmptyRespawnFingerprint '2a82106a' '61.4381638' '64.4427338' $factoryPlacement) -cne '9bdbd9af'){
    throw 'deadline projection must undo and reapply exact nonzero placement without quantization'
}
foreach($placement in @('','00',$factoryPlacementNext)){
    if((Get-EnvironmentEmptyRespawnFingerprint '9bdbd9af' '64.4427338' '61.4381638' $placement) -ceq '2a82106a'){
        throw 'missing, malformed or changed placement cannot reproduce the factory deadline golden'
    }
}
# 9abcdef0 is deliberately an arbitrary echoed sample hash, not a packed-wire
# golden. Keep it unchanged; applying the suffix projection above from deadline
# 100 to 103 with saved placement gives 4de1e9e6 (not the old-layout 5ceeb6e6).
$twoDeadline=@($pending|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){
        $_.Replace('native=9abcdef0','native=4de1e9e6').Replace('emptyExpectedNative=9abcdef0','emptyExpectedNative=4de1e9e6').Replace('groupRespawn=100','groupRespawn=103')
    }else{$_}
})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $twoDeadline) $true 'typed native empty source may retain its actual intermediate deadline before the exact paired HOST deadline' -JoinPickup
foreach($change in @(@('native=4de1e9e6','native=abcdef01'),@('emptyExpectedNative=4de1e9e6','emptyExpectedNative=abcdef01'),@('targetNative=9abcdef0','targetNative=abcdef01'),@('targetRespawn=100','targetRespawn=101'),@('targetRespawn=100','targetRespawn=9'),@('nativeOperationPending=1','nativeOperationPending=0'),@('emptyTransition=1','emptyTransition=0'),@('groupRespawn=103','groupRespawn=104'))){
    $bad=@($twoDeadline|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false "two-deadline proof rejects $($change[0])" -JoinPickup
}
$forgedEmpty=@($twoDeadline|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){
        $_.Replace('native=4de1e9e6','native=abcdef01').Replace('emptyExpectedNative=4de1e9e6','emptyExpectedNative=abcdef01')
    }else{$_}
})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $forgedEmpty) $false 'matching raw and claimed intermediate hashes cannot replace independent respawn-only projection to the actual target' -JoinPickup
foreach($placement in @($factoryPlacement,'00','')){
    $bad=@($twoDeadline|ForEach-Object {
        if($_ -match ' ITEM .*id=42 '){
            if($placement -ceq ''){[regex]::Replace($_," groupPlacement='[^']*'",'')}else{$_.Replace("groupPlacement='$savedPlacement'","groupPlacement='$placement'")}
        }else{$_}
    })
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'JOIN deadline-only pending proof cannot change, corrupt or omit source placement' -JoinPickup
}
foreach($field in @('emptyTransition','emptyExpectedNative','targetNative','targetRespawn','nativeOperationPending')){
    $bad=@($twoDeadline|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=42 '){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false "pending empty source requires explicit $field" -JoinPickup
}
foreach($change in @(@("loadedSource=''","loadedSource='ghost'"),@("loadedInstance=''","loadedInstance='ghost'"),@('loadedZone=0,0','loadedZone=1,0'),@('loadedPresent=0','loadedPresent=1'))){
    $bad=@($twoDeadline|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'respawn-only fingerprint projection requires an actually zero loaded-source suffix' -JoinPickup
}
$leakedEmptyProof=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -WorldBefore|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){$_+' emptyTransition=1 emptyExpectedNative=1234abcd targetNative=9abcdef0 targetRespawn=100 nativeOperationPending=1'}else{$_}
})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $leakedEmptyProof) $false 'empty-transition authority cannot be attached to the still-occupied original source' -JoinPickup
$pendingEvidence=Get-EnvironmentNativeEvidence $pendingJoin JOIN
if($pendingEvidence.PendingSamples.Count -ne 1 -or $pendingEvidence.Samples.Count -ne 9){throw 'pending checkpoint must be retained separately, never counted as complete AFTER'}
foreach($worldBefore in @($false,$true)){
    foreach($inventoryBefore in @($false,$true)){
        $mixed=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -WorldBefore:$worldBefore -InventoryBefore:$inventoryBefore)
        Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $mixed) $true "pending source BEFORE=$worldBefore and full recipient BEFORE=$inventoryBefore independently conserve" -JoinPickup
    }
}
foreach($change in @(@(' pending=1',''),@('authority=none','authority=replica'),@('handoffBasis=host_catalogue','handoffBasis=replica'),@('interactionsBlocked=1','interactionsBlocked=0'),@('targetEpoch=6','targetEpoch=5'),@('targetEpoch=6','targetEpoch=06'),@('targetEpoch=6','targetEpoch=4294967296'),@('targetDigest=1234abcd','targetDigest=bad'),@('targetDigest=1234abcd','targetDigest=deadbeef'),@('ready=0','ready=1'),@('bound=0','bound=1'),@('preserved=1','preserved=0'),@('clock=10','clock=NaN'),@('startTick=100','startTick=101'),@('tick=11100','tick=11099'),@('scope=4','scope=5'),@("room='reported-bar'","room='other-room'"),@('identityGeneration=1','identityGeneration=2'),@(' identityGeneration=1',''))){
    $bad=@($pending|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false "pending proof rejects $($change[0])" -JoinPickup
}
foreach($kind in @('ITEM','INVENTORY','INVROW')){
    $bad=@($pending|Where-Object {$_ -notmatch " ENVIRONMENT $kind "})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false "marker cannot excuse missing complete $kind capture" -JoinPickup
}
foreach($change in @(@(' ITEM .*id=43 ','qty=3','qty=4'),@(' ITEM .*id=43 ','hand=4,3,4,5,6','hand=4,3,4,5,7'),@(' ITEM .*id=42 ',"groupInstance='instance_a'","groupInstance='other'"),@(' ITEM .*id=42 ','groupPos=1,2,3','groupPos=1,2,4'),@(' INVROW .*actorKey=1,3,33,3,303 .*sid=''iron'' ','qty=3','qty=2'),@(' INVROW .*actorKey=1,2,22,2,202 .*sid=''food'' ','qty=5','qty=6'),@(' ITEM .*id=42 ','parentPos=4,5,6','parentPos=4,5,7'))){
    $bad=@($pending|ForEach-Object {if($_ -match $change[0]){$_.Replace($change[1],$change[2])}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'a lone unpaired pending checkpoint cannot hide unrelated world, inventory or source damage' -JoinPickup
}
$pendingBefore=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -WorldBefore)
foreach($change in @(@("sid='food'","sid='wrong'"),@('qty=2','qty=1'),@('quality=1','quality=2'))){
    $bad=@($pendingBefore|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'pending occupied source must retain its exact original recipe and quantity' -JoinPickup
}
foreach($change in @(@('targetEpoch=6','targetEpoch=7'),@('targetDigest=1234abcd','targetDigest=deadbeef'))){
    $drift=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -Time 11500|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($pending+$drift)) $false 'one pending transition cannot drift its complete target' -JoinPickup
}
$unclosed=@($pendingJoin|Where-Object {$_ -notmatch ' ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE) .*epoch=6 '})
Assert-EnvironmentGate $handoffHost $unclosed $false 'pending observations alone never close or replace real complete AFTER' -JoinPickup
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent @(New-EnvironmentHandoffCheckpoint $handoffCurrent -Time 9000)) $false 'pending raw tick must follow actual pickup' -JoinPickup
Assert-EnvironmentGate $handoffHost @($pendingJoin|ForEach-Object {$_;if($_ -match ' SAMPLE .*pending=1'){'SCENARIO ENVIRONMENT FIXTURE-REJECT side=JOIN t=11000 terminal=0 reason=native_capture_failed'}}) $false 'pending does not suppress a genuine post-baseline capture rejection' -JoinPickup
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($pending+$pending)) $false 'pending checkpoint membership and observation time remain unique' -JoinPickup
Assert-EnvironmentGate $handoffHost @($pendingJoin|Where-Object {$_ -notmatch 'stage=1 t=19200 '}) $false 'pending never supplies the eighth acceptance AFTER' -JoinPickup
foreach($claim in @('granted=1','grantCheckpoint=19')){
    $bad=@($pending|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){$_+" $claim"}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'HOST catalogue classification cannot assert a nonexistent inventory grant' -JoinPickup
}
$earlyPending=@($handoffCurrent|ForEach-Object {if($_ -match ' ENVIRONMENT PICKUP '){$pending};$_})
Assert-EnvironmentGate $handoffHost $earlyPending $false 'future-timestamp marker before the actual local native submission is not an earlier pickup proof' -JoinPickup
$extraWorld=@($pending|ForEach-Object {
    if($_ -match ' ENVIRONMENT SAMPLE '){$_.Replace('count=2 nativeCount=2','count=3 nativeCount=3')}
    else{$_;if($_ -match ' ITEM .*id=43 '){$_.Replace('id=43','id=44').Replace('hand=4,3,4,5,6','hand=4,3,4,5,7')}}
})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $extraWorld) $false 'complete count-adjusted extra native world member still fails the original source-only handoff' -JoinPickup
foreach($change in @(@(' interaction=-1',''),@('interaction=-1','interaction=0'),@('interaction=-1','interaction=1'),@(' interaction=0',''),@('interaction=0','interaction=-1'))){
    $bad=@($pending|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false 'summary cannot replace each actual blocked occupied-item or explicit empty-row interaction' -JoinPickup
}
$secondPending=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -Time 11500)
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($pending+$secondPending)) $true 'multiple complete pending checkpoints retain one stable catalogue target' -JoinPickup
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent @($pending|ForEach-Object {$_.Replace('stage=1','stage=2')})) $true 'ordinary JOIN observation stage two may report the same strict pending handoff' -JoinPickup
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($secondPending+$pending)) $false 'pending raw observations cannot run backwards' -JoinPickup
foreach($bad in @(
    @{Rows=@($pending|Where-Object {$_ -notmatch ' INVENTORY .*actorKey=1,3,33,3,303 '})},
    @{Rows=@($pending|ForEach-Object {$_;if($_ -match ' INVENTORY .*actorKey=1,3,33,3,303 '){$_}})},
    @{Rows=@($pending|ForEach-Object {$_;if($_ -match ' ITEM .*id=43 '){$_}})},
    @{Rows=@($pending|ForEach-Object {if($_ -match ' INVROW .*sid=''kit'' '){$_.Replace('parentIdx=0','parentIdx=3')}else{$_}})},
    @{Rows=@($pending|ForEach-Object {$_.Replace('pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=6 targetDigest=1234abcd','')})}
)){
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad.Rows) $false 'pending marker cannot excuse missing actor, extra row, altered full root, or missing proof' -JoinPickup
}
foreach($field in @('pending','authority','handoffBasis','interactionsBlocked','targetEpoch','targetDigest','tick','startTick')){
    $bad=@($pending|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}})
    Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $bad) $false "complete pending proof requires explicit $field" -JoinPickup
}
foreach($field in @('identityGeneration','scope','protected')){
    $bad=@($pendingJoin|ForEach-Object {
        if($_ -match ' ENVIRONMENT SAMPLE .*epoch=6 '){[regex]::Replace($_," $field=[0-9]+"," $field=9")}else{$_}
    })
    Assert-EnvironmentGate $handoffHost $bad $false "complete handoff closure retains original $field" -JoinPickup
}
$oldCurrent=@(New-EnvironmentHandoffCheckpoint $handoffCurrent -Time 10500 -WorldBefore -InventoryBefore|ForEach-Object {
    $_.Replace('bound=0','bound=1').Replace('ready=0','ready=1').Replace(' interaction=-1','').Replace(' pending=1 authority=none handoffBasis=host_catalogue interactionsBlocked=1 targetEpoch=6 targetDigest=1234abcd','')
})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($oldCurrent+$pending)) $true 'unchanged complete old-applied native observation may precede the bounded handoff' -JoinPickup
$interrupt=@($oldCurrent|ForEach-Object {$_.Replace('t=10500','t=11200').Replace('tick=10600','tick=11300')})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($pending+$interrupt+$secondPending)) $false 'complete non-target observation inside the handoff cannot be silently skipped' -JoinPickup
Assert-EnvironmentGate $handoffHost ($pendingJoin+@(New-EnvironmentHandoffCheckpoint $handoffCurrent -Time 21000)) $false 'a handoff cannot reopen after actual complete target AFTER' -JoinPickup
$hostModeH=@(New-EnvironmentHandoffEvidence HOST HOST)
$hostModeJ=@(New-EnvironmentHandoffEvidence JOIN HOST)
Assert-EnvironmentGate $hostModeH @(Add-EnvironmentHandoffCheckpoint $hostModeJ @(New-EnvironmentHandoffCheckpoint $hostModeJ)) $false 'catalogue handoff cannot invent a local JOIN attempt for an observed HOST pickup'
$wrapH=@(New-EnvironmentHandoffEvidence HOST -StartTick 4294960000)
$wrapJ=@(New-EnvironmentHandoffEvidence JOIN -StartTick 4294960000)
Assert-EnvironmentGate $wrapH @(Add-EnvironmentHandoffCheckpoint $wrapJ @(New-EnvironmentHandoffCheckpoint $wrapJ)) $true 'strict handoff preserves raw uint32 tick rollover' -JoinPickup
$lateTargetH=@($handoffHost|ForEach-Object {
    if($_ -match ' ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE) .*stage=1 '){
        $f=ConvertFrom-EnvironmentFields $_
        $row=[regex]::Replace($_,' t=[0-9]+ '," t=$([int]$f.t+47800) ")
        if($row -match ' ENVIRONMENT SAMPLE '){$row=[regex]::Replace($row,' tick=[0-9]+ '," tick=$([int]$f.tick+47800) ")}
        $row
    }else{$_}
})
$lateTargetJ=@($handoffCurrent|ForEach-Object {
    if($_ -match ' ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE) .*stage=1 '){
        $f=ConvertFrom-EnvironmentFields $_
        $row=[regex]::Replace($_,' t=[0-9]+ '," t=$([int]$f.t+47800) ")
        if($row -match ' ENVIRONMENT SAMPLE '){$row=[regex]::Replace($row,' tick=[0-9]+ '," tick=$([int]$f.tick+47800) ")}
        $row
    }else{$_}
})
Assert-EnvironmentGate $lateTargetH @(Add-EnvironmentHandoffCheckpoint $lateTargetJ @(New-EnvironmentHandoffCheckpoint $lateTargetJ -Time 59000)) $false 'target at original sixty-second JOIN deadline cannot close a pending handoff' -JoinPickup
Assert-EnvironmentGate $handoffHost @($pendingJoin|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){$_.Replace('identityGeneration=1','identityGeneration=2')}else{$_}}) $false 'self-consistent SAMPLE generation cannot replace the native ROSTER and RAW-BEGIN generation' -JoinPickup
Assert-EnvironmentGate @($handoffHost|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){$_.Replace('identityGeneration=1','identityGeneration=2')}else{$_}}) $pendingJoin $false 'paired HOST target generation is independently pinned to its native visit' -JoinPickup
$changedEmpty=@($pending|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace('native=9abcdef0','native=abcdef01')}else{$_}})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent $changedEmpty) $false 'consumed pending source native signature must equal the real paired target' -JoinPickup
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($changedEmpty+$secondPending)) $false 'consumed pending native signature cannot drift between checkpoints' -JoinPickup
$fakeTarget=@($handoffCurrent|Where-Object {$_ -match ' ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE) .*stage=1 t=12200 '}|ForEach-Object {
    $row=$_.Replace('t=12200','t=11600').Replace('tick=12300','tick=11700').Replace('epoch=6','epoch=7')
    if($row -match ' ENVIRONMENT SAMPLE '){$row=$row.Replace('digest=1234abcd','digest=deadbeef').Replace('nativeDigest=1234abcd','nativeDigest=deadbeef')}
    $row
})
$fakePending=@($pending|ForEach-Object {$_.Replace('targetEpoch=6','targetEpoch=7').Replace('targetDigest=1234abcd','targetDigest=deadbeef')})
Assert-EnvironmentGate $handoffHost @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($fakePending+$fakeTarget)) $false 'JOIN-only target cannot close against eight real pairs at another epoch and digest' -JoinPickup
$oneTargetHost=@($handoffHost|Where-Object {$_ -match ' ENVIRONMENT (ITEM|INVENTORY|INVROW|SAMPLE) .*stage=1 t=12200 '}|ForEach-Object {
    $row=$_.Replace('t=12200','t=11600').Replace('tick=12300','tick=11700').Replace('epoch=6','epoch=7')
    if($row -match ' ENVIRONMENT SAMPLE '){$row=$row.Replace('digest=1234abcd','digest=deadbeef').Replace('nativeDigest=1234abcd','nativeDigest=deadbeef')}
    $row
})
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $handoffHost $oneTargetHost) @(Add-EnvironmentHandoffCheckpoint $handoffCurrent ($fakePending+$fakeTarget)) $false 'one real paired target does not borrow eight stability AFTER pairs from another epoch and digest' -JoinPickup
function New-EnvironmentLoadedHandoffEvidence([string]$Side){
    New-EnvironmentHandoffEvidence $Side|ForEach-Object {
        if($_ -match ' ENVIRONMENT ITEM .*id=43 '){
            $_+" loadedPresent=1 loadedSource='zone.22.32.zone' loadedInstance='HOST-saved-uid' loadedZone=22,32 loadedKnown=1 loadedLocalSource='zone.22.32.zone' loadedLocalInstance='$Side-saved-uid' loadedToken=55 loadedGeneration=1 loadedRevision=7 loadedOnGround=0"
        }else{$_}
    }
}
function New-EnvironmentLoadedHandoffCheckpoint([string[]]$Lines){
    New-EnvironmentHandoffCheckpoint $Lines|ForEach-Object {
        if($_ -match ' ENVIRONMENT ITEM .*id=43 '){
            $_.Replace('native=5678abcd','native=1111abcd').Replace("loadedInstance='HOST-saved-uid'","loadedInstance='JOIN-saved-uid'").Replace('loadedRevision=7','loadedRevision=8')+
                " baselineNative=5678abcd baselineLoadedSource='zone.22.32.zone' baselineLoadedInstance='HOST-saved-uid' baselineLoadedZone=22,32"
        }else{$_}
    }
}
$loadedHost=@(New-EnvironmentLoadedHandoffEvidence HOST)
$loadedCurrent=@(New-EnvironmentLoadedHandoffEvidence JOIN)
$loadedPending=@(New-EnvironmentLoadedHandoffCheckpoint $loadedCurrent)
$loadedJoin=@(Add-EnvironmentHandoffCheckpoint $loadedCurrent $loadedPending)
Assert-EnvironmentGate $loadedHost $loadedJoin $true 'pending comparison uses explicit verified baseline evidence without rewriting actual JOIN saved UID or raw native hash' -JoinPickup
$loadedEvidence=Get-EnvironmentNativeEvidence $loadedJoin JOIN
$loadedView=Get-EnvironmentPendingComparison $loadedEvidence.Samples[0] $loadedEvidence.PendingSamples[0]
if($null -eq $loadedView -or $loadedView.Rows['43'].native -cne '5678abcd' -or
    $loadedView.Rows['43'].loadedInstance -cne 'HOST-saved-uid'){throw 'verified pending comparison requires a separate baseline identity view'}
if($loadedEvidence.PendingSamples[0].Rows['43'].native -cne '1111abcd' -or
    $loadedEvidence.PendingSamples[0].Rows['43'].loadedInstance -cne 'JOIN-saved-uid'){throw 'pending comparison must preserve actual raw loaded rows'}
foreach($change in @(
    @('loadedToken=55','loadedToken=56'),@("loadedLocalInstance='JOIN-saved-uid'","loadedLocalInstance='other'"),
    @("loadedInstance='JOIN-saved-uid'","loadedInstance='other'"),@('hand=4,3,4,5,6','hand=4,3,4,5,7'),
    @('loadedGeneration=1','loadedGeneration=2'),@('loadedRevision=8','loadedRevision=6'),
    @('loadedOnGround=0','loadedOnGround=1'),@('loadedOnGround=0','loadedOnGround=2'),
    @('loadedToken=55','loadedToken=0'),@("loadedLocalSource='zone.22.32.zone'","loadedLocalSource='other'"),
    @("baselineLoadedSource='zone.22.32.zone'","baselineLoadedSource='other'"),
    @("baselineLoadedInstance='HOST-saved-uid'","baselineLoadedInstance='other'"),
    @('baselineLoadedZone=22,32','baselineLoadedZone=23,32'),@('baselineNative=5678abcd','baselineNative=1111abcd'),
    @('condition=1','condition=2'),@('qty=3','qty=4'),@('pos=1,2,3','pos=1,2,4'),
    @('rot=1,0,0,0','rot=0,1,0,0'),@('parentPos=0,0,0','parentPos=0,0,1')
)){
    $bad=@($loadedPending|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $loadedHost @(Add-EnvironmentHandoffCheckpoint $loadedCurrent $bad) $false 'loaded baseline evidence cannot excuse changed local identity, token, generation, alias, hash or native semantics' -JoinPickup
}
foreach($field in @('baselineNative','baselineLoadedSource','baselineLoadedInstance','baselineLoadedZone','loadedOnGround')){
    $bad=@($loadedPending|ForEach-Object {[regex]::Replace($_," $field=(?:'[^']*'|[^ ]+)",'')})
    Assert-EnvironmentGate $loadedHost @(Add-EnvironmentHandoffCheckpoint $loadedCurrent $bad) $false "pending loaded member requires complete explicit $field evidence" -JoinPickup
}
Assert-EnvironmentGate $loadedHost @($loadedJoin|ForEach-Object {if($_ -match ' ITEM .*stage=0 .*id=43 '){$_.Replace(' loadedOnGround=0','')}else{$_}}) $false 'pending loaded identity proof requires actual admitted BEFORE on-ground state' -JoinPickup
Assert-EnvironmentGate @($loadedHost|ForEach-Object {$_.Replace('loadedOnGround=0','loadedOnGround=1')}) @($loadedJoin|ForEach-Object {$_.Replace('loadedOnGround=0','loadedOnGround=1')}) $true 'loaded identity proof also accepts unchanged true native on-ground membership' -JoinPickup
# Actual261 retained this exact source/root and HOST deadline across native queue
# completion. Its old packed 59df7c5e becomes f4dd035e by the same independent
# 32-zero-byte insertion (16777619^32 mod 2^32), not oracle reconstruction.
# The fixture does not turn actual261's failed checkpoint into accepted evidence.
function New-EnvironmentCompletedHandoffEvidence([string]$Side){
    New-EnvironmentHostNativeEvidence $Side|ForEach-Object {
        $row=$_.Replace('c951ebb5','f4dd035e').Replace('71.4671631','61.4636612')
        if($row -match ' ENVIRONMENT ITEM .*id=43 '){
            $row+=" loadedPresent=1 loadedSource='zone.22.32.zone' loadedInstance='HOST-saved-uid' loadedZone=22,32 loadedKnown=1 loadedLocalSource='zone.22.32.zone' loadedLocalInstance='$Side-saved-uid' loadedToken=55 loadedGeneration=1 loadedRevision=7 loadedOnGround=0"
        }
        $row
    }
}
function New-EnvironmentCompletedHandoffCheckpoint([string[]]$Lines,[int]$Time=11500,[switch]$InventoryBefore,[switch]$Queued){
    New-EnvironmentHandoffCheckpoint $Lines -Time $Time -InventoryBefore:$InventoryBefore|ForEach-Object {
        $row=$_
        if(-not $Queued -and $row -match ' ENVIRONMENT ITEM .*id=42 '){
            $row=$row.Replace('nativeOperationPending=1','nativeOperationPending=0 nativeOperationComplete=1')
        }
        if($row -match ' ENVIRONMENT ITEM .*id=43 '){
            $row=$row.Replace('native=5678abcd','native=1111abcd').Replace("loadedInstance='HOST-saved-uid'","loadedInstance='JOIN-saved-uid'").Replace('loadedRevision=7','loadedRevision=8')+
                " baselineNative=5678abcd baselineLoadedSource='zone.22.32.zone' baselineLoadedInstance='HOST-saved-uid' baselineLoadedZone=22,32"
        }
        if(-not $Queued -and $row -match ' ENVIRONMENT SAMPLE '){$row+=' nativeOperationPending=0 nativeOperationComplete=1'}
        $row
    }
}
$completeH=@(New-EnvironmentCompletedHandoffEvidence HOST)
$completeJ=@(New-EnvironmentCompletedHandoffEvidence JOIN)
$completeQueued=@(New-EnvironmentCompletedHandoffCheckpoint $completeJ -Time 11000 -InventoryBefore -Queued)
$completeBeforeGrant=@(New-EnvironmentCompletedHandoffCheckpoint $completeJ -InventoryBefore)
$completeGranted=@(New-EnvironmentCompletedHandoffCheckpoint $completeJ -Time 11800)
foreach($field in @('emptyTransition','emptyExpectedNative','targetNative','targetRespawn')){
    $bad=@($completeBeforeGrant|ForEach-Object {
        if($_ -match ' ENVIRONMENT ITEM .*id=42 '){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}
    })
    Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $bad) $false "completed source still requires its independent selected EMPTY $field" -JoinPickup
}
$completeSequence=@($completeQueued+$completeBeforeGrant+$completeGranted)
$completeLines=@(Add-EnvironmentHandoffCheckpoint $completeJ $completeSequence)
Assert-EnvironmentGate $completeH $completeLines $true 'queued native source advances to positively completed empty phase before recipient grant, then exact grant and actual paired publication' -JoinPickup
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $completeBeforeGrant) $true 'positively completed native proof does not require a sampled earlier queue or premature inventory grant' -JoinPickup
$completeIntermediateQueued=@($completeQueued|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){
        $_.Replace(' native=f4dd035e ',' native=c951ebb5 ').
            Replace('emptyExpectedNative=f4dd035e','emptyExpectedNative=c951ebb5').
            Replace('groupRespawn=61.4636612','groupRespawn=71.4671631')
    }else{$_}
})
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ @($completeIntermediateQueued+$completeBeforeGrant+$completeGranted)) $true 'a stable queued intermediate native deadline advances once to positively completed exact HOST state before grant and real paired publication' -JoinPickup
$completeUnwitnessedClockChange=@(New-EnvironmentCompletedHandoffCheckpoint $completeJ -Time 11200 -InventoryBefore -Queued)
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ @($completeIntermediateQueued+$completeUnwitnessedClockChange+$completeBeforeGrant+$completeGranted)) $false 'a queued deadline cannot drift without positively witnessed native completion' -JoinPickup
$completeWrongClock=@($completeBeforeGrant|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){
        $_.Replace(' native=f4dd035e ',' native=c951ebb5 ').
            Replace('emptyExpectedNative=f4dd035e','emptyExpectedNative=c951ebb5').
            Replace('groupRespawn=61.4636612','groupRespawn=71.4671631')
    }else{$_}
})
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ @($completeIntermediateQueued+$completeWrongClock+$completeGranted)) $false 'completed native receipt cannot preserve an intermediate deadline instead of the exact HOST target' -JoinPickup
$completeEvidence=Get-EnvironmentNativeEvidence $completeLines JOIN
if($completeEvidence.PendingSamples.Count -ne 3 -or $completeEvidence.Samples.Count -ne 9 -or
    $completeEvidence.PendingSamples[1].Rows['42'].native -cne 'f4dd035e' -or
    $completeEvidence.PendingSamples[1].Inventory['1|1,2,22,2,202'].qty -cne '3'){
    throw 'completed native phase retains raw census and original recipient inventory without READY or paired AFTER credit'
}
foreach($kind in @('ITEM','SAMPLE')){
    foreach($field in @('nativeOperationPending','nativeOperationComplete')){
        $bad=@($completeBeforeGrant|ForEach-Object {
            if($_ -match " ENVIRONMENT $kind "){[regex]::Replace($_," $field=[^ ]+",'')}else{$_}
        })
        Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ ($completeQueued+$bad)) $false "completed native phase requires matching $kind $field" -JoinPickup
    }
    foreach($change in @(@('nativeOperationPending=0','nativeOperationPending=1'),@('nativeOperationComplete=1','nativeOperationComplete=0'),@('nativeOperationComplete=1','nativeOperationComplete=true'),@('nativeOperationPending=0','nativeOperationPending=00'))){
        $bad=@($completeBeforeGrant|ForEach-Object {if($_ -match " ENVIRONMENT $kind "){$_.Replace($change[0],$change[1])}else{$_}})
        Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $bad) $false 'contradictory, malformed or nonpositive completed ITEM/SAMPLE markers cannot admit native completion' -JoinPickup
    }
}
foreach($change in @(@('ready=0','ready=1'),@('bound=0','bound=1'),@('targetEpoch=6','targetEpoch=7'),@('targetDigest=1234abcd','targetDigest=deadbeef'),@('world=99','world=98'))){
    $bad=@($completeBeforeGrant|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $bad) $false 'completed native source is neither READY, rebound, another world, nor a forecast target' -JoinPickup
}
foreach($claim in @('nativeOperationComplete=1','nativeOperationPending=0 nativeOperationComplete=1')){
    $bad=@($completeQueued|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE '){$_+" $claim"}else{$_}})
    Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $bad) $false 'a SAMPLE completion claim cannot reinterpret an actual queued selected source' -JoinPickup
    $bad=@($completeBeforeGrant|ForEach-Object {if($_ -match ' ENVIRONMENT ITEM .*id=43 '){$_+" $claim"}else{$_}})
    Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $bad) $false 'native completed proof cannot leak to another room item' -JoinPickup
}
$completedOccupied=@(New-EnvironmentHandoffCheckpoint $completeJ -WorldBefore -InventoryBefore|ForEach-Object {
    if($_ -match ' ENVIRONMENT (ITEM|SAMPLE) '){$_+' nativeOperationPending=0 nativeOperationComplete=1'}else{$_}
})
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $completedOccupied) $false 'occupied BEFORE cannot claim completed empty native source' -JoinPickup
Assert-EnvironmentGate @(Add-EnvironmentHandoffCheckpoint $completeH @($completeBeforeGrant|ForEach-Object {$_.Replace('side=JOIN','side=HOST')})) $completeJ $false 'completed catalogue phase is JOIN-only and never substitutes for HOST native pending' -JoinPickup
Assert-EnvironmentGate $completeH @($completeJ|ForEach-Object {if($_ -match ' ENVIRONMENT SAMPLE .*stage=1 '){$_+' nativeOperationPending=0 nativeOperationComplete=1'}else{$_}}) $false 'a published READY checkpoint cannot claim the pending completed-native phase' -JoinPickup
foreach($change in @(
    @(' ITEM .*id=42 ','native=f4dd035e','native=deadbeef'),
    @(' ITEM .*id=42 ','emptyExpectedNative=f4dd035e','emptyExpectedNative=deadbeef'),
    @(' ITEM .*id=42 ','targetNative=f4dd035e','targetNative=deadbeef'),
    @(' ITEM .*id=42 ','targetRespawn=61.4636612','targetRespawn=62'),
    @(' ITEM .*id=42 ','groupRespawn=61.4636612','groupRespawn=62'),
    @(' ITEM .*id=42 ','parentPos=-51181.1328,1576.15125,2638.97046','parentPos=-51181.1328,1576.15125,2639.97046'),
    @(' ITEM .*id=43 ','qty=3','qty=4'),
    @(' ITEM .*id=43 ','loadedToken=55','loadedToken=56'),
    @(' ITEM .*id=43 ','loadedOnGround=0','loadedOnGround=1'),
    @(' INVROW .*actorKey=1,2,22,2,202 .*sid=''food'' ','qty=3','qty=4'),
    @(' INVROW .*actorKey=1,3,33,3,303 .*sid=''iron'' ','qty=3','qty=2'),
    @(' INVROW .*sid=''kit'' ','parentIdx=0','parentIdx=3')
)){
    $bad=@($completeBeforeGrant|ForEach-Object {if($_ -match $change[0]){$_.Replace($change[1],$change[2])}else{$_}})
    Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ ($completeQueued+$bad+$completeGranted)) $false 'completed native afterimage cannot hide source hash/deadline/anchor, unrelated loaded world or claimed actor inventory damage' -JoinPickup
}
# Even agreement of every claimed hash and all final pairs is not independent
# evidence: the source-derived packed reconstruction must still reject it.
$forgedCompleteH=@($completeH|ForEach-Object {$_.Replace('f4dd035e','deadbeef')})
$forgedCompleteJ=@($completeJ|ForEach-Object {$_.Replace('f4dd035e','deadbeef')})
$forgedComplete=@($completeBeforeGrant|ForEach-Object {$_.Replace('f4dd035e','deadbeef')})
Assert-EnvironmentGate $forgedCompleteH @(Add-EnvironmentHandoffCheckpoint $forgedCompleteJ $forgedComplete) $false 'matching raw, expected, target and final published hashes cannot forge a completed source fingerprint' -JoinPickup
$completeIntermediate=@($completeBeforeGrant|ForEach-Object {
    if($_ -match ' ENVIRONMENT ITEM .*id=42 '){$_.Replace('native=f4dd035e','native=c951ebb5').Replace('emptyExpectedNative=f4dd035e','emptyExpectedNative=c951ebb5').Replace('groupRespawn=61.4636612','groupRespawn=71.4671631')}else{$_}
})
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ $completeIntermediate) $false 'completed source must already match exact HOST deadline, not a merely projectable queued intermediate deadline' -JoinPickup
Assert-EnvironmentGate $completeH @($completeLines|Where-Object {$_ -notmatch ' ENVIRONMENT (ITEM|INVROW|INVENTORY|SAMPLE) .*epoch=6 '}) $false 'completed native source without real final publication and actor grant never closes' -JoinPickup
Assert-EnvironmentGate $completeH @($completeLines|Where-Object {$_ -notmatch 'stage=1 t=19200 '}) $false 'queued and completed pending phases provide none of the eight mandatory final paired AFTER samples' -JoinPickup
Assert-EnvironmentGate $completeH @($completeLines|ForEach-Object {$_;if($_ -match ' SAMPLE .*nativeOperationComplete=1'){'SCENARIO ENVIRONMENT FIXTURE-REJECT side=JOIN t=11500 terminal=0 reason=postbaseline_native_scope_or_inventory_incomplete'}}) $false 'completed proof never erases actual261-style failed native capture evidence' -JoinPickup
Assert-EnvironmentGate $completeH @(Add-EnvironmentHandoffCheckpoint $completeJ ($completeBeforeGrant+@(New-EnvironmentCompletedHandoffCheckpoint $completeJ -Time 11900 -Queued))) $false 'completed native phase cannot regress to queued native evidence' -JoinPickup
$rebasedVisit=@($jj|ForEach-Object {if($_ -match ' ENVIRONMENT (SAMPLE|PICKUP) '){[regex]::Replace($_.Replace('startTick=100','startTick=200'),' tick=([0-9]+)',{param($m) " tick=$([long]$m.Groups[1].Value+100)"})}else{$_}})
Assert-EnvironmentGate $hj $rebasedVisit $false 'internally consistent pickup observations cannot replace the original validated native visit origin' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace(' rot=1,0,0,0 ',' rot=0.99999994,0.00000002,0,0 ')}else{$_}}) $true 'native quaternion roundoff uses the existing bounded physical-room orientation comparison' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace(' rot=1,0,0,0 ',' rot=-1,0,0,0 ')}else{$_}}) $true 'opposite unit quaternion signs describe the same physical orientation' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace(' rot=1,0,0,0 ',' rot=0.9999995,0.001,0,0 ')}else{$_}}) $false 'a real angular drift is not float-normalization roundoff' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace(' rot=1,0,0,0 ',' rot=1.001,0,0,0 ')}else{$_}}) $false 'arbitrary rescaling cannot be normalized into a matching native rotation' -JoinPickup
$lateH=@(New-EnvironmentEvidence HOST JOIN -VisitMs 20000);$lateJ=@(New-EnvironmentEvidence JOIN JOIN -VisitMs 20000)
Assert-EnvironmentGate $lateH $lateJ $true 'late native room entry preserves real absolute BEFORE and eight conserved AFTER observations' -JoinPickup
Assert-EnvironmentGate $lateH @($lateJ|Where-Object {$_ -notmatch 'SCENARIO ENVVISIT '}) $false 'eight conserved paired AFTER observations alone cannot replace actual normal room entry' -JoinPickup
Assert-EnvironmentGate @($lateH|ForEach-Object {$_.Replace('stage=0','stage=1')}) @($lateJ|ForEach-Object {$_.Replace('stage=0','stage=1')}) $false 'pickup after late entry still requires an actual pre-pickup phase' -JoinPickup
foreach($stage in @('ENVVISIT ORDER .*stage=ENTRY ','ENVVISIT ENTRY ','ENVVISIT ORDER .*stage=ROOM ')){
    Assert-EnvironmentGate $hj @($jj|Where-Object {$_ -notmatch $stage}) $false "actual JOIN pickup cannot omit $stage" -JoinPickup
    Assert-EnvironmentGate $hj @($jj|ForEach-Object {$_;if($_ -match $stage){$_}}) $false "actual JOIN pickup cannot duplicate $stage" -JoinPickup
}
$joinRoute=@($jj|Where-Object {$_ -match 'ENVVISIT (ORDER|ENTRY) '})
$joinObserver=@($jj|Where-Object {$_ -notmatch 'ENVVISIT (ORDER|ENTRY) '})
Assert-EnvironmentGate $hj (@($joinRoute[0],$joinRoute[2],$joinRoute[1])+$joinObserver) $false 'conserved pickup cannot conceal ROOM submission before actual ENTRY' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('nativeLocationReached=1 ','')}else{$_}}) $false 'conserved pickup cannot substitute proximity for native ENTRY arrival' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('nativeControllerReached=0','nativeControllerReached=1')}else{$_}}) $true 'conserved pickup accepts native GOAP arrival with either diagnostic controller flag' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('nativeLocationReached=1','nativeLocationReached=0').Replace('nativeControllerReached=0','nativeControllerReached=1')}else{$_}}) $false 'conserved pickup cannot use stale controller completion instead of native GOAP arrival' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('pos=-51185,1573,2627','pos=-51167,1581,2620').Replace('nativeControllerReached=0','nativeControllerReached=1')}else{$_}}) $false 'conserved pickup rejects far feet even when both native arrival flags claim completion' -JoinPickup
Assert-EnvironmentGate $hj @($jj|ForEach-Object {if($_ -match 'ENVVISIT ORDER .*stage=ROOM '){$_.Replace('door=0,2069,11111,96,2594726657','door=0,2069,11111,97,2594726657')}else{$_}}) $false 'pickup route must preserve the same exact native entry door' -JoinPickup
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST JOIN -VisitMs 39999) @(New-EnvironmentEvidence JOIN JOIN -VisitMs 39999) $true 'both native legs may consume just under forty seconds without altering pickup cadence or conservation' -JoinPickup
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST JOIN -VisitMs 40000) @(New-EnvironmentEvidence JOIN JOIN -VisitMs 40000) $false 'two twenty-second native legs cannot each receive a fresh forty-second timeout' -JoinPickup
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('qty=0','qty=1')}else{$_}}) @($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('qty=0','qty=1')}else{$_}}) $false 'explicit native empty slot rejects ghost item quantity even with matching peers'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('hand=0,0,0,0,0','hand=4,9,9,9,9')}else{$_}}) @($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('hand=0,0,0,0,0','hand=4,9,9,9,9')}else{$_}}) $false 'empty group cannot hide a physical child hand'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('groupRespawn=100','groupRespawn=10')}else{$_}}) @($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('groupRespawn=100','groupRespawn=10')}else{$_}}) $false 'native empty slot deadline must be in the future'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('groupPos=1,2,3','groupPos=9,2,3').Replace('pos=1,2,3','pos=9,2,3')}else{$_}}) @($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace('groupPos=1,2,3','groupPos=9,2,3').Replace('pos=1,2,3','pos=9,2,3')}else{$_}}) $false 'group root pose cannot drift even with paired empty rows'
$duplicateGroupH=@($h|ForEach-Object {if($_ -match ' ITEM .*stage=0 .*id=43 '){$_.Replace("groupPresent=0 groupOccupied=0 groupSID='' groupSource='' groupInstance=''","groupPresent=1 groupOccupied=1 groupSID='group_a' groupSource='source_a' groupInstance='instance_a'").Replace('groupPos=0,0,0 groupRot=0,0,0,0','groupPos=1,2,3 groupRot=1,0,0,0')}else{$_}})
$duplicateGroupJ=@($j|ForEach-Object {if($_ -match ' ITEM .*stage=0 .*id=43 '){$_.Replace("groupPresent=0 groupOccupied=0 groupSID='' groupSource='' groupInstance=''","groupPresent=1 groupOccupied=1 groupSID='group_a' groupSource='source_a' groupInstance='instance_a'").Replace('groupPos=0,0,0 groupRot=0,0,0,0','groupPos=1,2,3 groupRot=1,0,0,0')}else{$_}})
Assert-EnvironmentGate $duplicateGroupH $duplicateGroupJ $false 'duplicate exact native source key cannot pass a complete region set'
$lostSlotH=@($h|Where-Object {$_ -notmatch ' ITEM .*stage=1 .*id=42 '}|ForEach-Object {if($_ -match ' SAMPLE .*stage=1 '){$_.Replace('count=2 nativeCount=2','count=1 nativeCount=1')}else{$_}})
$lostSlotJ=@($j|Where-Object {$_ -notmatch ' ITEM .*stage=1 .*id=42 '}|ForEach-Object {if($_ -match ' SAMPLE .*stage=1 '){$_.Replace('count=2 nativeCount=2','count=1 nativeCount=1')}else{$_}})
Assert-EnvironmentGate $lostSlotH $lostSlotJ $false 'removing the native slot row cannot masquerade as completed pickup'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace("groupInstance='instance_a'","groupInstance='replacement_a'")}else{$_}}) @($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=42 '){$_.Replace("groupInstance='instance_a'","groupInstance='replacement_a'")}else{$_}}) $false 'same slot ID with replacement native source key fails'
Assert-EnvironmentGate $hj $jj $false 'JOIN cannot submit the HOST mode pickup'
Assert-EnvironmentGate $h $j $false 'HOST cannot submit the JOIN mode pickup' -JoinPickup
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST -NoOp) @(New-EnvironmentEvidence JOIN -NoOp) $false 'accepted native submission with unchanged world and inventories is a no-op'
Assert-EnvironmentGate $h @() $false 'missing JOIN cannot pass'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch ' ITEM '}) $false 'catalog/ACK alone cannot prove native membership'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('protected=1','protected=0')}) $false 'unknown saved sentinel must be present'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('preserved=1','preserved=0')}) $false 'unknown sentinel mutation fails'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('world=99','world=98')}) $false 'stale world cannot pair'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('scope=4','scope=0')}) $false 'no admitted region scope fails'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace('world=99','world=98')}else{$_}}) @($j|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace('world=99','world=98')}else{$_}}) $false 'paired native AFTER observations in a different world cannot prove this pickup'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace('load=3','load=4')}else{$_}}) @($j|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace('load=7','load=8')}else{$_}}) $false 'paired native AFTER observations must retain the admitted pickup load'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('qty=2','qty=3')}) $false 'same digest cannot hide native quantity divergence'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('epoch=6','epoch=5')}) $false 'pickup must advance epoch'
Assert-EnvironmentGate @($h|Where-Object {$_ -notmatch ' PICKUP '}) $j $false 'static agreement is not pickup proof'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch 't=19000 '}) $false 'eight distinct native AFTER observations required on JOIN'
Assert-EnvironmentGate @($h|Where-Object {$_ -notmatch 't=19000 '}) $j $false 'one HOST snapshot cannot be reused to inflate eight pairs'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match 'stage=1 '){[regex]::Replace($_,'t=[0-9]+ ','t=12000 ')}else{$_}}) @($j|ForEach-Object {if($_ -match 'stage=1 '){[regex]::Replace($_,'t=[0-9]+ ','t=12000 ')}else{$_}}) $false 'repeated timestamp rows cannot manufacture eight real observations'
$legacy=@($h|Where-Object {$_ -notmatch ' PICKUP | INVENTORY '})+'SCENARIO ENVIRONMENT MUTATE side=HOST t=10000 world=99 load=3 scope=2 region=22,32 epoch=5 id=42 nativeRemoved=1'
Assert-EnvironmentGate $legacy @($j|Where-Object {$_ -notmatch ' INVENTORY '}) $false 'old MUTATE-only removal is never actual pickup proof'
foreach($kind in @('0','1','83')){
    $badH=@($h|ForEach-Object{if($_ -match ' ITEM '){$_.Replace('type=4 ',"type=$kind ")}else{$_}})
    $badJ=@($j|ForEach-Object{if($_ -match ' ITEM '){$_.Replace('type=4 ',"type=$kind ")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "paired building/character/group data kind $kind is not a world item"
    $badH=@($h|ForEach-Object{if($_ -match ' ITEM '){$_.Replace('hand=4,',"hand=$kind,")}elseif($_ -match ' PICKUP '){$_.Replace('sourceHand=4,',"sourceHand=$kind,")}else{$_}})
    $badJ=@($j|ForEach-Object{if($_ -match ' ITEM '){$_.Replace('hand=4,',"hand=$kind,")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "paired building/character/group native handle kind $kind is not a world item"
}
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' PICKUP '){$_.Replace('nativeSubmitted=1','nativeSubmitted=0')}else{$_}}) $j $false 'rejected native request fails'
foreach($change in @(@('sourceHand=4,2,3,4,5','sourceHand=4,2,3,4,6'),@('actorOwner=0','actorOwner=1'),@('actorKey=1,1,11,1,101','actorKey=1,9,99,9,909'),@('beforeUnits=3','beforeUnits=4'),@('qty=2','qty=1'),@('world=99','world=98'),@('load=3','load=2'),@('scope=2','scope=1'),@('epoch=5','epoch=4'),@('region=22,32','region=23,32'),@('id=42','id=43'),@('t=10000','t=4000'))){
    Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' PICKUP '){$_.Replace($change[0],$change[1])}else{$_}}) $j $false "request must match witnessed baseline: $($change[0])"
}
Assert-EnvironmentGate @($h|ForEach-Object {$_;if($_ -match ' PICKUP '){$_}}) $j $false 'duplicate native submissions fail'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch ' INVENTORY '}) $false 'world disappearance without inventory proof fails'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('complete=1','complete=0')}) $false 'partial inventory tree fails'
$missingActorH=@($h|Where-Object {$_ -notmatch ' (INVENTORY|INVROW) .*actorKey=1,3,33,3,303 '})
$missingActorJ=@($j|Where-Object {$_ -notmatch ' (INVENTORY|INVROW) .*actorKey=1,3,33,3,303 '})
Assert-EnvironmentGate $missingActorH $missingActorJ $false 'identical actor omissions on both replicas cannot evade the roster cardinality closure'
Assert-EnvironmentGate @($missingActorH|ForEach-Object {$_.Replace('actorCount=3','actorCount=2')}) @($missingActorJ|ForEach-Object {$_.Replace('actorCount=3','actorCount=2')}) $true 'a genuinely complete two-actor topology is valid without fixed characters per owner'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('rosterComplete=1','rosterComplete=0')}) $false 'unconfirmed claimed-actor roster cannot close inventories'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace('localId=1','localId=0')}) $false 'two roles cannot claim the same live local owner ID'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' PICKUP '){$_.Replace('localId=0','localId=1').Replace('actorOwner=0','actorOwner=1').Replace('actorKey=1,1,11,1,101','actorKey=1,2,22,2,202').Replace('beforeUnits=3','beforeUnits=11')}else{$_}}) $j $false 'a consistent peer-owned request cannot impersonate the requesting-side SAMPLE local ID'
Assert-EnvironmentGate $h @($j|ForEach-Object {$_;if($_ -match ' INVENTORY .*t=5000 .*actorOwner=0 '){$_}}) $false 'duplicate canonical inventory actor fails'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch ' INVENTORY .*actorOwner=0 '}) $false 'missing recipient fails'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '}) $false 'changed actor set fails'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 '){$_.Replace('actorKey=1,3,33,3,303','actorKey=1,4,44,4,404')}else{$_}}) @($j|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 '){$_.Replace('actorKey=1,3,33,3,303','actorKey=1,4,44,4,404')}else{$_}}) $false 'equal roster cardinality cannot hide a changed canonical actor across pickup'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' INVENTORY .*actorKey=1,3,33,3,303 '){$_.Replace('actorOwner=1','actorOwner=7')}else{$_}}) @($j|ForEach-Object {if($_ -match ' INVENTORY .*actorKey=1,3,33,3,303 '){$_.Replace('actorOwner=1','actorOwner=7')}else{$_}}) $false 'an unrelated third owner cannot replace a claimed actor in the two-native topology'
Assert-EnvironmentGate @($h|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 '){$_.Replace('id=42','id=43')}else{$_}}) @($j|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 '){$_.Replace('id=42','id=43')}else{$_}}) $false 'inventory evidence must remain latched to the exact selected world ID'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' INVENTORY '){$_.Replace('scope=4','scope=5')}else{$_}}) $false 'inventory from a different native scope fails'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5','qty=3')}else{$_}}) $false 'native submission and world absence do not prove recipient delta'
foreach($qty in @(3,4,6)){
    $badH=@($h|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5',"qty=$qty")}else{$_}})
    $badJ=@($j|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5',"qty=$qty")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "paired no-op/loss/duplicate recipient delta $qty"
}
$otherH=@($h|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}})
$otherJ=@($j|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}})
Assert-EnvironmentGate $otherH $otherJ $false 'duplicate units on a nonrecipient fail even when both replicas agree'
# Full checkpoints must detect changes invisible to the selected-food projection.
foreach($change in @(@("sid='kit'","sid='lost-kit'"),@('qty=1 quality=1 level=95','qty=2 quality=1 level=95'),@('quality=1','quality=2'),@('level=95','level=80'),@('equipped=1','equipped=0'),@('slot=0','slot=1'),@('locked=0','locked=1'),@('section=0','section=42'),@("manufacturer=''","manufacturer='changed'"),@("material=''","material='changed'"))){
    $badH=@($h|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='kit' "){$_.Replace($change[0],$change[1])}else{$_}})
    $badJ=@($j|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='kit' "){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "unrelated full inventory change fails even when both peers agree: $($change[0])"
}
foreach($qty in @(1,3)){
    $badH=@($h|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='copper' "){$_.Replace('qty=2',"qty=$qty")}else{$_}})
    $badJ=@($j|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='copper' "){$_.Replace('qty=2',"qty=$qty")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "unrelated container recipe quantity $qty cannot be lost or duplicated despite unchanged selected-recipe totals"
}
foreach($mutation in @('missing','duplicate','ordinal','self','cycle','absentParent','deepParent','actorHand','truncated','unterminated','unclaimed')){
    $bad=@($j|ForEach-Object {
        if($_ -match " INVROW .*stage=1 .*actorKey=1,1,11,1,101 .*ordinal=4 "){
            switch($mutation){
                missing {}
                duplicate {$_;$_}
                ordinal {$_.Replace('ordinal=4','ordinal=3')}
                self {$_.Replace('parentIdx=3','parentIdx=4')}
                cycle {$_.Replace('parentIdx=3','parentIdx=6')}
                absentParent {$_.Replace('parentIdx=3','parentIdx=7')}
                deepParent {$_.Replace('parentIdx=3','parentIdx=6')}
                actorHand {$_.Replace('hand=4,0,0,20,1104','hand=4,0,0,20,1201')}
                truncated {$_.Replace("sid='copper'","sid='$('x'*48)'")}
                unterminated {$_.Replace("sid='copper'","sid='copper")}
                unclaimed {$_.Replace('actorKey=1,1,11,1,101','actorKey=1,9,99,9,909')}
            }
        }elseif($mutation -ceq 'cycle' -and $_ -match " INVROW .*stage=1 .*actorKey=1,1,11,1,101 .*ordinal=6 "){
            $_.Replace('parentIdx=5','parentIdx=4')
        }else{$_}
    })
    Assert-EnvironmentGate $h $bad $false "malformed full actor checkpoint fails closed: $mutation"
}
foreach($change in @(@('inventoryCount=6','inventoryCount=0'),@('inventoryComplete=1','inventoryComplete=0'),@('inventoryConserved=1','inventoryConserved=0'))){
    Assert-EnvironmentGate $h @($j|ForEach-Object {$_.Replace($change[0],$change[1])}) $false "full checkpoint summary rejects $($change[0])"
}
$bagMovedH=@($h|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='copper' "){$_.Replace('parentIdx=3','parentIdx=5')}else{$_}})
$bagMovedJ=@($j|ForEach-Object {if($_ -match " INVROW .*stage=1 .*sid='copper' "){$_.Replace('parentIdx=3','parentIdx=5')}else{$_}})
Assert-EnvironmentGate $bagMovedH $bagMovedJ $false 'aggregate inventory units cannot hide moving contents between otherwise identical bags'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match " INVROW .*sid='kit' "){$_.Replace('level=95','level=80')}else{$_}}) $false 'paired inventories independently compare every full semantic row'
$failedAfter='SCENARIO ENVIRONMENT SAMPLE side=JOIN stage=1 t=11500 tick=11600 startTick=100 world=0 load=0 scope=0 region=22,32 epoch=0 ready=0'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE .*stage=0 '){$_;$failedAfter}else{$_}}) $false 'failed postbaseline capture cannot be skipped before eight later valid AFTER observations'
$initialFailure='SCENARIO ENVIRONMENT SAMPLE side=JOIN stage=0 t=0 tick=100 startTick=100 world=0 load=0 scope=0 region=22,32 epoch=0 ready=0'
Assert-EnvironmentGate $h (@($initialFailure)+$j) $true 'prebaseline waiting is not fabricated inventory evidence'
Assert-EnvironmentGate $h @(New-EnvironmentEvidence JOIN -Repack) $true 'full checkpoints tolerate cross-peer stack splitting, row reordering and remapped bag parent indices'
$reversedJ=@();$pendingRows=@()
foreach($line in $j){
    if($line -match ' INVROW '){$pendingRows+=,$line}
    elseif($line -match ' INVENTORY '){
        [array]::Reverse($pendingRows);$reversedJ+=$pendingRows;$pendingRows=@();$reversedJ+=,$line
    }else{$reversedJ+=,$line}
}
Assert-EnvironmentGate $h $reversedJ $true 'native entry ordinals rather than log arrival order define parent references'
$transient=@($j|Where-Object {$_ -match 'stage=0 t=5000 '}|ForEach-Object {
    $_.Replace('stage=0','stage=1').Replace('t=5000','t=11000').Replace('tick=5100','tick=11100').Replace('inventoryConserved=1','inventoryConserved=0')
})
Assert-EnvironmentGate $h @($j|ForEach-Object {$_;if($_ -match ' SAMPLE .*stage=0 '){$transient}}) $true 'complete old-epoch transient checkpoints are validated but never counted as completed AFTER proof'
$escapedH=@($h|ForEach-Object {$_.Replace("sid='food'","sid='f%27o%25%80od'")})
$escapedJ=@($j|ForEach-Object {$_.Replace("sid='food'","sid='f%27o%25%80od'")})
Assert-EnvironmentGate $escapedH $escapedJ $true 'quoted percent and nonASCII native metadata bytes retain exact pickup identity'
foreach($value in @('bad%','bad%GG','bad%00','bad%61')){
    Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' INVROW '){$_.Replace("manufacturer=''","manufacturer='$value'")}else{$_}}) $false "malformed native metadata encoding fails closed: $value"
}
$unpairedDamage=@($j|Where-Object {$_ -match 'stage=1 t=19000 '}|ForEach-Object {
    $line=$_.Replace('t=19000','t=30000').Replace('tick=19100','tick=30100')
    if($line -match " INVROW .*sid='kit' "){$line.Replace("sid='kit'","sid='lost-kit'")}else{$line}
})
Assert-EnvironmentGate $h ($j+$unpairedDamage) $false 'eight valid paired AFTER observations cannot hide a later unpaired damaged full checkpoint'
$unpairedWorld=@($j|Where-Object {$_ -match 'stage=1 t=19000 '}|ForEach-Object {$_.Replace('t=19000','t=30000').Replace('tick=19100','tick=30100')})
Assert-EnvironmentGate $h ($j+$unpairedWorld) $true 'an extra genuinely conserved unpaired world observation is allowed'
foreach($change in @(@("sid='food'","sid='lost-food'"),@('qty=3','qty=4'),@('quality=1','quality=2'),@('pos=1,2,3','pos=8,2,3'),@('rot=1,0,0,0','rot=0,1,0,0'),@("ownerSID=''","ownerSID='lost-owner'"))){
    $damaged=@($unpairedWorld|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $h ($j+$damaged) $false "an unpaired world checkpoint cannot hide unrelated damage: $($change[0])"
}
$unpairedLost=@($unpairedWorld|Where-Object {$_ -notmatch ' ITEM .*id=43 '}|ForEach-Object {if($_ -match ' SAMPLE '){$_.Replace('count=2 nativeCount=2','count=1 nativeCount=1')}else{$_}})
Assert-EnvironmentGate $h ($j+$unpairedLost) $false 'a complete unpaired checkpoint cannot lose an unrelated physical source'
foreach($change in @(@('groupRespawn=100','groupRespawn=101'),@('groupPos=1,2,3','groupPos=8,2,3'),@("groupInstance='instance_a'","groupInstance='replacement'"))){
    $damaged=@($unpairedWorld|ForEach-Object {if($_ -match ' ITEM .*id=42 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $h ($j+$damaged) $false "unpaired consumed group conservation retains $($change[0])"
}
$oldEpochDamage=@($transient|ForEach-Object {if($_ -match ' ITEM .*id=43 '){$_.Replace("sid='food'","sid='lost-food'")}else{$_}})
Assert-EnvironmentGate $h @($j|ForEach-Object {$_;if($_ -match ' SAMPLE .*stage=0 '){$oldEpochDamage}}) $false 'old-epoch transient world damage cannot be filtered out while waiting for consumption'
$rejected='SCENARIO ENVIRONMENT FIXTURE-REJECT side=JOIN phase=sample reason=native_region_capture_incomplete terminal=0 t=11500'
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' SAMPLE .*stage=0 '){$_;$rejected}else{$_}}) $false 'postbaseline failed capture without a SAMPLE cannot be skipped'
Assert-EnvironmentGate $h ($j+'SCENARIO ENVIRONMENT TERMINAL side=JOIN t=21000 pass=0 failed=1') $false 'a failed native terminal cannot be overridden by earlier conserved snapshots'
Assert-EnvironmentGate $h @($j|Where-Object {$_ -notmatch ' INVROW '}) $false 'missing rows never fabricate empty full inventory checkpoints'
Assert-EnvironmentGate $zeroH @($zeroJ|Where-Object {$_ -notmatch ' INVENTORY .*stage=0 .*actorOwner=0 '}) $false 'even an empty actor inventory requires its explicit zero-count checkpoint summary'
foreach($qty in @(1,5)){
    $extraH=@($h|ForEach-Object {if($_ -match ' ITEM .*stage=1 '){$_.Replace('qty=3',"qty=$qty")}else{$_}})
    $extraJ=@($j|ForEach-Object {if($_ -match ' ITEM .*stage=1 '){$_.Replace('qty=3',"qty=$qty")}else{$_}})
    Assert-EnvironmentGate $extraH $extraJ $false "world recipe loss/duplication $qty fails conservation despite correct recipient"
}
Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' ITEM '){$_.Replace('pos=1,2,3','pos=9,2,3')}else{$_}}) $false 'full pose agreement remains mandatory'
foreach($change in @(@("parent=''","parent='unrelated-building'"),@("ownerSID=''","ownerSID='unrelated-owner'"),@('ownerKey=0,0,0,0,0','ownerKey=1,9,99,9,909'),@('quality=1','quality=2'),@('locked=0','locked=1'))){
    Assert-EnvironmentGate $h @($j|ForEach-Object {if($_ -match ' ITEM '){$_.Replace($change[0],$change[1])}else{$_}}) $false "full native parent/owner/recipe equality remains mandatory: $($change[0])"
}
Assert-EnvironmentGate $h $j $false 'pickup alone cannot pass lifecycle' -Lifecycle
$hl=@(New-EnvironmentEvidence HOST HOST -Lifecycle);$jl=@(New-EnvironmentEvidence JOIN HOST -Lifecycle)
Assert-EnvironmentGate $hl $jl $true 'pickup plus fresh region reload and reconnect evidence' -Lifecycle
function New-PendingRebind([int]$Stage){
    $t=if($Stage -eq 3){81000}else{149000}
    $load=if($Stage -eq 3){7}else{8}
    $generation=if($Stage -eq 3){1}else{2}
    $name=if($Stage -eq 3){'protected_set_rebound_after_native_return'}else{'protected_set_rebound_after_native_reconnect'}
    $transition=if($Stage -eq 3){'native_unload_return'}else{'native_reconnect_new_load'}
    "SCENARIO ENVIRONMENT SENTINEL-REBIND side=JOIN transition=$transition world=99 oldLoad=7 load=$load oldGeneration=1 identityGeneration=$generation scope=5 epoch=6 digest=1234abcd protected=1 priorSetBijection=1 semanticStateUnchanged=1 censusClosed=1 oldHand=4,1,1,1,1 hand=4,2,2,2,2 oldSavedInput=1 savedInput=1 oldRawStateType=83 rawStateType=83 oldRawState='saved' oldRawSource='source' rawState='saved' rawSource='source' oldNativeInstance='old-instance' nativeInstance='new-instance' envAuthority=none"
    "SCENARIO ENVIRONMENT PHASE side=JOIN name=$name ok=1 t=$t"
    "SCENARIO ENVIRONMENT FIXTURE-REJECT side=JOIN phase=stabilize reason=rebound_full_set_awaiting_fresh_unchanged_sample terminal=0 t=$t"
    "SCENARIO ENVIRONMENT SAMPLE side=JOIN stage=$Stage t=$t tick=$($t+100) startTick=100 world=99 load=$load scope=5 region=22,32 room='reported-bar' roomSID='bar-building' epoch=6 count=2 nativeCount=2 ready=0 protected=1 preserved=0 digest=1234abcd nativeDigest=1234abcd localId=1 actorCount=3 rosterComplete=1 clock=10"
}
foreach($stage in @(3,4)){
    $pending=@(New-PendingRebind $stage)
    $withPending=@($jl|ForEach-Object {if($_ -match " ITEM .*stage=$stage " -and $_ -match 't=(82000|150000) .*id=42 '){$pending};$_})
    Assert-EnvironmentGate $hl $withPending $true "explicit same-time stage $stage full-set rebind waits for a fresh sample without masking failure" -Lifecycle
    foreach($mutation in @('phase','phaseName','phaseTime','stage','window','reason','rejectTime','rejectPhase','terminal','ready','failed','side','proof','proofScope','missingReject','missingPhase','missingProof')){
        $badPending=@($pending|ForEach-Object {
            if($mutation -eq 'missingReject' -and $_ -match ' FIXTURE-REJECT '){return}
            if($mutation -eq 'missingPhase' -and $_ -match ' PHASE '){return}
            if($mutation -eq 'missingProof' -and $_ -match ' SENTINEL-REBIND '){return}
            if($mutation -eq 'phase' -and $_ -match ' PHASE '){$_.Replace('ok=1','ok=0')}
            elseif($mutation -eq 'phaseName' -and $_ -match ' PHASE '){$_.Replace($(if($stage -eq 3){'after_native_return'}else{'after_native_reconnect'}),$(if($stage -eq 3){'after_native_reconnect'}else{'after_native_return'}))}
            elseif($mutation -eq 'phaseTime' -and $_ -match ' PHASE '){[regex]::Replace($_,' t=[0-9]+',' t=80001')}
            elseif($mutation -eq 'stage' -and $_ -match ' SAMPLE '){$_.Replace("stage=$stage",'stage=1')}
            elseif($mutation -eq 'window'){$_.Replace('t=81000','t=79000').Replace('tick=81100','tick=79100').Replace('t=149000','t=134000').Replace('tick=149100','tick=134100')}
            elseif($mutation -eq 'reason' -and $_ -match ' FIXTURE-REJECT '){$_.Replace('rebound_full_set_awaiting_fresh_unchanged_sample','native_region_capture_incomplete')}
            elseif($mutation -eq 'rejectTime' -and $_ -match ' FIXTURE-REJECT '){[regex]::Replace($_,' t=[0-9]+',' t=80001')}
            elseif($mutation -eq 'rejectPhase' -and $_ -match ' FIXTURE-REJECT '){$_.Replace('phase=stabilize','phase=sample')}
            elseif($mutation -eq 'terminal' -and $_ -match ' FIXTURE-REJECT '){$_.Replace('terminal=0','terminal=1')}
            elseif($mutation -eq 'ready' -and $_ -match ' SAMPLE '){$_.Replace('ready=0','ready=1')}
            elseif($mutation -eq 'failed' -and $_ -match ' SAMPLE '){"$_ failed=1"}
            elseif($mutation -eq 'side' -and $_ -match ' PHASE '){$_.Replace('side=JOIN','side=HOST')}
            elseif($mutation -eq 'proof' -and $_ -match ' SENTINEL-REBIND '){$_.Replace('priorSetBijection=1','priorSetBijection=0')}
            elseif($mutation -eq 'proofScope' -and $_ -match ' SENTINEL-REBIND '){$_.Replace('scope=5','scope=6')}
            else{$_}
        })
        $bad=@($jl|ForEach-Object {if($_ -match " ITEM .*stage=$stage " -and $_ -match 't=(82000|150000) .*id=42 '){$badPending};$_})
        Assert-EnvironmentGate $hl $bad $false "stage $stage pending rebind rejects mismatched $mutation evidence" -Lifecycle
    }
    Assert-EnvironmentGate $hl @($withPending|Where-Object {$_ -notmatch "stage=$stage t=$(if($stage -eq 3){89000}else{157000}) "}) $false "pending stage $stage rows never count as a complete lifecycle observation" -Lifecycle
    Assert-EnvironmentGate $hl ($withPending+'SCENARIO ENVIRONMENT TERMINAL side=JOIN t=180000 pass=0 failed=1') $false "a pending stage $stage rebind never masks the real failed lifecycle terminal" -Lifecycle
}
$awayWait='SCENARIO ENVIRONMENT SAMPLE side=JOIN stage=2 t=50000 tick=50100 startTick=100 world=0 load=0 scope=0 region=22,32 epoch=0 ready=0'
Assert-EnvironmentGate $hl @($jl|ForEach-Object {if($_ -match ' ITEM .*stage=3 .*t=82000 .*id=42 '){$awayWait};$_}) $true 'intentional native travel-away stage two may still wait without becoming a complete observation' -Lifecycle
Assert-EnvironmentGate $hl ($jl+'SCENARIO ENVIRONMENT FIXTURE-REJECT side=JOIN phase=protected reason=ground_census_fault terminal=0 t=160000') $false 'real postbaseline lifecycle protected capture errors remain fatal' -Lifecycle
$homeLifecycleH=@(New-EnvironmentEvidence HOST HOST -Lifecycle -HomeAnchor);$homeLifecycleJ=@(New-EnvironmentEvidence JOIN HOST -Lifecycle -HomeAnchor)
Assert-EnvironmentGate $homeLifecycleH $homeLifecycleJ $true 'nonzero native home parent remains valid through reload and reconnect' -Lifecycle
Assert-EnvironmentGate @($homeLifecycleH|ForEach-Object {if($_ -match ' ITEM .*stage=3 .*id=42 '){$_.Replace('parentPos=4,5,6','parentPos=4,5,7')}else{$_}}) @($homeLifecycleJ|ForEach-Object {if($_ -match ' ITEM .*stage=3 .*id=42 '){$_.Replace('parentPos=4,5,6','parentPos=4,5,7')}else{$_}}) $false 'paired reload cannot silently move the empty native home parent' -Lifecycle
Assert-EnvironmentGate $hl @($jl|Where-Object {$_ -notmatch 'name=native_region_unloaded'}) $false 'real unload phase remains required' -Lifecycle
Assert-EnvironmentGate $hl @($jl|ForEach-Object {$_.Replace('load=8','load=7')}) $false 'reconnect must change JOIN load generation' -Lifecycle
# Standalone original-save props have no group slot or respawn clock. Their
# exact physical source must disappear while every other object is unchanged.
$sh=@(New-EnvironmentEvidence HOST -Standalone);$sj=@(New-EnvironmentEvidence JOIN -Standalone)
Assert-EnvironmentGate $sh $sj $true 'authenticated standalone saved prop conserves units without inventing a native empty slot'
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST JOIN -Standalone) @(New-EnvironmentEvidence JOIN JOIN -Standalone) $true 'standalone ordinary JOIN pickup reaches only its exact claimed recipient' -JoinPickup
Assert-EnvironmentGate @(New-EnvironmentEvidence HOST HOST -Standalone -Lifecycle) @(New-EnvironmentEvidence JOIN HOST -Standalone -Lifecycle) $true 'standalone absence and conservation survive real lifecycle requirements' -Lifecycle
Assert-EnvironmentGate $sh $sj $false 'standalone pickup alone never satisfies lifecycle' -Lifecycle
foreach($change in @(@('loadedKnown=1','loadedKnown=0'),@("loadedInstance='saved-prop'","loadedInstance=''"),@('loadedPresent=1','loadedPresent=0'),@("loadedSource='zone.22.32.zone'","loadedSource=''"),@("room='reported-bar'","room='other-room'"),@("roomSID='bar-building'","roomSID='other-building'"))){
    $badH=@($sh|ForEach-Object {$_.Replace($change[0],$change[1])})
    $badJ=@($sj|ForEach-Object {$_.Replace($change[0],$change[1])})
    Assert-EnvironmentGate $badH $badJ $false "standalone source requires actual loaded provenance and reported room: $($change[0])"
}
foreach($change in @(@('sourceInstances=0','sourceInstances=1'),@('sourceInstances=0','sourceInstances=2'),@('sourceCensus=1','sourceCensus=0'),@('selectedId=42','selectedId=43'),@('sourceKind=standalone','sourceKind=group'),@('epoch=6','epoch=5'),@('scope=2','scope=8'),@('world=99','world=98'))){
    $badH=@($sh|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace($change[0],$change[1])}else{$_}})
    $badJ=@($sj|ForEach-Object {if($_ -match 'stage=1 '){$_.Replace($change[0],$change[1])}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "standalone AFTER rejects missing/duplicate/stale physical evidence: $($change[0])"
}
Assert-EnvironmentGate @($sh|ForEach-Object {[regex]::Replace($_,' sourceInstances=[0-9]+','')}) $sj $false 'standalone absence cannot be inferred from missing evidence'
Assert-EnvironmentGate $sh @($sj|Where-Object {$_ -notmatch 't=19000 '}) $false 'standalone still requires eight distinct complete paired snapshots'
foreach($change in @(@('sourceHand=4,2,3,4,5','sourceHand=4,2,3,4,6'),@('id=42','id=43'),@('qty=2','qty=1'),@('actorOwner=0','actorOwner=1'),@('epoch=5','epoch=4'))){
    Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' PICKUP '){$_.Replace($change[0],$change[1])}else{$_}}) $sj $false "standalone request must identify exact source, quantity, scope and owner: $($change[0])"
}
foreach($qty in @(3,4,6)){
    $badH=@($sh|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5',"qty=$qty")}else{$_}})
    $badJ=@($sj|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5',"qty=$qty")}else{$_}})
    Assert-EnvironmentGate $badH $badJ $false "standalone quantity loss/no-op/duplication delta $qty fails"
}
Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=43 '){$_.Replace('qty=3','qty=5')}else{$_}}) @($sj|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=43 '){$_.Replace('qty=3','qty=5')}else{$_}}) $false 'standalone disappearance cannot hide duplicate world units'
Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=43 '){$_.Replace('id=43','id=42')}else{$_}}) @($sj|ForEach-Object {if($_ -match ' ITEM .*stage=1 .*id=43 '){$_.Replace('id=43','id=42')}else{$_}}) $false 'wrong physical object disappearing cannot prove selected source consumption'
Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}}) @($sj|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}}) $false 'standalone nonrecipient duplication fails even with agreeing peers'
Assert-EnvironmentGate $sh @($sj|Where-Object {$_ -notmatch ' INVENTORY '}) $false 'standalone world absence without complete inventory is not pickup proof'
Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' SAMPLE .*stage=0 '){$_.Replace('sourceInstances=1','sourceInstances=2')}else{$_}}) $sj $false 'standalone baseline requires exactly one original physical source'
$unpairedStandalone=@($sj|Where-Object {$_ -match 'stage=1 t=19000 '}|ForEach-Object {$_.Replace('t=19000','t=30000').Replace('tick=19100','tick=30100')})
Assert-EnvironmentGate $sh ($sj+$unpairedStandalone) $true 'a complete unpaired standalone absence observation conserves the original saved source'
foreach($change in @(@('sourceInstances=0','sourceInstances=1'),@('sourceCensus=1','sourceCensus=0'))){
    Assert-EnvironmentGate $sh ($sj+@($unpairedStandalone|ForEach-Object {$_.Replace($change[0],$change[1])})) $false "unpaired standalone source conservation requires $($change[0])"
}
Assert-EnvironmentGate @($sh|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5','qty=3')}elseif($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}}) @($sj|ForEach-Object {if($_ -match ' INVENTORY .*stage=1 .*actorOwner=0 '){$_.Replace('qty=5','qty=3')}elseif($_ -match ' INVENTORY .*stage=1 .*actorKey=1,3,33,3,303 '){$_.Replace('qty=11','qty=13')}else{$_}}) $false 'standalone transfer to wrong actor fails even when total units conserve'
foreach($field in @('loadedLocalSource','loadedLocalInstance','loadedToken','loadedGeneration','loadedRevision')){
    $badH=@($sh|ForEach-Object {[regex]::Replace($_," $field=(?:'[^']*'|[^\s]+)",'')})
    Assert-EnvironmentGate $badH $sj $false "standalone requires exact local saved witness: $field"
}
Import-Module (Join-Path $PSScriptRoot '../CoopOracles.psm1') -Force
. (Join-Path $PSScriptRoot '../oracles/ProceduralBeds.ps1')
. (Join-Path $PSScriptRoot '../oracles/SevenSyncNative.ps1')
function New-CarryEvidence([string]$Side,[string]$Fixture){
    $identity='passenger=1,2,3,4,5 carrier=6,7,8,9,10 world=99 load=3'
    foreach($action in $(if($Side -eq 'owner'){@('exit')}else{@('pickup','placement')})){
        $t=if($action -eq 'exit'){42000}elseif($action -eq 'pickup'){16000}else{20000}
        "SCENARIO CARRYBED ACTION side=$Side ms=$t action=$action ok=1 $identity"
    }
    for($t=18000;$t -lt 19500;$t+=250){"SCENARIO CARRYBED side=$Side ms=$t $identity read=1 kind=0 furn=0,0,0,0,0 carried=1 failed=0 exactCarry=1 moved=0"}
    for($t=25000;$t -lt 40000;$t+=250){
        "SCENARIO CARRYBED side=$Side ms=$t $identity read=1 kind=1 furn=$Fixture carried=0 failed=0 exactCarry=0 moved=0"
        "SCENARIO CARRYBED FIXTURE side=$Side ms=$t world=99 load=3 descriptor=1 sid='sleeping-bag' pos=1,2,3 heading=0 floor=0 class=1 owner='' inside='' insidePos=0,0,0 town='hub' townPos=4,5,6"
    }
    for($t=47000;$t -le 52000;$t+=250){"SCENARIO CARRYBED side=$Side ms=$t $identity read=1 kind=0 furn=0,0,0,0,0 carried=0 failed=0 exactCarry=0 moved=1"}
    for($t=18000;$t -le 52000;$t+=250){
        "SCENARIO CARRYBED CLAIM side=$Side ms=$t passengerOwner=0 passengerCanonical=1,2,3,4,5 carrierOwner=1 carrierCanonical=6,7,8,9,10 world=99 load=3"
    }
}
$temp=Join-Path ([IO.Path]::GetTempPath()) ('SevenSyncOracle-'+[guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $temp)
try{
    $hostPath=Join-Path $temp 'host.log';$joinPath=Join-Path $temp 'join.log'
    function Assert-EnvironmentFileGate($H,$J,[string]$Gate,[string]$Want,[string]$Case){
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H));[IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Invoke-OneOracle -Id $Gate -HostLog $hostPath -JoinLog $joinPath)
        $result=@(Get-GateResults)[-1]
        if($result.status -cne $Want){throw "$Case expected $Want; got $($result.status): $($result.detail)"}
    }
    Assert-EnvironmentFileGate $h $j environment_items PASS 'HOST file consumer accepts actual pickup evidence'
    Assert-EnvironmentFileGate $hj $jj environment_items_join_pickup PASS 'JOIN file consumer accepts actual JOIN pickup evidence'
    Assert-EnvironmentFileGate $h $j environment_items_join_pickup FAIL 'JOIN file consumer rejects HOST-side actual pickup'
    Assert-EnvironmentFileGate $legacy $j environment_items FAIL 'HOST file consumer rejects direct removal even if native sets converge'
    Assert-EnvironmentFileGate $hl $jl environment_items_lifecycle PASS 'lifecycle file consumer retains actual pickup and fresh load requirements'
    function Assert-CarryGate($H,$J,[string]$Want,[string]$Case){
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H))
        [IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Test-CarryBedNative -HostFile $hostPath -JoinFile $joinPath)
        $gate=@(Get-GateResults)[-1]
        if($gate.status -ne $Want){throw "$Case expected $Want; got $($gate.status): $($gate.detail)"}
    }
    function New-AggroLossEvidence([string]$Role){
        $hostSide=$Role -ceq 'HOST'
        $own=if($hostSide){'1,1,11,1,101'}else{'1,20,220,20,2200'}
        $peer=if($hostSide){'1,2,22,2,202'}else{'1,10,110,10,1100'}
        $canon=if($hostSide){'1,1,11,1,101'}else{'1,2,22,2,202'}
        $peerCanon=if($hostSide){'1,2,22,2,202'}else{'1,1,11,1,101'}
        $npc=if($hostSide){'1,10,100,3,303'}else{'1,50,500,6,606'}
        $owner=if($hostSide){0}else{1};$peerOwner=1-$owner
        $s=[ordered]@{schema=1;case='mint_aggro_scope_loss';seq=0;role=$Role;event='';op='none';ok=1;reason='fixture';snapshot='current_tick';t=0;bootMs=0;bornMs=90000;admittedMs=100000;pinnedWorld=99;pinnedLoad=3;currentWorld=99;currentLoad=3;currentLocal=$owner;nativeLive=1;paired=1;peerWitness=1;ownOwner=$owner;own5=$own;ownCanon5=$canon;peerOwner=$peerOwner;peer5=$peer;peerCanon5=$peerCanon;npc5=$npc;npcCanon5='1,10,100,3,303';hostProbeMs=0;joinProbeMs=0;triggerAt=0;attemptMs=0;triggerResultMs=0;triggerAccepted=0;lossMs=0;nativeCalls=0;rejections=0;lost=0}
        function Emit-AggroLossRow([string]$Event,[long]$Boot,[hashtable]$Extra=@{}){
            ++$s.seq;if($Event -ceq 'native_begin'){++$s.nativeCalls}
            $f=[ordered]@{};foreach($key in $s.Keys){$f[$key]=$s[$key]}
            $f.event=$Event;$f.bootMs=$Boot;$f.t=$Boot-100000
            foreach($key in $Extra.Keys){$f[$key]=$Extra[$key]}
            ('['+([TimeSpan]::FromMilliseconds($Boot).ToString('hh\:mm\:ss\.fff'))+'] SCENARIO AGGRO_SCOPE_LOSS ')+(($f.GetEnumerator()|ForEach-Object {"$($_.Key)=$($_.Value)"}) -join ' ')
        }
        if($hostSide){
            'handshake: peer present id=1 (local id=0)'
        }else{
            '[net] peer connected id=1 (proto v83) - received WELCOME'
            'handshake: peer present id=0 (local id=1)'
        }
        Emit-AggroLossRow admitted 100000
        Emit-AggroLossRow native_begin 100001 @{op='tick_claimed_actors'}
        Emit-AggroLossRow actor_check 100001 @{op='queryClaimedActor';requestedOwner=$owner;requested5=$own;requestedCanon5=$canon;actualOwner=$owner;actualCanon5=$canon}
        Emit-AggroLossRow actor_check 100001 @{op='queryClaimedActor';requestedOwner=$peerOwner;requested5=$peer;requestedCanon5=$peerCanon;actualOwner=$peerOwner;actualCanon5=$peerCanon}
        Emit-AggroLossRow native_end 100002 @{op='tick_claimed_actors'}
        if($hostSide){
            Emit-AggroLossRow native_begin 108000 @{op='spawn_hostile_fixture'}
            Emit-AggroLossRow fixture 108001 @{op='spawn_hostile_fixture'}
            Emit-AggroLossRow native_end 108001 @{op='spawn_hostile_fixture'}
        }else{
            $s.hostProbeMs=108005
            Emit-AggroLossRow native_begin 108006 @{op='pick_minted_fixture'}
            Emit-AggroLossRow fixture_search 108007 @{op='pick_minted_fixture';reference5=$npc;searchRefs=1;searchCallbacks=1;searchUnrelated=0;searchTruncated=0}
            Emit-AggroLossRow native_end 108008 @{op='pick_minted_fixture'}
        }
        $probeAt=if($hostSide){108002}else{108010}
        Emit-AggroLossRow native_begin $probeAt @{op='npc_full5_combat_probe'}
        Emit-AggroLossRow native_end ($probeAt+1) @{op='npc_full5_combat_probe'}
        Emit-AggroLossRow native_probe ($probeAt+1) @{op='npc_full5_combat_probe';actual5=$npc;combatRead=1;combatValid=1;inCombat=0;modeActive=0}
        if($hostSide){$s.hostProbeMs=108005;$published=108005}else{$s.joinProbeMs=108020;$published=108020}
        Emit-AggroLossRow probe_published $published
        $s.hostProbeMs=108005;$s.joinProbeMs=108020
        Emit-AggroLossRow peer_probe 108025
        $s.triggerAt=111030
        Emit-AggroLossRow armed $(if($hostSide){108030}else{108035})
        if(-not$hostSide){
            Emit-AggroLossRow native_begin 111030 @{op='npc_full5_combat_probe'}
            Emit-AggroLossRow native_end 111031 @{op='npc_full5_combat_probe'}
            Emit-AggroLossRow native_probe 111032 @{op='npc_full5_combat_probe';actual5=$npc;combatRead=1;combatValid=1;inCombat=0;modeActive=0}
            $s.attemptMs=111033
            Emit-AggroLossRow trigger_attempt 111033 @{op='reconnectSession'}
            '[coop-ui] disconnect'
            '[net] NATIVE_DROP n=1 path=stop-request conn=123 player=0 reason=1000 role=join phase=5 members=3 world=99 load=3 localReady=1 peerReady=1 admitted=1 closed=0'
            '[coop-ui] connect: role=JOIN transport=udp peer=0 ownRanks={1} src=role'
            $s.triggerResultMs=111050;$s.triggerAccepted=1
            Emit-AggroLossRow trigger_result 111050 @{op='reconnectSession';snapshot='pre_callback'}
        }else{
            $s.attemptMs=111033;$s.triggerResultMs=111050;$s.triggerAccepted=1
            Emit-AggroLossRow await_loss 111033
            '[00:01:51.034] [net] NATIVE_DROP n=1 path=provider-disconnected conn=456 player=1 reason=1000 role=host phase=2 members=3 world=99 load=0 localReady=1 peerReady=1 admitted=1 closed=0 expectedWorld=99 expectedLoad=3'
        }
        $s.paired=0;$s.lossMs=if($hostSide){111060}else{111065};$s.lost=1
        Emit-AggroLossRow observed_loss $s.lossMs @{op='scenario_native_dispatch'}
        if($hostSide){
            # Real HOST can observe the provider departure before receipt arrival.
            '[00:01:51.060] handshake: peer left id=1'
            Emit-AggroLossRow trigger_receipt $s.lossMs @{op='reconnectSession'}
            'handshake: peer present id=1 (local id=0)'
        }else{
            '[00:01:51.066] [net] peer connected id=1 (proto v83) - received WELCOME'
            'handshake: peer present id=0 (local id=1)'
        }
        for($i=0;$i -le 6;$i++){++$s.rejections;Emit-AggroLossRow rejected ($s.lossMs+500*$i) @{op='scenario_native_dispatch'}}
        Emit-AggroLossRow expected_rejection ($s.lossMs+3000) @{op='scenario_native_dispatch';reason='real_post_admission_scope_loss'}
        'SCENARIO RESULT PASS'
    }
    function Assert-AggroLossGate($H,$J,[string]$Want,[string]$Case){
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H));[IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Test-NativeAggroScopeLoss -HostFile $hostPath -JoinFile $joinPath)
        $gate=@(Get-GateResults)[-1]
        if($gate.status -cne $Want){throw "$Case expected $Want; got $($gate.status): $($gate.detail)"}
        if($Want -ceq 'PASS' -and (-not$gate.metrics.ContainsKey('reconnectAdmissionProof') -or
            $gate.metrics.reconnectAdmissionProof -ne $false)){throw 'transport WELCOME must not certify completed native world readmission'}
    }
    $ha=@(New-AggroLossEvidence HOST);$ja=@(New-AggroLossEvidence JOIN)
    Assert-AggroLossGate $ha $ja PASS 'real paired loss with independent native probes and sustained guarded rejection'
    $afterLoss=$false
    $haFresh=@(foreach($line in $ha){
        if($line -match 'event=observed_loss '){$afterLoss=$true}
        if($afterLoss){$line.Replace('peer present id=1','peer present id=2')}else{$line}
    })
    $afterLoss=$false
    $jaFresh=@(foreach($line in $ja){
        if($line -match 'event=observed_loss '){$afterLoss=$true}
        if($afterLoss){$line.Replace('peer connected id=1','peer connected id=2').Replace('(local id=1)','(local id=2)').Replace('currentLocal=1','currentLocal=2')}else{$line}
    })
    Assert-AggroLossGate $haFresh $jaFresh PASS 'fresh transport slot2 may replace original slot1 while old native identity remains latched'
    Assert-AggroLossGate $haFresh $ja FAIL 'second WELCOME must match the new HOST member rather than an unrelated transport slot'
    Assert-AggroLossGate $ha $jaFresh FAIL 'new JOIN local slot must match HOST post-trigger membership'
    Assert-AggroLossGate $haFresh @($jaFresh|ForEach-Object {if($_ -match 'received WELCOME'){$_.Replace('peer connected id=2','peer connected id=4')}else{$_}}) FAIL 'new transport slot must remain within multiplayer member bounds'
    $hostShutdown='[00:01:55.000] [net] NATIVE_DROP n=1 path=stop-request conn=789 player=1 reason=1000 role=host'
    $joinShutdown='[00:01:55.000] [net] NATIVE_DROP n=1 path=stop-request conn=987 player=0 reason=1000 role=join'
    Assert-AggroLossGate @($ha+$hostShutdown) @($ja+$joinShutdown) PASS 'normal shutdown after the completed verdict cannot invalidate scoped evidence'
    Assert-AggroLossGate @($haFresh+$hostShutdown) @($jaFresh+$joinShutdown) PASS 'post-verdict shutdown also cannot invalidate legitimate fresh-slot transport'
    Assert-AggroLossGate $ha @() FAIL 'one surviving native role is not paired certification'
    Assert-AggroLossGate $ha @($ja|Where-Object {$_ -notmatch 'event=observed_loss '}) FAIL 'accepted callback alone never proves loss'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('paired=0','paired=1')}) FAIL 'loss must be recomputed from actual current scope'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('actual5=1,50,500,6,606','actual5=1,50,500,6,607')}) FAIL 'native pointer readback must match all five fields'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('npcCanon5=1,10,100,3,303','npcCanon5=1,10,100,3,304')}) FAIL 'nearby unrelated minted NPC is not the HOST fixture'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('combatValid=1','combatValid=0')}) FAIL 'unreadable native NPC is not a probe'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=trigger_result '){$_.Replace('triggerAccepted=1','triggerAccepted=0')}else{$_}}) FAIL 'rejected actual reconnect cannot pass'
    Assert-AggroLossGate $ha @($ja|Where-Object {$_ -notmatch 'NATIVE_DROP '}) FAIL 'receipt cannot substitute independent real network stop'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=observed_loss '){$_.Replace('snapshot=current_tick','snapshot=pre_callback')}else{$_}}) FAIL 'pre-callback scalar copy never proves actual loss'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=rejected '){$_.Replace('event=rejected','event=native_begin')}else{$_}}) FAIL 'continued native calls after loss fail closed'
    Assert-AggroLossGate $ha @($ja|Where-Object {$_ -notmatch 'event=actor_check '}) FAIL 'native fixture must have authenticated fresh participant guards'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=armed '){$_.Replace('hostProbeMs=108005','hostProbeMs=80000')}else{$_}}) FAIL 'stale receipt cannot arm current scope'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=rejected .*rejections=1 '){$_.Replace('nativeCalls=','nativeCalls=999 bogus=')}else{$_}}) FAIL 'unobserved native counter advance fails'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('event=fixture_search ','event=await_loss ')}) FAIL 'renaming the only native census binding cannot publish a proxy'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('reference5=1,50,500,6,606','reference5=1,50,500,6,607')}) FAIL 'nearest unrelated native reference cannot bind the published proxy'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=fixture_search '){$_.Replace('npc5=1,50,500,6,606','npc5=1,51,501,6,607').Replace('reference5=1,50,500,6,606','reference5=1,51,501,6,607')}else{$_}}) FAIL 'successful census body must be the body actually probed and published'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchRefs=1','searchRefs=0')}) FAIL 'zero native census cannot prove presence'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchCallbacks=1','searchCallbacks=2')}) FAIL 'callbacks cannot exceed enumerated native references'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchUnrelated=0','searchUnrelated=1')}) FAIL 'successful selected callback is not an unrelated candidate'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchTruncated=0','searchTruncated=2')}) FAIL 'census completeness marker must be boolean'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchTruncated=0','searchTruncated=1')}) PASS 'partial native census still proves an exact observed body, never absence'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchRefs=1','searchRefs=45').Replace('searchCallbacks=1','searchCallbacks=19').Replace('searchUnrelated=0','searchUnrelated=18')}) PASS 'live400 complete census can skip eighteen unrelated bodies before selecting the exact native fixture'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('searchRefs=1','searchRefs=512').Replace('searchCallbacks=1','searchCallbacks=19').Replace('searchUnrelated=0','searchUnrelated=18').Replace('searchTruncated=0','searchTruncated=1')}) PASS 'bounded partial census may select an exact native body without asserting absent bodies'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=fixture_search '){$_.Replace('npcCanon5=1,10,100,3,303','npcCanon5=1,10,100,3,304')}else{$_}}) FAIL 'census canonical binding must be the canonical body actually published'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=fixture_search '){$_.Replace('ok=1','ok=0').Replace('searchTruncated=0','searchTruncated=1')}else{$_}}) FAIL 'truncated unsuccessful census cannot arm from receipt alone'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'event=fixture_search '){$_.Replace('ok=1','ok=0')}else{$_}}) FAIL 'complete unsuccessful census also cannot publish an unobserved body'
    function Move-AggroRecord($Lines,[string]$Pattern,[string]$Before){
        $selected=-1
        for($i=0;$i -lt $Lines.Count;$i++){if($Lines[$i] -match $Pattern){$selected=$i}}
        if($selected -lt 0){throw "missing mutation record $Pattern"}
        for($i=0;$i -lt $Lines.Count;$i++){
            if($i -eq $selected){continue}
            if($Lines[$i] -match $Before){$Lines[$selected]}
            $Lines[$i]
        }
    }
    $earlyWelcome=@(Move-AggroRecord $ja 'received WELCOME' 'event=trigger_attempt ')
    Assert-AggroLossGate $ha $earlyWelcome FAIL 'two stale WELCOMEs before trigger do not prove reconnect'
    Assert-AggroLossGate @(Move-AggroRecord $ha 'peer left id=' 'event=admitted ') $ja FAIL 'historic HOST departure before admission is unrelated'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_;if($_ -match 'received WELCOME'){$_}}) FAIL 'duplicate WELCOME cannot inflate controlled admission evidence'
    Assert-AggroLossGate @($ha|ForEach-Object {$_;if($_ -match 'peer left id='){$_}}) $ja FAIL 'duplicate HOST departure is not one controlled trigger'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('peer connected id=1','peer connected id=2')}) FAIL 'unrelated assigned peer cannot impersonate original admission'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('world=99','world=98')}else{$_}}) FAIL 'network stop must bind original admitted world'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('load=3','load=2')}else{$_}}) FAIL 'network stop must bind original admitted load'
    Assert-AggroLossGate @($ha|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('player=1','player=2')}else{$_}}) $ja FAIL 'HOST must lose the original admitted peer'
    Assert-AggroLossGate @($ha|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('expectedLoad=3','expectedLoad=2')}else{$_}}) $ja FAIL 'HOST departure must match peer admitted load, not zero local send load'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('conn=123','conn=0')}else{$_}}) FAIL 'unknown connection is not actual admitted stop'
    Assert-AggroLossGate $ha @($ja|Where-Object {$_ -notmatch 'handshake: peer present'}) FAIL 'WELCOME and callback acceptance are not completed peer handshake'
    Assert-AggroLossGate $ha @($ja|Where-Object {$_ -notmatch '\[coop-ui\] connect:'}) FAIL 'disconnect echo without actual reconnect request cannot pass'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_;if($_ -match 'NATIVE_DROP '){$_}}) FAIL 'duplicate connection stop is not one actual callback'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_;if($_ -match 'handshake: peer present'){$_}}) FAIL 'duplicate handshake cannot stand in for controlled membership'
    Assert-AggroLossGate @(Move-AggroRecord $ha 'path=provider-disconnected' 'event=armed ') $ja FAIL 'stale HOST native departure cannot precede the actual trigger window'
    Assert-AggroLossGate $ha @(Move-AggroRecord $ja 'path=stop-request' 'event=trigger_attempt ') FAIL 'stale JOIN stop before actual callback cannot pass'
    Assert-AggroLossGate $ha @(Move-AggroRecord $ja 'received WELCOME' 'SCENARIO RESULT PASS') FAIL 'reconnection after the verdict cannot retroactively certify the rejection window'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'NATIVE_DROP '){$_.Replace('admitted=1','admitted=0')}else{$_}}) FAIL 'unadmitted network connection is not the original admitted session'
    Assert-AggroLossGate @($ha|ForEach-Object {if($_ -match 'path=provider-disconnected'){$_.Replace('[00:01:51.034]','[00:01:51.020]')}else{$_}}) $ja FAIL 'HOST departure just before actual attempt cannot hide inside a broad observation gap'
    Assert-AggroLossGate @($ha|ForEach-Object {if($_ -match 'peer left id='){$_.Replace('[00:01:51.060]','[00:01:50.000]')}else{$_}}) $ja FAIL 'stale HOST departure timestamp cannot be relabeled by causal line position'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {if($_ -match 'received WELCOME'){$_.Replace('[00:01:51.066]','[00:01:51.040]')}else{$_}}) FAIL 'old WELCOME timestamp cannot certify a new post-callback transport'
    $instantLoss=@($ja|ForEach-Object {if($_ -match 'event=(observed_loss|rejected|expected_rejection) '){[regex]::Replace([regex]::Replace($_,'bootMs=\d+','bootMs=114065'),' t=\d+',' t=14065')}else{$_}})
    Assert-AggroLossGate $ha $instantLoss FAIL 'backdated latch cannot turn simultaneous observations into three seconds'
    $flatRejections=@($ja|ForEach-Object {if($_ -match 'event=rejected '){[regex]::Replace([regex]::Replace($_,'bootMs=\d+','bootMs=112565'),' t=\d+',' t=12565')}else{$_}})
    Assert-AggroLossGate $ha $flatRejections FAIL 'rejection counters at one instant are not advancing native-free observations'
    Assert-AggroLossGate $ha @($ja|ForEach-Object {$_.Replace('lossMs=111065','lossMs=110065')}) FAIL 'latched loss timestamp must be the observed current tick'
    function New-MerchantBodyEvidence([string]$Role){
        $native=if($Role -eq 'HOST'){'1,2,3,4,5'}else{'1,20,30,40,50'}
        $gear=if($Role -eq 'HOST'){'2,2,3,6,7'}else{'2,20,30,60,70'}
        for($i=0;$i -lt 12;$i++){
            $ms=100000+$i*500
            "NATIVE_TX WATCH world=99 load=3 role=$Role extraction=0 sampleMs=$ms hand=$native sourceCanonical=1,2,3,4,5"
            "NATIVE_BODY SAMPLE world=99 load=3 role=$Role sampleMs=$ms hand=$native canonical=1,2,3,4,5 binding=1 bindingWorld=99 bindingLoad=3 readable=1 complete=1 truncated=0 count=1 scope=wornHeld"
            "NATIVE_BODY ITEM world=99 load=3 role=$Role sampleMs=$ms index=0 native=$gear slot=8 section=123 sid='shirt' type=3 qty=1 condition=10000 grade=2 material='cloth' manufacturer='' locked=0"
        }
    }
    function Assert-MerchantBodyGate($H,$J,[string]$Want,[string]$Case){
        # Empty pipeline input must truncate the previous successful role fixture.
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H))
        [IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Test-NativeMerchantBody -HostFile $hostPath -JoinFile $joinPath)
        $gate=@(Get-GateResults)[-1]
        if($gate.status -ne $Want){throw "$Case expected $Want; got $($gate.status): $($gate.detail)"}
    }
    $hb=@(New-MerchantBodyEvidence HOST);$jb=@(New-MerchantBodyEvidence JOIN)
    Assert-MerchantBodyGate $hb $jb PASS 'actual same canonical subject and exact readable body multiset'
    Assert-MerchantBodyGate $hb @() FAIL 'missing body role fails independently'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace("sid='shirt'","sid='pants'")}) FAIL 'merchant stock equality cannot hide unequal body'
    Assert-MerchantBodyGate $hb @($jb|Where-Object {$_ -notmatch 'NATIVE_BODY ITEM'}) FAIL 'missing native gear row fails'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace('truncated=0','truncated=1')}) FAIL 'bounded/truncated capture never passes'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace('complete=1','complete=0')}) FAIL 'missing source getter never passes'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace('readable=1','readable=0')}) FAIL 'native unreadability never passes'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace('world=99','world=98')}) FAIL 'wrong admitted world cannot pair'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_.Replace('canonical=1,2,3,4,5','canonical=1,2,3,4,6')}) FAIL 'same template is not the selected merchant'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {$_;if($_ -match 'NATIVE_BODY ITEM'){$_}}) FAIL 'duplicate native identity cannot inflate multiset'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {if($_ -match 'NATIVE_BODY SAMPLE'){$_.Replace('count=1','count=2')}else{$_};if($_ -match 'NATIVE_BODY ITEM'){$_.Replace('index=0','index=1')}}) FAIL 'distinct indices cannot disguise duplicate native gear'
    Assert-MerchantBodyGate @($hb|Where-Object {$_ -notmatch 'NATIVE_TX WATCH'}) $jb FAIL 'body must bind actual selected trade subject'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {if($_ -match 'NATIVE_BODY'){$_.Replace('load=3','load=4')}else{$_}}) FAIL 'stale local load cannot bind current selection'
    Assert-MerchantBodyGate @($hb|Where-Object {$_ -notmatch 'NATIVE_BODY ITEM'}|ForEach-Object {$_.Replace('count=1','count=0')}) @($jb|Where-Object {$_ -notmatch 'NATIVE_BODY ITEM'}|ForEach-Object {$_.Replace('count=1','count=0')}) FAIL 'empty observations do not certify merchant clothing'
    Assert-MerchantBodyGate @($hb|ForEach-Object {$_.Replace('type=3','type=2')}) @($jb|ForEach-Object {$_.Replace('type=3','type=2')}) FAIL 'weapon-only agreement leaves worn garment fixture unexercised'
    Assert-MerchantBodyGate @($hb|Where-Object {$_ -match 'sampleMs=100000 '}) $jb FAIL 'one HOST snapshot cannot satisfy sustained JOIN observations'
    function Add-SecondBodyItem($Lines){
        foreach($line in $Lines){
            if($line -match 'NATIVE_BODY SAMPLE'){$line.Replace('count=1','count=2')}else{$line}
            if($line -match 'NATIVE_BODY ITEM'){$line.Replace('index=0','index=1').Replace(',6,7 ', ',8,9 ').Replace(',60,70 ', ',80,90 ')}
        }
    }
    $hb2=@(Add-SecondBodyItem $hb);$jb2=@(Add-SecondBodyItem $jb)
    Assert-MerchantBodyGate $hb2 $jb2 PASS 'distinct physical gear of the same template preserves native multiplicity'
    Assert-MerchantBodyGate $hb2 $jb FAIL 'same-template native multiplicity is part of body parity'
    # A native shop checkpoint can be pending while its authenticated actor
    # binding and physical body remain independently current/readable.
    $pending=@($jb|ForEach-Object {if($_ -match 'NATIVE_TX WATCH'){$_.Replace('sourceCanonical=1,2,3,4,5','sourceCanonical=0,0,0,0,0')+' complete=0'}else{$_}})
    Assert-MerchantBodyGate $hb $pending PASS 'pending stock is not missing physical clothing when independent live binding proves identity'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {$_.Replace('binding=1','binding=0')}) FAIL 'unknown live binding cannot reuse an earlier body identity'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {$_.Replace('bindingWorld=99','bindingWorld=98')}) FAIL 'stale body binding world cannot certify pending stock'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {$_.Replace('bindingLoad=3','bindingLoad=2')}) FAIL 'stale body binding load cannot certify pending stock'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {$_.Replace('binding=1 bindingWorld=99 bindingLoad=3 ','')}) FAIL 'unknown TX canonical requires explicit independent binding, not shared-save fallback'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {$_.Replace('canonical=1,2,3,4,5','canonical=1,2,3,4,6')}) FAIL 'live body binding must still pair the same canonical merchant'
    Assert-MerchantBodyGate $hb @($jb|ForEach-Object {if($_ -match 'NATIVE_TX WATCH'){$_.Replace('sourceCanonical=1,2,3,4,5','sourceCanonical=1,2,3,4,6')}else{$_}}) FAIL 'any available stock canonical must agree with independent body binding'
    Assert-MerchantBodyGate $hb @($pending|ForEach-Object {if($_ -match 'NATIVE_BODY SAMPLE'){$_.Replace('count=1','count=0')}elseif($_ -notmatch 'NATIVE_BODY ITEM'){$_}}) FAIL 'pending stock and live identity cannot hide actual missing physical garments'
    $hc=@(New-CarryEvidence owner '4,3,2,1,9');$jc=@(New-CarryEvidence carrier '9,8,7,6,5')
    Assert-CarryGate $hc $jc PASS 'native fixture handles differ but canonical descriptor agrees'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace('passenger=1,2,3,4,5','passenger=9,2,3,4,6')}) PASS 'peer-local native handles may differ while admitted canonical actor agrees'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace("pos=1,2,3 ","pos=8,2,3 ")}) FAIL 'same sleeping bag template at different position cannot pass'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace('exactCarry=1','exactCarry=0')}) FAIL 'bed occupancy alone does not prove actual cross-owner carry'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace('passengerCanonical=1,2,3,4,5','passengerCanonical=1,2,3,4,6')}) FAIL 'canonical serial reuse cannot impersonate passenger'
    Assert-CarryGate @($hc|ForEach-Object {$_.Replace('moved=1','moved=0')}) $jc FAIL 'voluntary owner exit requires actual movement'
    Assert-CarryGate $hc @($jc|Where-Object {$_ -notmatch 'action=placement'}) FAIL 'native one-shot placement must exist'
    Assert-CarryGate $hc @($jc|Where-Object {$_ -notmatch 'ms=3[0-9][0-9][0-9][0-9]'}) FAIL 'sample gap cannot count as sustained occupancy'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace('passengerOwner=0','passengerOwner=1')}) FAIL 'separate squad tabs are not authenticated ownership claims'
    Assert-CarryGate $hc @($jc|ForEach-Object {$_.Replace('world=99','world=98')}) FAIL 'stale world cannot prove current carry occupancy'
    function New-TransactionEvidence([string]$Role,[switch]$Extraction,[switch]$SingleStock){
        $actor=if($Role -eq 'HOST'){'1,2,3,4,5'}else{'6,7,8,9,10'}
        $peer=if($Role -eq 'HOST'){'6,7,8,9,10'}else{'1,2,3,4,5'}
        $owner=if($Role -eq 'HOST'){0}else{1};$peerOwner=1-$owner
        for($t=0;$t -le 90000;$t+=500){
            $stock=10;$hu=1;$ju=2;$wallet=100;$revision=1
            if($t -ge 5000){$stock=8;$hu=3;$wallet=80;$revision=2}
            if($t -ge 6000){$stock=10;$hu=1;$wallet=90;$revision=3}
            if($t -ge 30000){$stock=8;$ju=4;$wallet=70;$revision=4}
            if($t -ge 31000){$stock=10;$ju=2;$wallet=80;$revision=5}
            $extractionFlag=0;$output=-1
            if($Extraction){
                $extractionFlag=1;$stock=10;$hu=1;$ju=2;$wallet=100;$revision=1
                if($t -ge 5000){$stock=8;$hu=3;$revision=2}
                if($t -ge 30000){$stock=6;$ju=4;$revision=3}
                $output=0
                if($SingleStock){
                    $stock=2;$hu=1;$ju=2;$wallet=100;$revision=1
                    if($t -ge 5000){$stock=0;$hu=3;$revision=2}
                }
            }
            $units=if($Role -eq 'HOST'){$hu}else{$ju};$peerUnits=if($Role -eq 'HOST'){$ju}else{$hu}
            $at=if($Role -eq 'HOST'){5000}else{30000};$done=$at+1000
            $step=if($t -lt $at){0}elseif($t -lt $done){1}else{3}
            $invoked=if($step){1}else{0}
            $attempted=if($step){1}else{0}
            if($SingleStock -and $Role -eq 'JOIN'){$invoked=0}
            $nativeHand=if($Role -eq 'HOST'){'4,4,4,4,4'}else{'4,4,4,40,400'}
            if($Role -eq 'JOIN'){$revision+=100}
            $sampleMs=100000+$t
            "NATIVE_TX WATCH world=99 load=3 role=$Role extraction=$extractionFlag t=$t sampleMs=$sampleMs preparedAt=0 step=$step attempted=$attempted invoked=$invoked hand=$nativeHand sourceCanonical=4,4,4,4,4 actor=$actor sid=food qty=2 peerActor=$peer peerUnits=$peerUnits peerHash=$peerUnits actorOwner=$owner actorCanonical=$actor peerOwner=$peerOwner peerCanonical=$peer revision=$revision hash=$stock actorHash=$units stock=$stock actorUnits=$units wallet=$wallet output=$output complete=1"
        }
    }
    function Assert-TransactionGate($H,$J,[string]$Want,[string]$Case,[switch]$Extraction,[switch]$Race){
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H))
        [IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Test-NativeTransactionWatch -HostFile $hostPath -JoinFile $joinPath -Extraction:$Extraction -Race:$Race)
        $gate=@(Get-GateResults)[-1]
        if($gate.status -ne $Want){throw "$Case expected $Want; got $($gate.status): $($gate.detail)"}
    }
    $ht=@(New-TransactionEvidence HOST);$jt=@(New-TransactionEvidence JOIN)
    Assert-TransactionGate $ht $jt PASS 'both native buy/debit/sale/credit arcs converge at source and both actors'
    $joinPreCall=@($jt|ForEach-Object {
        $f=ConvertFrom-EnvironmentFields $_
        if($f.t -eq '30000'){
            $_.Replace('step=1','step=0').Replace('attempted=1','attempted=0').Replace('invoked=1','invoked=0').Replace('stock=8','stock=10').Replace('hash=8','hash=10').Replace('actorUnits=4','actorUnits=2').Replace('actorHash=4','actorHash=2').Replace('wallet=70','wallet=90').Replace('revision=104','revision=103')
        }else{$_}
    })
    Assert-TransactionGate $ht $joinPreCall PASS 'HOST completion window ends at the actual JOIN pre-call sample, not its later attempted observation'
    $hostLost=@($ht|ForEach-Object {if((ConvertFrom-EnvironmentFields $_).t -eq '20000'){$_.Replace('stock=10','stock=9').Replace('hash=10','hash=9')}else{$_}})
    $joinLost=@($joinPreCall|ForEach-Object {if((ConvertFrom-EnvironmentFields $_).t -eq '20000'){$_.Replace('stock=10','stock=9').Replace('hash=10','hash=9')}else{$_}})
    Assert-TransactionGate $hostLost $joinLost FAIL 'a real conserved-stock loss before the next participant acts still fails'
    $walletDiverged=@($jt|ForEach-Object {$f=ConvertFrom-EnvironmentFields $_;$_.Replace("wallet=$($f.wallet)","wallet=$([long]$f.wallet+1)")})
    Assert-TransactionGate $ht $walletDiverged FAIL 'equal goods cannot certify different native shared wallets'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('world=99','world=98')}) FAIL 'stale native transaction world'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('complete=1','complete=0')}) FAIL 'partial native inventory cannot prove conserved transfer'
    Assert-TransactionGate @($ht|ForEach-Object {$_.Replace('wallet=80','wallet=100')}) @($jt|ForEach-Object {$_.Replace('wallet=80','wallet=100')}) FAIL 'stock decrease alone without native HOST payment'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('step=1','step=0')}) FAIL 'local completion flag cannot replace paired observed before and debit'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('peerHash=3','peerHash=99')}) FAIL 'source convergence cannot hide peer actor contents divergence'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('sourceCanonical=4,4,4,4,4','sourceCanonical=4,4,4,4,5')}) FAIL 'same template in another canonical source is not shared stock'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('load=3','load=4')}) FAIL 'another admitted load cannot certify the current transaction'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('preparedAt=0','preparedAt=broken')}) FAIL 'malformed native timing evidence fails the gate without crashing the runner'
    Assert-TransactionGate $ht @($jt|ForEach-Object {$_.Replace('revision=101','revision=999999999999999999999999')}) FAIL 'overflowed native revision is invalid evidence, not a runner exception'
    $he=@(New-TransactionEvidence HOST -Extraction);$je=@(New-TransactionEvidence JOIN -Extraction)
    Assert-TransactionGate $he $je PASS 'two actual conserved native output pickups converge with unchanged wallet' -Extraction
    Assert-TransactionGate $he @($je|ForEach-Object {$_.Replace('actorUnits=4','actorUnits=2')}) FAIL 'output decrease without actual JOIN resource grant is not extraction proof' -Extraction
    Assert-TransactionGate $he @($je|ForEach-Object {$_.Replace('output=0','output=0.2')}) FAIL 'native production progress must converge too' -Extraction
    $hs=@(New-TransactionEvidence HOST -Extraction -SingleStock)
    $js=@(New-TransactionEvidence JOIN -Extraction -SingleStock)
    Assert-TransactionGate $hs $js PASS 'one physical stack has one native winner; a stale JOIN retry grants nothing' -Extraction
    $earlierArmedJoin=@($js|ForEach-Object {
        $fields=ConvertFrom-EnvironmentFields $_
        $_.Replace(" t=$($fields.t) "," t=$([long]$fields.t+20000) ").Replace('preparedAt=0','preparedAt=20000')
    })
    Assert-TransactionGate $hs $earlierArmedJoin PASS 'different scenario arm times must pair observations at the same monotonic sample time' -Extraction
    Assert-TransactionGate $hs @($js|ForEach-Object {$_.Replace('sampleMs=100000','sampleMs=broken')}) FAIL 'malformed shared sample time is not usable native evidence' -Extraction
    Assert-TransactionGate $hs @($js|ForEach-Object {$_.Replace('sampleMs=100500','sampleMs=99999')}) FAIL 'native shared sample time cannot regress' -Extraction
    Assert-TransactionGate $hs @($js|ForEach-Object {$_.Replace('attempted=1','attempted=0')}) FAIL 'matching empty stock alone is not an attempted stale pickup' -Extraction
    $hostDuplicate=@($hs|ForEach-Object {
        if([long](ConvertFrom-EnvironmentFields $_).t -ge 30000){$_.Replace('peerUnits=2','peerUnits=4').Replace('peerHash=2','peerHash=4')}else{$_}
    })
    $joinDuplicate=@($js|ForEach-Object {
        if([long](ConvertFrom-EnvironmentFields $_).t -ge 30000){$_.Replace('actorUnits=2','actorUnits=4').Replace('actorHash=2','actorHash=4')}else{$_}
    })
    Assert-TransactionGate $hostDuplicate $joinDuplicate FAIL 'even paired matching inventories cannot certify two grants from one physical stack' -Extraction
    function New-RaceEvidence([string]$Role,[string]$Winner='HOST',[switch]$Duplicate,[switch]$Lost){
        foreach($line in New-TransactionEvidence $Role -Extraction -SingleStock){
            $f=ConvertFrom-EnvironmentFields $line
            $t=[long]$f.t
            $hu=1;$ju=2
            if($t -ge 5000){
                if(-not $Lost){
                    if($Winner -eq 'HOST' -or $Duplicate){$hu+=2}
                    if($Winner -eq 'JOIN' -or $Duplicate){$ju+=2}
                }
            }
            $units=if($Role -eq 'HOST'){$hu}else{$ju}
            $peer=if($Role -eq 'HOST'){$ju}else{$hu}
            $step=if($t -lt 5000){0}elseif($t -lt 6000){1}else{3}
            $attempt=if($step){1}else{0}
            $invoked=if($Role -eq $Winner -and $step){1}else{0}
            $line=$line -replace ' actorUnits=\d+', " actorUnits=$units" -replace ' actorHash=\d+', " actorHash=$units"
            $line=$line -replace ' peerUnits=\d+', " peerUnits=$peer" -replace ' peerHash=\d+', " peerHash=$peer"
            $line=$line -replace ' step=\d+', " step=$step" -replace ' attempted=\d+', " attempted=$attempt" -replace ' invoked=\d+', " invoked=$invoked"
            "$line race=1 takeAt=105000"
        }
        $hostRole=if($Role -eq 'HOST'){1}else{0}
        "NATIVE_TX ACTION host=$hostRole attempted=1 returned=1 stock=2 actor=0 peer=0 sampleMs=105000"
    }
    $hr=@(New-RaceEvidence HOST);$jr=@(New-RaceEvidence JOIN)
    Assert-TransactionGate $hr $jr PASS 'simultaneous real attempts have one HOST winner with conserved endpoints' -Extraction -Race
    Assert-TransactionGate @(New-RaceEvidence HOST JOIN) @(New-RaceEvidence JOIN JOIN) PASS 'simultaneous extraction may have JOIN as the sole winner' -Extraction -Race
    Assert-TransactionGate @(New-RaceEvidence HOST -Duplicate) @(New-RaceEvidence JOIN -Duplicate) FAIL 'matching paired endpoints cannot hide two grants from one contested stack' -Extraction -Race
    Assert-TransactionGate @(New-RaceEvidence HOST -Lost) @(New-RaceEvidence JOIN -Lost) FAIL 'matching empty source cannot hide a missing contested stack' -Extraction -Race
    Assert-TransactionGate $hr @($jr|Where-Object {$_ -notmatch 'NATIVE_TX ACTION'}) FAIL 'both actual native attempts must be observed' -Extraction -Race
    Assert-TransactionGate $hr @($jr|ForEach-Object {if($_ -match 'NATIVE_TX ACTION'){$_.Replace('sampleMs=105000','sampleMs=106000')}else{$_}}) FAIL 'widely separated attempts are not a simultaneous contention test' -Extraction -Race
    Assert-TransactionGate $hr @($jr|ForEach-Object {$_.Replace('takeAt=105000','takeAt=105001')}) FAIL 'participants must use the exact same contention deadline' -Extraction -Race
    # Hand-checked real-state fixture: first unlock after the old 60s boundary,
    # second after 120s; peer elapsed clocks differ, shared sample clock does not.
    function New-LockEvidence([int]$HostRole,[int]$FirstUnlock=65000,[int]$SecondUnlock=160000,[string]$LocalTarget='1.2.3.4.5',[string]$CanonicalTarget='10.20.30.40.50'){
        "CRIT LOCK ANCHOR host=$HostRole have=1 containers=1 hand=$LocalTarget"
        "CRIT LOCK CHEST host=$HostRole hand=$LocalTarget class=2 complete=1 pos=1,2,3 sid='chest' name='native fixture'"
        $relockAt=$FirstUnlock+20000;$pick2At=$relockAt+10000
        for($clock=0;$clock -le $SecondUnlock+30000;$clock+=500){
            $delay=if($HostRole -eq 1){0}else{1000}
            $epoch=if($clock -lt $FirstUnlock+$delay){0}elseif($clock -lt $relockAt+$delay){1}elseif($clock -lt $SecondUnlock+$delay){2}else{3}
            $locked=if($epoch -eq 0 -or $epoch -eq 2){1}else{0}
            $phase=if($epoch -eq 0){'pick1'}elseif($epoch -eq 1){'hold1'}elseif($epoch -eq 2){'pick2'}else{'final'}
            $t=$clock+$(if($HostRole -eq 1){0}else{7000})
            $sampleMs=1000000+$clock
            $order=if($HostRole -eq 0){'0/0'}elseif($clock -lt 10000){'0/0'}elseif($clock -lt $pick2At){'1/0'}else{'1/1'}
            $task=if($HostRole -eq 1 -and (($clock -ge 10000 -and $clock -lt $FirstUnlock) -or ($clock -ge $pick2At -and $clock -lt $SecondUnlock))){76}else{1}
            $subject=if($task -eq 76){$LocalTarget}else{'0.0.0.0.0'}
            "CRIT LOCK host=$HostRole t=$t locked=$locked epoch=$epoch phase=$phase sampleMs=$sampleMs world=99 load=3 ready=1"
            "CRIT LOCK NATIVE host=$HostRole t=$t order=$order task=$task subject5=$subject target5=$LocalTarget rootBound=1 canonical5=$CanonicalTarget"
            "CRIT LOCK ACTOR host=$HostRole t=$t hand=9.8.7.6.5 canonical=9.8.7.6.5 owner=0 owned=1 resolved=1 prepared=$HostRole stat=37 skill=100.000 body=1 stealth=1"
            "CRIT LOCK FIXTURE host=$HostRole t=$t ready=1 ownership=1 staged2=1 target=$LocalTarget parent=0.0.0.2.9 chestOwner='player' parentOwner='player'"
        }
        if($HostRole -eq 1){
            "CRIT LOCK ACTION host=1 t=10000 sampleMs=1010000 kind=pick1 ok=1 target=$LocalTarget actor=9.8.7.6.5 owner=0"
            "CRIT LOCK ACTION host=1 t=$relockAt sampleMs=$(1000000+$relockAt) kind=relock ok=1 target=$LocalTarget actor=9.8.7.6.5 owner=0"
            "CRIT LOCK ACTION host=1 t=$pick2At sampleMs=$(1000000+$pick2At) kind=pick2 ok=1 target=$LocalTarget actor=9.8.7.6.5 owner=0"
        }
    }
    function Assert-LockGate($H,$J,[string]$Want,[string]$Case){
        [IO.File]::WriteAllLines($hostPath,[string[]]@($H))
        [IO.File]::WriteAllLines($joinPath,[string[]]@($J))
        Reset-GateResults
        [void](Test-ChestLockNative -HostFile $hostPath -JoinFile $joinPath)
        $gate=@(Get-GateResults)[-1]
        if($gate.status -ne $Want){throw "$Case expected $Want; got $($gate.status): $($gate.detail)"}
    }
    $hl=@(New-LockEvidence 1);$jl=@(New-LockEvidence 0)
    Assert-LockGate $hl $jl PASS 'late genuine unlocks and sustained ordered peer states do not depend on identical elapsed clocks'
    foreach($canonical in '11.20.30.40.50','10.21.30.40.50','10.20.31.40.50','10.20.30.41.50','10.20.30.40.51'){
        Assert-LockGate $hl @(New-LockEvidence 0 -CanonicalTarget $canonical) FAIL "equal local handles cannot hide a different full canonical chest: $canonical"
    }
    foreach($missing in 'rootBound=1 ','canonical5=10.20.30.40.50'){
        Assert-LockGate @($hl|ForEach-Object {$_.Replace($missing,'')}) $jl FAIL "HOST native root evidence is mandatory: $missing"
        Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace($missing,'')}) FAIL "JOIN native root evidence is mandatory: $missing"
    }
    # One bad contemporaneous sample in any accepted epoch invalidates the run.
    foreach($clock in 5000,70000,90000,170000){
        Assert-LockGate @($hl|ForEach-Object {
            if($_ -match " LOCK NATIVE host=1 t=$clock "){$_.Replace('canonical5=10.20.30.40.50','')}else{$_}
        }) $jl FAIL "a missing canonical root at native epoch sample $clock cannot hide among valid rows"
        Assert-LockGate @($hl|ForEach-Object {
            if($_ -match " LOCK NATIVE host=1 t=$clock "){$_.Replace('rootBound=1','rootBound=0')}else{$_}
        }) $jl FAIL "an unbound canonical root at native epoch sample $clock cannot hide among valid rows"
        $changedHost=@($hl|ForEach-Object {
            if($_ -match " LOCK NATIVE host=1 t=$clock "){$_.Replace('canonical5=10.20.30.40.50','canonical5=10.20.30.40.51')}else{$_}
        })
        $joinTime=$clock+7000
        $changedJoin=@($jl|ForEach-Object {
            if($_ -match " LOCK NATIVE host=0 t=$joinTime "){$_.Replace('canonical5=10.20.30.40.50','canonical5=10.20.30.40.51')}else{$_}
        })
        Assert-LockGate $changedHost $changedJoin FAIL "paired agreement cannot hide a transient canonical root change at native epoch sample $clock"
    }
    foreach($canonical in '0.0.0.0.0','10.20.30.40','10.20.30.40.50.60','10.20.30.40.-1','10.20.30.40.4294967296'){
        Assert-LockGate @(New-LockEvidence 1 -CanonicalTarget $canonical) @(New-LockEvidence 0 -CanonicalTarget $canonical) FAIL "matching malformed or null canonical roots are not authenticated full handles: $canonical"
    }
    Assert-LockGate @(New-LockEvidence 1 -CanonicalTarget '4294967295.20.30.40.50') @(New-LockEvidence 0 -CanonicalTarget '4294967295.20.30.40.50') PASS 'a full unsigned canonical word may reach UINT32_MAX'
    $localHost=@(New-LockEvidence 1 -LocalTarget '11.12.13.14.15')
    $localJoin=@(New-LockEvidence 0 -LocalTarget '21.22.23.24.25')
    Assert-LockGate $localHost $localJoin PASS 'stable distinct local chest handles authenticate to one canonical root'
    Assert-LockGate @($localHost|ForEach-Object {$_.Replace('subject5=11.12.13.14.15','subject5=21.22.23.24.25')}) $localJoin FAIL 'a shared canonical root does not excuse PICK_LOCK against the peer local handle'
    Assert-LockGate @($localHost|ForEach-Object {
        if($_ -match ' LOCK ACTION '){$_.Replace('target=11.12.13.14.15','target=21.22.23.24.25')}else{$_}
    }) $localJoin FAIL 'owner action targets must match the owner local anchor, not the peer local handle'
    Assert-LockGate @(New-LockEvidence 1 185000 390000) @(New-LockEvidence 0 185000 390000) PASS 'two real 175-second operations fit the finite native allowance with sustained peer readbacks'
    Assert-LockGate @(New-LockEvidence 1 195000 400000) @(New-LockEvidence 0 195000 400000) FAIL 'a first native unlock after its 180-second order deadline is not success'
    Assert-LockGate @(New-LockEvidence 1 65000 280000) @(New-LockEvidence 0 65000 280000) FAIL 'a second native unlock after its independent order deadline is not success'
    Assert-LockGate $hl @() FAIL 'missing JOIN cannot certify paired native state'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('locked=0','locked=1')}) FAIL 'latched flags and orders cannot replace actual JOIN unlocks'
    foreach($missing in 1,2,3){
        Assert-LockGate $hl @($jl|Where-Object {$_ -notmatch " LOCK host=.* epoch=$missing "}) FAIL "missing actual transition epoch $missing fails"
    }
    Assert-LockGate @($hl|Where-Object {$_ -notmatch 'kind=pick2'}) $jl FAIL 'both genuine owner-issued native picks are mandatory'
    Assert-LockGate @($hl|Where-Object {$_ -notmatch 'kind=relock'}) $jl FAIL 'actual fixture relock must be observed'
    Assert-LockGate @($hl|Where-Object {$_ -notmatch ' LOCK NATIVE '}) $jl FAIL 'native API and task evidence cannot be omitted'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('host=0','host=1')}) FAIL 'wrong native role is not peer evidence'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('hand=1.2.3.4.5','hand=1.2.3.4.6')}) FAIL 'same index with reused serial is another native target'
    Assert-LockGate $hl @($jl|ForEach-Object {if($_ -match 't=77000 '){$_.Replace('target=1.2.3.4.5','target=1.2.3.4.6')}else{$_}}) FAIL 'one unstable fixture target cannot hide among matching rows'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('canonical=9.8.7.6.5','canonical=9.8.7.6.6')}) FAIL 'pinned canonical actor must agree across peers'
    Assert-LockGate @($hl|ForEach-Object {$_.Replace('owner=0','owner=1')}) $jl FAIL 'only the authenticated HOST owner issues picks'
    Assert-LockGate @($hl|ForEach-Object {$_.Replace('subject5=1.2.3.4.5','subject5=1.2.3.4.6')}) $jl FAIL 'native PICK_LOCK against another full hand cannot count'
    Assert-LockGate @($hl|ForEach-Object {$_.Replace('skill=100.000','skill=0.000')}) $jl FAIL 'real owner stat preparation must be read back'
    Assert-LockGate @($hl|ForEach-Object {$_.Replace('stealth=1','stealth=0')}) $jl FAIL 'native mode readback is mandatory'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('ready=1','ready=0')}) FAIL 'unadmitted paired world cannot certify native transitions'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('world=99','world=98')}) FAIL 'another world cannot pair with this lock'
    Assert-LockGate $hl @($jl|ForEach-Object {if($_ -match ' LOCK host=0 t=77000 '){$_.Replace('locked=0','locked=1')}else{$_}}) FAIL 'transient native regression inside first unlock hold fails'
    Assert-LockGate $hl @($jl|Where-Object {$_ -notmatch ' LOCK host=.* epoch=1 ' -or $_ -match 't=73000 '}) FAIL 'one fleeting actual unlock is not sustained peer observation'
    Assert-LockGate $hl @($jl|Where-Object {$_ -notmatch ' LOCK host=.* epoch=3 ' -or $_ -match 't=168000 '}) FAIL 'one final unlock sample cannot complete the lifecycle'
    $earlyJoinFinal=@($jl|Where-Object {
        if($_ -match '\bt=(\d+)'){[long]$Matches[1] -le 178000}else{$true}
    })
    Assert-LockGate $hl $earlyJoinFinal FAIL 'JOIN ending after only ten final unlocked seconds cannot complete the paired final hold'
    Assert-LockGate $hl @($jl|Where-Object {$_ -notmatch ' LOCK host=0 t=(7[5-9]|8[0-4])[0-9]{3} '}) FAIL 'long native sampling gap cannot count as sustained first unlock'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('sampleMs=1070000','sampleMs=broken')}) FAIL 'malformed native observation clock fails without a runner exception'
    Assert-LockGate @($hl|ForEach-Object {$_.Replace('kind=pick1 ok=1','kind=pick1 ok=0')}) $jl FAIL 'desired order echo without native API success is insufficient'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('complete=1','complete=0')}) FAIL 'incomplete native chest cannot be the admitted fixture'
    Assert-LockGate $hl @($jl|ForEach-Object {if($_ -match ' LOCK host=0 t=77000 '){$_.Replace('epoch=1','epoch=0')}else{$_}}) FAIL 'an observed epoch cannot regress even with matching actual bits elsewhere'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('sampleMs=1070000','sampleMs=1060000')}) FAIL 'shared native clock must be strictly monotonic'
    Assert-LockGate $hl @($jl|ForEach-Object {$_.Replace('parent=0.0.0.2.9','parent=0.0.0.2.10')}) FAIL 'same chest in another full native parent identity cannot pair'
    Assert-LockGate @($hl|ForEach-Object {if($_ -match ' LOCK ACTION .*kind=relock '){$_.Replace('sampleMs=1085000','sampleMs=1070000')}else{$_}}) $jl FAIL 'relocking before sustained actual first unlock readback fails'
    Assert-LockGate @($hl|ForEach-Object {if($_ -match ' LOCK ACTION .*kind=pick2 '){$_.Replace('sampleMs=1095000','sampleMs=1086000')}else{$_}}) $jl FAIL 'second pick cannot skip the sustained actual relocked precondition'
    Assert-LockGate @($hl|ForEach-Object {if($_ -match ' LOCK host=1 .*epoch=3 '){$_.Replace('epoch=3','epoch=2').Replace('phase=final','phase=pick2').Replace('locked=0','locked=1')}else{$_}}) $jl FAIL 'second native order without actual owner unlock cannot pass'
}finally{Remove-Item -LiteralPath $temp -Recurse -Force}
Write-Output 'Seven-sync native oracle consumer regression cases passed'
