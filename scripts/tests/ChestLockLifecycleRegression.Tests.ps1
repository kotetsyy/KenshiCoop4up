$ErrorActionPreference='Stop'
Import-Module (Join-Path $PSScriptRoot '..\CoopOracles.psm1') -Force
. (Join-Path $PSScriptRoot '..\oracles\EnvironmentItems.ps1')
. (Join-Path $PSScriptRoot '..\oracles\SevenSyncNative.ps1')
. (Join-Path $PSScriptRoot '..\oracles\ChestLockLifecycle.ps1')

# Complete observation transcripts exercise the real independent parser and its
# unchanged basic prerequisite. They are not native runtime certification.
function New-ChestLockLifecycleTranscript([string]$Role) {
    $lines=New-Object 'System.Collections.Generic.List[string]'
    $hostRole=if($Role -eq 'HOST'){1}else{0};$offset=if($hostRole){0}else{7000}
    $local=if($hostRole){'1.2.3.4.5'}else{'1.2.3.4.6'}
    $root='10.20.30.40.50';$actor='9.8.7.6.5';$actorCanonical='90.80.70.60.50';$parent='12.13.14.15.16'
    $nonce='0123456789abcdef0123456789abcdef'
    $finalStart=if($hostRole){90000}else{93000}
    function L([string]$Text){$lines.Add($Text)}
    function Phase([string]$Name,[int]$Clock) {
        $basic=if($Name -eq 'required'){0}else{1};$roster=if($basic){2}else{0};$region=if($basic){'2,3'}else{'0,0'}
        $away=if($Clock -ge 86000){1}else{0};$returned=if($Clock -ge 87000 -and $Name -ne 'move_return' -and $Name -notin @('reload_required','reload_run')){1}else{0}
        $unloaded=if($Clock -ge 86000){1}else{0};$reloaded=$returned
        $requested=if(-not $hostRole -and $Clock -ge 88000 -and $Name -notin @('reconnect_required','reconnect_run')){1}else{0}
        $disconnected=if($Clock -ge 88001){1}else{0};$reconnected=if($Clock -ge 89000){1}else{0}
        $load=if($reconnected){4}else{3};$old=if($reloaded){3}else{0};$ready=if($Name -eq 'disconnected'){0}else{1}
        $samples=if($Name -in @('final_complete','complete')){[int](($Clock-$finalStart)/1000)+1}else{0}
        $reason=if($Name -in @('move_away','move_return')){'native_relocation_and_camera_applied'}else{'native_phase_evidence'}
        $session=if($Name -eq 'disconnected'){0}else{1}
        L "CRIT LOCKLIFE role=$Role phase=$Name ok=1 t=$($Clock+$offset) sampleMs=$(1000000+$Clock) world=99 load=$load boundWorld=99 boundLoad=$load oldLoad=$old live=1 ready=$ready session=$session region=$region roster=$roster basic=$basic away=$away returned=$returned unloaded=$unloaded reloaded=$reloaded requested=$requested disconnected=$disconnected reconnected=$reconnected samples=$samples reason=$reason"
    }
    function Barrier([int]$Number,[int]$Peer,[int]$Clock){L "CRIT LOCKLIFE BARRIER role=$Role phase=$Number nonce=$nonce t=$($Clock+$offset) sampleMs=$(1000000+$Clock) world=99 load=3 own=1 peer=$Peer canonical=$root source=private_pair_timing_only"}
    function Region([int]$Clock,[int]$Present,[int]$Load=3){L "CRIT LOCKLIFE REGION role=$Role t=$($Clock+$offset) sampleMs=$(1000000+$Clock) world=99 load=$Load region=2,3 complete=1 count=4 matches=$Present present=$Present source=native_active_zone_registry"}
    function Readback([string]$Name,[int]$Clock,[int]$Scope=0){
        $target=if($Scope -eq 0){$local}elseif($Scope -eq 1){$local -replace '^1\.','2.'}else{$local -replace '^1\.','3.'}
        $readActor=if($Scope -eq 2 -and -not $hostRole){'9.8.7.6.7'}else{$actor}
        $readParent=if($Scope -eq 2 -and -not $hostRole){'22.13.14.15.16'}else{$parent};$load=if($Scope -eq 2){4}else{3}
        L "CRIT LOCKLIFE READ role=$Role phase=$Name t=$($Clock+$offset) sampleMs=$(1000000+$Clock) world=99 load=$load target=$target canonical=$root actor=$readActor actorCanonical=$actorCanonical owner=0 claimed=1 resolved=1 actorPos=1,2,3 parent=$readParent sid='chest' pos=1,2,3 floor=0 heading=0 chestOwner='player' parentOwner='player' parentSid='building' parentPos=5,6,7 complete=1 hasLock=1 locked=0 ownership=1 ok=1 class=2 outside=0 ownerPresent=1"
    }
    function Add-NativeMoveRows([int]$Away,[int]$Clock){
        foreach($member in @(@($actor,1),@('8.8.7.6.6',4))){
            $x=[int]$member[1];if($Away){$x+=60000}
            L "CRIT LOCKLIFE MOVE role=$Role t=$($Clock+$offset) sampleMs=$(1000000+$Clock) away=$Away hand=$($member[0]) target=$x,2,3 terrain=1 applied=1"
        }
    }
    function Poses([int]$Away,[int]$Clock){
        $region=if($Away){'15,3'}else{'2,3'}
        foreach($member in @(@($actor,1),@('8.8.7.6.6',4))){
            $x=[int]$member[1];if($Away){$x+=60000}
            L "CRIT LOCKLIFE POSE role=$Role t=$($Clock+$offset) sampleMs=$(1000000+$Clock) away=$Away hand=$($member[0]) target=$x,2,3 observed=$x,2,3 yaw=0 region=$region terrain=1 read=1 matches=1 ok=1"
        }
    }
    L 'SCENARIO chest_lock_lifecycle start'
    Phase required (-$offset)
    L "CRIT LOCK ANCHOR host=$hostRole have=1 hand=$local"
    L "CRIT LOCK CHEST host=$hostRole hand=$local complete=1 class=2 pos=1,2,3 sid='chest'"
    for($clock=0;$clock -le 78000;$clock+=500){
        if($hostRole -and $clock -in @(10000,33000,43000)){
            $kind=if($clock -eq 10000){'pick1'}elseif($clock -eq 33000){'relock'}else{'pick2'}
            L "CRIT LOCK ACTION host=1 t=$clock sampleMs=$(1000000+$clock) kind=$kind ok=1 target=$local actor=$actor owner=0"
        }
        $epoch=if($clock -lt 13000){0}elseif($clock -lt 33000){1}elseif($clock -lt 46000){2}else{3}
        $locked=if($epoch -in @(0,2)){1}else{0};$t=$clock+$offset
        $phase=if($epoch -eq 0){'pick1'}elseif($epoch -eq 1){'hold1'}elseif($epoch -eq 2){'pick2'}else{'final'}
        $order=if(-not $hostRole -or $clock -lt 10000){'0/0'}elseif($clock -lt 43000){'1/0'}else{'1/1'}
        $task=if($hostRole -and (($clock -ge 10000 -and $clock -lt 13000) -or ($clock -ge 43000 -and $clock -lt 46000))){76}else{1}
        $subject=if($task -eq 76){$local}else{'0.0.0.0.0'}
        L "CRIT LOCK host=$hostRole t=$t locked=$locked epoch=$epoch phase=$phase sampleMs=$(1000000+$clock) world=99 load=3 ready=1"
        L "CRIT LOCK NATIVE host=$hostRole t=$t order=$order task=$task subject5=$subject target5=$local rootBound=1 canonical5=$root"
        L "CRIT LOCK ACTOR host=$hostRole t=$t hand=$actor canonical=$actorCanonical owner=0 owned=1 resolved=1 prepared=$hostRole stat=37 skill=100.000 body=1 stealth=1"
        L "CRIT LOCK FIXTURE host=$hostRole t=$t ready=1 ownership=1 staged2=1 target=$local parent=$parent chestOwner='player' parentOwner='player'"
    }
    L "CRIT LOCKLIFE ROSTER role=$Role t=$(79000+$offset) sampleMs=1079000 world=99 load=3 count=2 index=0 hand=$actor pos=1,2,3 yaw=0 complete=1 source=native_player_registry"
    L "CRIT LOCKLIFE ROSTER role=$Role t=$(79000+$offset) sampleMs=1079000 world=99 load=3 count=2 index=1 hand=8.8.7.6.6 pos=4,2,3 yaw=0 complete=1 source=native_player_registry"
    Region 79000 1;Readback baseline 79000;Phase basic_complete 79000;Barrier 0 0 79000
    Readback baseline_hold 80000;Barrier 0 1 80000
    Phase run 80000;Phase unload_required 80000;Phase unload_run 80000
    Add-NativeMoveRows 1 80000;Phase move_away 80000;Poses 1 80000;Region 80000 1
    for($clock=81000;$clock -le 86000;$clock+=1000){Region $clock 0;Poses 1 $clock}
    Phase unloaded 86000;Phase unload_complete 86000;Barrier 1 0 86000
    Region 87000 0;Poses 1 87000;Barrier 1 1 87000
    Phase reload_required 87000;Phase reload_run 87000
    Add-NativeMoveRows 0 87000;Phase move_return 87000;Poses 0 87000;Region 87000 1;Readback rebind 87000 1
    Phase reloaded 87000;Phase reload_complete 87000;Barrier 2 0 87000;Barrier 2 1 88000
    Phase reconnect_required 88000;Phase reconnect_run 88000
    if(-not $hostRole){
        L '[coop-ui] disconnect'
        L 'NATIVE_DROP n=1 path=stop-request conn=20 player=0 reason=1000 lane=0 type=0 bytes=0 role=join phase=5 members=3 world=99 load=3 epoch=2 localReady=1 peerReady=1 admitted=1 closed=0 ageMs=50000 expectedWorld=0 expectedLoad=0 pub=0/0 pending=0,0,0 states=2 delayed=0 detail=local NetLink::stop'
        L '[coop-ui] connect: role=JOIN transport=udp peer=0 ownRanks={1} src=env'
        Phase reconnect_requested 88000
    }else{
        L 'NATIVE_DROP n=1 path=provider-disconnected conn=10 player=1 reason=1000 lane=0 type=0 bytes=0 role=host phase=5 members=3 world=99 load=0 epoch=2 localReady=1 peerReady=1 admitted=1 closed=0 ageMs=50000 expectedWorld=99 expectedLoad=3 pub=0/0 pending=0,0,0 states=2 delayed=0 detail=remote closed'
        L 'handshake: peer left id=1'
    }
    Phase disconnected 88001
    if(-not $hostRole){
        L 'peer connected id=1 (proto v17) - received WELCOME'
        L "[load] GO id=4 name='native-fixture' fp=123 MATCH -> loading"
        L '[boot] WORLD-LIVE: waiting for complete procedural region reconciliation'
        L '[boot] READY->host loadId=4 completed-world-live procedural-regions-reconciled'
    }else{
        L "[boot] GO->join id=4 name='native-fixture' fp=123 (push on connect)"
        L '[boot] READY<-join id=1 loadId=4'
    }
    Region 89000 1 4;Readback rebind 89000 2
    Phase reconnected 89000;Phase reconnect_complete 89000;Barrier 3 0 89000;Barrier 3 1 $finalStart
    Phase final_required $finalStart;Phase final_run $finalStart
    # HOST continues observing after its own final signal while JOIN completes.
    $last=if($hostRole){33}else{30}
    for($i=0;$i -le $last;$i++){
        $clock=$finalStart+$i*1000;Region $clock 1 4;Readback final $clock 2
        if($i -eq 30){Barrier 4 0 $clock}
    }
    $clock=$finalStart+$last*1000;Barrier 4 1 $clock;Phase final_complete $clock;Phase complete $clock
    L 'SCENARIO RESULT PASS'
    return ,$lines.ToArray()
}

