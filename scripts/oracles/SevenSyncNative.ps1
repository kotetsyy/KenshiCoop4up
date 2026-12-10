# These gates consume native observations, never transport ACKs or desired-state echoes.
function Test-EnvironmentItemsGate {
    param([string]$HostFile,[string]$JoinFile,[switch]$Lifecycle)
    $name=if($Lifecycle){'environment_items_lifecycle'}else{'environment_items'}
    if(-not(Test-Path -LiteralPath $HostFile) -or -not(Test-Path -LiteralPath $JoinFile)){
        return (Add-GateResult -Name $name -Status FAIL -Metrics @{} -Detail 'Both native logs are required')
    }
    $r=Test-EnvironmentItemsNativePair -HostLines @(Get-Content -LiteralPath $HostFile) -JoinLines @(Get-Content -LiteralPath $JoinFile) -Lifecycle:$Lifecycle
    return (Add-GateResult -Name $name -Status $(if($r.Passed){'PASS'}else{'FAIL'}) -Metrics @{hostSamples=$r.HostSamples;joinSamples=$r.JoinSamples;pairs=$r.Pairs.Count;savedItemGroupProvenance='UNVERIFIED unless positive native rows exist'} -Detail ($r.Errors -join '; '))
}
function Test-NativeTransactionWatch {
    param([string]$HostFile,[string]$JoinFile,[switch]$Extraction,[switch]$Race)
    $name=if($Race){'native_extraction_race_watch'}elseif($Extraction){'native_extraction_watch'}else{'native_trade_watch'}
    $errors=@();$sides=@();$actionSides=@();$expected=if($Extraction){'1'}else{'0'}
    if($Race -and -not $Extraction){$errors+='contention requires the extraction contract'}
    foreach($spec in @(@($HostFile,'HOST'),@($JoinFile,'JOIN'))){
        $rows=@();$actions=@()
        if(Test-Path -LiteralPath $spec[0]){foreach($line in Get-Content -LiteralPath $spec[0]){
            if($Race -and $line -match 'NATIVE_TX ACTION '){$actions+=,(ConvertFrom-EnvironmentFields $line)}
            if($line -notmatch 'NATIVE_TX WATCH world='){continue}
            $f=ConvertFrom-EnvironmentFields $line
            if($f.complete -eq '0' -and $f.step -eq '0'){continue}
            $valid=$f.role -ceq $spec[1] -and $f.extraction -ceq $expected -and $f.complete -eq '1' -and $f.world -match '^[1-9][0-9]*$' -and $f.load -match '^[1-9][0-9]*$'
            foreach($key in @('hand','sourceCanonical','actor','peerActor','actorCanonical','peerCanonical')){if($f[$key] -notmatch '^\d+,\d+,\d+,\d+,\d+$' -or $f[$key] -eq '0,0,0,0,0'){$valid=$false}}
            foreach($key in @('t','preparedAt','load','step','qty','peerUnits','peerHash','revision','hash','actorHash','stock','actorUnits')){
                [uint32]$number=0
                if(-not [uint32]::TryParse([string]$f[$key],[ref]$number)){$valid=$false}
            }
            [uint64]$world=0;[uint64]$sampleMs=0;[int]$wallet=0
            if(-not [uint64]::TryParse([string]$f.world,[ref]$world) -or
                -not [uint64]::TryParse([string]$f.sampleMs,[ref]$sampleMs) -or $sampleMs -gt [long]::MaxValue -or
                -not [int]::TryParse([string]$f.wallet,[ref]$wallet) -or $wallet -lt 0 -or
                $f.step -notmatch '^[0-3]$' -or $f.invoked -notmatch '^[01]$' -or $f.attempted -notmatch '^[01]$'){$valid=$false}
            if($valid -and ([long]$f.preparedAt -gt [long]$f.t -or ($f.step -ne '0' -and $f.attempted -ne '1') -or
                ($f.invoked -eq '1' -and $f.attempted -ne '1'))){$valid=$false}
            if($Extraction -and $f.output -notmatch '^\d+(\.\d+)?$'){$valid=$false}
            if($Race){
                [uint64]$takeAt=0
                if($f.race -cne '1' -or -not [uint64]::TryParse([string]$f.takeAt,[ref]$takeAt) -or
                    $takeAt -eq 0 -or $takeAt -gt [long]::MaxValue){$valid=$false}
            }
            $owner=if($spec[1] -eq 'HOST'){'0'}else{'1'}
            $peerOwner=if($spec[1] -eq 'HOST'){'1'}else{'0'}
            if($f.actorOwner -cne $owner -or $f.peerOwner -cne $peerOwner -or $f.actorCanonical -ceq $f.peerCanonical){$valid=$false}
            if(-not $valid -or -not $f.sid -or $f.qty -eq '0' -or $f.revision -eq '0'){$errors+='invalid/incomplete native transaction observation';continue}
            $rows+=,$f
        }}
        if($rows.Count -lt 20){$errors+="missing sustained $($spec[1]) native samples"}
        foreach($key in @('hand','sourceCanonical','actor','peerActor','actorOwner','peerOwner','actorCanonical','peerCanonical','sid','qty','world','load','preparedAt')){
            if(@($rows|ForEach-Object {$_[$key]}|Select-Object -Unique).Count -ne 1){$errors+="unstable transaction identity/scope $key"}
        }
        for($i=1;$i -lt $rows.Count;$i++){
            if([long]$rows[$i].t -le [long]$rows[$i-1].t -or
                [long]$rows[$i].sampleMs -le [long]$rows[$i-1].sampleMs -or
                [uint32]$rows[$i].revision -lt [uint32]$rows[$i-1].revision){
                $errors+='native observation time/revision regressed'
            }
        }
        if($Race -and @($rows|ForEach-Object {$_.takeAt}|Select-Object -Unique).Count -ne 1){$errors+='unstable contention deadline'}
        $actionSides+=,@($actions)
        $sides+=,@($rows)
    }
    $paired=@(@(),@())
    $hostWindowEnd=0L
    $joinAttempt=@($sides[1]|Where-Object {$_.attempted -eq '1'}|Select-Object -First 1)
    if($joinAttempt.Count){
        # WATCH is emitted before the native call. Its first attempted=1 row is
        # a later observation, after HOST may already have committed that call.
        $joinBefore=@($sides[1]|Where-Object {$_.step -eq '0' -and
            [long]$_.sampleMs -lt [long]$joinAttempt[0].sampleMs}|Select-Object -Last 1)
        if($joinBefore.Count){$hostWindowEnd=[long]$joinBefore[0].sampleMs}
    }
    for($side=0;$side -lt 2;$side++){
        foreach($r in $sides[$side]){foreach($peer in $sides[1-$side]){
            # Local handles/revision counters belong to different engine heaps.
            # Pair the actual contents through the proven full canonical root.
            # run_test launches both native processes on this Windows host.
            # sampleMs is the shared boot clock, not each scenario's arm clock.
            if($r.world -ceq $peer.world -and $r.load -ceq $peer.load -and
                $r.sourceCanonical -ceq $peer.sourceCanonical -and $r.sid -ceq $peer.sid -and $r.qty -ceq $peer.qty -and
                $r.actorCanonical -ceq $peer.peerCanonical -and $r.peerCanonical -ceq $peer.actorCanonical -and
                $r.actorCanonical -cne $r.peerCanonical -and $r.hash -ceq $peer.hash -and $r.stock -ceq $peer.stock -and $r.actorHash -ceq $peer.peerHash -and
                $r.peerHash -ceq $peer.actorHash -and $r.actorUnits -ceq $peer.peerUnits -and $r.peerUnits -ceq $peer.actorUnits -and $r.wallet -ceq $peer.wallet -and
                [Math]::Abs([long]$r.sampleMs-[long]$peer.sampleMs) -le 1500 -and
                (-not $Race -or $r.takeAt -ceq $peer.takeAt) -and (-not $Extraction -or $r.output -ceq $peer.output)){
                $r['pairedPeerStep']=$peer.step
                $paired[$side]+=,$r;break
            }
        }}
        $singleStack=$Extraction -and $paired[$side].Count -gt 0 -and $paired[$side][0].stock -ceq $paired[$side][0].qty
        if($Race){
            $before=@($paired[$side]|Where-Object {$_.step -eq '0' -and $_.pairedPeerStep -eq '0' -and
                [long]$_.sampleMs -lt [long]$_.takeAt}|Select-Object -Last 1)
            $after=@($paired[$side]|Where-Object {$_.step -eq '3' -and $_.pairedPeerStep -eq '3' -and
                $_.attempted -eq '1' -and [long]$_.sampleMs -ge [long]$_.takeAt})
            if($before.Count -ne 1 -or $after.Count -lt 8){
                $errors+='missing paired contention baseline or sustained single-winner result';continue
            }
            $b=$before[0];$winner=$null
            if($b.stock -cne $b.qty){$errors+='contention requires one complete physical source stack'}
            $actions=@($actionSides[$side])
            [uint64]$actionMs=0
            $hostFlag=if($side -eq 0){'1'}else{'0'}
            if($actions.Count -ne 1 -or $actions[0].host -cne $hostFlag -or
                $actions[0].attempted -cne '1' -or
                -not [uint64]::TryParse([string]$actions[0].sampleMs,[ref]$actionMs) -or
                $actionMs -lt [uint64]$b.takeAt -or $actionMs-[uint64]$b.takeAt -gt 250){
                $errors+='missing or late actual native contention attempt'
            }
            foreach($r in $after){
                $selfWon=[long]$r.actorUnits -eq [long]$b.actorUnits+[long]$b.qty -and $r.peerUnits -ceq $b.peerUnits
                $peerWon=[long]$r.peerUnits -eq [long]$b.peerUnits+[long]$b.qty -and $r.actorUnits -ceq $b.actorUnits
                if([long]$r.stock -ne 0 -or (-not $selfWon -and -not $peerWon) -or
                    $r.wallet -cne $b.wallet -or [uint32]$r.revision -le [uint32]$b.revision){
                    $errors+='contested stack duplicated, lost, refilled or changed the wallet'
                }
                if($null -eq $winner){$winner=$selfWon}elseif($winner -ne $selfWon){$errors+='contested grant changed winner after completion'}
            }
            continue
        }
        $before=@($paired[$side]|Where-Object {$_.step -eq '0' -and (-not $singleStack -or $_.pairedPeerStep -eq '0')}|Select-Object -Last 1)
        $taken=@($paired[$side]|Where-Object {$_.step -eq '1' -or $_.step -eq '2'})
        $after=@($paired[$side]|Where-Object {$_.step -eq '3' -and $_.attempted -eq '1' -and
            ($_.invoked -eq '1' -or ($singleStack -and $side -eq 1)) -and
            ($side -ne 0 -or [long]$_.sampleMs -lt $hostWindowEnd)})
        if($before.Count -ne 1 -or $after.Count -lt 8){$errors+='missing paired native before and sustained complete transaction';continue}
        $b=$before[0];$debit=$null
        if($singleStack -and $side -eq 1){
            # One native stack was already taken by HOST. JOIN's stale attempt
            # must leave no second grant, regardless of a local entrypoint return.
            $observed=@($taken|Where-Object {$_.attempted -eq '1' -and
                [long]$_.t -ge [long]$_.preparedAt+30000 -and
                [long]$_.stock -eq 0 -and [long]$_.actorUnits -eq [long]$b.actorUnits -and
                [long]$_.peerUnits -eq [long]$b.peerUnits+[long]$b.qty -and
                $_.wallet -ceq $b.wallet -and [uint32]$_.revision -gt [uint32]$b.revision})
            if(-not $observed.Count){$errors+='no paired native stale extraction attempt with a single conserved winner';continue}
            foreach($r in $after){
                if([long]$r.t -le [long]$observed[0].t -or [long]$r.stock -ne 0 -or
                    [long]$r.actorUnits -ne [long]$b.actorUnits -or
                    [long]$r.peerUnits -ne [long]$b.peerUnits+[long]$b.qty -or $r.wallet -cne $b.wallet){
                    $errors+='single-stack extraction duplicated, refilled or changed the wallet'
                }
            }
            continue
        }
        foreach($r in $taken){
            if([long]$r.t -le [long]$b.t -or [long]$r.stock -ne [long]$b.stock-[long]$r.qty -or [long]$r.actorUnits -ne [long]$b.actorUnits+[long]$r.qty -or [uint32]$r.revision -le [uint32]$b.revision){continue}
            if(($Extraction -and $r.wallet -ceq $b.wallet) -or (-not $Extraction -and [long]$r.wallet -lt [long]$b.wallet)){$debit=$r;break}
        }
        if(-not $debit){$errors+='no paired native conserved pickup/purchase with actual wallet result';continue}
        foreach($r in $after){
            if([long]$r.t -le [long]$debit.t){$errors+='completion predates observed native transaction';continue}
            if($Extraction){
                if([long]$r.stock -ne [long]$b.stock-[long]$r.qty -or [long]$r.actorUnits -ne [long]$b.actorUnits+[long]$r.qty -or $r.wallet -cne $b.wallet){$errors+='extraction source/actor conservation or wallet not retained'}
            }elseif([long]$r.stock -ne [long]$b.stock -or [long]$r.actorUnits -ne [long]$b.actorUnits -or [long]$r.wallet -le [long]$debit.wallet){
                $errors+='native sale did not restore both quantities and credit actual wallet'
            }
        }
    }
    return (Add-GateResult -Name $name -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{hostPairedSamples=$paired[0].Count;joinPairedSamples=$paired[1].Count;pairedNativeTransaction=($errors.Count -eq 0);atomicityProof=$false;reconnectProof=$false} -Detail (($errors+@('Native paired endpoint/payment regression; replay/atomicity/reconnect require separate evidence')) -join '; '))
}
function Test-NativeAggroScopeLoss {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@();$sides=@{}
    $numeric=@('seq','t','bootMs','bornMs','admittedMs','pinnedWorld','pinnedLoad','currentWorld','currentLoad','currentLocal','nativeLive','paired','peerWitness','ownOwner','peerOwner','hostProbeMs','joinProbeMs','triggerAt','attemptMs','triggerResultMs','triggerAccepted','lossMs','nativeCalls','rejections','lost','ok')
    $hands=@('own5','ownCanon5','peer5','peerCanon5','npc5','npcCanon5')
    $events=@('native_begin','native_end','actor_check','admitted','fixture','fixture_search','native_probe','probe_published','peer_probe','armed','trigger_attempt','trigger_result','trigger_receipt','await_loss','observed_loss','rejected','expected_rejection','FAIL')
    foreach($spec in @(@($HostFile,'HOST','0','1'),@($JoinFile,'JOIN','1','0'))){
        try {
            if(-not(Test-Path -LiteralPath $spec[0])){throw 'missing native log'}
            $lines=@(Get-Content -LiteralPath $spec[0]);$rows=@();$lineIndex=0
            foreach($line in $lines){
                ++$lineIndex
                if($line -match 'SCENARIO RESULT FAIL|SCENARIO TRAVELFIGHT admission=FAIL'){throw 'ordinary scenario failure is not expected rejection'}
                if($line -notmatch 'SCENARIO AGGRO_SCOPE_LOSS '){continue}
                $f=ConvertFrom-EnvironmentFields $line
                if($f.schema -cne '1' -or $f.case -cne 'mint_aggro_scope_loss' -or $f.role -cne $spec[1] -or $f.event -cnotin $events){throw 'invalid scope-loss schema/role/event'}
                foreach($key in $numeric){
                    [uint64]$value=0
                    if(-not[uint64]::TryParse([string]$f[$key],[ref]$value) -or $value -gt [long]::MaxValue){throw "missing/invalid scope-loss field $key"}
                }
                foreach($key in $hands){
                    if($f[$key] -notmatch '^\d+,\d+,\d+,\d+,\d+$'){throw "missing full native hand $key"}
                    foreach($part in $f[$key].Split(',')){[uint32]$value=0;if(-not[uint32]::TryParse($part,[ref]$value)){throw 'native hand component overflow'}}
                }
                foreach($key in @('nativeLive','paired','peerWitness','triggerAccepted','lost','ok')){
                    if($f[$key] -cnotin @('0','1')){throw "invalid scope-loss boolean $key"}
                }
                if(-not$f.op -or -not$f.reason -or $f.snapshot -cnotin @('current_tick','pre_callback')){throw 'incomplete scope-loss observation'}
                if($f.snapshot -ceq 'pre_callback' -and $f.event -cne 'trigger_result'){throw 'stale callback snapshot used as fresh native evidence'}
                $fields=@([regex]::Matches($line,'(?:^|\s)([A-Za-z][A-Za-z0-9_]*)=')|ForEach-Object {$_.Groups[1].Value})
                if(@($fields|Select-Object -Unique).Count -ne $fields.Count){throw 'duplicate scope-loss field'}
                $f.lineIndex=$lineIndex;$rows+=,$f
            }
            if(-not$rows.Count){throw 'missing actual scope-loss observations'}
            $single=@{}
            foreach($event in @('admitted','probe_published','peer_probe','armed','observed_loss','expected_rejection')){
                $r=@($rows|Where-Object {$_.event -ceq $event})
                if($r.Count -ne 1 -or $r[0].ok -cne '1'){throw "missing/duplicate successful $event"}
                $single[$event]=$r[0]
            }
            $admit=$single.admitted;$probe=$single.probe_published;$arm=$single.armed;$loss=$single.observed_loss;$end=$single.expected_rejection
            $seq=0L;$boot=0L;$calls=0L;$depth=0;$admitted=$false;$lost=$false
            foreach($r in $rows){
                if([long]$r.seq -ne $seq+1 -or [long]$r.bootMs -lt $boot){throw 'missing/reordered native observation'}
                $seq=[long]$r.seq;$boot=[long]$r.bootMs
                $expectedCalls=$calls+$(if($r.event -ceq 'native_begin'){1}else{0})
                if([long]$r.nativeCalls -ne $expectedCalls){throw 'native operation count changed without an observed guarded call'}
                $calls=[long]$r.nativeCalls
                if($r.event -ceq 'FAIL'){throw 'driver rejected the negative fixture'}
                if($r.event -ceq 'admitted'){$admitted=$true}
                $live=$r.nativeLive -ceq '1' -and $r.paired -ceq '1' -and [long]$r.currentWorld -gt 0 -and [long]$r.currentLoad -gt 0 -and [long]$r.currentLocal -lt 4
                $same=$live -and $r.currentWorld -ceq $admit.pinnedWorld -and $r.currentLoad -ceq $admit.pinnedLoad -and $r.currentLocal -ceq $admit.ownOwner
                if($admitted){
                    foreach($key in @('pinnedWorld','pinnedLoad','bornMs','admittedMs','ownOwner','peerOwner','own5','peer5','ownCanon5','peerCanon5')){
                        if($r[$key] -cne $admit[$key]){throw "pinned native identity changed: $key"}
                    }
                }
                if($r.event -ceq 'observed_loss'){
                    if(-not$admitted -or $same -or $r.snapshot -cne 'current_tick' -or $depth){throw 'loss was not an independently observed unsafe current scope'}
                    # The latch and this read are adjacent GetTickCount64 calls;
                    # allow one Windows clock tick, never a backdated hold.
                    if([long]$r.lossMs -gt [long]$r.bootMs -or [long]$r.bootMs-[long]$r.lossMs -gt 16){throw 'scope-loss timestamp is not the observed current tick'}
                    $lost=$true
                }
                if($lost -and $r.event -in @('native_begin','native_end','actor_check','native_probe','fixture','fixture_search')){throw 'native access continued after scope loss'}
                if($r.event -in @('native_begin','native_end','actor_check','native_probe','fixture_search') -and (-not$live -or ($admitted -and -not$same))){throw 'native operation used stale/unready scope'}
                if($r.event -ceq 'native_begin'){if($depth){throw 'overlapping native operation'};$depth=1}
                if($r.event -ceq 'native_end'){if(-not$depth){throw 'unpaired native completion'};$depth=0}
                if($r.event -ceq 'actor_check'){
                    $own=$r.requested5 -ceq $r.own5
                    $peer=$r.requested5 -ceq $r.peer5
                    $wantedOwner=if($own){$r.ownOwner}else{$r.peerOwner}
                    $wantedCanonical=if($own){$r.ownCanon5}else{$r.peerCanon5}
                    if((-not$own -and -not$peer) -or $r.ok -cne '1' -or $r.actualOwner -cne $wantedOwner -or $r.requestedOwner -cne $wantedOwner -or $r.requestedCanon5 -cne $wantedCanonical -or $r.actualCanon5 -cne $wantedCanonical){throw 'authenticated native participant did not match pinned full identity'}
                }
                if($r.event -ceq 'native_probe' -and ($r.ok -cne '1' -or $r.actual5 -cne $r.npc5 -or $r.combatRead -cne '1' -or $r.combatValid -cne '1')){throw 'missing actual valid native NPC readback'}
                if($r.event -ceq 'fixture_search'){
                    foreach($key in @('searchRefs','searchCallbacks','searchUnrelated')){
                        [uint32]$count=0
                        if(-not[uint32]::TryParse([string]$r[$key],[ref]$count)){throw 'invalid native census count'}
                    }
                    if($spec[1] -cne 'JOIN' -or $r.searchTruncated -cnotin @('0','1') -or
                        [long]$r.searchRefs -gt 512 -or [long]$r.searchCallbacks -gt [long]$r.searchRefs -or
                        [long]$r.searchUnrelated -gt [long]$r.searchCallbacks){throw 'invalid complete/partial native census'}
                    # A truncated enumeration proves this exact body's presence,
                    # not completeness or absence of other bodies.
                    if($r.ok -ceq '1' -and ($r.reference5 -cne $r.npc5 -or $r.npc5 -ceq '0,0,0,0,0' -or
                        [long]$r.searchCallbacks -eq 0 -or [long]$r.searchUnrelated -ge [long]$r.searchCallbacks)){
                        throw 'selected proxy was not a successful enumerated native NPC'
                    }
                }
                if($lost -and ($r.lost -cne '1' -or $r.lossMs -cne $loss.lossMs -or $r.nativeCalls -cne $loss.nativeCalls)){throw 'latched loss reopened or native counter advanced'}
            }
            if($depth -or $admit.pinnedWorld -eq '0' -or $admit.pinnedLoad -eq '0' -or
                $admit.ownOwner -cne $spec[2] -or $admit.peerOwner -cne $spec[3] -or
                $admit.own5 -ceq $admit.peer5 -or $admit.ownCanon5 -ceq $admit.peerCanon5){throw 'invalid admitted participants/scope'}
            foreach($key in @('own5','peer5','ownCanon5','peerCanon5')){if($admit[$key] -ceq '0,0,0,0,0'){throw 'empty participant identity'}}
            if([long]$admit.bornMs -le 0 -or [long]$admit.admittedMs -lt [long]$admit.bornMs -or [long]$admit.bootMs -lt [long]$admit.admittedMs){throw 'admission predates current native process'}
            $previous=[long]$admit.seq
            foreach($event in @('probe_published','peer_probe','armed','observed_loss','expected_rejection')){
                if([long]$single[$event].seq -le $previous){throw 'native phase order invalid'}
                $previous=[long]$single[$event].seq
            }
            $nativeProbes=@($rows|Where-Object {$_.event -ceq 'native_probe'})
            if(-not@($nativeProbes|Where-Object {[long]$_.seq -lt [long]$probe.seq -and [long]$_.seq -gt [long]$admit.seq}).Count){throw 'published receipt lacks actual preceding native probe'}
            if($spec[1] -ceq 'JOIN'){
                $search=@($rows|Where-Object {$_.event -ceq 'fixture_search' -and $_.ok -ceq '1'})
                if($search.Count -ne 1 -or [long]$search[0].seq -le [long]$admit.seq -or
                    [long]$search[0].seq -ge [long]$probe.seq -or $search[0].npc5 -cne $probe.npc5 -or
                    $search[0].npcCanon5 -cne $probe.npcCanon5){throw 'published JOIN proxy lacks exact post-admission native census binding'}
                foreach($r in $nativeProbes|Where-Object {[long]$_.seq -lt [long]$probe.seq}){
                    if([long]$r.seq -le [long]$search[0].seq -or $r.npc5 -cne $search[0].npc5 -or
                        $r.npcCanon5 -cne $search[0].npcCanon5){throw 'actual native probe differs from selected census body'}
                }
            }
            foreach($participant in @($admit.own5,$admit.peer5)){
                if(-not@($rows|Where-Object {$_.event -ceq 'actor_check' -and $_.requested5 -ceq $participant -and [long]$_.seq -gt [long]$admit.seq -and [long]$_.seq -lt [long]$probe.seq}).Count){throw 'native fixture probe lacks fresh authenticated actor guards'}
            }
            foreach($r in $rows|Where-Object {[long]$_.seq -ge [long]$probe.seq}){
                if($r.npc5 -cne $probe.npc5 -or $r.npcCanon5 -cne $probe.npcCanon5){throw 'native fixture identity changed after publication'}
            }
            foreach($r in @($arm,$loss,$end)){
                if($r.hostProbeMs -cne $arm.hostProbeMs -or $r.joinProbeMs -cne $arm.joinProbeMs -or $r.triggerAt -cne $arm.triggerAt){throw 'scope rendezvous changed after arm'}
            }
            if([long]$arm.triggerAt -lt [long]$arm.bootMs -or
                [long]$arm.hostProbeMs -lt [long]$admit.admittedMs -or
                [long]$arm.joinProbeMs -lt [long]$admit.bornMs -or
                [long]$arm.t -ge 45000 -or [long]$end.t -ge 60000){throw 'stale probe/arm or negative deadline exceeded'}
            $rejected=@($rows|Where-Object {$_.event -ceq 'rejected'})
            if($rejected.Count -lt 2 -or [long]$end.bootMs-[long]$loss.bootMs -lt 3000 -or
                [long]$end.t-[long]$loss.t -lt 3000 -or [long]$end.rejections -ne $rejected.Count){throw 'missing sustained native-free rejection'}
            $previous=[long]$loss.bootMs;$previousTick=[long]$loss.t
            for($i=0;$i -lt $rejected.Count;$i++){
                $r=$rejected[$i]
                if($r.ok -cne '1' -or [long]$r.seq -le [long]$loss.seq -or [long]$r.seq -ge [long]$end.seq -or
                    [long]$r.rejections -ne $i+1 -or [long]$r.bootMs-$previous -gt 1500 -or
                    [long]$r.bootMs -lt $previous -or [long]$r.t -lt $previousTick -or
                    ($i -gt 0 -and ([long]$r.bootMs -le $previous -or [long]$r.t -le $previousTick))){throw 'rejection observation missing or not advancing'}
                $previous=[long]$r.bootMs;$previousTick=[long]$r.t
            }
            if([long]$end.bootMs-$previous -gt 1500 -or [long]$end.t -lt $previousTick -or
                $end.triggerAccepted -cne '1' -or $end.reason -cne 'real_post_admission_scope_loss'){throw 'final negative verdict lacks current actual trigger/rejection evidence'}
            if(-not@($lines|Where-Object {$_ -match 'SCENARIO RESULT PASS'}).Count){throw 'missing native driver completion'}
            $sides[$spec[1]]=@{rows=$rows;lines=$lines;one=$single;probes=$nativeProbes;rejected=$rejected}
        }catch{$errors+=("$($spec[1]): "+$_.Exception.Message)}
    }
    if($sides.Count -eq 2){
        try {
            $h=$sides.HOST;$j=$sides.JOIN;$ha=$h.one.admitted;$ja=$j.one.admitted
            if($ha.pinnedWorld -cne $ja.pinnedWorld -or $ha.pinnedLoad -cne $ja.pinnedLoad -or $ha.ownCanon5 -cne $ja.peerCanon5 -or $ha.peerCanon5 -cne $ja.ownCanon5){throw 'paired canonical participants/world/load differ'}
            $fixtures=@($h.rows|Where-Object {$_.event -ceq 'fixture'})
            $keys=@($fixtures|ForEach-Object {$_.npcCanon5})
            if(-not$keys.Count -or @($keys|Select-Object -Unique).Count -ne $keys.Count -or
                @($fixtures|Where-Object {$_.ok -cne '1' -or $_.npc5 -cne $_.npcCanon5 -or [long]$_.seq -ge [long]$h.one.probe_published.seq}).Count){throw 'missing exact native HOST fixture set'}
            foreach($side in @($h,$j)){
                if($side.one.probe_published.npcCanon5 -cnotin $keys){throw 'probe used unrelated minted NPC'}
                foreach($r in $side.probes){if($r.npcCanon5 -cnotin $keys){throw 'native probe changed to unrelated fixture'}}
            }
            $hp=$h.one.probe_published;$jp=$j.one.probe_published;$har=$h.one.armed;$jar=$j.one.armed
            foreach($key in @('hostProbeMs','joinProbeMs','triggerAt')){if($har[$key] -cne $jar[$key]){throw 'paired arm references differ'}}
            if($har.hostProbeMs -cne $hp.hostProbeMs -or $har.joinProbeMs -cne $jp.joinProbeMs -or
                [long]$har.triggerAt-[long]$har.bootMs -ne 3000 -or
                [long]$hp.hostProbeMs -gt [long]$hp.bootMs -or [long]$jp.joinProbeMs -gt [long]$jp.bootMs){throw 'arm not linked to fresh real probes'}
            $attempt=@($j.rows|Where-Object {$_.event -ceq 'trigger_attempt'});$result=@($j.rows|Where-Object {$_.event -ceq 'trigger_result'});$receipt=@($h.rows|Where-Object {$_.event -ceq 'trigger_receipt'})
            if($attempt.Count -ne 1 -or $result.Count -ne 1 -or $receipt.Count -ne 1 -or
                @($h.rows|Where-Object {$_.event -in @('trigger_attempt','trigger_result')}).Count -or
                @($j.rows|Where-Object {$_.event -ceq 'trigger_receipt'}).Count){throw 'missing/duplicate actual JOIN reconnect'}
            $a=$attempt[0];$r=$result[0];$ack=$receipt[0]
            if($a.ok -cne '1' -or $r.ok -cne '1' -or $ack.ok -cne '1' -or $r.snapshot -cne 'pre_callback' -or
                $r.triggerAccepted -cne '1' -or $ack.triggerAccepted -cne '1' -or
                [long]$a.seq -le [long]$jar.seq -or [long]$r.seq -le [long]$a.seq -or
                [long]$r.attemptMs -lt [long]$har.triggerAt -or [long]$r.attemptMs-[long]$har.triggerAt -gt 2000 -or
                [long]$r.triggerResultMs -lt [long]$r.attemptMs -or [long]$r.triggerResultMs-[long]$har.triggerAt -gt 10000){throw 'invalid actual callback/trigger timing'}
            foreach($key in @('attemptMs','triggerResultMs','triggerAt')){if($r[$key] -cne $ack[$key] -or $r[$key] -cne $j.one.expected_rejection[$key] -or $r[$key] -cne $h.one.expected_rejection[$key]){throw 'actual callback receipt mismatch'}}
            foreach($side in @($h,$j)){
                if([long]$side.one.observed_loss.lossMs -lt [long]$r.attemptMs -or [long]$side.one.observed_loss.lossMs-[long]$har.triggerAt -gt 10000){throw 'scope loss predates real trigger or missed deadline'}
            }
            # Index real records, not callback receipts. A second WELCOME only
            # proves transport reconnection, never completed world admission.
            function Get-AggroRecordClock([string]$Line){
                if($Line -notmatch '^\[(\d{2}:\d{2}:\d{2}\.\d{3})\]'){throw 'missing native network causal timestamp'}
                return [long]([TimeSpan]::ParseExact($Matches[1],'hh\:mm\:ss\.fff',[Globalization.CultureInfo]::InvariantCulture).TotalMilliseconds)
            }
            $attemptClock=Get-AggroRecordClock $j.lines[([int]$a.lineIndex-1)]
            $resultClock=Get-AggroRecordClock $j.lines[([int]$r.lineIndex-1)]
            $network=@{}
            foreach($role in @('HOST','JOIN')){
                $side=$sides[$role];$records=@();$index=0
                foreach($line in $side.lines){
                    ++$index
                    # Teardown after the completed native verdict is outside
                    # this controlled transport observation interval.
                    if($index -ge $side.one.expected_rejection.lineIndex){break}
                    $kind='';$id='';$local=''
                    if($line -match '\[net\] peer connected id=(\d+) .*received WELCOME'){$kind='welcome';$id=$Matches[1]}
                    elseif($line -match 'handshake: peer present id=(\d+) \(local id=(\d+)\)'){$kind='present';$id=$Matches[1];$local=$Matches[2]}
                    elseif($line -match 'handshake: peer left id=(\d+)\b'){$kind='left';$id=$Matches[1]}
                    elseif($line -match 'NATIVE_DROP '){$kind='drop'}
                    elseif($line -match '\[coop-ui\] disconnect\b'){$kind='disconnect'}
                    elseif($line -match '\[coop-ui\] connect:'){$kind='connect'}
                    if($kind){
                        $fields=if($kind -in @('drop','connect')){ConvertFrom-EnvironmentFields $line}else{@{}}
                        $records+=,@{kind=$kind;lineIndex=$index;id=$id;local=$local;raw=$line;fields=$fields}
                    }
                }
                $network[$role]=$records
                $present=@($records|Where-Object {$_.kind -ceq 'present'})
                $drops=@($records|Where-Object {$_.kind -ceq 'drop'})
                if($present.Count -ne 2 -or $drops.Count -ne 1){throw 'missing/duplicate controlled native membership records'}
                if($present[0].id -cne $side.one.admitted.peerOwner -or
                    $present[0].local -cne $side.one.admitted.ownOwner){throw 'initial network handshake belongs to unrelated peer'}
                if($present[0].lineIndex -ge $side.one.admitted.lineIndex -or
                    $present[1].lineIndex -le $side.one.armed.lineIndex -or
                    $present[1].lineIndex -ge $side.one.expected_rejection.lineIndex){throw 'stale initial or reconnect handshake'}
                $d=$drops[0];$f=$d.fields;$ad=$side.one.admitted
                [uint32]$connection=0
                if(-not[uint32]::TryParse([string]$f.conn,[ref]$connection) -or $connection -eq 0 -or
                    $f.role -cne $role.ToLowerInvariant() -or $f.player -cne $ad.peerOwner -or
                    $f.world -cne $ad.pinnedWorld -or $f.members -cne '3' -or $f.admitted -cne '1' -or
                    $f.localReady -cne '1' -or $f.peerReady -cne '1' -or $f.closed -cne '0' -or $f.reason -cne '1000'){
                    throw 'departure does not bind the original admitted native connection/scope'
                }
                if($role -ceq 'JOIN'){
                    if($f.path -cne 'stop-request' -or $f.load -cne $ad.pinnedLoad -or
                        $d.lineIndex -le $a.lineIndex -or $d.lineIndex -ge $r.lineIndex){throw 'JOIN stop is not the actual scoped callback'}
                }else{
                    # HOST send load can be zero; the peer's expected scope is
                    # the authoritative original membership being torn down.
                    if($f.path -cne 'provider-disconnected' -or $f.expectedWorld -cne $ad.pinnedWorld -or
                        $f.expectedLoad -cne $ad.pinnedLoad -or $d.lineIndex -le $har.lineIndex -or
                        $d.lineIndex -ge $side.one.observed_loss.lineIndex){throw 'HOST departure is not original post-arm membership'}
                    $before=@($side.rows|Where-Object {$_.lineIndex -lt $d.lineIndex}|Select-Object -Last 1)
                    $after=@($side.rows|Where-Object {$_.lineIndex -gt $d.lineIndex}|Select-Object -First 1)
                    if(-not$before.Count -or -not$after.Count -or [long]$after[0].bootMs -lt [long]$a.attemptMs -or
                        [long]$before[0].bootMs -lt [long]$a.attemptMs-1500 -or
                        [long]$after[0].bootMs -gt [long]$r.triggerResultMs+1500){throw 'HOST departure is outside actual trigger observation window'}
                }
            }
            $jn=$network.JOIN;$hn=$network.HOST
            $welcome=@($jn|Where-Object {$_.kind -ceq 'welcome'})
            $jpresents=@($jn|Where-Object {$_.kind -ceq 'present'})
            $hpresents=@($hn|Where-Object {$_.kind -ceq 'present'})
            $left=@($hn|Where-Object {$_.kind -ceq 'left'})
            $hd=@($hn|Where-Object {$_.kind -ceq 'drop'})[0]
            $jd=@($jn|Where-Object {$_.kind -ceq 'drop'})[0]
            $disconnect=@($jn|Where-Object {$_.kind -ceq 'disconnect'})
            $connect=@($jn|Where-Object {$_.kind -ceq 'connect'})
            if($welcome.Count -ne 2 -or $welcome[0].id -cne $ja.ownOwner -or
                $welcome[1].id -cnotmatch '^[1-3]$' -or
                $hpresents[1].id -cne $welcome[1].id -or $hpresents[1].local -cne $ha.ownOwner -or
                $jpresents[1].id -cne $ja.peerOwner -or $jpresents[1].local -cne $welcome[1].id -or
                $welcome[0].lineIndex -ge $jpresents[0].lineIndex -or
                $welcome[1].lineIndex -le $r.lineIndex -or $welcome[1].lineIndex -ge $jpresents[1].lineIndex -or
                $left.Count -ne 1 -or $left[0].id -cne $ha.peerOwner -or
                $left[0].lineIndex -le $hd.lineIndex -or $left[0].lineIndex -ge $hpresents[1].lineIndex -or
                @($jn|Where-Object {$_.kind -ceq 'left'}).Count -or
                @($hn|Where-Object {$_.kind -in @('welcome','disconnect','connect')}).Count){throw 'stale/duplicate/unrelated network departure or WELCOME'}
            # Both native processes run on this Windows host. These log clocks
            # constrain cross-log causality only; native rows prove physical
            # identity/loss. Modulo arithmetic permits a midnight rollover.
            $dropClock=Get-AggroRecordClock $hd.raw
            $leftClock=Get-AggroRecordClock $left[0].raw
            $welcomeClock=Get-AggroRecordClock $welcome[1].raw
            if(($dropClock-$attemptClock+86400000)%86400000 -gt 1500 -or
                ($leftClock-$dropClock+86400000)%86400000 -gt 1500 -or
                ($welcomeClock-$resultClock+86400000)%86400000 -gt 1500){
                throw 'network records are stale or precede the actual trigger/reconnect'
            }
            if($disconnect.Count -ne 1 -or $connect.Count -ne 1 -or
                $disconnect[0].lineIndex -le $a.lineIndex -or $disconnect[0].lineIndex -ge $jd.lineIndex -or
                $connect[0].lineIndex -le $jd.lineIndex -or $connect[0].lineIndex -ge $r.lineIndex -or
                $connect[0].fields.role -cne 'JOIN' -or $connect[0].fields.peer -cne $ja.peerOwner){
                throw 'native callback lacks causal actual disconnect/connect records'
            }
        }catch{$errors+=('PAIR: '+$_.Exception.Message)}
    }
    return (Add-GateResult -Name 'mint_aggro_scope_loss' -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{pairedRoles=$sides.Count;actualPostAdmissionScopeLoss=($errors.Count -eq 0);reconnectAdmissionProof=$false;combatParityProof=$false;broaderNpcDesyncClosed=$false} -Detail ($errors -join '; '))
}

