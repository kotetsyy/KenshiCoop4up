$ErrorActionPreference='Stop'
Import-Module (Join-Path $PSScriptRoot '../CoopOracles.psm1') -Force
# These fixtures exercise the exported consumer, not implementation text. Removing
# exact census/parent/birth binding must turn the rejection cases below green.
function New-ParentLifecycleFixture([string]$Role,[int]$Members=2,[switch]$Recreated) {
    $local=if($Role -ceq 'HOST'){10}else{3000000010}
    $parent=if($Role -ceq 'HOST'){'1.2.3.4.5'}else{'1.22.33.44.4294967295'}
    function Birth([string]$Hand,[int]$Member) {
        "[procworld] SUBSET_BIRTH generation=1 origin=1 saveFlags=15 sid='3460-otto.mod' function=6 handRead=1 hand=$Hand refmask=4 sourceReadFlags=15 sourceState=1 sourceInstance=1 sourceContainer=1 sourceBase=1 sourceBaseDatafile=1 scopeGeneration=1 scopeGenerated=1 scopeBedsOnly=1 scopeSource=2 sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='61' sourceBaseSidLength=13 sourceBaseSidFlags=3 sourceBaseSidCopied=13 sourceBaseSidHex='333436302d6f74746f2e6d6f64' sourceInstanceIdLength=1 sourceInstanceIdFlags=3 sourceInstanceIdCopied=1 sourceInstanceIdHex='$('{0:x2}' -f (98+$Member))' sourceRefIdLength=13 sourceRefIdFlags=3 sourceRefIdCopied=13 sourceRefIdHex='333436302d6f74746f2e6d6f64'"
    }
    foreach($n in 0..($Members-1)){if($Members -gt 0){Birth "6.7.8.$($n+9).$local" $n}}
    foreach($phase in @('first_entry','absent','reentered')) {
        $id=if($phase -ceq 'first_entry'){1}elseif($phase -ceq 'absent'){2}else{3}
        $epoch=if($id -eq 3){8}else{7};$region=if($id -eq 2){'24,34'}else{'25,34'}
        $count=if($id -eq 2){0}else{$Members};$clock=if($id -eq 1){20000}elseif($id -eq 2){150000}else{270000}
        $birthSamples=if($id -eq 3 -and $Recreated){$Members*2}else{$Members}
        if($id -eq 3 -and $Recreated){foreach($n in 0..($Members-1)){if($Members -gt 0){Birth "6.7.8.$($n+9).$($local+1)" $n}}}
        "[procworld] CENSUSBEGIN role=$Role world=99 load=3 census=$id count=1 source=native"
        "[procworld] CATALOG role=$Role world=99 load=3 census=$id region=$region epoch=$epoch complete=1 count=1 preserved=$count digest=1234abcd source=native"
        "[procworld] OBJECT role=$Role world=99 load=3 census=$id region=$region epoch=$epoch id=42 category=1 sid='camp' pos=1,2,3 yaw=0 rotationX=0 rotationY=0 rotationZ=0 rotationW=1 floor=0 flags=0 function=5 state=0 progress=1 owner='' town='' townPos=0,0,0 inside='' insidePos=0,0,0 source=native"
        foreach($n in 0..($count-1)) {
            if($count -eq 0){continue}
            $serial=if($id -eq 3 -and $Recreated){$local+1}else{$local};$hand="6.7.8.$($n+9).$serial";$layout='{0:x2}' -f (98+$n)
            $scope="role=$Role world=99 load=3 census=$id region=$region epoch=$epoch hand=$hand sid='3460-otto.mod' function=6"
            "[procworld] PRESERVED $scope category=1 pos=$($n+1),2,3 yaw=0 rotationX=0 rotationY=0 rotationZ=0 rotationW=1 floor=0 flags=4 state=0 progress=1 owner='' town='' townPos=0,0,0 inside='house' insidePos=10,11,12 source=native"
            "[procworld] PERSISTENT_ID $scope identityRead=1 baseIndex=1 modIndex=2 modified=0 uidLength=0 uidTruncated=0 uidHex='' layoutLength=1 layoutTruncated=0 layoutHex='$layout' sourceGeneration=1 sourceBirthSamples=$birthSamples source=native"
            "[procworld] PARENT_ID $scope parentTrace=1 parentExists=1 parentRead=1 parentHandRead=1 parentCurrent=1 parentInsideRead=1 parentInsideMatches=1 parentOwnerPlayer=0 parentHand=$parent parentInsideHand=$parent parentBase=4 parentMod=5 parentModified=0 parentPositionFinite=1 parentPos=1e-05,-2E-06,3 parentSidLength=1 parentSidTruncated=0 parentSidHex='64' parentUidLength=1 parentUidTruncated=0 parentUidHex='65' parentLayoutLength=0 parentLayoutTruncated=0 parentLayoutHex='' source=native"
        }
        "[procworld] REGIONEND role=$Role world=99 load=3 census=$id region=$region epoch=$epoch count=1 preserved=$count source=native"
        "[procworld] CENSUSEND role=$Role world=99 load=3 census=$id complete=1 count=1 beds=1 preserved=$count source=native"
        $phaseEpoch=if($id -eq 2){0}else{$epoch}
        "SCENARIO PARENTLIFE role=$Role phase=$phase ok=1 world=99 load=3 census=$id region=25,34 epoch=$phaseEpoch subset=$count t=$clock source=native"
    }
}
function New-ParentLifecycleSavedAliasFixture([string]$Role) {
    $local=if($Role -ceq 'HOST'){10}else{3000000010}
    $hand="6.7.8.9.$local";$parent=if($Role -ceq 'HOST'){'1.2.3.4.5'}else{'1.22.33.44.4294967295'}
    $saved=if($Role -ceq 'HOST'){'66'}else{'67'}
    $sid='333436302d6f74746f2e6d6f64';$collection='302d6275696c64696e676c697374'
    $birth="[procworld] SUBSET_BIRTH generation=1 origin=1 saveFlags=15 sid='3460-otto.mod' function=6 handRead=1 hand=$hand refmask=4 sourceReadFlags=15 sourceState=1 sourceInstance=1 sourceContainer=1 sourceBase=1 sourceBaseDatafile=1 scopeGeneration=1 scopeGenerated=1 scopeBedsOnly=1 scopeSource=2 sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='61' sourceBaseSidLength=13 sourceBaseSidFlags=3 sourceBaseSidCopied=13 sourceBaseSidHex='$sid' sourceInstanceIdLength=1 sourceInstanceIdFlags=3 sourceInstanceIdCopied=1 sourceInstanceIdHex='62' sourceRefIdLength=13 sourceRefIdFlags=3 sourceRefIdCopied=13 sourceRefIdHex='$sid'"
    $loaded="[procworld] SUBSET_BIRTH generation=1 origin=0 saveFlags=13 sid='3460-otto.mod' function=6 handRead=1 hand=$hand refmask=0 sourceReadFlags=15 sourceState=1 sourceInstance=1 sourceContainer=1 sourceBase=1 sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='69' sourceBaseSidLength=13 sourceBaseSidFlags=3 sourceBaseSidCopied=13 sourceBaseSidHex='$sid' sourceInstanceIdLength=1 sourceInstanceIdFlags=3 sourceInstanceIdCopied=1 sourceInstanceIdHex='$saved' sourceRefIdLength=13 sourceRefIdFlags=3 sourceRefIdCopied=13 sourceRefIdHex='$sid'"
    $saveIdentity="generation=1 sample=7 thread=42 read=1 current=1 hand=$hand function=6 base=1 mod=2 modified=0 sidLength=13 sidFlags=3 sidCopied=13 sidHex='$sid' layoutLength=1 layoutFlags=3 layoutCopied=1 layoutHex='62' parentRead=1 parentCurrent=1 insideMatches=1 parentHand=$parent parentBase=4 parentMod=5 parentModified=0 parentSidLength=1 parentSidFlags=3 parentSidCopied=1 parentSidHex='64' parentUidLength=1 parentUidFlags=3 parentUidCopied=1 parentUidHex='65' parentLayoutLength=0 parentLayoutFlags=3 parentLayoutCopied=0 parentLayoutHex=''"
    $saveEntry="[procworld] SAVE_ID phase=entry $saveIdentity uidLength=0 uidFlags=3 uidCopied=0 uidHex=''"
    $saveReturn="[procworld] SAVE_ID phase=return $saveIdentity uidLength=1 uidFlags=3 uidCopied=1 uidHex='$saved'"
    # Constructor sample 41 and load sample 99 are independent of SAVE_ID sample 7.
    $ctor="[procworld] SAVE_SOURCE_CTOR generation=1 sample=41 thread=42 caller=0000000140551A5F imageBase=0000000140000000 receiver=0000000000000100 result=0000000000000100 resultMatches=1 sourceArg=0000000000000400 baseArg=0000000000000500 collectionArg=0000000000000300 idArg=000000000000000A entryFlags=15 returnFlags=31 stateInstancePtr=0000000000000200 stateSourceMatchesArg=1 suppliedCollectionReadFlags=3 suppliedCollectionType=30 suppliedCollectionSourceRelationFlags=1 suppliedCollectionSourceMatchesArg=1 suppliedCollectionSidLength=14 suppliedCollectionSidFlags=3 suppliedCollectionSidCopied=14 suppliedCollectionSidHex='$collection' sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='68' baseSidLength=13 baseSidFlags=3 baseSidCopied=13 baseSidHex='$sid' entryUidLength=0 entryUidFlags=3 entryUidCopied=0 entryUidHex='' returnUidLength=1 returnUidFlags=3 returnUidCopied=1 returnUidHex='$saved' stateUidLength=1 stateUidFlags=3 stateUidCopied=1 stateUidHex='$saved'"
    $edge="[procworld] SAVE_EDGE generation=1 generationAfter=1 sample=7 thread=42 normalReturn=1 outputMatches=1 sourceMatches=1 collectionPresent=1 readFlags=3 state=1 instance=1 container=1 sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='68' savedUidLength=1 savedUidFlags=3 savedUidCopied=1 savedUidHex='$saved' sourceStatePtr=0000000000000100 sourceInstancePtr=0000000000000200 suppliedCollectionPtr=0000000000000300 suppliedCollectionReadFlags=3 suppliedCollectionType=30 suppliedCollectionSourceRelationFlags=1 suppliedCollectionSourceMatchesArg=1 suppliedCollectionSidLength=14 suppliedCollectionSidFlags=3 suppliedCollectionSidCopied=14 suppliedCollectionSidHex='$collection' saveContainerMatchesState=1"
    $load="[procworld] LOAD_INSTANCE_SOURCE generation=1 sample=99 thread=42 receiver=0000000000000600 state=0000000000000100 source=0000000000000700 instance=0000000000000800 objectDatas=0000000000000700 objectDatasMatchesSource=1 readFlags=31 groupType=4 dataFileLength=1 dataFileFlags=3 dataFileCopied=1 dataFileHex='69' sourceNameLength=1 sourceNameFlags=3 sourceNameCopied=1 sourceNameHex='69' stateUidLength=1 stateUidFlags=3 stateUidCopied=1 stateUidHex='$saved' baseSidLength=13 baseSidFlags=3 baseSidCopied=13 baseSidHex='$sid' refIdLength=13 refIdFlags=3 refIdCopied=13 refIdHex='$sid' zoneRegionFlags=15 zoneRegion=25,34"
    foreach($line in @(New-ParentLifecycleFixture $Role 1)) {
        if($line -match 'SUBSET_BIRTH '){$birth;continue}
        if($line -match 'PERSISTENT_ID .*census=1 '){$line.Replace('sourceBirthSamples=1','sourceBirthSamples=1 identityAddress=000000000000000A');continue}
        if($line -match 'PERSISTENT_ID .*census=3 '){
            $line.Replace("uidLength=0 uidTruncated=0 uidHex='' layoutLength=1 layoutTruncated=0 layoutHex='62'","uidLength=1 uidTruncated=0 uidHex='$saved' layoutLength=0 layoutTruncated=0 layoutHex=''").Replace('baseIndex=1 modIndex=2 modified=0','baseIndex=-1 modIndex=-1 modified=0').Replace('sourceBirthSamples=1','sourceBirthSamples=2');continue
        }
        if($line -match 'PARENTLIFE .*phase=absent '){$line;$loaded;$load;continue}
        if($line -match 'PARENTLIFE .*phase=first_entry '){
            "SCENARIO PARENTORIGIN role=$Role world=99 load=3 census=1 region=25,34 epoch=7 hand=$hand sid='3460-otto.mod' function=6 generation=1 canonical=1 savedAlias=0 savedReload=0 sourceNameHex='61' originLayoutHex='62' originParentSidHex='64' originParentUidHex='65' savedUidHex='' source=native_member_alias ownership=UNPROVEN mutationPermission=0"
            $line;$saveEntry;$ctor;$saveReturn;$edge;continue
        }
        if($line -match 'PARENTLIFE .*phase=reentered '){
            "SCENARIO PARENTORIGIN role=$Role world=99 load=3 census=3 region=25,34 epoch=8 hand=$hand sid='3460-otto.mod' function=6 generation=1 canonical=1 savedAlias=1 savedReload=1 sourceNameHex='61' originLayoutHex='62' originParentSidHex='64' originParentUidHex='65' savedUidHex='$saved' source=native_member_alias ownership=UNPROVEN mutationPermission=0"
        }
        $line
    }
}
$script:cases=0
function Assert-ParentLifecycle($H,$J,[string]$Want,[string]$Name,[hashtable]$Metrics=@{}) {
    Reset-GateResults
    $status=Test-ProceduralParentLifecycle -HostLines @($H) -JoinLines @($J)
    $g=@(Get-GateResults)[-1]
    if($status -cne $Want -or $g.status -cne $Want){throw "$Name expected $Want, got $status / $($g.detail)"}
    foreach($key in $Metrics.Keys){if($g.metrics[$key] -cne $Metrics[$key]){throw "$Name metric $key expected $($Metrics[$key]), got $($g.metrics[$key])"}}
    if($g.metrics.globalLifetimeCertified -ne $false -or $g.metrics.safeMutationCertified -ne $false){throw "$Name overclaims lifetime/mutation"}
    ++$script:cases
}
$h=@(New-ParentLifecycleFixture HOST);$j=@(New-ParentLifecycleFixture JOIN)
Assert-ParentLifecycle $h $j PASS 'retained exact births and different local UInt32 serials' @{retained=4;recreated=0}
Assert-ParentLifecycle @(New-ParentLifecycleFixture HOST -Recreated) @(New-ParentLifecycleFixture JOIN -Recreated) PASS 'new factory births after nonempty certified absence' @{retained=0;recreated=4}
Assert-ParentLifecycle @(New-ParentLifecycleFixture HOST 1) @(New-ParentLifecycleFixture JOIN 1) PASS 'dynamic one-member population'
Assert-ParentLifecycle @(New-ParentLifecycleFixture HOST 3) @(New-ParentLifecycleFixture JOIN 3) PASS 'dynamic three-member population'
foreach($pair in @(@('origin=1','origin=0'),@('scopeGenerated=1','scopeGenerated=0'),@('scopeBedsOnly=1','scopeBedsOnly=0'),@('sourceBaseDatafile=1','sourceBaseDatafile=0'))){
    Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace($pair[0],$pair[1])}) FAIL "initial generation requires positive $($pair[0])"
}
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] SUBSET_BIRTH '){$_.Replace('origin=1 ','')}else{$_}}) FAIL 'missing initial origin is not generated proof'
$savedHost=@(New-ParentLifecycleSavedAliasFixture HOST);$savedJoin=@(New-ParentLifecycleSavedAliasFixture JOIN)
Assert-ParentLifecycle $savedHost $savedJoin PASS 'literal local saved UID retains original cohort despite changed native encoding' @{retained=0;recreated=2}
Assert-ParentLifecycle $savedHost @($savedJoin|Where-Object {$_ -notmatch '\] SAVE_SOURCE_CTOR '}) FAIL 'saved alias needs its owning native constructor'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {$_.Replace('idArg=000000000000000A','idArg=000000000000000B')}) FAIL 'constructor must receive original exact instanceID member'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {$_;if($_ -match '\] SAVE_SOURCE_CTOR '){$_}}) FAIL 'same-member constructor must be unambiguous'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {$_.Replace('returnUidCopied=1','returnUidCopied=0')}) FAIL 'partial saved UID is not alias proof'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {if($_ -match '\] SUBSET_BIRTH .*origin=0 '){$_.Replace('sourceInstanceIdCopied=1','sourceInstanceIdCopied=0')}else{$_}}) FAIL 'partial returned source ID cannot bind alias'
Assert-ParentLifecycle $savedHost @($savedJoin|Where-Object {$_ -notmatch '\] LOAD_INSTANCE_SOURCE '}) FAIL 'saved UID needs positive loaded state'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {if($_ -match '\] PARENT_ID .*census=3 '){$_.Replace("parentUidHex='65'","parentUidHex='66'")}else{$_}}) FAIL 'different returned parent cannot inherit original cohort'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {if($_ -match 'SCENARIO PARENTORIGIN .*census=3 '){$_.Replace('census=3','census=2')}else{$_}}) FAIL 'stale scenario alias cannot bind current native row'
Assert-ParentLifecycle $savedHost @($savedJoin|Where-Object {$_ -notmatch '\] (SAVE_ID|SAVE_SOURCE_CTOR|SAVE_EDGE|LOAD_INSTANCE_SOURCE) '}) FAIL 'scenario alias flags alone cannot certify saved cohort'
Assert-ParentLifecycle $savedHost @($savedJoin|ForEach-Object {if($_ -match '\] SUBSET_BIRTH .*origin=1 '){$_.Replace('origin=1','origin=0')}else{$_}}) FAIL 'saved origin zero cannot establish initial generation'
Assert-ParentLifecycle @(New-ParentLifecycleFixture HOST 0) @(New-ParentLifecycleFixture JOIN 0) FAIL 'all-empty is not identity proof'
Assert-ParentLifecycle $h @(New-ParentLifecycleFixture JOIN 1) FAIL 'current membership mismatch'
foreach($kind in @('PARENT_ID','PERSISTENT_ID','PRESERVED','CENSUSEND')) {
    Assert-ParentLifecycle $h @($j|Where-Object {$_ -notmatch "\] $kind .*census=3 "}) FAIL "missing current $kind"
    Assert-ParentLifecycle $h @($j|ForEach-Object {$_;if($_ -match "\] $kind .*census=3 "){$_}}) FAIL "duplicate current $kind"
}
foreach($pair in @(
    @('parentExists=1','parentExists=0'),@('parentRead=1','parentRead=0'),@('parentCurrent=1','parentCurrent=0'),
    @('parentHand=1.22.33.44.4294967295','parentHand=0.0.0.0.0'),@('parentHand=1.22.33.44.4294967295','parentHand=1.22.33.44.4294967296'),
    @('parentUidTruncated=0','parentUidTruncated=1'),@("parentUidHex='65'",''),@("parentLayoutHex=''",''),
    @("uidHex=''",''),@('baseIndex=1','baseIndex=no'),@('parentBase=4','parentBase=2147483648'),
    @('sourceNameFlags=3','sourceNameFlags=1'),@('sourceNameCopied=1','sourceNameCopied=0'),@("sourceNameHex='61'",''),
    @('sourceReadFlags=15','sourceReadFlags=19'),@('sourceInstanceIdLength=1','sourceInstanceIdLength=161'),
    @('parentPos=1e-05,-2E-06,3','parentPos=NaN,0,0'),@('parentPos=1e-05,-2E-06,3','parentPos=Infinity,0,0'),
    @('parentPos=1e-05,-2E-06,3','parentPos=1e999,0,0'),@('epoch=8','epoch=7')
)) { Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace($pair[0],$pair[1])}) FAIL "reject malformed $($pair[0])" }
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] PARENT_ID .*census=3 '){$_.Replace('load=3','load=4')}else{$_}}) FAIL 'parent cannot bind to other local load'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] PERSISTENT_ID .*census=3 '){$_.Replace('epoch=8','epoch=9')}else{$_}}) FAIL 'child cannot bind to other current epoch'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] PARENT_ID .*census=3 '){$_.Replace('census=3','census=1')}else{$_}}) FAIL 'stale parent row is not current'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] PARENT_ID .*census=3 '){$_.Replace('parentRead=1','parentRead=1 parentRead=1')}else{$_}}) FAIL 'duplicate explicit fields'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=3 .*hand=6.7.8.10.'){ $_.Replace("layoutHex='63'","layoutHex='62'") }else{$_}}|ForEach-Object {if($_ -match 'SUBSET_BIRTH .*hand=6.7.8.10.'){$_.Replace("sourceInstanceIdHex='63'","sourceInstanceIdHex='62'")}else{$_}}) FAIL 'duplicate candidate multiplicity is ambiguous'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=3 '){$_.Replace('3000000010','3000000011')}else{$_}}) FAIL 'changed serial without new birth is not recreation'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('sourceBirthSamples=2','sourceBirthSamples=4');if($_ -match 'SUBSET_BIRTH '){$_}}) FAIL 'ambiguous exact-hand birth'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=absent '){$_.Replace('census=2','census=1')}else{$_}}) FAIL 'receipt cannot choose nearest or stale census'
Assert-ParentLifecycle $h @($j|Where-Object {$_ -notmatch 'PARENTLIFE .*phase=absent '}) FAIL 'missing absence phase'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_;if($_ -match 'PARENTLIFE .*phase=absent '){$_}}) FAIL 'duplicate phase'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=2 '){$_.Replace('region=24,34','region=25,34')}else{$_}}) FAIL 'empty target region is not registry absence'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'CENSUSEND .*census=2 '){$_.Replace('complete=1','complete=0')}else{$_}}) FAIL 'incomplete registry is not absence'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=2 ' -and $_ -match '\] (CATALOG|OBJECT|REGIONEND) '){return};if($_ -match 'census=2 '){$_.Replace('count=1','count=0').Replace('beds=1','beds=0')}else{$_}}) FAIL 'empty entire registry is not absence'
# Reorder only metadata within a current census: parent must follow its child identity.
$reordered=New-Object 'System.Collections.Generic.List[string]'
foreach($line in $j){if($line -match '\] PERSISTENT_ID .*census=3 '){$saved=$line;continue};$reordered.Add($line);if($line -match '\] PARENT_ID .*census=3 '){$reordered.Add($saved)}}
Assert-ParentLifecycle $h @($reordered) FAIL 'reordered parent before child metadata'
$interrupted=@($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=reentered '){'[procworld] CENSUSBEGIN role=JOIN world=99 load=3 census=4 count=1 source=native'};$_})
Assert-ParentLifecycle $h $interrupted FAIL 'partial newer census invalidates older current scope'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=reentered '){$_.Replace('t=270000','t=149999')}else{$_}}) FAIL 'elapsed phase order is strict'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=first_entry '){$_.Replace('t=20000','t=100001')}else{$_}}) FAIL 'first-entry deadline unchanged'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=3 ' -and $_ -match '\] OBJECT '){$_.Replace('id=42','id=43')}else{$_}}) FAIL 'managed HOST logical ID cannot be replaced'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=3 ' -and $_ -match '\] PRESERVED '){$_.Replace('rotationX=0 rotationY=0 rotationZ=0 rotationW=1','rotationX=0.7071 rotationY=0 rotationZ=0 rotationW=0.7071')}else{$_}}) FAIL 'all eighteen native descriptor fields retained'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('load=3','load=7')}) PASS 'each peer has its own current load domain'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('parentPos=1e-05,-2E-06,3','parentPos=0.00001,-0.000002,3')}) PASS 'negative exponent coordinates compare numerically'
$sameHandBirth=@(New-ParentLifecycleFixture JOIN -Recreated|ForEach-Object {$_.Replace('3000000011','3000000010')})
Assert-ParentLifecycle $h $sameHandBirth PASS 'reused full hand needs new exact factory birth, not changed serial' @{retained=2;recreated=2}
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace("parentUidLength=1 parentUidTruncated=0 parentUidHex='65'","parentUidLength=0 parentUidTruncated=0 parentUidHex=''")}) FAIL 'empty parent UID cannot distinguish parent instances'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match '\] PARENT_ID .*census=3 '){$_.Replace('role=JOIN','role=HOST')}else{$_}}) FAIL 'wrong-role metadata cannot bind'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=reentered '){$_.Replace('subset=2','subset=1')}else{$_}}) FAIL 'receipt cannot narrow actual current candidate population'
$phaseSwap=@($j|ForEach-Object {if($_ -match 'PARENTLIFE .*phase=first_entry '){$_.Replace('phase=first_entry','phase=absent')}elseif($_ -match 'PARENTLIFE .*phase=absent '){$_.Replace('phase=absent','phase=first_entry')}else{$_}})
Assert-ParentLifecycle $h $phaseSwap FAIL 'phase order cannot be relabeled'
$lateBirth=New-Object 'System.Collections.Generic.List[string]'
$pending=@()
foreach($line in @(New-ParentLifecycleFixture JOIN -Recreated)){
    if($line -match 'SUBSET_BIRTH .*3000000011 '){$pending+=$line;continue}
    $lateBirth.Add($line)
    if($line -match 'CENSUSBEGIN .*census=3 '){foreach($birth in $pending){$lateBirth.Add($birth)}}
}
Assert-ParentLifecycle $h @($lateBirth) FAIL 'birth inside reentry census is not a pre-census lifecycle witness'
$outsideRegion=New-Object 'System.Collections.Generic.List[string]'
$pending=@()
foreach($line in $j){
    if($line -match '\] PARENT_ID .*census=3 '){$pending+=$line;continue}
    $outsideRegion.Add($line)
    if($line -match '\] REGIONEND .*census=3 '){foreach($row in $pending){$outsideRegion.Add($row)}}
}
Assert-ParentLifecycle $h @($outsideRegion) FAIL 'parent metadata after region end is not current region evidence'
function Set-ParentLifecycleNoncandidate([string[]]$Lines) {
    foreach($line in $Lines){
        if($line -match '\] PARENT_ID .*hand=6\.7\.8\.10\.'){continue}
        if($line -match '\] PERSISTENT_ID .*hand=6\.7\.8\.10\.'){
            $line=$line.Replace("uidLength=0 uidTruncated=0 uidHex=''","uidLength=1 uidTruncated=0 uidHex='66'")
        }
        if($line -match 'PARENTLIFE .*phase=(first_entry|reentered) '){$line=$line.Replace('subset=2','subset=1')}
        $line
    }
}
$hn=@(Set-ParentLifecycleNoncandidate $h);$jn=@(Set-ParentLifecycleNoncandidate $j)
Assert-ParentLifecycle $hn $jn PASS 'bounded readable nonempty UID is not a candidate and needs no parent binding' @{retained=2;recreated=0}
foreach($pair in @(@("uidHex='66'",''),@('uidLength=1 uidTruncated=0','uidLength=1 uidTruncated=1'),@('identityRead=1','identityRead=0'))){
    Assert-ParentLifecycle $hn @($jn|ForEach-Object {$_.Replace($pair[0],$pair[1])}) FAIL 'unreadable UID cannot safely exclude a current member'
}
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('sourceGeneration=1','sourceGeneration=2')}) FAIL 'stale generation birth cannot bind current hand'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('generation=1','generation=2').Replace('sourceGeneration=1','sourceGeneration=2').Replace('scopeGeneration=1','scopeGeneration=2')}) PASS 'generation belongs to each peer independently'
foreach($field in @('sourceGeneration=1 ','sourceBirthSamples=2 ')){
    Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace($field,'')}) FAIL 'missing current native generation/counter anchor'
}
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('sourceGeneration=1','sourceGeneration=0')}) FAIL 'source generation must be nonzero'
Assert-ParentLifecycle $h @($j|ForEach-Object {if($_ -match 'census=3 '){$_.Replace('sourceGeneration=1','sourceGeneration=2')}else{$_}}) FAIL 'generation cannot change within a role lifecycle'
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('sourceBirthSamples=2','sourceBirthSamples=3')}) FAIL 'missing current-generation source prefix cannot certify uniqueness'
function Add-ParentLifecycleBirthPrefix([string[]]$Lines,[int]$Samples) {
    $template=@($Lines|Where-Object {$_ -match 'SUBSET_BIRTH '})[0]
    for($n=0;$n -lt ($Samples-2);++$n){$template -replace 'hand=\d+\.\d+\.\d+\.\d+\.\d+',"hand=6.70.80.$($n+100).10"}
    foreach($line in $Lines){$line.Replace('sourceBirthSamples=2',"sourceBirthSamples=$Samples")}
}
$h127=@(Add-ParentLifecycleBirthPrefix $h 127);$j127=@(Add-ParentLifecycleBirthPrefix $j 127)
Assert-ParentLifecycle $h127 $j127 PASS 'complete127-row generation prefix below native cap'
foreach($samples in @(128,129)){
    Assert-ParentLifecycle @(Add-ParentLifecycleBirthPrefix $h $samples) @(Add-ParentLifecycleBirthPrefix $j $samples) FAIL 'saturated birth counter cannot certify retained or recreated sources'
}
Assert-ParentLifecycle $h127 @($j127|Where-Object {$_ -notmatch 'hand=6.70.80.100.10 '}) FAIL 'missing unselected current-generation history also invalidates source completeness'
$hns=@($hn|ForEach-Object {$_.Replace('3460-otto.mod','64614-rebirth.mod').Replace('function=6','function=25').Replace('333436302d6f74746f2e6d6f64','36343631342d726562697274682e6d6f64').Replace('sourceBaseSidLength=13','sourceBaseSidLength=17').Replace('sourceBaseSidCopied=13','sourceBaseSidCopied=17').Replace('sourceRefIdLength=13','sourceRefIdLength=17').Replace('sourceRefIdCopied=13','sourceRefIdCopied=17')})
$jns=@($jn|ForEach-Object {$_.Replace('3460-otto.mod','64614-rebirth.mod').Replace('function=6','function=25').Replace('333436302d6f74746f2e6d6f64','36343631342d726562697274682e6d6f64').Replace('sourceBaseSidLength=13','sourceBaseSidLength=17').Replace('sourceBaseSidCopied=13','sourceBaseSidCopied=17').Replace('sourceRefIdLength=13','sourceRefIdLength=17').Replace('sourceRefIdCopied=13','sourceRefIdCopied=17')})
Assert-ParentLifecycle $hns $jns PASS 'skeleton function25 nonempty UID follows the same validated exclusion rule'
$oldHost=@($h|Where-Object {$_ -match 'SUBSET_BIRTH '}|ForEach-Object {$_.Replace('generation=1','generation=9')})
$oldJoin=@($j|Where-Object {$_ -match 'SUBSET_BIRTH '}|ForEach-Object {$_.Replace('generation=1','generation=9')})
Assert-ParentLifecycle @($oldHost+$h) @($oldJoin+$j) PASS 'other-generation history remains diagnostic and cannot supply current bindings'
$unrelated=$j[0] -replace 'hand=\d+\.\d+\.\d+\.\d+\.\d+','hand=6.70.80.100.10'
$unrelatedReloads=@($unrelated,$unrelated)+@($j|ForEach-Object {$_.Replace('sourceBirthSamples=2','sourceBirthSamples=4')})
Assert-ParentLifecycle $h $unrelatedReloads PASS 'legitimate repeated unrelated source loads do not invalidate current candidate bindings' @{retained=4;recreated=0}
Assert-ParentLifecycle $h @($unrelatedReloads|ForEach-Object {if($_ -match 'hand=6\.70\.80\.100\.10 '){$_.Replace('handRead=1','handRead=0')}else{$_}}) FAIL 'unreadable unrelated history still invalidates source completeness'
foreach($pair in @(@("sid='3460-otto.mod'","sid='64614-rebirth.mod'"),@('function=6','function=25'))){
    $competing=$j[0].Replace($pair[0],$pair[1])
    $competingBirths=@($competing)+@($j|ForEach-Object {$_.Replace('sourceBirthSamples=2','sourceBirthSamples=3')})
    Assert-ParentLifecycle $h $competingBirths FAIL "same full candidate hand with competing $($pair[0]) is ambiguous"
    $competingAfterAbsence=@($sameHandBirth|ForEach-Object {if($_ -match 'CENSUSBEGIN .*census=3 '){$competing};$_.Replace('sourceBirthSamples=4','sourceBirthSamples=5')})
    Assert-ParentLifecycle $h $competingAfterAbsence FAIL "same full candidate hand with competing $($pair[0]) after absence is ambiguous"
}
Assert-ParentLifecycle $h @($j|ForEach-Object {$_.Replace('sourceGeneration=1','sourceGeneration=4294967296')}) FAIL 'native source generation is a full bounded UInt32'
Write-Output "Procedural parent lifecycle actual-consumer assertions: $script:cases"