# Insert scalar-only streaming intervals into otherwise complete parser inputs.
# A post-unload wait must earn a NEW six-sample absence window before release.
function Add-LockStreamingWait([string[]]$Lines,[string]$Stage) {
    $away=$Stage -eq 'away';$shift=if($away){10000}else{5000}
    $anchor=if($away){'LOCKLIFE REGION .*sampleMs=1087000 .*present=0 '}else{'LOCKLIFE REGION .*sampleMs=1087000 .*present=1 '}
    $template=@($Lines|Where-Object {$_ -match $(if($away){'phase=unloaded '}else{'phase=reloaded '})})[0]
    $template=$template -replace 'phase=(unloaded|reloaded) ','phase=streaming_wait ' -replace 'ready=1 ','ready=0 ' -replace 'reason=\S+',"reason=controlled_native_streaming_$Stage"
    if(-not $away){$template=$template -replace 'reloaded=1 ','reloaded=0 ' -replace 'oldLoad=3 ','oldLoad=0 '}
    $region=@($Lines|Where-Object {$_ -match 'LOCKLIFE REGION .*sampleMs=1086000 '})[0]
    $poses=@($Lines|Where-Object {$_ -match 'LOCKLIFE POSE .*sampleMs=1086000 '})
    $returnPoses=@($Lines|Where-Object {$_ -match 'LOCKLIFE POSE .*sampleMs=1087000 .*away=0 '})
    $inserted=$false
    return ,@(foreach($line in $Lines){
        if(-not $inserted -and $line -match $anchor){
            $inserted=$true;$f=ConvertFrom-EnvironmentFields $template
            $wait=$template -replace ('t='+$f.t+' '),('t='+([long]$f.t+$(if($away){1000}else{0}))+' ') -replace ('sampleMs='+$f.sampleMs+' '),'sampleMs=1087000 '
            $wait
            $resumeMs=if($away){1091000}else{1092000};$wf=ConvertFrom-EnvironmentFields $wait
            for($ms=1088000;$ms -lt $resumeMs;$ms+=1000){
                $wait -replace ('t='+$wf.t+' '),('t='+([long]$wf.t+$ms-1087000)+' ') -replace 'sampleMs=1087000 ',("sampleMs=$ms ")
            }
            $resume=$wait -replace 'phase=streaming_wait ','phase=streaming_resume ' -replace 'ready=0 ','ready=1 ' -replace ('t='+$wf.t+' '),('t='+([long]$wf.t+$resumeMs-1087000)+' ') -replace 'sampleMs=1087000 ',("sampleMs=$resumeMs ")
            $resume
            if($away){
                foreach($ms in 1091000,1092000,1093000,1094000,1095000,1096000){
                    foreach($row in @($region)+$poses){
                        $rf=ConvertFrom-EnvironmentFields $row
                        $row -replace ('t='+$rf.t+' '),('t='+([long]$rf.t+$ms-1086000)+' ') -replace 'sampleMs=1086000 ',("sampleMs=$ms ")
                    }
                }
            }
            if(-not $away){
                foreach($row in $returnPoses){
                    $rf=ConvertFrom-EnvironmentFields $row
                    $row -replace ('t='+$rf.t+' '),('t='+([long]$rf.t+5000)+' ') -replace 'sampleMs=1087000 ','sampleMs=1092000 '
                }
            }
        }
        if($inserted -and $line -match 'CRIT LOCKLIFE '){
            $f=ConvertFrom-EnvironmentFields $line
            $line -replace ('t='+$f.t+' '),('t='+([long]$f.t+$shift)+' ') -replace ('sampleMs='+$f.sampleMs+' '),('sampleMs='+([long]$f.sampleMs+$shift)+' ')
        }else{$line}
    })
}