function Test-ChestLockNative {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@();$sides=@();$identities=@();$actionSides=@()
    $handPattern='^\d+\.\d+\.\d+\.\d+\.\d+$'
    $holds=@(3000L,10000L,5000L,25000L)
    foreach($spec in @(@($HostFile,'1'),@($JoinFile,'0'))){
        $rows=@();$anchors=@();$chests=@();$actions=@()
        $native=@{};$actors=@{};$fixtures=@{}
        if(Test-Path -LiteralPath $spec[0]){foreach($line in Get-Content -LiteralPath $spec[0]){
            if($line -match 'CRIT LOCK FAIL '){$errors+='native driver rejected admission, identity, state or deadline'}
            if($line -notmatch 'CRIT LOCK '){continue}
            $f=ConvertFrom-EnvironmentFields $line
            if($f.host -cne $spec[1]){$errors+='wrong native lock evidence role';continue}
            if($line -match 'CRIT LOCK ANCHOR '){$anchors+=,$f}
            elseif($line -match 'CRIT LOCK CHEST '){$chests+=,$f}
            elseif($line -match 'CRIT LOCK ACTION '){$actions+=,$f}
            elseif($line -match 'CRIT LOCK (NATIVE|ACTOR|FIXTURE) '){
                $map=if($Matches[1] -eq 'NATIVE'){$native}elseif($Matches[1] -eq 'ACTOR'){$actors}else{$fixtures}
                if(-not $f.t -or $map.ContainsKey([string]$f.t)){$errors+='duplicate or untimed native lock evidence'}
                else{$map[[string]$f.t]=$f}
            }
            elseif($line -match 'CRIT LOCK host='){$rows+=,$f}
        }}
        $anchor=$null
        if($anchors.Count -ne 1 -or $anchors[0].have -cne '1' -or
            $anchors[0].hand -notmatch $handPattern -or $anchors[0].hand -eq '0.0.0.0.0'){
            $errors+='missing unique full native lock anchor'
        }else{$anchor=$anchors[0].hand}
        if($chests.Count -ne 1 -or $chests[0].hand -cne $anchor -or
            $chests[0].complete -cne '1' -or $chests[0].class -notmatch '^[23]$' -or -not $chests[0].sid){
            $errors+='missing complete pinned native chest descriptor'
        }
        $valid=@();$identity=$null;$lastT=-1L;$lastSample=-1L;$lastEpoch=-1
        foreach($r in $rows){
            $numeric=$true
            foreach($key in @('t','sampleMs','world','load')){
                [uint64]$number=0
                if(-not [uint64]::TryParse([string]$r[$key],[ref]$number) -or $number -gt [long]::MaxValue){$numeric=$false}
            }
            if(-not $numeric -or $r.epoch -notmatch '^(-1|[0-3])$' -or
                $r.locked -notmatch '^-?[01]$' -or $r.ready -cne '1' -or
                $r.world -eq '0' -or $r.load -eq '0'){
                $errors+='invalid native lock state, admission or timing evidence';continue
            }
            if([long]$r.t -le $lastT -or [long]$r.sampleMs -le $lastSample -or [long]$r.t -gt 500000){
                $errors+='native lock observation clock regressed or exceeded finite deadline'
            }
            $lastT=[long]$r.t;$lastSample=[long]$r.sampleMs
            if($r.epoch -eq '-1'){
                if($lastEpoch -ne -1 -or [long]$r.t -gt 30000){$errors+='native setup regressed or exceeded deadline'}
                continue
            }
            $epoch=[int]$r.epoch
            if($epoch -ne $lastEpoch -and $epoch -ne $lastEpoch+1){$errors+='missing, reordered or regressed native lock transition'}
            $lastEpoch=$epoch
            $want=if($epoch -eq 0 -or $epoch -eq 2){'1'}else{'0'}
            $phases=@(@('initial','pick1'),@('hold1','relock'),@('relocked','pick2'),@('final'))
            if($r.locked -cne $want -or $phases[$epoch] -cnotcontains $r.phase){
                $errors+='actual native lock state disagrees with ordered observed epoch'
            }
            $n=$native[[string]$r.t];$a=$actors[[string]$r.t];$f=$fixtures[[string]$r.t]
            if($null -eq $n -or $null -eq $a -or $null -eq $f){
                $errors+='missing contemporaneous native task, actor or fixture readback';continue
            }
            $rootValid=$n.rootBound -ceq '1' -and $n.canonical5 -match $handPattern
            $rootNonzero=$false
            if($rootValid){foreach($word in $n.canonical5.Split('.')){
                [uint32]$value=0
                if(-not [uint32]::TryParse($word,[ref]$value)){$rootValid=$false}
                if($value -ne 0){$rootNonzero=$true}
            }}
            if(-not $rootValid -or -not $rootNonzero){$errors+='missing bound full canonical native lock root'}
            [int]$task=0;[uint32]$body=0;[double]$skill=0
            if($n.target5 -cne $anchor -or $n.subject5 -notmatch $handPattern -or
                -not [int]::TryParse([string]$n.task,[ref]$task) -or
                ($task -eq 76 -and $n.subject5 -cne $anchor) -or
                $n.order -notmatch '^(0/0|1/0|1/1)$' -or
                ($spec[1] -eq '0' -and $n.order -cne '0/0') -or
                ($spec[1] -eq '1' -and (($epoch -ge 1 -and $n.order -eq '0/0') -or ($epoch -eq 3 -and $n.order -cne '1/1')))){
                $errors+='invalid real native pick order or complete task subject'
            }
            if($a.hand -notmatch $handPattern -or $a.hand -eq '0.0.0.0.0' -or
                $a.canonical -notmatch $handPattern -or $a.canonical -eq '0.0.0.0.0' -or
                $a.owner -cne '0' -or $a.owned -cne '1' -or $a.resolved -cne '1' -or $a.stat -cne '37' -or
                -not [uint32]::TryParse([string]$a.body,[ref]$body) -or
                -not [double]::TryParse([string]$a.skill,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$skill) -or
                [double]::IsNaN($skill) -or [double]::IsInfinity($skill) -or $skill -lt 0 -or $a.stealth -notmatch '^[01]$' -or
                ($spec[1] -eq '1' -and ($a.prepared -cne '1' -or $skill -lt 100 -or $a.stealth -cne '1'))){
                $errors+='missing pinned actor ownership or actual native stat/mode readback'
            }
            if($f.ready -cne '1' -or $f.ownership -cne '1' -or $f.target -cne $anchor -or
                $f.parent -notmatch $handPattern -or -not $f.chestOwner -or
                ($f.parent -ne '0.0.0.0.0' -and -not $f.parentOwner) -or
                ($spec[1] -eq '1' -and $epoch -eq 3 -and $f.staged2 -cne '1')){
                $errors+='missing full pinned native fixture ownership or second preparation'
            }
            $current=@{target=$anchor;targetCanonical=$n.canonical5;actor=$a.hand;canonical=$a.canonical;parent=$f.parent;chestOwner=$f.chestOwner;parentOwner=$f.parentOwner;world=$r.world;load=$r.load}
            if($null -eq $identity){$identity=$current}
            else{foreach($key in $current.Keys){if($current[$key] -cne $identity[$key]){$errors+="unstable pinned lock identity/scope $key"}}}
            $valid+=,$r
        }
        for($epoch=0;$epoch -lt 4;$epoch++){
            $phaseRows=@($valid|Where-Object {[int]$_.epoch -eq $epoch})
            if($phaseRows.Count -lt 4 -or [long]$phaseRows[-1].sampleMs-[long]$phaseRows[0].sampleMs -lt $holds[$epoch]){
                $errors+="missing sustained actual native lock epoch $epoch";continue
            }
            for($i=1;$i -lt $phaseRows.Count;$i++){
                if([long]$phaseRows[$i].sampleMs-[long]$phaseRows[$i-1].sampleMs -gt 3000){
                    $errors+='native sampling gap cannot establish sustained lock state'
                }
            }
        }
        $sides+=,@($valid);$identities+=,$identity;$actionSides+=,@($actions)
    }
    if($null -eq $identities[0] -or $null -eq $identities[1]){$errors+='missing paired pinned native lock identities'}
    # Engine-local targets must match their own anchor/tasks/actions; only the
    # authenticated full canonical root identifies the chest across peers.
    else{foreach($key in @('targetCanonical','canonical','parent','chestOwner','parentOwner','world','load')){
        if($identities[0][$key] -cne $identities[1][$key]){$errors+="HOST/JOIN native lock identities differ: $key"}
    }}
    # Pair actual state readbacks on this host's shared boot clock, never each
    # process's independently armed elapsed clock, nor cumulative phase flags.
    for($side=0;$side -lt 2;$side++){for($epoch=0;$epoch -lt 4;$epoch++){
        $paired=@()
        foreach($r in @($sides[$side]|Where-Object {[int]$_.epoch -eq $epoch})){
            $peer=@($sides[1-$side]|Where-Object {[int]$_.epoch -eq $epoch -and $_.locked -ceq $r.locked -and
                [Math]::Abs([long]$_.sampleMs-[long]$r.sampleMs) -le 1500}|Select-Object -First 1)
            if($peer.Count){$paired+=,$r}
        }
        if($paired.Count -lt 4 -or [long]$paired[-1].sampleMs-[long]$paired[0].sampleMs -lt $holds[$epoch]){
            $errors+="missing sustained paired actual lock epoch $epoch"
        }
    }}
    $hostActions=@($actionSides[0])
    if($actionSides[1].Count -ne 0){$errors+='JOIN must observe, not issue native lock mutations'}
    $ordered=@()
    foreach($kind in @('pick1','relock','pick2')){
        $found=@($hostActions|Where-Object {$_.kind -ceq $kind})
        if($found.Count -ne 1){$errors+="missing unique real HOST native action $kind";continue}
        $action=$found[0];[uint64]$sample=0;[uint64]$elapsed=0
        if($action.ok -cne '1' -or $action.owner -cne '0' -or $null -eq $identities[0] -or
            $action.target -cne $identities[0].target -or $action.actor -cne $identities[0].actor -or
            -not [uint64]::TryParse([string]$action.sampleMs,[ref]$sample) -or $sample -gt [long]::MaxValue -or
            -not [uint64]::TryParse([string]$action.t,[ref]$elapsed) -or $elapsed -gt 500000){
            $errors+='invalid native owner-issued lock action';continue
        }
        $ordered+=,$action
    }
    if($hostActions.Count -ne 3){$errors+='expected exactly two real native picks and one fixture relock'}
    if($ordered.Count -eq 3){
        $p1=$ordered[0];$relock=$ordered[1];$p2=$ordered[2]
        $h0=@($sides[0]|Where-Object {$_.epoch -eq '0'});$h1=@($sides[0]|Where-Object {$_.epoch -eq '1'})
        $h2=@($sides[0]|Where-Object {$_.epoch -eq '2'});$h3=@($sides[0]|Where-Object {$_.epoch -eq '3'})
        if(-not $h0.Count -or -not $h1.Count -or -not $h2.Count -or -not $h3.Count){
            $errors+='native actions lack independently observed transition states'
        }elseif([long]$p1.sampleMs-[long]$h0[0].sampleMs -lt 10000 -or
            [long]$h1[0].sampleMs -lt [long]$p1.sampleMs -or [long]$h1[0].sampleMs-[long]$p1.sampleMs -gt 180000 -or
            [long]$relock.sampleMs-[long]$h1[0].sampleMs -lt 20000 -or
            [long]$h2[0].sampleMs -lt [long]$relock.sampleMs -or [long]$h2[0].sampleMs-[long]$relock.sampleMs -gt 10000 -or
            [long]$p2.sampleMs-[long]$h2[0].sampleMs -lt 10000 -or
            [long]$h3[0].sampleMs -lt [long]$p2.sampleMs -or [long]$h3[0].sampleMs-[long]$p2.sampleMs -gt 180000 -or
            [long]$h3[-1].sampleMs-[long]$h3[0].sampleMs -lt 30000){
            $errors+='native actions or actual states violate bounded sustained phase progression'
        }
    }
    return (Add-GateResult -Name chest_lock_native -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{observedEpochs=4;nativeLockpickRequired=$true;pickDeadlineMs=180000;overallDeadlineMs=500000;reconnectProof=$false;unloadProof=$false} -Detail ($errors -join '; '))
}
function Test-ProceduralOutsideLifecycle {
    param([string]$HostFile,[string]$JoinFile)
    [void](Test-ProceduralBeds -HostFile $HostFile -JoinFile $JoinFile)
    $base=@(Get-GateResults)[-1];$errors=@()
    if($base.status -ne 'PASS'){$errors+=$base.detail}
    $targets=@()
    foreach($spec in @(@($HostFile,'HOST'),@($JoinFile,'JOIN'))){
        $phases=@()
        if(Test-Path -LiteralPath $spec[0]){foreach($line in Get-Content -LiteralPath $spec[0]){
            if($line -notmatch 'SCENARIO PROCLIFE '){continue}
            $f=ConvertFrom-EnvironmentFields $line
            if($f.role -ceq $spec[1]){$phases+=,$f}
        }}
        $required=@($phases|Where-Object {$_.phase -ceq 'required'})
        if($required.Count -ne 1 -or $required[0].outside -cne '1' -or
            -not (Test-ProceduralOutsideRegion $required[0].region)){
            $errors+="$($spec[1]) lacks a declared outside-Hub native lifecycle target";continue
        }
        $region=$required[0].region;$targets+=,$region
        foreach($phase in $phases){
            if($phase.outside -cne '1' -or $phase.region -cne $region){
                $errors+="$($spec[1]) changed declared outside lifecycle scope"
            }
        }
        $final=@($phases|Where-Object {$_.phase -ceq 'preserved' -and $_.ok -ceq '1'})
        [uint64]$elapsed=0
        if($final.Count -ne 1 -or -not [uint64]::TryParse([string]$final[0].t,[ref]$elapsed) -or $elapsed -lt 340000){
            $errors+="$($spec[1]) lacks native region $region preservation through at least 340 seconds"
        }
    }
    if($targets.Count -ne 2 -or $targets[0] -cne $targets[1]){$errors+='HOST/JOIN outside native targets differ or are missing'}
    $target=if($targets.Count -eq 2 -and $targets[0] -ceq $targets[1]){$targets[0]}else{'unverified'}
    return (Add-GateResult -Name procedural_beds_outside_lifecycle -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{region=$target;minimumDurationMs=340000} -Detail ($errors -join '; '))
}
function Test-CarryBedNative {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@();$all=@();$fixtures=@();$identities=@();$worlds=@()
    foreach($spec in @(@($HostFile,'owner'),@($JoinFile,'carrier'))){
        $rows=@();$descriptors=@();$actions=@();$claims=@()
        if(Test-Path -LiteralPath $spec[0]){foreach($line in Get-Content -LiteralPath $spec[0]){
            if($line -notmatch 'SCENARIO CARRYBED '){continue}
            $f=ConvertFrom-EnvironmentFields $line
            if($f.side -cne $spec[1]){$errors+='wrong native actor role';continue}
            if($f.world -notmatch '^[1-9][0-9]*$' -or $f.load -notmatch '^[1-9][0-9]*$'){$errors+='missing actual admitted carry scope';continue}
            if($f.ms -notmatch '^[0-9]+$'){$errors+='invalid native observation time';continue}
            if($line -match 'CARRYBED ACTION '){$actions+=,$f}
            elseif($line -match 'CARRYBED CLAIM '){$claims+=,$f}
            elseif($line -match 'CARRYBED FIXTURE '){
                foreach($key in @('descriptor','sid','pos','heading','floor','class','owner','inside','insidePos','town','townPos')){if(-not $f.ContainsKey($key)){$errors+="missing native fixture field $key"}}
                $descriptors+=,$f
            }
            else{$rows+=,$f}
        }}
        $scope=@(@($rows)+@($actions)+@($descriptors)+@($claims)|ForEach-Object {"$($_.world)|$($_.load)"}|Select-Object -Unique)
        if($scope.Count -ne 1){$errors+='carry observations crossed admission scopes'}
        if($rows.Count){$worlds+=,$rows[0].world}
        if(@($rows|Where-Object {$_.failed -ne '0'}).Count){$errors+='native scenario recorded a failure'}
        $occupied=@($rows|Where-Object {[long]$_.ms -ge 25000 -and [long]$_.ms -lt 40000})
        if($occupied.Count -lt 40){$errors+='missing sustained 15s native occupancy'}
        else{
            if([long]$occupied[0].ms -gt 25500 -or [long]$occupied[-1].ms -lt 39500){$errors+='occupancy does not cover full 15s window'}
            for($i=0;$i -lt $occupied.Count;$i++){
                $r=$occupied[$i]
                if($r.read -ne '1' -or $r.kind -ne '1' -or $r.carried -ne '0' -or $r.furn -notmatch '^\d+,\d+,\d+,\d+,\d+$' -or $r.furn -eq '0,0,0,0,0'){$errors+='native bed occupancy lost'}
                if($i -and ([long]$r.ms -le [long]$occupied[$i-1].ms -or [long]$r.ms-[long]$occupied[$i-1].ms -gt 750 -or $r.furn -cne $occupied[0].furn)){$errors+='native bed changed or observation gap'}
            }
        }
        $pairs=@($rows|ForEach-Object {"$($_.passenger)|$($_.carrier)"}|Select-Object -Unique)
        if($pairs.Count -ne 1 -or $rows.Count -eq 0){$errors+='unstable full actor identities'}
        else{
            if($rows[0].passenger -ceq $rows[0].carrier -or $rows[0].passenger -notmatch '^\d+,\d+,\d+,\d+,\d+$' -or $rows[0].carrier -notmatch '^\d+,\d+,\d+,\d+,\d+$'){$errors+='two separate claimed actors required'}
        }
        $canonical=@($claims|ForEach-Object {"$($_.passengerCanonical)|$($_.carrierCanonical)"}|Select-Object -Unique)
        if($claims.Count -lt $rows.Count -or $canonical.Count -ne 1 -or @($claims|Where-Object {$_.passengerOwner -ne '0' -or $_.carrierOwner -ne '1' -or $_.passengerCanonical -ceq $_.carrierCanonical -or $_.passengerCanonical -notmatch '^\d+,\d+,\d+,\d+,\d+$' -or $_.carrierCanonical -notmatch '^\d+,\d+,\d+,\d+,\d+$'}).Count){
            $errors+='missing exact admitted HOST/JOIN actor claims'
        }else{$identities+=,$canonical[0]}
        foreach($r in $rows){
            if(@($claims|Where-Object {$_.ms -ceq $r.ms}).Count -ne 1){$errors+='native sample lacks its exact current actor-claim observation';break}
        }
        $carried=@($rows|Where-Object {[long]$_.ms -ge 18000 -and [long]$_.ms -lt 19500})
        if($carried.Count -lt 4 -or @($carried|Where-Object {$_.exactCarry -ne '1'}).Count){$errors+='missing exact native passenger/carrier relationship'}
        $exit=@($rows|Where-Object {[long]$_.ms -ge 47000})
        if($exit.Count -lt 10 -or @($exit|Where-Object {$_.read -ne '1' -or $_.kind -ne '0' -or $_.carried -ne '0'}).Count){$errors+='explicit exit did not cross'}
        if($spec[1] -eq 'owner' -and @($exit|Where-Object {$_.moved -eq '1'}).Count -eq 0){$errors+='no voluntary owner movement after exit'}
        foreach($action in $(if($spec[1] -eq 'owner'){@('exit')}else{@('pickup','placement')})){
            $a=@($actions|Where-Object {$_.action -ceq $action})
            $minimum=if($action -eq 'exit'){42000}elseif($action -eq 'pickup'){16000}else{20000}
            if($a.Count -ne 1 -or $a[0].ok -ne '1' -or [long]$a[0].ms -lt $minimum -or $pairs.Count -ne 1 -or "$($a[0].passenger)|$($a[0].carrier)" -cne $pairs[0]){$errors+="missing unique native $action action"}
        }
        $d=@($descriptors|Where-Object {[long]$_.ms -ge 25000 -and [long]$_.ms -lt 40000})
        if($d.Count -ne $occupied.Count -or @($d|Where-Object {$_.descriptor -ne '1' -or -not $_.sid}).Count){$errors+='missing actual native bed descriptors'}
        $all+=,@($occupied);$fixtures+=,@($d)
    }
    if($identities.Count -ne 2 -or $identities[0] -cne $identities[1]){$errors+='peers disagree on full claimed actor identities'}
    if($worlds.Count -ne 2 -or $worlds[0] -cne $worlds[1]){$errors+='HOST/JOIN carry world scope differs'}
    foreach($j in $fixtures[1]){
        $matching=@($fixtures[0]|Where-Object {[Math]::Abs([long]$_.ms-[long]$j.ms) -le 500})
        $same=$false
        foreach($h in $matching){
            $ok=$true
            foreach($field in @('sid','floor','class','owner','inside','town')){if($h[$field] -cne $j[$field]){$ok=$false}}
            foreach($field in @('pos','insidePos','townPos')){
                try{if(-not(Test-ProceduralPositionParity (ConvertTo-ProceduralPosition $h[$field]) (ConvertTo-ProceduralPosition $j[$field]))){$ok=$false}}catch{$ok=$false}
            }
            try{
                $ha=[double]::Parse($h.heading,[Globalization.CultureInfo]::InvariantCulture)
                $ja=[double]::Parse($j.heading,[Globalization.CultureInfo]::InvariantCulture)
                if([double]::IsNaN($ha) -or [double]::IsNaN($ja) -or [double]::IsInfinity($ha) -or [double]::IsInfinity($ja) -or [Math]::Abs($ha-$ja) -gt 0.01){$ok=$false}
            }catch{$ok=$false}
            if($ok){$same=$true;break}
        }
        if(-not $same){$errors+='paired native fixture descriptors differ';break}
    }
    return (Add-GateResult -Name carry_bed -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{hostOccupancy=$all[0].Count;joinOccupancy=$all[1].Count;nativeHoldMs=15000;explicitExit=$true} -Detail ($errors -join '; '))
}

