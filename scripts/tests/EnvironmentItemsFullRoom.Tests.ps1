$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../oracles/EnvironmentItems.ps1')
# Fixed little-endian roomItemState/groupRecipe schema: SID "a", no manufacturer
# or material, XYZ=(1,2,3), four absent anchors. Expectations never use the parser.
function New-FullRoomItemState([string]$Rotation='0000803f000000000000000000000000',[uint32]$Type=4,[uint16]$Quantity=1) {
    $typeHex=[BitConverter]::ToString([BitConverter]::GetBytes($Type)).Replace('-','').ToLowerInvariant()
    $quantityHex=[BitConverter]::ToString([BitConverter]::GetBytes($Quantity)).Replace('-','').ToLowerInvariant()
    return "0100000061${typeHex}${quantityHex}640000ff00000000000000000000803f0000004000004040${Rotation}00000000250000000000803f0000803f0000803f0000000000000000"+('00'*208)
}
$script:FullRoomItemState=New-FullRoomItemState
$script:FullRoomOtherState=New-FullRoomItemState -Type 5
$script:FullRoomGroupSource='010000007301000000690100000067'+('00'*32)
$script:FullRoomGroupState='0000803f00000040000040400000803f0000000000000000000000000000803f00000000'
# Consumer-visible false PASS: the managed 69 rows agree while an unknown native
# shelf prop differs. These synthetic logs are parser checks, not runtime proof.
function New-FullRoomEvidence([string]$Side,[string]$Recipe=$script:FullRoomItemState,[int]$Copies=1,[int]$Samples=16,[int]$Cadence=1000,[uint32]$StartTick=100,[int]$FirstMs=0,[int]$TickDelayMs=0) {
    if($Side -ceq 'HOST'){
        '[12:00:00.000] [HOST] INFO: [boot] HOST PAUSED while join loads (consensus speed unchanged)'
        '[12:00:00.020] [HOST] INFO: [boot] READY<-join id=1 loadId=3'
        '[12:00:00.030] [HOST] INFO: [boot] HOST RESUMED while join loads (consensus speed unchanged)'
    }else{
        '[12:00:00.010] [JOIN] INFO: [boot] READY->host loadId=3 completed-world-live procedural-regions-reconciled'
    }
    for($seq=1;$seq -le $Samples;$seq++) {
        $t=$FirstMs+($seq-1)*$Cadence
        $tick=([uint64]$StartTick+[uint64]$t+[uint64]$TickDelayMs)%4294967296
        $clock=(34.0+($seq-1)*0.01).ToString('R',[Globalization.CultureInfo]::InvariantCulture)
        $clockEnd=(34.0001+($seq-1)*0.01).ToString('R',[Globalization.CultureInfo]::InvariantCulture)
        "[12:00:$('{0:00}' -f $seq).000] [$Side] INFO: SCENARIO ENVROOM BEGIN side=$Side seq=$seq t=$t tick=$tick startTick=$StartTick world=99 load=3 gen=7 scope=2 epoch=4 region=20,32 room=abcd roomPos=-51190,1581,2640 target=reported_hub_bar targetPos=-51190,1581,2640 targetFixture=0,2069,11111,502,3265991168 targetSID=3472-otto.mod targetAnchor=ccdd fixturePos=-51177.2,1581,2624.7 anchorMatches=1 nativeHome=1 actor=0102 floor=0 actors=000000000100000002000000030000000400000005000000 actorCount=1 rosterComplete=1 clock=$clock clockEnd=$clockEnd hourLength=60 speed=1 paired=1 live=1 paused=0 managedCount=69 managedDigest=12345678 candidates=70 coverage=zone_global_union globalComplete=1 count=$Copies roots=1 unknown=$Copies complete=1 observeOnly=1 removalAuthority=none"
        for($i=1;$i -le $Copies;$i++) {
            "SCENARIO ENVROOM ITEM side=$Side seq=$seq ordinal=$i hand=4,2,3,$i,5 physical=1 inventory=0 equipped=0 onGround=0 provenance=unknown state=$Recipe"
        }
        "SCENARIO ENVROOM GROUP side=$Side seq=$seq ordinal=1 source=$script:FullRoomGroupSource occupied=0 state=$script:FullRoomGroupState"
        "SCENARIO ENVROOM END side=$Side seq=$seq count=$Copies roots=1 unknown=$Copies complete=1 censusClosed=1 globalClosed=1 generationClosed=1 scopeClosed=1 anchorClosed=1 rosterClosed=1 clockClosed=1 readinessClosed=1"
    }
    "SCENARIO ENVROOM TERMINAL side=$Side pass=1 samples=$Samples observeOnly=1 pickupAcceptance=0 lifecycleAcceptance=0"
}
function Assert-FullRoom($H,$J,[bool]$Expected,[string]$Case) {
    $result=Test-EnvironmentFullRoomPair -HostLines $H -JoinLines $J
    if($result.Passed -ne $Expected){throw "$Case expected $Expected; $($result.Errors -join '; ')"}
}
$h=@(New-FullRoomEvidence HOST);$j=@(New-FullRoomEvidence JOIN)
Assert-FullRoom $h $j $true 'complete unknown shelf prop and explicit empty group compare'
# Real native admission is separate from scenario READY/paired/paused claims.
# The reported stall had matching physical observations but no current-load
# procedural READY and the HOST bootstrap pause remained held.
Assert-FullRoom $h @($j|Where-Object {$_ -notmatch '\[boot\] READY->host '}) $false 'physical parity cannot certify a JOIN that never sent actual bootstrap READY'
Assert-FullRoom @($h|Where-Object {$_ -notmatch '\[boot\] READY<-join '}) $j $false 'HOST must receive actual current-load JOIN READY'
Assert-FullRoom @($h|Where-Object {$_ -notmatch '\[boot\] HOST RESUMED '}) $j $false 'HOST bootstrap hold must actually release'
Assert-FullRoom @($h|Where-Object {$_ -notmatch '\[boot\]'}) @($j|Where-Object {$_ -notmatch '\[boot\]'}) $false 'scenario readiness alone is not native free play'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('READY->host loadId=3','READY->host loadId=2')}) $false 'stale JOIN READY from another load is rejected'
Assert-FullRoom @($h|ForEach-Object {$_.Replace('READY<-join id=1 loadId=3','READY<-join id=1 loadId=2')}) $j $false 'stale HOST READY receipt from another load is rejected'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('[boot] READY->host loadId=3 completed-world-live procedural-regions-reconciled','[save] READY->host loadId=3')}) $false 'save-only READY cannot substitute bootstrap admission'
Assert-FullRoom @($h|ForEach-Object {$_.Replace('[12:00:00.020]','[12:00:00.040]')}) $j $false 'HOST release cannot precede current READY receipt'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('[12:00:00.010]','[12:00:00.025]')}) $false 'HOST receipt cannot precede actual JOIN send'
Assert-FullRoom @($h|ForEach-Object {$_.Replace('[12:00:00.030]','[12:00:01.001]')}) $j $false 'physical observations must follow HOST bootstrap release'
Assert-FullRoom ($h+@('[12:00:17.000] [HOST] INFO: [boot] HOST PAUSED while join loads (consensus speed unchanged)')) $j $false 'later bootstrap hold invalidates free-play certification'
Assert-FullRoom @($h|ForEach-Object {$_.Replace('[12:00:00.030] ','')}) $j $false 'untimestamped release cannot prove observations followed native unpause'
$hostRelease=@($h|Where-Object {$_ -match '\[boot\] HOST RESUMED '})
$hostWithoutRelease=@($h|Where-Object {$_ -notmatch '\[boot\] HOST RESUMED '})
Assert-FullRoom ($hostRelease+$hostWithoutRelease) $j $false 'release before HOST READY in file order is rejected even with plausible timestamps'
Assert-FullRoom ($hostWithoutRelease+$hostRelease) $j $false 'release logged after physical samples cannot certify earlier observations'
Assert-FullRoom $h (@($j|Where-Object {$_ -notmatch '\[boot\] READY->host '})+@($j|Where-Object {$_ -match '\[boot\] READY->host '})) $false 'JOIN send after physical samples cannot certify earlier observations'
Assert-FullRoom @($h|ForEach-Object {$_.Replace('[12:00:00.','[23:59:59.').Replace('[12:00:','[00:00:')}) @($j|ForEach-Object {$_.Replace('[12:00:00.','[23:59:59.').Replace('[12:00:','[00:00:')}) $true 'real log clock midnight rollover preserves ordered bootstrap release'
$hostBoot=@($h|Where-Object {$_ -match '\[boot\]'})
$hostSamples=@($h|Where-Object {$_ -notmatch '\[boot\]'})
$nextHostBoot=@(
    '[12:00:00.040] [HOST] INFO: [boot] HOST PAUSED while join loads (consensus speed unchanged)'
    '[12:00:00.050] [HOST] INFO: [boot] READY<-join id=1 loadId=4'
    '[12:00:00.060] [HOST] INFO: [boot] HOST RESUMED while join loads (consensus speed unchanged)'
)
Assert-FullRoom ($hostBoot+$nextHostBoot+$hostSamples) $j $false 'an older matching HOST READY cannot borrow a later different-load release'
$joinBoot=@($j|Where-Object {$_ -match '\[boot\]'})
$joinSamples=@($j|Where-Object {$_ -notmatch '\[boot\]'})
Assert-FullRoom $h ($joinBoot+@('[12:00:00.040] [JOIN] INFO: [boot] READY->host loadId=4 completed-world-live procedural-regions-reconciled')+$joinSamples) $false 'an older matching JOIN READY cannot certify observations after another load became ready'
Assert-FullRoom ($hostBoot+@($nextHostBoot|Where-Object {$_ -notmatch 'READY<-join'})+$hostSamples) $j $false 'a new hold released without a fresh READY cannot reuse the previous load receipt'
Assert-FullRoom (@($h|ForEach-Object {$_.Replace('loadId=3','loadId=2').Replace('[12:00:00.','[11:59:59.')}|Where-Object {$_ -match '\[boot\]'})+$h) $j $true 'an older completed bootstrap does not invalidate the latest matching load'
# Native133: original per-process elapsed clocks differ by 5891ms while actual
# GetTickCount observations are only 16ms apart. Never rebase either local t.
Assert-FullRoom @(New-FullRoomEvidence HOST -StartTick 71502640 -FirstMs 20297) @(New-FullRoomEvidence JOIN -StartTick 71508515 -FirstMs 14406) $true 'native133 coincident absolute observations retain different original local origins'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN -StartTick 1600) $true 'absolute observation skew at the existing 1500ms boundary is accepted'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN -StartTick 1601) $false 'equal local elapsed times cannot hide actual native observation skew above 1500ms'
Assert-FullRoom @(New-FullRoomEvidence HOST -StartTick 4294967040) @(New-FullRoomEvidence JOIN -StartTick 4294967040) $true 'native uint32 tick rollover preserves local cadence and absolute pairing'
Assert-FullRoom @(New-FullRoomEvidence HOST -StartTick 4294967040) @(New-FullRoomEvidence JOIN -StartTick 244) $true 'cross-peer absolute observation skew is signed rollover-safe'
Assert-FullRoom @(New-FullRoomEvidence HOST -StartTick 244) @(New-FullRoomEvidence JOIN -StartTick 4294967040) $true 'reverse cross-peer rollover skew is also bounded'
Assert-FullRoom @(New-FullRoomEvidence HOST -StartTick 4294967040) @(New-FullRoomEvidence JOIN -StartTick 1245) $false 'rollover cannot conceal native observation skew above 1500ms'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN -StartTick 2147483748) $false 'ambiguous half-cycle absolute separation cannot certify coincident observations'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN -TickDelayMs 1000) $true 'native frame collection retains the existing at-most-one-second clock evidence allowance'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN -TickDelayMs 1001) $false 'frame evidence allowance cannot expand beyond one second'
foreach($field in @('tick','startTick')){
    foreach($bad in @($null,'-1','4294967296','NaN','01')){
        Assert-FullRoom $h @($j|ForEach-Object {
            if($_ -match 'ENVROOM BEGIN '){
                $replacement=if($null -eq $bad){''}else{" $field=$bad"}
                $_ -replace " $field=[0-9]+",$replacement
            }else{$_}
        }) $false "native observation rejects missing or invalid $field '$bad'"
    }
}
Assert-FullRoom $h @($j|ForEach-Object {if($_ -match 'ENVROOM BEGIN .*seq=1 '){$_.Replace('tick=100','tick=99')}else{$_}}) $false 'native observation tick cannot precede its reported local elapsed time'
Assert-FullRoom $h @($j|ForEach-Object {if($_ -match 'ENVROOM BEGIN .*seq=1 '){$_.Replace('startTick=100','startTick=101').Replace('tick=100','tick=101')}else{$_}}) $false 'a coherent but changed native observation origin cannot reset the scenario clock'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('provenance=unknown','provenance=saved').Replace('unknown=1','unknown=0')}) $true 'local origin classification is not shared game state'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('load=3','load=4')}) $false 'same world with a different bootstrap load cannot certify shared room state'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN $script:FullRoomOtherState) $false 'managed agreement cannot mask native recipe mismatch'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN $script:FullRoomItemState 2) $false 'managed agreement cannot mask native multiplicity mismatch'
Assert-FullRoom $h @($j|Where-Object {$_ -notmatch 'ENVROOM ITEM '}) $false 'unknown native prop cannot be omitted'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace("state=$script:FullRoomGroupState","state=$($script:FullRoomGroupState.Substring(0,64))01000000")}) $false 'empty native group state mismatch'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('generationClosed=1','generationClosed=0')}) $false 'generation fence required'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('coverage=zone_global_union globalComplete=1 ','')}) $false 'a zone-owned registry walk alone is not a complete physical-world census'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('globalComplete=1','globalComplete=0')}) $false 'unreadable or overflowed independent global native registry cannot certify parity'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('globalClosed=1','globalClosed=0')}) $false 'changed independent registry storage or native identities cannot certify a closed room sample'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('inventory=0','inventory=1')}) $false 'inventory is not physical room membership'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN $script:FullRoomItemState 1 16 1001) $true 'millisecond cadence drift retains all sixteen paired closed samples'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN $script:FullRoomItemState 1 15 1001) $false 'early fifteen-sample terminal is not a completed producer'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN $script:FullRoomItemState 1 17) $false 'extra unmatched tail is not discarded'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('room=abcd','room=abce')}) $false 'another native home cannot substitute for the reported room'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('roomPos=-51190,1581,2640','roomPos=-51191,1581,2640')}) $false 'matching opaque room token cannot mask a different native anchor position'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('target=reported_hub_bar','target=nearest_merchant')}) $false 'generic merchant selection is not reported-room proof'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('targetPos=-51190,1581,2640','targetPos=-51190,1581,3152')}) $false 'other Hub building locus is rejected'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('anchorMatches=1','anchorMatches=2')}) $false 'ambiguous native building parents fail closed'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('targetFixture=0,2069,11111,502,3265991168','targetFixture=0,2069,11111,503,2739746048')}) $false 'another real nearby table is not the reported fixture selector'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('targetSID=3472-otto.mod','targetSID=3468-otto.mod')}) $false 'same handle cannot substitute a different native fixture template'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('targetAnchor=ccdd','targetAnchor=ccee')}) $false 'rebound fixture persistent anchor is rejected'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('fixturePos=-51177.2,1581,2624.7','fixturePos=-51177.1,1581,2624.7')}) $false 'fixture poses within admission window still require exact cross-peer agreement'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('fixturePos=-51177.2,1581,2624.7','fixturePos=-51177.2,1581,3152')}) $false 'same handle in a different building locus cannot pass'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('nativeHome=1','nativeHome=0')}) $false 'target requires positive native nonplayer trader-home evidence'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('anchorClosed=1','anchorClosed=0')}) $false 'native target anchor must survive second census'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('actorCount=1','actorCount=2')}) $false 'partial canonical actor roster is rejected'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('actors=000000000100000002000000030000000400000005000000','actors=000000000100000002000000030000000400000006000000')}) $false 'another claimed actor cannot be omitted from cross-peer agreement'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('clockEnd=34.0001','clockEnd=33.9')}) $false 'native clock regression across census is rejected'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('clockEnd=34.0001','clockEnd=34.02')}) $false 'clock rollback from a closed census to the next opening cannot pass'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('paired=1','paired=0')}) $false 'stale READY is not current paired admission'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace('paused=0','paused=1')}) $false 'paused world cannot certify live observation'
Assert-FullRoom $h @($j|ForEach-Object {if($_ -match 'ENVROOM ITEM .*seq=16 '){$_.Replace("state=$script:FullRoomItemState","state=$script:FullRoomOtherState")}else{$_}}) $false 'the final paired native prop mismatch is never trimmed'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN (New-FullRoomItemState '000080bf000000800000008000000080')) $true 'q and minus q describe the same physical rotation'
# Native first-difference row 1: 1/1/2/2 float ULPs, 3.606465e-8 rad after normalization.
$nativeHost=New-FullRoomItemState 'cb67103f5164aa3b1c5f53bfe92aebbb'
$nativeJoin=New-FullRoomItemState 'cc67103f5264aa3b1e5f53bfeb2aebbb'
Assert-FullRoom @(New-FullRoomEvidence HOST $nativeHost) @(New-FullRoomEvidence JOIN $nativeJoin) $true 'native normalization roundoff is not a physical orientation mismatch'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN (New-FullRoomItemState '0000803f000000000000003600000000')) $false 'a real 3.814697e-6 rad rotation cannot hide inside normalization error'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN (New-FullRoomItemState -Type 5)) $false 'item type remains exact'
Assert-FullRoom $h @(New-FullRoomEvidence JOIN (New-FullRoomItemState -Quantity 2)) $false 'quantity remains exact'
foreach($rotation in @('00000000000000000000000000000000','0000807f000000000000000000000000','0000c07f000000000000000000000000','00000040000000000000000000000000')){
    $bad=@(New-FullRoomEvidence HOST (New-FullRoomItemState $rotation))
    Assert-FullRoom $bad @($bad|ForEach-Object {$_.Replace('side=HOST','side=JOIN')}) $false 'zero/nonfinite/nonunit serialized rotations fail even when identical'
}
foreach($badState in @('aa',($script:FullRoomItemState+'00'),('ffffffff'+$script:FullRoomItemState.Substring(8)),$script:FullRoomItemState.Substring(0,100))){
    Assert-FullRoom @(New-FullRoomEvidence HOST $badState) @(New-FullRoomEvidence JOIN $badState) $false 'malformed binary state cannot pass by exact equality'
}
$outside=@(
    $script:FullRoomItemState.Substring(0,46)+'0100803f'+$script:FullRoomItemState.Substring(54),
    $script:FullRoomItemState.Substring(0,102)+'01000000'+$script:FullRoomItemState.Substring(110),
    $script:FullRoomItemState.Substring(0,158)+'01000000'+$script:FullRoomItemState.Substring(166)
)
foreach($state in $outside){Assert-FullRoom $h @(New-FullRoomEvidence JOIN $state) $false 'position/floor/owner anchor bytes remain exact'}
# Approximate equality is not transitive: matching must preserve a complete
# one-to-one assignment, not greedily consume the first nearby orientation.
$q0=New-FullRoomItemState
$q1=New-FullRoomItemState '0000803f000000000000003400000000'
$q2=New-FullRoomItemState '0000803f000000000000c03400000000'
if(-not (Test-EnvironmentRoomMultiset @("0|$q1","0|$q0") @("0|$q0","0|$q2"))){throw 'rotation multiset needs an augmenting match, not greedy consumption'}
if(Test-EnvironmentRoomMultiset @("0|$q0","0|$q0") @("0|$q0","0|$q2")){throw 'rotation multiplicity cannot reuse a nearby counterpart'}
# Remaining distinct native quaternion pairs cover all seventeen actual rows;
# different item recipes/positions still enter the exact nonrotation key.
foreach($pair in @(
    @('d0a52e3f1540813ba3263bbfa67631bc','d1a52e3f1640813ba4263bbfa77631bc'),
    @('413b6b3f85f40f39d2c4c9be5d6d9ebc','3f3b6b3f84f40f39d0c4c9be5c6d9ebc'),
    @('43c3263f88d08c3b793642bf2f7721bc','44c3263f89d08c3b7b3642bf307721bc'),
    @('4c85fe3ea55dbe3b721e5ebf4358aabb','4e85fe3ea65dbe3b741e5ebf4458aabb'),
    @('e5ab7d3fcb441ebb46b607be491cbebc','e7ab7d3fcc441ebb47b607be4a1cbebc')
)){
    Assert-FullRoom @(New-FullRoomEvidence HOST (New-FullRoomItemState $pair[0])) @(New-FullRoomEvidence JOIN (New-FullRoomItemState $pair[1])) $true 'all native normalization-roundoff classes remain equivalent'
}
$groupRoundoff=$script:FullRoomGroupState.Substring(0,24)+'0100803f000000000000000000000000'+$script:FullRoomGroupState.Substring(56)
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace("state=$script:FullRoomGroupState","state=$groupRoundoff")}) $true 'empty/occupied group orientation uses the same float error bound'
$groupAngle=$script:FullRoomGroupState.Substring(0,24)+'0000803f000000000000003600000000'+$script:FullRoomGroupState.Substring(56)
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace("state=$script:FullRoomGroupState","state=$groupAngle")}) $false 'true group orientation mismatch remains visible'
$groupNan=$script:FullRoomGroupState.Substring(0,24)+'0000c07f000000000000000000000000'+$script:FullRoomGroupState.Substring(56)
$nanGroups=@($h|ForEach-Object {$_.Replace("state=$script:FullRoomGroupState","state=$groupNan")})
Assert-FullRoom $nanGroups @($nanGroups|ForEach-Object {$_.Replace('side=HOST','side=JOIN')}) $false 'identical nonfinite group orientation is not evidence'
Assert-FullRoom $h @($j|ForEach-Object {$_.Replace("source=$script:FullRoomGroupSource",'source=010000007401000000690100000067')}) $false 'group root source membership stays byte-exact'
$member=$script:FullRoomItemState.Substring(0,150)+'01000000'+$script:FullRoomItemState.Substring(158)+$script:FullRoomGroupSource
$otherMember=$member.Substring(0,$member.Length-$script:FullRoomGroupSource.Length)+'010000007401000000690100000067'+('00'*32)
Assert-FullRoom @(New-FullRoomEvidence HOST $member) @(New-FullRoomEvidence JOIN $member) $true 'physical group member source suffix is fully decoded'
Assert-FullRoom @(New-FullRoomEvidence HOST $member) @(New-FullRoomEvidence JOIN $otherMember) $false 'group child membership cannot migrate to a different native source'
# A normal native visit is separate from observation-only parity. Both actual
# worlds must witness the complete canonical roster in the exact room.
function New-FullRoomVisitEvidence([string]$Side,[int]$ReadyMs=200,[int]$EntryMs=100,[int]$RoomMs=100,[uint32]$StartTick=100) {
    $owner=if($Side -ceq 'HOST'){0}else{1}
    $local=if($owner -eq 0){'1,2,3,4,5'}else{'1,2,3,6,7'}
    $tick=([uint64]$StartTick+[uint64]$ReadyMs)%4294967296
    $entryTick=([uint64]$StartTick+[uint64]$EntryMs)%4294967296
    $roomTick=([uint64]$StartTick+[uint64]$RoomMs)%4294967296
    $scope="startTick=$StartTick world=99 load=3 gen=7"
    $door='0,2069,11111,96,2594726657'
    "SCENARIO ENVVISIT ORDER side=$Side stage=ENTRY t=0 tick=$StartTick $scope owner=$owner actor=$local table=0,2069,11111,502,3265991168 room=0,2069,11111,95,2594726656 door=$door waypoint=-51180,1581,2620 nativeDoorOutside=1 nativePlayerOrder=1 exactQueuedOrder=1 shift=0 attempts=1 submitted=1 arrivalAcceptance=0 pickupAcceptance=0"
    "SCENARIO ENVVISIT ENTRY side=$Side t=$EntryMs tick=$entryTick $scope owner=$owner actor=$local room=0,2069,11111,95,2594726656 door=$door waypoint=-51180,1581,2620 pos=-51185,1573,2627 nativeDoorOutside=1 nativeLocationReached=1 nativeControllerReached=0 reached=1"
    "SCENARIO ENVVISIT ORDER side=$Side stage=ROOM t=$RoomMs tick=$roomTick $scope owner=$owner actor=$local table=0,2069,11111,502,3265991168 room=0,2069,11111,95,2594726656 door=$door waypoint=-51177,1581,2625 nativePlayerOrder=1 exactQueuedOrder=1 shift=0 attempts=2 submitted=1 arrivalAcceptance=0 pickupAcceptance=0"
    "SCENARIO ENVVISIT ROSTER side=$Side phase=OBSERVER-START t=$ReadyMs tick=$tick $scope count=2 inside=2 participants=2 complete=1 room=0,2069,11111,95,2594726656 pairedWorld=1 pickupAcceptance=0"
    "SCENARIO ENVVISIT ACTOR side=$Side phase=OBSERVER-START t=$ReadyMs ordinal=1 owner=0 local=1,2,3,4,5 canonical=1,2,3,4,5 inside=0,2069,11111,95,2594726656 pos=-51177,1581,2625 exactRoom=1 live=1 claimed=1"
    "SCENARIO ENVVISIT ACTOR side=$Side phase=OBSERVER-START t=$ReadyMs ordinal=2 owner=1 local=1,2,3,6,7 canonical=1,2,3,6,7 inside=0,2069,11111,95,2594726656 pos=-51177,1581,2625 exactRoom=1 live=1 claimed=1"
    "SCENARIO ENVVISIT READY side=$Side t=$ReadyMs tick=$tick $scope count=2 inside=2 participants=2 room=0,2069,11111,95,2594726656 rosterComplete=1 localNativeRoom=1 runtimePeerRoomAck=0 pairedWorld=1 attempts=2 submitted=1 pickupAcceptance=0 acceptance=pending"
    New-FullRoomEvidence $Side -StartTick $StartTick -FirstMs $ReadyMs | ForEach-Object {
        $line=$_
        $line.Replace('actorCount=1','actorCount=2').Replace(
            'actors=000000000100000002000000030000000400000005000000',
            'actors=000000000100000002000000030000000400000005000000010000000100000002000000030000000600000007000000')
    }
    "SCENARIO ENVVISIT TERMINAL side=$Side pass=1 t=$(15000+$ReadyMs) attempts=2 submitted=1 observerStarted=1 observerPass=1 pickupAcceptance=0"
}
function Assert-FullRoomVisit($H,$J,[bool]$Expected,[string]$Case) {
    $result=Test-EnvironmentFullRoomPair -HostLines $H -JoinLines $J -Visit
    if($result.Passed -ne $Expected){throw "$Case expected $Expected; $($result.Errors -join '; ')"}
}
$vh=@(New-FullRoomVisitEvidence HOST);$vj=@(New-FullRoomVisitEvidence JOIN)
Assert-FullRoomVisit $vh $vj $true 'normal native visit retains all sixteen paired observations'
# A different save can register the same physical table with a new native
# incarnation. Its exact hand must agree throughout entry and physical proof.
$currentFixture='0,2069,11111,502,123456789'
$currentHost=@($vh|ForEach-Object {$_.Replace('0,2069,11111,502,3265991168',$currentFixture)})
$currentJoin=@($vj|ForEach-Object {$_.Replace('0,2069,11111,502,3265991168',$currentFixture)})
Assert-FullRoomVisit $currentHost $currentJoin $true 'complete current native table incarnation is not pinned to another save'
Assert-FullRoomVisit $currentHost @($currentJoin|ForEach-Object {
    if($_ -match 'ENVVISIT ORDER .*stage=ROOM '){$_.Replace($currentFixture,'0,2069,11111,502,987654321')}else{$_}
}) $false 'native table cannot change incarnation between the two original commands'
$detachedHost=@($currentHost|ForEach-Object {
    if($_ -match 'ENVROOM BEGIN '){$_.Replace($currentFixture,'0,2069,11111,502,987654321')}else{$_}
})
$detachedJoin=@($currentJoin|ForEach-Object {
    if($_ -match 'ENVROOM BEGIN '){$_.Replace($currentFixture,'0,2069,11111,502,987654321')}else{$_}
})
Assert-FullRoomVisit $detachedHost $detachedJoin $false 'matching peer samples cannot substitute a different table after actual entry'
Assert-FullRoomVisit @($currentHost|ForEach-Object {$_.Replace($currentFixture,'1,2069,11111,502,123456789')}) @($currentJoin|ForEach-Object {$_.Replace($currentFixture,'1,2069,11111,502,123456789')}) $false 'a typed character hand cannot stand in for the reported table'
Assert-FullRoomVisit @(New-FullRoomVisitEvidence HOST -ReadyMs 20297 -StartTick 71502640) @(New-FullRoomVisitEvidence JOIN -ReadyMs 14406 -StartTick 71508515) $true 'native visit observations pair by absolute tick despite different unchanged original starts'
Assert-FullRoomVisit @(New-FullRoomVisitEvidence HOST -StartTick 4294967040) @(New-FullRoomVisitEvidence JOIN -StartTick 4294967040) $true 'native visit and all sixteen room samples survive uint32 rollover'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {
    if($_ -match 'ENVROOM BEGIN .* t=([0-9]+) '){
        $time=[uint32]$Matches[1]
        $_.Replace('startTick=100','startTick=101').Replace(" tick=$(100+$time) "," tick=$(101+$time) ")
    }else{$_}
}) $false 'coherent actual-source room sample origin cannot differ from the original validated native visit start'
$visitDiagnostics=@(
    'SCENARIO ENVVISIT NATIVE-BINDING observeOnly=1 function=00007FF70E8B8B20 commandIssued=0 admission=unchanged',
    'SCENARIO ENVVISIT NATIVE-COMMAND observeOnly=1 actor=00000001AA80D600 noFallback=1',
    'SCENARIO ENVVISIT PATH-RESULT observeOnly=1 originalCalls=1 queueMutations=0 commandIssued=0'
)
Assert-FullRoomVisit (@($visitDiagnostics)+$vh) (@($visitDiagnostics)+$vj) $true 'native diagnostic records do not impersonate side-bearing visit evidence'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ORDER '){$_.Replace('side=JOIN','side=HOST')}else{$_}}) $false 'movement evidence from another peer cannot certify this visit'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT READY '){$_.Replace('side=JOIN ','')}else{$_}}) $false 'mandatory room readiness without its peer identity is rejected'
Assert-FullRoomVisit $vh @($vj|Where-Object {$_ -notmatch 'ENVVISIT READY '}) $false 'one world cannot stand in for both native room witnesses'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_.Replace('inside=2','inside=1')}) $false 'proximity or one indoor actor cannot certify complete native room entry'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT '){$_.Replace('world=99','world=98')}else{$_}}) $false 'a visit from another native world cannot certify this physical room'
Assert-FullRoomVisit $vh @($vj|Where-Object {$_ -notmatch 'ENVVISIT ACTOR .*ordinal=2 '}) $false 'partial normal-visit actor records cannot certify the complete roster'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_.Replace('exactQueuedOrder=1','exactQueuedOrder=0')}) $false 'unresolved normal movement is not real entry proof'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_.Replace('observerPass=1','observerPass=0')}) $false 'the visit wrapper cannot mask a failed original observer'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_.Replace('startTick=100','startTick=0')}) $false 'missing original scenario start tick cannot certify normal native visit timing'
Assert-FullRoomVisit $vh (@($vj|Where-Object {$_ -match 'ENVVISIT TERMINAL '})+@($vj|Where-Object {$_ -notmatch 'ENVVISIT TERMINAL '})) $false 'wrapper terminal before physical observation cannot certify its completion'
Assert-FullRoomVisit $vh (@($vj|Where-Object {$_ -notmatch 'ENVVISIT READY '})+@($vj|Where-Object {$_ -match 'ENVVISIT READY '})) $false 'READY after physical observation cannot certify admission'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ORDER '){$_.Replace('owner=1 actor=1,2,3,6,7','owner=0 actor=1,2,3,4,5')}else{$_}}) $false 'JOIN cannot substitute a host-owned movement order'
Assert-FullRoomVisit @($vh|ForEach-Object {if($_ -match 'ENVVISIT ORDER '){$_.Replace('owner=0 actor=1,2,3,4,5','owner=1 actor=1,2,3,6,7')}else{$_}}) $vj $false 'HOST cannot substitute a join-owned movement order'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT TERMINAL '){$_.Replace('t=15200','t=90001')}else{$_}}) $false 'visit completion beyond its original native scenario budget is rejected'
foreach($missing in @('ENVVISIT ORDER .*stage=ENTRY ','ENVVISIT ENTRY ','ENVVISIT ORDER .*stage=ROOM ')){
    Assert-FullRoomVisit $vh @($vj|Where-Object {$_ -notmatch $missing}) $false "two-stage route cannot omit $missing"
    Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_;if($_ -match $missing){$_}}) $false "two-stage route cannot duplicate $missing"
}
$entryOrder=@($vj|Where-Object {$_ -match 'ENVVISIT ORDER .*stage=ENTRY '})
$entryWitness=@($vj|Where-Object {$_ -match 'ENVVISIT ENTRY '})
$roomOrder=@($vj|Where-Object {$_ -match 'ENVVISIT ORDER .*stage=ROOM '})
$afterRoute=@($vj|Where-Object {$_ -notmatch 'ENVVISIT (ORDER|ENTRY) '})
Assert-FullRoomVisit $vh ($entryWitness+$entryOrder+$roomOrder+$afterRoute) $false 'ENTRY cannot precede its actual native order'
Assert-FullRoomVisit $vh ($entryOrder+$roomOrder+$entryWitness+$afterRoute) $false 'ROOM cannot be submitted before the ENTRY witness'
Assert-FullRoomVisit $vh ($roomOrder+$entryWitness+$entryOrder+$afterRoute) $false 'ROOM then ENTRY orders cannot certify the approved route'
foreach($kind in @('ENVVISIT ORDER .*stage=ENTRY ','ENVVISIT ENTRY ','ENVVISIT ORDER .*stage=ROOM ')){
    foreach($change in @(
        @('side=JOIN','side=HOST'),
        @('owner=1 actor=1,2,3,6,7','owner=0 actor=1,2,3,4,5'),
        @('actor=1,2,3,6,7','actor=1,2,3,8,9'),
        @('door=0,2069,11111,96,2594726657','door=0,2069,11111,97,2594726657'),
        @('room=0,2069,11111,95,2594726656','room=0,2069,11111,95,2594726657'),
        @('world=99','world=98'),@('load=3','load=4'),@('gen=7','gen=8'),
        @('startTick=100','startTick=101')
    )){
        Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match $kind){$_.Replace($change[0],$change[1])}else{$_}}) $false "$kind must retain exact local actor, native door and scope: $($change[0])"
    }
}
foreach($door in @('0,0,0,0,0','0,2069,11111,0,0','1,2069,11111,96,2594726657','0,2069,11111,96,4294967296','0,2069,11111,96')){
    Assert-FullRoomVisit $vh @($vj|ForEach-Object {$_.Replace('door=0,2069,11111,96,2594726657',"door=$door")}) $false 'even matching door rows require a full nonnull native BUILDING hand'
}
foreach($change in @(
    @('nativeLocationReached=1','nativeLocationReached=0'),
    @('nativeLocationReached=1 ',''),
    @('nativeLocationReached=1','nativeLocationReached=true'),
    @('nativeLocationReached=1','nativeLocationReached=01'),
    @('nativeControllerReached=0','nativeControllerReached=2'),
    @('nativeControllerReached=0','nativeControllerReached=true'),
    @('nativeControllerReached=0','nativeControllerReached=01'),
    @('nativeControllerReached=0 ',''),
    @('nativeDoorOutside=1','nativeDoorOutside=0'),
    @('reached=1','reached=0'),
    @('waypoint=-51180,1581,2620','waypoint=-51181,1581,2620'),
    @('pos=-51185,1573,2627','pos=NaN,1581,2620'),
    @('pos=-51185,1573,2627 ','')
)){
    Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace($change[0],$change[1])}else{$_}}) $false "ENTRY requires actual native arrival at the pinned outside point: $($change[0])"
}
foreach($controller in @('0','1')){
    foreach($geometry in @(
        @('-51185,1573,2627',$true,'native GOAP arrival with actual-style horizontal and vertical separation'),
        @('-51168,1581,2620',$false,'exact horizontal twelve boundary'),
        @('-51180,1601,2620',$false,'exact vertical twenty boundary'),
        @('-51180,1561,2620',$false,'negative vertical twenty boundary'),
        @('-51168.001,1600.999,2620',$true,'strictly inside both native location bounds'),
        @('-51167,1581,2620',$false,'far horizontal feet despite claimed native arrival'),
        @('-51180,1602,2620',$false,'different-floor feet despite claimed native arrival')
    )){
        Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('pos=-51185,1573,2627',"pos=$($geometry[0])").Replace('nativeControllerReached=0',"nativeControllerReached=$controller")}else{$_}}) $geometry[1] "controller=$controller remains diagnostic: $($geometry[2])"
    }
    Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('nativeLocationReached=1','nativeLocationReached=0').Replace('nativeControllerReached=0',"nativeControllerReached=$controller")}else{$_}}) $false "controller=$controller cannot replace native GOAP location arrival even within bounds"
    Assert-FullRoomVisit @($vh|ForEach-Object {$_.Replace('waypoint=-51180,1581,2620','waypoint=0,1581,0').Replace('pos=-51185,1573,2627','pos=0,1581,0')}) @($vj|ForEach-Object {$_.Replace('waypoint=-51180,1581,2620','waypoint=0,1581,0').Replace('pos=-51185,1573,2627','pos=7.2,1581,9.6').Replace('nativeControllerReached=0',"nativeControllerReached=$controller")}) $false "controller=$controller cannot accept the diagonal horizontal twelve boundary"
}
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ORDER .*stage=ENTRY '){$_.Replace('nativeDoorOutside=1 ','')}else{$_}}) $false 'ENTRY order must positively identify the native door outside point'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ORDER .*stage=ROOM '){$_.Replace('attempts=2','attempts=1')}else{$_}}) $false 'second native submission must retain attempts two'
foreach($kind in @('ENVVISIT READY ','ENVVISIT TERMINAL ')){
    Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match $kind){$_.Replace('attempts=2','attempts=1')}else{$_}}) $false 'READY and terminal cannot retain the obsolete one-order accounting'
}
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ENTRY '){$_.Replace('t=100 tick=200','t=101 tick=201')}else{$_}}) $false 'file-ordered ROOM cannot precede ENTRY in actual elapsed time or ticks'
Assert-FullRoomVisit $vh @($vj|ForEach-Object {if($_ -match 'ENVVISIT ORDER .*stage=ROOM '){$_.Replace('tick=200','tick=199')}else{$_}}) $false 'native ticks cannot regress between witnessed ENTRY and ROOM even with equal elapsed times'
Assert-FullRoomVisit @(New-FullRoomVisitEvidence HOST -ReadyMs 39999 -EntryMs 20000 -RoomMs 20000) @(New-FullRoomVisitEvidence JOIN -ReadyMs 39999 -EntryMs 20000 -RoomMs 20000) $true 'both native movement legs share the original just-under-forty-second allowance'
foreach($arrival in @(40000,45000)){
    Assert-FullRoomVisit @(New-FullRoomVisitEvidence HOST -ReadyMs $arrival -EntryMs 20000 -RoomMs 20000) @(New-FullRoomVisitEvidence JOIN -ReadyMs $arrival -EntryMs 20000 -RoomMs 20000) $false 'two individually short legs cannot reset the original forty-second approach deadline'
}
$rebasedPair=@{}
foreach($side in @('HOST','JOIN')){
    $rebasedPair[$side]=@(New-FullRoomVisitEvidence $side -ReadyMs 45000 -EntryMs 20000 -RoomMs 20000|ForEach-Object {
        if($_ -match 'ENVVISIT ORDER .*stage=ROOM |ENVVISIT (READY|ROSTER|ACTOR) '){
            $line=$_.Replace('startTick=100','startTick=20100')
            if($line -match ' t=([0-9]+) '){$line=$line.Replace(" t=$($Matches[1]) "," t=$([int]$Matches[1]-20000) ")}
            $line
        }else{$_}
    })
}
Assert-FullRoomVisit $rebasedPair.HOST $rebasedPair.JOIN $false 'rebasing ROOM and admission to a fresh per-leg origin cannot disguise a forty-five-second combined route'
# Pickup visit boundaries exercise the same visit parser with native inventory
# sample shapes; these fixtures intentionally do not manufacture ENVROOM proof.
function New-PickupVisitEvidence([string]$Side) {
    $visit=@(New-FullRoomVisitEvidence $Side|Where-Object {$_ -match 'SCENARIO ENVVISIT '})
    $visit|Where-Object {$_ -match 'ENVVISIT (ORDER|ENTRY) '}
    $visit|Where-Object {$_ -match 'ENVVISIT READY '}
    $visit|Where-Object {$_ -match 'ENVVISIT (ROSTER|ACTOR) '}
    "SCENARIO ENVIRONMENT RAW-BEGIN side=$Side world=99 load=3 identityGeneration=7"
    for($i=1;$i -le 9;$i++){
        "SCENARIO ENVIRONMENT SAMPLE side=$Side t=$($i*1000) tick=$(100+$i*1000) startTick=100"
    }
    "SCENARIO ENVIRONMENT TERMINAL side=$Side t=9000 pass=1 failed=0"
    $visit|Where-Object {$_ -match 'ENVVISIT TERMINAL '}|ForEach-Object {
        $_.Replace('t=15200','t=9000').Replace('pickupAcceptance=0','pickupAcceptance=1')
    }
}
$pickupVisitSamples=@{}
for($i=1;$i -le 9;$i++){
    $pickupVisitSamples[[string]$i]=@{
        Fields=@{world='99';load='3';actorCount='2';t=[string]($i*1000);tick=[string](100+$i*1000);startTick='100'}
        Inventory=@{'0|1,2,3,4,5'=@{};'1|1,2,3,6,7'=@{}}
    }
}
function Assert-PickupVisit($H,$J,[bool]$Expected,[string]$Case) {
    $errors=@(Get-EnvironmentFullRoomVisitErrors $H HOST $pickupVisitSamples -Pickup)+
        @(Get-EnvironmentFullRoomVisitErrors $J JOIN $pickupVisitSamples -Pickup)
    if(($errors.Count -eq 0) -ne $Expected){throw "$Case expected $Expected; $($errors -join '; ')"}
}
$ph=@(New-PickupVisitEvidence HOST);$pj=@(New-PickupVisitEvidence JOIN)
Assert-PickupVisit $ph $pj $true 'normal entry precedes native pickup observer without fabricated physical-room samples'
foreach($field in @('tick','startTick')){
    foreach($bad in @($null,'-1','4294967296','NaN','01')){
        Assert-PickupVisit $ph @($pj|ForEach-Object {
            if($_ -match 'ENVIRONMENT SAMPLE '){
                $replacement=if($null -eq $bad){''}else{" $field=$bad"}
                $_ -replace " $field=[0-9]+",$replacement
            }else{$_}
        }) $false "actual-source pickup SAMPLE rejects missing or invalid $field '$bad' despite valid supplied sample map"
    }
}
Assert-PickupVisit $ph @($pj|ForEach-Object {
    if($_ -match 'ENVIRONMENT SAMPLE .* t=([0-9]+) '){
        $time=[uint32]$Matches[1]
        $_.Replace('startTick=100','startTick=101').Replace(" tick=$(100+$time) "," tick=$(101+$time) ")
    }else{$_}
}) $false 'coherent actual-source pickup SAMPLE origin cannot differ from original visit even when supplied sample map is valid'
Assert-PickupVisit $ph @($pj|ForEach-Object {if($_ -match 'ENVIRONMENT SAMPLE '){$_ -replace ' tick=[0-9]+ ',' tick=100 '}else{$_}}) $false 'actual-source pickup clock disagreement cannot hide behind valid supplied sample map'
Assert-PickupVisit $ph @($pj|Where-Object {$_ -notmatch 'ENVVISIT '}) $false 'missing normal visit is a failure, never a skip'
Assert-PickupVisit $ph (@($pj|Where-Object {$_ -match 'ENVVISIT ORDER '})+$pj) $false 'duplicate actual native movement orders fail'
foreach($change in @(
    @('side=JOIN','side=HOST'),
    @('room=0,2069,11111,95,2594726656','room=0,2069,11111,96,2594726656'),
    @('world=99','world=98'),
    @('load=3','load=4'),
    @('gen=7','gen=8'),
    @('identityGeneration=7','identityGeneration=8'),
    @('inside=2','inside=1'),
    @('claimed=1','claimed=0'),
    @('submitted=1','submitted=2'),
    @('attempts=2','attempts=3'),
    @('startTick=100','startTick=101'),
    @('observerPass=1','observerPass=0'),
    @('pass=1 failed=0','pass=0 failed=1')
)){
    Assert-PickupVisit $ph @($pj|ForEach-Object {$_.Replace($change[0],$change[1])}) $false "pickup visit rejects $($change[0]) -> $($change[1])"
}
Assert-PickupVisit $ph @($pj|Where-Object {$_ -notmatch 'ACTOR .*ordinal=2 '}) $false 'pickup cannot omit a claimed native indoor actor'
Assert-PickupVisit $ph @($pj|Where-Object {$_ -notmatch 'RAW-BEGIN '}) $false 'native pickup identity-generation witness is mandatory'
Assert-PickupVisit $ph @($pj|ForEach-Object {if($_ -match 'ENVVISIT READY '){$_.Replace('t=200 tick=300','t=40000 tick=40100')}else{$_}}) $false 'arrival at forty-second timeout cannot pass'
Assert-PickupVisit $ph (@($pj|Where-Object {$_ -notmatch 'ENVVISIT READY '})+@($pj|Where-Object {$_ -match 'ENVVISIT READY '})) $false 'arrival after pickup BEFORE cannot pass'
Assert-PickupVisit $ph (@($pj|Where-Object {$_ -match 'ENVVISIT TERMINAL '})+@($pj|Where-Object {$_ -notmatch 'ENVVISIT TERMINAL '})) $false 'visit terminal must follow actual pickup observer result'
Assert-PickupVisit $ph @($pj|ForEach-Object {$_.Replace('canonical=1,2,3,6,7','canonical=1,2,3,8,9')}) $false 'pickup inventories must preserve the complete entered canonical actor roster'
# Factory placement is exact identity, independent of the mutable physical pose.
$templatePlacement='010000000000803f00000040000040400000803f000000000000000000000000'
$templateSource=$script:FullRoomGroupSource.Substring(0,30)+$templatePlacement
$otherTemplateSource=$script:FullRoomGroupSource.Substring(0,30)+$templatePlacement.Replace('00000040','01000040')
$templateHost=@($h|ForEach-Object {$_.Replace("source=$script:FullRoomGroupSource","source=$templateSource")})
$templateJoin=@($j|ForEach-Object {$_.Replace("source=$script:FullRoomGroupSource","source=$templateSource")})
Assert-FullRoom $templateHost $templateJoin $true 'complete factory placement source decodes without changing physical pose'
Assert-FullRoom $templateHost @($templateJoin|ForEach-Object {$_.Replace($templateSource,$otherTemplateSource)}) $false 'different factory slot identity cannot hide behind equal current group pose'
$invalidPlacement=$script:FullRoomGroupSource.Substring(0,30)+'00000000'+$templatePlacement.Substring(8)
Assert-FullRoom @($h|ForEach-Object {$_.Replace($script:FullRoomGroupSource,$invalidPlacement)}) @($j|ForEach-Object {$_.Replace($script:FullRoomGroupSource,$invalidPlacement)}) $false 'saved modezero placement payload must be entirely zero'
$missingPlacement=$script:FullRoomGroupSource.Substring(0,30)
Assert-FullRoom @($h|ForEach-Object {$_.Replace($script:FullRoomGroupSource,$missingPlacement)}) @($j|ForEach-Object {$_.Replace($script:FullRoomGroupSource,$missingPlacement)}) $false 'truncated placement identity is never accepted as a saved identity'
if((Test-EnvironmentFullRoomPair -HostLines $h -JoinLines $j -Squin).Passed){throw 'Hub evidence must never pass the separate Squin gate'}
function Add-SecondTemplateSlot($Lines,[string]$Source) {
    foreach($line in $Lines){
        if($line -match 'ENVROOM (BEGIN|END) '){$line=$line.Replace('roots=1','roots=2')}
        $line
        if($line -match 'ENVROOM GROUP '){$line.Replace('ordinal=1','ordinal=2').Replace($templateSource,$Source)}
    }
}
Assert-FullRoom @(Add-SecondTemplateSlot $templateHost $otherTemplateSource) @(Add-SecondTemplateSlot $templateJoin $otherTemplateSource) $true 'repeated raw factory tuple with distinct exact slots remains two independent physical roots'
Assert-FullRoom @(Add-SecondTemplateSlot $templateHost $templateSource) @(Add-SecondTemplateSlot $templateJoin $templateSource) $false 'exact full placement collision remains ambiguous even when both worlds collide identically'
function New-SquinAnchor([string]$UID,[string]$SID) {
    $stream=[IO.MemoryStream]::new();$writer=[IO.BinaryWriter]::new($stream)
    try{
        $writer.Write([uint32]1);$writer.Write([uint32]0)
        foreach($value in @($UID,$SID)){
            $bytes=[Text.Encoding]::UTF8.GetBytes($value);$writer.Write([uint32]$bytes.Length);$writer.Write($bytes)
        }
        for($i=0;$i -lt 6;$i++){$writer.Write([uint32]0)}
        foreach($value in @(-62580,330,16286)){$writer.Write([single]$value)}
        $writer.Flush();return [BitConverter]::ToString($stream.ToArray()).Replace('-','').ToLowerInvariant()
    }finally{$writer.Dispose();$stream.Dispose()}
}
$script:SquinRoom=New-SquinAnchor 'actual-room-uid' '3384-TwoStorey.mod'
$script:SquinFurnishing=New-SquinAnchor 'actual-interior-uid' '3472-otto.mod'
$script:SquinRoster='000000000100000002000000030000000400000005000000010000000100000002000000030000000600000007000000'
function New-SquinEvidence([string]$Side,[int]$FirstMs=0) {
    New-FullRoomEvidence $Side -FirstMs $FirstMs|ForEach-Object {
        $line=$_.Replace('region=20,32','region=18,35').Replace('room=abcd',"room=$script:SquinRoom").
            Replace('roomPos=-51190,1581,2640','roomPos=-62580,330,16286').
            Replace('target=reported_hub_bar','target=streamed_squin_merchant_room').
            Replace('targetPos=-51190,1581,2640','targetPos=-62176.2,368.1,16461.9').
            Replace('targetAnchor=ccdd',"targetAnchor=$script:SquinFurnishing").
            Replace('fixturePos=-51177.2,1581,2624.7','fixturePos=-62580,330,16286').
            Replace('actorCount=1','actorCount=2').
            Replace('actors=000000000100000002000000030000000400000005000000',"actors=$script:SquinRoster").
            Replace("source=$script:FullRoomGroupSource","source=$templateSource")
        if($line -match 'ENVROOM BEGIN '){$line+=' streamedGroups=1'}
        $line
    }
}
function Assert-Squin($H,$J,[bool]$Expected,[string]$Case,[switch]$Visit) {
    $result=Test-EnvironmentFullRoomPair -HostLines $H -JoinLines $J -Squin -Visit:$Visit
    if($result.Passed -ne $Expected){throw "$Case expected $Expected; $($result.Errors -join '; ')"}
}
$sh=@(New-SquinEvidence HOST);$sj=@(New-SquinEvidence JOIN)
Assert-Squin $sh $sj $true 'separate Squin observer decodes actual persistent room descriptors and fresh template roots'
Assert-FullRoom $sh $sj $false 'Squin acceptance cannot replace the original exact Hub acceptance'
Assert-Squin $sh @($sj|ForEach-Object {$_.Replace('region=18,35','region=20,32')}) $false 'Squin cannot relabel the Hub region'
Assert-Squin $sh @($sj|ForEach-Object {$_.Replace('streamedGroups=1','streamedGroups=0')}) $false 'positive freshly streamed template root proof is mandatory'
Assert-Squin @($sh|ForEach-Object {$_.Replace($templateSource,$script:FullRoomGroupSource)}) @($sj|ForEach-Object {$_.Replace($templateSource,$script:FullRoomGroupSource)}) $false 'saved modezero roots cannot certify a new streamed city'
Assert-Squin $sh @($sj|ForEach-Object {$_.Replace('targetFixture=0,2069,11111,502,3265991168','targetFixture=0,99,88,77,66')}) $true 'different local furnishing hands do not replace stable cross-peer building identity'
Assert-Squin $sh @($sj|ForEach-Object {$_.Replace($script:SquinRoom,$script:SquinFurnishing)}) $false 'another real building descriptor cannot substitute for the observed Squin room'
Assert-Squin $sh @($sj|Where-Object {$_ -notmatch 'ENVROOM ITEM '}) $false 'unknown physical Squin props cannot be dropped'
function New-SquinVisitEvidence([string]$Side) {
    $owner=if($Side -ceq 'HOST'){0}else{1}
    $actor=if($owner -eq 0){'1,2,3,4,5'}else{'1,2,3,6,7'}
    $room='0,2069,11111,100,200'
    function Emit-Squin([string]$Kind,[int]$T,[string]$Payload) {
        "SCENARIO ENVSQUIN $Kind side=$Side t=$T tick=$(100+$T) startTick=100 world=99 load=3 gen=7 count=2 localOwner=$owner room=$room $Payload"
    }
    function Emit-SquinActors([string]$Phase,[int]$T,[string]$Region,[string]$Inside,[string]$Position) {
        Emit-Squin ACTOR $T "phase=$Phase ordinal=1 owner=0 actor=1,2,3,4,5 local=1,2,3,4,5 inside=$Inside region=$Region pos=$Position live=1 claimed=1"
        Emit-Squin ACTOR $T "phase=$Phase ordinal=2 owner=1 actor=1,2,3,6,7 local=1,2,3,6,7 inside=$Inside region=$Region pos=$Position live=1 claimed=1"
    }
    Emit-Squin START 0 'initialRegion=20,32 destination=-62176.2,368.1,16461.9 nativeMovementOnly=1'
    Emit-SquinActors START 0 '20,32' '0,0,0,0,0' '-51177,1581,2625'
    Emit-Squin ORDER 100 "stage=TRAVEL owner=$owner actor=$actor waypoint=-62176.2,368.1,16461.9 nativePlayerOrder=1 exactQueuedOrder=1 submitted=1 attempts=1"
    Emit-Squin ARRIVED 10000 'region=18,35 nativeLocationReached=1 nativeOrdersEmpty=1'
    Emit-SquinActors ARRIVED 10000 '18,35' '0,0,0,0,0' '-62176.2,368.1,16461.9'
    Emit-Squin ORDER 10010 "stage=ENTRY owner=$owner actor=$actor waypoint=-62580,330,16290 nativePlayerOrder=1 exactQueuedOrder=1 submitted=1 attempts=1"
    Emit-Squin ENTRY 12000 'nativeLocationReached=1 nativeOrdersEmpty=1'
    Emit-Squin ORDER 12010 "stage=ROOM owner=$owner actor=$actor waypoint=-62580,330,16286 nativePlayerOrder=1 exactQueuedOrder=1 submitted=1 attempts=1"
    Emit-SquinActors READY 13000 '18,35' $room '-62580,330,16286'
    Emit-Squin READY 13000 'region=18,35 allNativeInside=1 rosterComplete=1 pairedWorld=1 nativeLocationReached=1 nativeOrdersEmpty=1'
    New-SquinEvidence $Side -FirstMs 13000
    Emit-Squin TERMINAL 28000 'pass=1 observerStarted=1 observerPass=1 nativeMovementOnly=1'
}
$svh=@(New-SquinVisitEvidence HOST);$svj=@(New-SquinVisitEvidence JOIN)
Assert-Squin $svh $svj $true 'native three-stage journey precedes the unchanged complete physical observer' -Visit
Assert-Squin $sh $sj $false 'observer alone is not an autonomous Squin journey proof' -Visit
foreach($change in @(
    @('exactQueuedOrder=1','exactQueuedOrder=0'),
    @('initialRegion=20,32','initialRegion=18,35'),
    @('allNativeInside=1','allNativeInside=0'),
    @('attempts=1','attempts=2'),
    @('observerPass=1','observerPass=0'),
    @('phase=ARRIVED ordinal=2','phase=OTHER ordinal=2')
)){
    Assert-Squin $svh @($svj|ForEach-Object {$_.Replace($change[0],$change[1])}) $false "Squin journey rejects $($change[0]) -> $($change[1])" -Visit
}
foreach($field in @('nativeLocationReached','nativeOrdersEmpty')){
    foreach($replacement in @("$field=0",'')){
        $bad=@($svj|ForEach-Object {if($_ -match 'ENVSQUIN READY '){$_.Replace("$field=1",$replacement)}else{$_}})
        Assert-Squin $svh $bad $false "indoor membership cannot replace complete furnishing arrival: $field" -Visit
    }
}
Assert-Squin $svh @($svj|Where-Object {$_ -notmatch 'ENVSQUIN ORDER .*stage=TRAVEL '}) $false 'actual cross-region native move order cannot be omitted' -Visit
Write-Host 'EnvironmentItemsFullRoom semantic checks passed'