function Add-LockBaselineStreamingWait([string[]]$Lines) {
    $template=@($Lines|Where-Object {$_ -match 'LOCKLIFE role=\S+ phase=basic_complete '})[0]
    $fields=ConvertFrom-EnvironmentFields $template
    $inserted=$false
    return ,@(foreach($line in $Lines){
        if(-not $inserted -and $line -match 'LOCKLIFE READ .*phase=baseline_hold '){
            $inserted=$true
            foreach($delta in 200,800,1000){
                $phase=if($delta -eq 1000){'streaming_resume'}else{'streaming_wait'}
                $ready=if($delta -eq 1000){1}else{0}
                $template -replace 'phase=basic_complete ',("phase=$phase ") -replace 'ready=1 ',("ready=$ready ") -replace 'reason=\S+','reason=controlled_native_streaming_baseline' -replace ('t='+$fields.t+' '),('t='+([long]$fields.t+$delta)+' ') -replace ('sampleMs='+$fields.sampleMs+' '),('sampleMs='+([long]$fields.sampleMs+$delta)+' ')
            }
        }
        $line
    })
}

$temp=Join-Path ([IO.Path]::GetTempPath()) ('KenshiCoop-LockLife-Regression-'+[guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $temp)
$script:caseCount=0
function Assert-LockLifecycleCase([string]$Name,[string[]]$HostLines,[string[]]$JoinLines,[string]$Expected='FAIL') {
    $hf=Join-Path $temp 'host.log';$jf=Join-Path $temp 'join.log'
    [IO.File]::WriteAllLines($hf,$HostLines);[IO.File]::WriteAllLines($jf,$JoinLines)
    Reset-GateResults
    [void](Test-ChestLockNativeLifecycle -HostFile $hf -JoinFile $jf)
    $gate=@(Get-GateResults)[-1]
    if($gate.gate -cne 'chest_lock_native_lifecycle' -or $gate.status -cne $Expected){throw "$Name expected $Expected, got $($gate.status): $($gate.detail)"}
    $script:caseCount++
}
try {
    $h=New-ChestLockLifecycleTranscript HOST;$j=New-ChestLockLifecycleTranscript JOIN
    Assert-LockLifecycleCase 'complete native chain, legal fresh aliases, continued HOST hold' $h $j PASS
    $baselineH=Add-LockBaselineStreamingWait $h;$baselineJ=Add-LockBaselineStreamingWait $j
    Assert-LockLifecycleCase 'peer relocation may transiently unready the other current-session baseline' $baselineH $baselineJ PASS
    $staleBaseline=@($h|Where-Object {$_ -match 'LOCKLIFE READ .*phase=baseline_hold '})[0] -replace 't=80000 ','t=79100 ' -replace 'sampleMs=1080000 ','sampleMs=1079100 '
    $staleH=@($baselineH|ForEach-Object {if($_ -match 'phase=streaming_wait .*sampleMs=1079200 '){$staleBaseline};if($_ -notmatch 'LOCKLIFE READ .*phase=baseline_hold '){$_}})
    Assert-LockLifecycleCase 'baseline streaming resume cannot reuse a stale pre-wait native root readback' $staleH $baselineJ
    $earlyBaseline=@($baselineH|Where-Object {$_ -match 'LOCKLIFE READ .*phase=baseline_hold '})[0] -replace 't=80000 ','t=79500 ' -replace 'sampleMs=1080000 ','sampleMs=1079500 '
    Assert-LockLifecycleCase 'native baseline read is forbidden during scalar-only baseline wait' @($baselineH|ForEach-Object {$_;if($_ -match 'phase=streaming_wait .*sampleMs=1079200 '){$earlyBaseline}}) $baselineJ
    Assert-LockLifecycleCase 'baseline streaming cannot hide actual session loss' @($baselineH|ForEach-Object {if($_ -match 'phase=streaming_wait '){$_ -replace 'session=1 ','session=0 '}else{$_}}) $baselineJ
    $race=@($h|ForEach-Object {
        if($_ -match 'phase=reconnect_(required|run) '){$_ -replace 'ready=1 ','ready=0 ' -replace 'session=1 ','session=0 '}
        elseif($_ -match 'phase=disconnected '){$_ -replace 't=88001 ','t=88000 ' -replace 'sampleMs=1088001 ','sampleMs=1088000 '}
        else{$_}
    })
    Assert-LockLifecycleCase 'peer callback may race pointer-free Reload to Reconnect transition' $race $j PASS
    $zeroScopeRace=@($race|ForEach-Object {if($_ -match 'phase=(reconnect_required|reconnect_run|disconnected) '){$_ -replace '\bworld=99 ','world=0 ' -replace '\bload=3 ','load=0 '}else{$_}})
    Assert-LockLifecycleCase 'controlled scalar boundary reports actual zero current scope without native calls' $zeroScopeRace $j PASS
    $cancelWait=@($h|Where-Object {$_ -match 'LOCKLIFE role=HOST phase=reloaded '})[0] -replace 'phase=reloaded ','phase=streaming_wait ' -replace 'ready=1 ','ready=0 ' -replace 't=87000 ','t=87999 ' -replace 'sampleMs=1087000 ','sampleMs=1087999 ' -replace 'reason=\S+','reason=controlled_native_streaming_reload'
    $cancelRace=@($race|ForEach-Object {if($_ -match 'LOCKLIFE BARRIER .*phase=2 .*peer=1 '){$cancelWait};$_})
    Assert-LockLifecycleCase 'real paired reload reconnect boundary may cancel scalar reload wait without pretending native resume' $cancelRace $j PASS
    Assert-LockLifecycleCase 'unsafe transition still requires real unsafe observation' @($race|ForEach-Object {if($_ -match 'phase=disconnected '){$_ -replace 'ready=0 ','ready=1 ' -replace 'session=0 ','session=1 '}else{$_}}) $j
    Assert-LockLifecycleCase 'unsafe transition cannot spill into unrelated phases' @($h|ForEach-Object {if($_ -match 'phase=reload_run '){$_ -replace 'ready=1 ','ready=0 '}else{$_}}) $j
    $raceNative=@($h|Where-Object {$_ -match 'LOCKLIFE READ .*phase=rebind .*sampleMs=1087000 '})[0] -replace 'phase=rebind','phase=reload_hold' -replace 't=87000 ','t=88000 ' -replace 'sampleMs=1087000 ','sampleMs=1088000 '
    Assert-LockLifecycleCase 'unsafe scalar transition cannot hide a native read before loss marker' @($race|ForEach-Object {$_;if($_ -match 'phase=reconnect_run '){$raceNative}}) $j
    $awayH=Add-LockStreamingWait $h away;$awayJ=Add-LockStreamingWait $j away
    Assert-LockLifecycleCase 'controlled scalar away wait earns fresh native absence and full roster' $awayH $awayJ PASS
    $reloadH=Add-LockStreamingWait $h reload;$reloadJ=Add-LockStreamingWait $j reload
    Assert-LockLifecycleCase 'controlled scalar return wait resumes current native descriptor readback' $reloadH $reloadJ PASS
    Assert-LockLifecycleCase 'return streaming resume cannot omit fresh whole-roster readback' @($reloadH|Where-Object {$_ -notmatch 'LOCKLIFE POSE .*sampleMs=1092000 .*away=0 '}) $reloadJ
    foreach($field in 'session','live'){
        Assert-LockLifecycleCase "streaming wait without current $field fails" @($awayH|ForEach-Object {if($_ -match 'phase=streaming_wait '){$_ -replace ("$field=1 "),("$field=0 ")}else{$_}}) $awayJ
    }
    Assert-LockLifecycleCase 'streaming wait missing fresh session scalar fails' @($awayH|ForEach-Object {if($_ -match 'phase=streaming_wait '){$_ -replace 'session=1 ',''}else{$_}}) $awayJ
    foreach($replacement in @(@('world=99 ','world=0 '),@('load=3 ','load=0 '),@('load=3 ','load=5 '))){
        Assert-LockLifecycleCase 'streaming wait cannot hide world or current load loss' @($awayH|ForEach-Object {if($_ -match 'phase=streaming_wait '){$_ -replace $replacement[0],$replacement[1]}else{$_}}) $awayJ
    }
    Assert-LockLifecycleCase 'streaming wait cannot consume old unloaded marker after an evidence gap' @($awayH|Where-Object {$_ -notmatch 'LOCKLIFE (REGION|POSE) .*sampleMs=109[1-5]000 '}) $awayJ
    Assert-LockLifecycleCase 'streaming resume requires current complete roster proof' @($awayH|Where-Object {$_ -notmatch 'LOCKLIFE POSE .*sampleMs=1091000 .*hand=8\.8\.7\.6\.6 '}) $awayJ
    Assert-LockLifecycleCase 'moved-back roster after streaming cannot reuse old unload proof' @($awayH|ForEach-Object {if($_ -match 'LOCKLIFE POSE .*sampleMs=1091000 '){$_ -replace 'region=15,3','region=2,3'}else{$_}}) $awayJ
    $waitNative=@($awayH|Where-Object {$_ -match 'LOCKLIFE REGION .*sampleMs=1091000 '})[0] -replace 't=91000 ','t=87000 ' -replace 'sampleMs=1091000 ','sampleMs=1087000 '
    Assert-LockLifecycleCase 'native registry access forbidden inside scalar-only streaming wait' @($awayH|ForEach-Object {$_;if($_ -match 'phase=streaming_wait .*sampleMs=1087000 '){$waitNative}}) $awayJ
    Assert-LockLifecycleCase 'missing streaming resume cannot silently restore native access' @($reloadH|Where-Object {$_ -notmatch 'phase=streaming_resume '}) $reloadJ
    Assert-LockLifecycleCase 'successful peer unload release still requires same-tick whole roster pose' @($h|Where-Object {$_ -notmatch 'LOCKLIFE POSE .*sampleMs=1087000 .*away=1 '}) $j
    Assert-LockLifecycleCase 'callback acceptance without transport stop' $h @($j|Where-Object {$_ -notmatch 'path=stop-request'})
    Assert-LockLifecycleCase 'callback missing entirely' $h @($j|Where-Object {$_ -notmatch 'phase=reconnect_requested '})
    Assert-LockLifecycleCase 'callback but scope never actually unsafe' $h @($j|ForEach-Object {if($_ -match 'phase=disconnected '){$_ -replace 'ready=0','ready=1' -replace 'session=0','session=1'}else{$_}})
    Assert-LockLifecycleCase 'callback but same current load' $h @($j|ForEach-Object {$_ -replace 'load=4','load=3'})
    Assert-LockLifecycleCase 'HOST never observed loss' @($h|Where-Object {$_ -notmatch 'phase=disconnected '}) $j
    Assert-LockLifecycleCase 'no actual provider membership departure' @($h|Where-Object {$_ -notmatch 'provider-disconnected|handshake: peer left'}) $j
    Assert-LockLifecycleCase 'departure from unrelated old world' @($h|ForEach-Object {if($_ -match 'provider-disconnected'){$_ -replace 'expectedWorld=99','expectedWorld=100'}else{$_}}) $j
    Assert-LockLifecycleCase 'missing new WELCOME' $h @($j|Where-Object {$_ -notmatch 'received WELCOME'})
    Assert-LockLifecycleCase 'new load lacks actual READY' $h @($j|Where-Object {$_ -notmatch 'READY->host'})
    Assert-LockLifecycleCase 'new world-live before GO' $h @($j|ForEach-Object {if($_ -match '\[load\] GO id=4'){$_ -replace '\[load\] GO id=4', '[load] GO id=3'}else{$_}})
    Assert-LockLifecycleCase 'missing original second real pick' @($h|Where-Object {$_ -notmatch 'CRIT LOCK ACTION .*kind=pick2 '}) $j
    Assert-LockLifecycleCase 'binding flags without native lifecycle readbacks' @($h|Where-Object {$_ -notmatch 'LOCKLIFE READ '}) $j
    Assert-LockLifecycleCase 'snapshot echo instead of native registry absence' @($h|ForEach-Object {$_ -replace 'source=native_active_zone_registry','source=replicated_snapshot'}) $j
    Assert-LockLifecycleCase 'empty registry is not absence' @($h|ForEach-Object {if($_ -match 'LOCKLIFE REGION .*present=0 '){$_ -replace 'count=4','count=0'}else{$_}}) $j
    Assert-LockLifecycleCase 'incomplete registry is not absence' @($h|ForEach-Object {if($_ -match 'LOCKLIFE REGION .*present=0 '){$_ -replace 'complete=1','complete=0'}else{$_}}) $j
    Assert-LockLifecycleCase 'only five absence samples' @($h|Where-Object {$_ -notmatch 'LOCKLIFE REGION .*sampleMs=1081000 '}) $j
    Assert-LockLifecycleCase 'whole saved member omitted from movement' @($h|Where-Object {$_ -notmatch 'LOCKLIFE MOVE .*hand=8\.8\.7\.6\.6 '}) $j
    Assert-LockLifecycleCase 'whole saved member omitted from independent poses' @($h|Where-Object {$_ -notmatch 'LOCKLIFE POSE .*hand=8\.8\.7\.6\.6 '}) $j
    Assert-LockLifecycleCase 'saved native roster lacks original member' @($h|Where-Object {$_ -notmatch 'LOCKLIFE ROSTER .*index=1 '}) $j
    Assert-LockLifecycleCase 'member stayed in original native region' @($h|ForEach-Object {if($_ -match 'LOCKLIFE POSE .*away=1 .*hand=8\.8\.7\.6\.6 '){$_ -replace 'region=15,3','region=2,3'}else{$_}}) $j
    Assert-LockLifecycleCase 'native observed pose contradicts success bit' @($h|ForEach-Object {if($_ -match 'LOCKLIFE POSE .*away=1 .*hand=8\.8\.7\.6\.6 '){$_ -replace 'observed=60004,2,3','observed=4,2,3'}else{$_}}) $j
    Assert-LockLifecycleCase 'return target differs from saved native pose' @($h|ForEach-Object {if($_ -match 'LOCKLIFE (MOVE|POSE) .*away=0 .*hand=8\.8\.7\.6\.6 '){$_ -replace 'target=4,2,3','target=14,2,3'}else{$_}}) $j
    Assert-LockLifecycleCase 'canonical root substitution after real reload' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=rebind '){$_ -replace 'canonical=10\.20\.30\.40\.50','canonical=10.20.30.40.51'}else{$_}}) $j
    Assert-LockLifecycleCase 'descriptor class mutation despite ok bit' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final '){$_ -replace 'class=2','class=3'}else{$_}}) $j
    Assert-LockLifecycleCase 'outside-furniture mutation despite ok bit' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final '){$_ -replace 'outside=0','outside=1'}else{$_}}) $j
    Assert-LockLifecycleCase 'ownership pointer lost despite owner SID echo' @($h|ForEach-Object {$_ -replace 'ownerPresent=1','ownerPresent=0'}) $j
    Assert-LockLifecycleCase 'parent semantic owner mutation' $h @($j|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final '){$_ -replace "parentOwner='player'","parentOwner='other'"}else{$_}})
    Assert-LockLifecycleCase 'local root changes between same-scope samples' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final .*sampleMs=1100000 '){$_ -replace 'target=3\.2\.3\.4\.5','target=4.2.3.4.5'}else{$_}}) $j
    Assert-LockLifecycleCase 'wrong canonical barrier key' @($h|ForEach-Object {if($_ -match 'LOCKLIFE BARRIER .*phase=3 '){$_ -replace 'canonical=10\.20\.30\.40\.50','canonical=10.20.30.40.51'}else{$_}}) $j
    Assert-LockLifecycleCase 'stale barrier nonce mixed into current run' @($h|ForEach-Object {if($_ -match 'LOCKLIFE BARRIER .*phase=4 '){$_ -replace 'nonce=0123456789abcdef0123456789abcdef','nonce=fedcba9876543210fedcba9876543210'}else{$_}}) $j
    Assert-LockLifecycleCase 'phase flags with no final native hold' @($h|Where-Object {$_ -notmatch 'LOCKLIFE READ .*phase=final '}) $j
    Assert-LockLifecycleCase 'only thirty final readbacks' $h @($j|Where-Object {$_ -notmatch 'LOCKLIFE READ .*phase=final .*sampleMs=1100000 '})
    Assert-LockLifecycleCase 'four-second gap in final observations' @($h|Where-Object {$_ -notmatch 'LOCKLIFE READ .*phase=final .*sampleMs=110[012]000 '}) $j
    Assert-LockLifecycleCase 'duplicate readback cannot inflate duration' @($h|ForEach-Object {$_;if($_ -match 'LOCKLIFE READ .*phase=final .*sampleMs=1100000 '){$_}}) $j
    Assert-LockLifecycleCase 'malformed nonfinite native descriptor' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final '){$_ -replace 'heading=0','heading=NaN'}else{$_}}) $j
    Assert-LockLifecycleCase 'duplicate native descriptor field' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final .*sampleMs=1100000 '){$_+' locked=0'}else{$_}}) $j
    Assert-LockLifecycleCase 'full actor container serial cannot be replaced by matching leaf' @($h|ForEach-Object {if($_ -match 'LOCKLIFE READ .*phase=final '){$_ -replace 'actorCanonical=90\.80\.70\.60\.50','actorCanonical=90.80.71.60.50'}else{$_}}) $j
    Assert-LockLifecycleCase 'duplicate timing receipts cannot stand for peer proof' @($h|ForEach-Object {$_;if($_ -match 'LOCKLIFE BARRIER .*phase=2 .*peer=0 '){$_}}) $j
    Assert-LockLifecycleCase 'native driver FAIL after otherwise complete evidence' @($h+'CRIT LOCK FAIL reason=scope_lost') $j
    $unsafeRead=@($h|Where-Object {$_ -match 'LOCKLIFE READ .*phase=rebind .*sampleMs=1087000 '})[0] -replace 'phase=rebind','phase=pre_disconnect' -replace 't=87000 ','t=88002 ' -replace 'sampleMs=1087000','sampleMs=1088002'
    Assert-LockLifecycleCase 'native command after actual observed loss' @($h|ForEach-Object {$_;if($_ -match 'LOCKLIFE role=HOST phase=disconnected '){$unsafeRead}}) $j
    $late=@($h|ForEach-Object {if($_ -match 'LOCKLIFE role=HOST phase=complete '){$_ -replace 't=123000 ','t=400000 ' -replace 'sampleMs=1123000','sampleMs=1400000'}else{$_}})
    Assert-LockLifecycleCase 'finite lifecycle deadline is mandatory' $late $j
    $inFinal=$false
    $shifted=@($j|ForEach-Object {
        if($_ -match 'LOCKLIFE role=JOIN phase=final_required '){$inFinal=$true}
        if($inFinal -and $_ -match 'CRIT LOCKLIFE '){
            $f=ConvertFrom-EnvironmentFields $_
            $_ -replace ('t='+[regex]::Escape($f.t)+' '),('t='+([long]$f.t+40000)+' ') -replace ('sampleMs='+[regex]::Escape($f.sampleMs)+' '),('sampleMs='+([long]$f.sampleMs+40000)+' ')
        }else{$_}
    })
    Assert-LockLifecycleCase 'own final holds without a common paired hold' $h $shifted
    $interleaved=@($h|ForEach-Object {$_;if($_ -match 'LOCKLIFE (MOVE|POSE) '){'net stats: ordinary worker log interleaved'}})
    Assert-LockLifecycleCase 'unrelated network logging may interleave native roster rows' $interleaved $j PASS
    $bindingOnly=@('SCENARIO chest_lock_lifecycle start','CRIT LOCKLIFE role=HOST phase=complete ok=1','SCENARIO RESULT PASS')
    Assert-LockLifecycleCase 'bare success flags are never native lifecycle proof' $bindingOnly @($bindingOnly -replace 'role=HOST','role=JOIN')
    Write-Host "Chest lock native lifecycle parser regression cases: $script:caseCount passed"
}finally{Remove-Item -LiteralPath $temp -Recurse -Force}