# Standalone opt-in body gate. Trade endpoints/coins remain a separate contract.
# Requires KENSHICOOP_NATIVE_MERCHANT_BODY_OBSERVE=1 on BOTH native roles.
# Native enums: ARMOUR=3; garment slots hat/body/legs/shirt/boots/gloves=3/5/6/8/9/10.
# This proves the physical worn/held multiset only, not rendering or bag contents.
# Identity is independently authenticated each sample. Stock checkpoint readiness
# may be pending, but a missing/unknown/stale physical-body binding never passes.
function Test-NativeMerchantBody {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@();$sides=@();$fixture=$false
    $validHand={
        param([string]$Text)
        if($Text -notmatch '^(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*),(0|[1-9][0-9]*)$' -or $Text -eq '0,0,0,0,0'){return $false}
        foreach($part in $Text.Split(',')){
            [uint32]$number=0
            if(-not [uint32]::TryParse($part,[ref]$number)){return $false}
        }
        return $true
    }
    foreach($spec in @(@($HostFile,'HOST'),@($JoinFile,'JOIN'))){
        $samples=@{};$items=@{};$selected=@{};$rows=@()
        try{
            if(-not(Test-Path -LiteralPath $spec[0])){throw 'missing native role log'}
            foreach($line in Get-Content -LiteralPath $spec[0]){
                if($line -notmatch 'NATIVE_(BODY (SAMPLE|ITEM)|TX WATCH world=)'){continue}
                $f=ConvertFrom-EnvironmentFields $line
                [long]$ms=0;[uint32]$load=0;[uint64]$world=0
                if($f.role -cne $spec[1] -or
                    -not [long]::TryParse([string]$f.sampleMs,[ref]$ms) -or $ms -le 0 -or
                    -not [uint32]::TryParse([string]$f.load,[ref]$load) -or $load -eq 0 -or
                    -not [uint64]::TryParse([string]$f.world,[ref]$world) -or $world -eq 0){
                    throw 'invalid current native role/world/load/time'
                }
                $key=[string]$ms
                if($line -match 'NATIVE_TX WATCH world='){
                    if($f.extraction -cne '0'){continue}
                    if($selected.ContainsKey($key)){throw 'duplicate selected-subject observation'}
                    $selected[$key]=$f;continue
                }
                if($line -match 'NATIVE_BODY SAMPLE '){
                    if($samples.ContainsKey($key)){throw 'duplicate body sample identity'}
                    $samples[$key]=$f
                    if($samples.Count -gt 192){throw 'body observation sample bound exceeded'}
                }else{
                    if(-not $items.ContainsKey($key)){$items[$key]=@()}
                    $items[$key]+=,$f
                    if($items[$key].Count -gt 64){throw 'body native entry bound exceeded'}
                }
            }
            foreach($key in $items.Keys){if(-not $samples.ContainsKey($key)){throw 'orphan native body entry'}}
            foreach($sample in @($samples.Values|Sort-Object {[long]$_.sampleMs})){
                $key=[string][long]$sample.sampleMs
                $anchor=$selected[$key]
                if(-not $anchor -or $anchor.world -cne $sample.world -or $anchor.load -cne $sample.load -or
                    $anchor.hand -cne $sample.hand -or
                    -not (& $validHand $sample.hand) -or -not (& $validHand $sample.canonical)){
                    throw 'body is not the actual current selected native merchant'
                }
                if($sample.binding -cne '1' -or $sample.bindingWorld -cne $sample.world -or
                    $sample.bindingLoad -cne $sample.load){
                    throw 'missing/unknown/stale independent live body binding'
                }
                # TX stock canonical can be explicitly unknown while its native
                # checkpoint settles. Never substitute it for body authentication,
                # and require agreement whenever TX does provide an identity.
                if($anchor.sourceCanonical -cne '0,0,0,0,0' -and
                    (-not (& $validHand $anchor.sourceCanonical) -or $anchor.sourceCanonical -cne $sample.canonical)){
                    throw 'transaction canonical disagrees with independent body binding'
                }
                [int]$count=0
                if($sample.scope -cne 'wornHeld' -or $sample.readable -cne '1' -or
                    $sample.complete -cne '1' -or $sample.truncated -cne '0' -or
                    -not [int]::TryParse([string]$sample.count,[ref]$count) -or $count -lt 0 -or $count -ge 64){
                    throw 'unreadable/incomplete/truncated native body'
                }
                $entries=@($items[$key]|Where-Object {$null -ne $_})
                if($entries.Count -ne $count){throw 'missing native body multiset entries'}
                $indices=@{};$native=@{};$multiset=@();$garment=$false
                foreach($entry in $entries){
                    if($entry.world -cne $sample.world -or $entry.load -cne $sample.load -or
                        $entry.sampleMs -cne $sample.sampleMs -or -not (& $validHand $entry.native)){
                        throw 'wrong-scope native body entry'
                    }
                    foreach($field in @('index','slot','section','type','qty','condition','grade','locked')){
                        [uint32]$number=0
                        if(-not [uint32]::TryParse([string]$entry[$field],[ref]$number)){throw "invalid body $field"}
                    }
                    if([uint32]$entry.index -ge $count -or [uint32]$entry.slot -gt 255 -or
                        [uint32]$entry.section -gt 65535 -or [uint32]$entry.qty -lt 1 -or
                        [uint32]$entry.qty -gt 65535 -or [uint32]$entry.condition -gt 10000 -or
                        [uint32]$entry.grade -gt 255 -or $entry.locked -notmatch '^[01]$' -or
                        -not $entry.sid -or -not $entry.ContainsKey('material') -or -not $entry.ContainsKey('manufacturer')){
                        throw 'invalid native gear identity'
                    }
                    if($indices.ContainsKey($entry.index) -or $native.ContainsKey($entry.native)){
                        throw 'duplicate native body index/identity'
                    }
                    $indices[$entry.index]=$true;$native[$entry.native]=$true
                    # Length-prefixed identity avoids delimiter collisions; sorting keeps
                    # multiplicity, so two distinct native items of one template stay two.
                    $identity=''
                    foreach($field in @('slot','section','sid','type','qty','condition','grade','material','manufacturer','locked')){
                        $value=[string]$entry[$field];$identity+="$($value.Length):$value"
                    }
                    $multiset+=,$identity
                    if($entry.type -ceq '3' -and [int]$entry.slot -in @(3,5,6,8,9,10)){$garment=$true}
                }
                $sample['body']=(@($multiset|Sort-Object -CaseSensitive) -join '|')
                $sample['garment']=$garment
                $rows+=,$sample
            }
            if($rows.Count -lt 8){throw 'missing sustained native body observations'}
            foreach($field in @('hand','canonical','world','load')){
                if(@($rows|ForEach-Object {$_[$field]}|Select-Object -Unique).Count -ne 1){throw "unstable native body $field"}
            }
        }catch{$errors+="$($spec[1]): $($_.Exception.Message)"}
        $sides+=,@($rows)
    }
    $pairs=@();$garmentPairs=@();$i=0;$j=0
    # Consume each native snapshot at most once; no one-to-many parity proof.
    while($i -lt $sides[0].Count -and $j -lt $sides[1].Count){
        $h=$sides[0][$i];$p=$sides[1][$j]
        $delta=[long]$h.sampleMs-[long]$p.sampleMs
        if([Math]::Abs($delta) -gt 750){
            if($pairs.Count){$errors+='gap in one-to-one native body pairing'}
            if($delta -lt 0){$i++}else{$j++}
            continue
        }
        if($h.world -cne $p.world -or $h.load -cne $p.load -or $h.canonical -cne $p.canonical){
            $errors+='different current merchant/world/load'
        }elseif($h.body -cne $p.body){$errors+='native merchant worn/held multiset mismatch'}
        if($h.garment){$garmentPairs+=,$h}
        if($pairs.Count -and ([long]$h.sampleMs-[long]$pairs[-1].sampleMs) -gt 1500){$errors+='native body evidence is not sustained'}
        $pairs+=,$h;$i++;$j++
    }
    if($pairs.Count -lt 8 -or ($pairs.Count -and ([long]$pairs[-1].sampleMs-[long]$pairs[0].sampleMs) -lt 5000)){
        $errors+='missing at least eight one-to-one body pairs spanning five seconds'
    }
    $fixture=$garmentPairs.Count -ge 8 -and
        ([long]$garmentPairs[-1].sampleMs-[long]$garmentPairs[0].sampleMs) -ge 5000
    if(-not $fixture){$errors+='fixture-unexercised: no sustained actual HOST worn garment; empty/weapon-only agreement cannot test missing clothing'}
    return (Add-GateResult -Name native_merchant_body -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{
        hostSamples=$sides[0].Count;joinSamples=$sides[1].Count;pairs=$pairs.Count;hostWornGarment=$fixture;hostGarmentPairs=$garmentPairs.Count;
        scope='physical worn/held only; no nested contents or rendered appearance';tradeContract='independent'
    } -Detail (@($errors|Select-Object -Unique) -join '; '))
}
