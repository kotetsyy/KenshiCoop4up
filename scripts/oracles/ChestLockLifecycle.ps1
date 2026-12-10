# Separate opt-in lifecycle gate. Events coordinate only; current session scalars
# permit pointer-free regional waits, never native proof or relaxed admission.
# Schema 2 requires session=current transport/membership/completed-load readiness.
# streaming_wait/resume are scalar-only Away/Reload intervals (live/session=1);
# resumed unload proof restarts six native samples rather than extending a gap.
function Get-ChestLockLifeNumber($Value,[long]$Maximum=[long]::MaxValue) {
    [uint64]$n=0
    if([string]$Value -cnotmatch '^(0|[1-9][0-9]*)$' -or -not [uint64]::TryParse([string]$Value,[ref]$n) -or $n -gt $Maximum){throw "invalid unsigned native number: $Value"}
    return [long]$n
}
function Get-ChestLockLifeHand([string]$Value,[switch]$AllowNull) {
    if($Value -cnotmatch '^\d+\.\d+\.\d+\.\d+\.\d+$'){throw "invalid full-five-word hand: $Value"}
    $words=$Value.Split('.')
    foreach($word in $words){[void](Get-ChestLockLifeNumber $word 4294967295)}
    if(([long]$words[3] -eq 0 -and [long]$words[4] -eq 0) -and (-not $AllowNull -or $Value -cne '0.0.0.0.0')){throw "unresolvable native hand: $Value"}
    return $Value
}
function Get-ChestLockLifeVector([string]$Value) {
    $parts=$Value.Split(',');$result=@()
    if($parts.Count -ne 3){throw "invalid native vector: $Value"}
    foreach($part in $parts){
        [double]$n=0
        if(-not [double]::TryParse($part,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$n) -or [double]::IsNaN($n) -or [double]::IsInfinity($n)){throw "nonfinite native vector: $Value"}
        $result+=,$n
    }
    return ,$result
}
function Get-ChestLockLifeFloat([string]$Value) {
    [double]$n=0
    if(-not [double]::TryParse($Value,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$n) -or [double]::IsNaN($n) -or [double]::IsInfinity($n)){throw "nonfinite native scalar: $Value"}
    return $n
}
function Assert-ChestLockLifePosition($A,$B,[double]$Tolerance=0.01) {
    for($i=0;$i -lt 3;$i++){if([Math]::Abs($A[$i]-$B[$i]) -gt $Tolerance){throw 'protected native position changed'}}
}
function Get-ChestLockLifeEvidence([string[]]$Lines,[string]$Role) {
    $rows=New-Object System.Collections.ArrayList;$phases=@{};$lastMs=-1L;$lastT=-1L
    $schema=@{
        STATE='phase ok world load boundWorld boundLoad oldLoad live ready session region roster basic away returned unloaded reloaded requested disconnected reconnected samples reason'
        REGION='world load region complete count matches present source'
        MOVE='away hand target terrain applied'
        POSE='away hand target observed yaw region terrain read matches ok'
        READ='phase world load target canonical actor actorCanonical owner claimed resolved actorPos parent sid pos floor heading chestOwner parentOwner parentSid parentPos class outside ownerPresent complete hasLock locked ownership ok'
        ROSTER='world load count index hand pos yaw complete source'
        BARRIER='phase nonce world load canonical own peer source'
    }
    for($index=0;$index -lt $Lines.Count;$index++){
        $line=$Lines[$index]
        if($line -match 'CRIT LOCK FAIL\b|SCENARIO (?:admission .*FAIL|RESULT FAIL)'){throw "$Role native scenario reported FAIL"}
        if($line -notmatch 'CRIT LOCKLIFE'){continue}
        if($line -cnotmatch 'CRIT LOCKLIFE(?: (?<kind>REGION|MOVE|POSE|READ|ROSTER|BARRIER))? (?<fields>.+)$'){throw "$Role malformed lifecycle record"}
        $kind=if($Matches.ContainsKey('kind') -and $Matches['kind']){$Matches['kind']}else{'STATE'};$payload=$Matches['fields']
        $pattern="[A-Za-z][A-Za-z0-9]*=(?:'[^']*'|[^\s']+)"
        if([regex]::Replace($payload,$pattern,'').Trim()){throw "$Role malformed lifecycle field syntax"}
        $f=ConvertFrom-EnvironmentFields $payload
        foreach($key in ('role t sampleMs '+$schema[$kind]).Split(' ')){if(-not $f.ContainsKey($key)){throw "$Role $kind missing $key"}}
        if($f.role -cne $Role){throw 'wrong lifecycle role'}
        $t=Get-ChestLockLifeNumber $f.t 4294967295;$ms=Get-ChestLockLifeNumber $f.sampleMs
        if($ms -eq 0 -or $ms -lt $lastMs -or $t -lt $lastT){throw "$Role lifecycle clock regressed"}
        $lastMs=$ms;$lastT=$t
        foreach($key in 'world','boundWorld'){if($f.ContainsKey($key)){[void](Get-ChestLockLifeNumber $f[$key])}}
        foreach($key in 'load','boundLoad','oldLoad','count','matches','roster','samples','index','owner'){if($f.ContainsKey($key)){[void](Get-ChestLockLifeNumber $f[$key] 4294967295)}}
        foreach($key in 'ok','live','ready','session','basic','away','returned','unloaded','reloaded','requested','disconnected','reconnected','complete','present','terrain','applied','read','claimed','resolved','outside','ownerPresent','hasLock','locked','ownership','own','peer'){
            if($f.ContainsKey($key) -and $f[$key] -cnotmatch '^[01]$'){throw "$Role invalid boolean $key"}
        }
        foreach($key in 'hand','target','canonical','actor','actorCanonical','parent'){
            if($f.ContainsKey($key) -and -not($kind -in @('MOVE','POSE') -and $key -eq 'target')){[void](Get-ChestLockLifeHand $f[$key] -AllowNull:($key -eq 'parent'))}
        }
        foreach($key in 'pos','actorPos','parentPos','observed'){if($f.ContainsKey($key)){[void](Get-ChestLockLifeVector $f[$key])}}
        if($kind -in @('MOVE','POSE')){[void](Get-ChestLockLifeVector $f.target)}
        foreach($key in 'heading','yaw'){if($f.ContainsKey($key)){[void](Get-ChestLockLifeFloat $f[$key])}}
        if($f.ContainsKey('region')){
            if($f.region -cnotmatch '^-?\d+,-?\d+$'){throw 'invalid native region'}
            foreach($word in $f.region.Split(',')){[int]$n=0;if(-not [int]::TryParse($word,[ref]$n)){throw 'overflowed native region'}}
        }
        if($kind -eq 'READ'){
            [int]$floor=0
            if($f.class -cnotmatch '^[23]$' -or -not [int]::TryParse($f.floor,[ref]$floor)){throw 'invalid native class/floor'}
            foreach($key in 'claimed','resolved','complete','hasLock','ownership','ok','ownerPresent'){if($f[$key] -cne '1'){throw "$Role failed native READ $key"}}
            if($f.owner -cne '0' -or $f.locked -cne '0' -or -not $f.sid -or -not $f.chestOwner){throw 'native root not owned/unlocked/readable'}
        }
        $row=[pscustomobject]@{Kind=$kind;F=$f;Index=$index;T=$t;Ms=$ms;Line=$line}
        [void]$rows.Add($row)
        if($kind -eq 'STATE'){
            if($f.ready -ceq '1' -and ($f.live -cne '1' -or $f.session -cne '1' -or $f.world -ceq '0' -or $f.load -ceq '0')){throw 'native-ready scalar contradicts actual live admitted scope'}
            if($f.phase -eq 'failure'){throw "$Role lifecycle failure: $($f.reason)"}
            if(-not $phases.ContainsKey($f.phase)){$phases[$f.phase]=New-Object System.Collections.ArrayList}
            [void]$phases[$f.phase].Add($row)
        }
    }
    return @{Role=$Role;Lines=$Lines;Rows=@($rows);Phases=$phases}
}
function Get-ChestLockLifePhase($Side,[string]$Name) {
    if(-not $Side.Phases.ContainsKey($Name) -or $Side.Phases[$Name].Count -ne 1){throw "$($Side.Role) missing/duplicate phase $Name"}
    $row=$Side.Phases[$Name][0]
    if($row.F.ok -cne '1'){throw "$($Side.Role) failed phase $Name"}
    return $row
}
function Get-ChestLockLifeBatches($Rows,[string]$Kind) {
    $batches=New-Object System.Collections.ArrayList;$current=$null
    foreach($r in $Rows){
        if($r.Kind -ne $Kind){$current=$null;continue}
        if($null -eq $current -or $r.T -ne $current[0].T -or $r.F.away -cne $current[0].F.away){
            $current=New-Object System.Collections.ArrayList;[void]$batches.Add($current)
        }
        [void]$current.Add($r)
    }
    return ,@($batches)
}
function Assert-ChestLockLifeSide($Side) {
    $ordered=@('required','basic_complete','run','unload_required','unload_run','unloaded','unload_complete','reload_required','reload_run','reloaded','reload_complete','reconnect_required','reconnect_run')
    if($Side.Role -eq 'JOIN'){$ordered+='reconnect_requested'}
    $ordered+=@('disconnected','reconnected','reconnect_complete','final_required','final_run','final_complete','complete')
    $p=@{};$previous=-1
    foreach($name in $ordered){$p[$name]=Get-ChestLockLifePhase $Side $name;if($p[$name].Index -le $previous){throw 'lifecycle phases reordered'};$previous=$p[$name].Index}
    foreach($name in $Side.Phases.Keys){if($name -notin ($ordered+@('move_away','move_return','streaming_wait','streaming_resume'))){throw "unexpected lifecycle phase $name"}}
    if($Side.Role -eq 'HOST' -and $Side.Phases.ContainsKey('reconnect_requested')){throw 'HOST must not reconnect itself'}
    if(@($Side.Lines|Where-Object {$_ -match 'SCENARIO chest_lock_lifecycle start\s*$'}).Count -ne 1){throw 'missing unique opt-in lifecycle start'}
    $pass=@(for($i=0;$i -lt $Side.Lines.Count;$i++){if($Side.Lines[$i] -match 'SCENARIO RESULT PASS\s*$'){$i}})
    if($pass.Count -ne 1 -or $pass[0] -le $p.complete.Index){throw 'missing terminal lifecycle PASS'}
    if($p.basic_complete.T -gt 500000 -or $p.complete.Ms-$p.basic_complete.Ms -ge 255000){throw 'basic/lifecycle finite deadline exceeded'}
    foreach($window in @(@('basic_complete','run',15000),@('unload_required','reload_required',60000),@('reload_required','reconnect_required',60000),@('reconnect_required','final_required',75000),@('final_required','complete',45000))){
        if($p[$window[1]].Ms-$p[$window[0]].Ms -ge $window[2]){throw "phase-relative deadline exceeded: $($window[0])"}
    }
    $reads=@($Side.Rows|Where-Object {$_.Kind -eq 'READ'});$baseline=@($reads|Where-Object {$_.F.phase -eq 'baseline'});$rebind=@($reads|Where-Object {$_.F.phase -eq 'rebind'})
    if($baseline.Count -ne 1 -or $rebind.Count -ne 2){throw 'missing unique baseline or both actual native rebinds'}
    $base=$baseline[0];$root=$base.F.canonical;$world=$base.F.world;$load=$base.F.load;$newLoad=$rebind[1].F.load
    if($world -eq '0' -or $load -eq '0' -or $newLoad -eq '0' -or $newLoad -ceq $load){throw 'reconnect requires a different real current load'}
    if($base.Index -ge $p.basic_complete.Index -or $base.Index -le $p.required.Index -or
        $rebind[0].Index -le $p.reload_run.Index -or $rebind[0].Index -ge $p.reloaded.Index -or
        $rebind[1].Index -le $p.disconnected.Index -or $rebind[1].Index -ge $p.reconnected.Index){throw 'native rebind observations outside real lifecycle windows'}
    $anchor=@($Side.Lines|Where-Object {$_ -match 'CRIT LOCK ANCHOR '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    $chest=@($Side.Lines|Where-Object {$_ -match 'CRIT LOCK CHEST '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    $basicNative=@($Side.Lines[0..$p.basic_complete.Index]|Where-Object {$_ -match 'CRIT LOCK NATIVE '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    $basicActor=@($Side.Lines[0..$p.basic_complete.Index]|Where-Object {$_ -match 'CRIT LOCK ACTOR '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    $basicFixture=@($Side.Lines[0..$p.basic_complete.Index]|Where-Object {$_ -match 'CRIT LOCK FIXTURE '}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    if($anchor.Count -ne 1 -or $chest.Count -ne 1 -or -not $basicNative.Count -or -not $basicActor.Count -or -not $basicFixture.Count){throw 'missing original basic native identities'}
    if($base.F.target -cne $anchor[0].hand -or $root -cne $basicNative[-1].canonical5 -or
        $base.F.actor -cne $basicActor[-1].hand -or $base.F.actorCanonical -cne $basicActor[-1].canonical -or
        $base.F.parent -cne $basicFixture[-1].parent -or $base.F.chestOwner -cne $basicFixture[-1].chestOwner -or
        $base.F.parentOwner -cne $basicFixture[-1].parentOwner -or $base.F.sid -cne $chest[0].sid -or $base.F.class -cne $chest[0].class){throw 'lifecycle replaced original basic root/actor/descriptor'}
    Assert-ChestLockLifePosition (Get-ChestLockLifeVector $base.F.pos) (Get-ChestLockLifeVector $chest[0].pos)
    $basicStates=@($Side.Lines[0..$p.basic_complete.Index]|Where-Object {$_ -match 'CRIT LOCK host='}|ForEach-Object {ConvertFrom-EnvironmentFields $_})
    if(@($Side.Lines[($p.basic_complete.Index+1)..($Side.Lines.Count-1)]|Where-Object {$_ -match 'CRIT LOCK ACTION '}).Count){throw 'extra native lock mutation after the original two-pick/relock prefix'}
    $basicFinal=@($basicStates|Where-Object {$_.epoch -ceq '3'})
    if(-not $basicStates.Count -or $basicStates[-1].world -cne $world -or $basicStates[-1].load -cne $load -or
        $basicFinal.Count -lt 31 -or [long]$basicFinal[-1].sampleMs-[long]$basicFinal[0].sampleMs -lt 30000 -or
        $base.Ms -lt [long]$basicFinal[-1].sampleMs){throw 'native baseline not linked to both original thirty-second basic holds/current scope'}
    $seen=@{};$final=@();$current=$base
    foreach($r in $reads){
        $f=$r.F;$key="$($f.phase)|$($r.T)|$($r.Ms)"
        if($seen.ContainsKey($key)){throw 'duplicate native readback'};$seen[$key]=$true
        if($f.phase -notin @('baseline','baseline_hold','rebind','reload_hold','pre_disconnect','reconnect_hold','final')){throw 'unknown native readback phase'}
        if($r.Index -ge $rebind[1].Index){$current=$rebind[1]}elseif($r.Index -ge $rebind[0].Index){$current=$rebind[0]}
        foreach($field in 'target','actor','parent'){if($f[$field] -cne $current.F[$field]){throw "unstable native handle within current scope: $field"}}
        foreach($field in 'canonical','actorCanonical','sid','floor','class','outside','ownerPresent','chestOwner','parentOwner','parentSid'){
            if($f[$field] -cne $base.F[$field]){throw "protected native identity/descriptor changed: $field"}
        }
        if(($f.parent -ceq '0.0.0.0.0') -ne ($base.F.parent -ceq '0.0.0.0.0') -or
            ($Side.Role -eq 'HOST' -and $f.parent -cne $base.F.parent)){throw 'native parent presence/HOST full identity changed'}
        if($f.parent -cne '0.0.0.0.0' -and (-not $f.parentSid -or -not $f.parentOwner)){throw 'missing protected parent semantics'}
        if($f.parent -ceq '0.0.0.0.0' -and ($f.parentSid -or $f.parentOwner)){throw 'null parent contradicts semantic owner/descriptor'}
        Assert-ChestLockLifePosition (Get-ChestLockLifeVector $f.pos) (Get-ChestLockLifeVector $base.F.pos)
        Assert-ChestLockLifePosition (Get-ChestLockLifeVector $f.parentPos) (Get-ChestLockLifeVector $base.F.parentPos)
        $yaw=[Math]::IEEERemainder((Get-ChestLockLifeFloat $f.heading)-(Get-ChestLockLifeFloat $base.F.heading),2*[Math]::PI)
        if([Math]::Abs($yaw) -gt 0.05){throw 'protected native heading changed'}
        if($f.world -cne $world -or $f.load -cne $current.F.load){throw 'stale/wrong native readback scope'}
        if($r.Index -gt $p.disconnected.Index -and $r.Index -lt $rebind[1].Index){throw 'native read attempted while disconnected'}
        if($r.Index -gt $p.unloaded.Index -and $r.Index -lt $rebind[0].Index){throw 'native chest read while its region is unloaded'}
        switch($f.phase){
            baseline_hold {if($r.Index -gt $p.unload_run.Index){throw 'stale baseline hold'}}
            reload_hold {if($r.Index -lt $rebind[0].Index -or $r.Index -gt $p.disconnected.Index){throw 'stale reload hold'}}
            pre_disconnect {if($Side.Role -ne 'HOST' -or $r.Index -lt $p.reconnect_run.Index -or $r.Index -gt $p.disconnected.Index){throw 'invalid pre-disconnect native read'}}
            reconnect_hold {if($r.Index -lt $rebind[1].Index -or $r.Index -gt $p.final_run.Index){throw 'stale reconnect hold'}}
            final {if($r.Index -le $p.final_run.Index -or $r.Index -ge $p.complete.Index){throw 'final read outside final observation window'};$final+=,$r}
        }
    }
    if($rebind[0].F.load -cne $load -or -not @($reads|Where-Object {$_.F.phase -eq 'baseline_hold'}).Count){throw 'missing original-load reload/baseline hold'}
    $region=$p.basic_complete.F.region;$roster=Get-ChestLockLifeNumber $p.basic_complete.F.roster 128
    if($roster -eq 0){throw 'empty saved native player roster'}
    $waits=@();$waiting=$null;$lastWait=$null
    foreach($r in @($Side.Rows|Where-Object {$_.Index -ge $p.basic_complete.Index})){
        $f=$r.F
        if($r.Kind -eq 'STATE' -and $f.phase -in @('streaming_wait','streaming_resume')){
            $stage=if($r.Index -gt $p.basic_complete.Index -and $r.Index -lt $p.run.Index){'baseline'}elseif($r.Index -gt $p.unload_run.Index -and $r.Index -lt $p.reload_required.Index){'away'}elseif($r.Index -gt $p.reload_run.Index -and $r.Index -lt $p.reconnect_required.Index){'reload'}else{throw 'scalar streaming wait outside controlled relocation'}
            if($f.ok -cne '1' -or $f.live -cne '1' -or $f.session -cne '1' -or $f.world -cne $world -or $f.load -cne $load -or $f.boundLoad -cne $load -or $f.reason -cne "controlled_native_streaming_$stage" -or $f.disconnected -cne '0' -or $f.reconnected -cne '0'){throw 'scalar streaming wait lost actual current admitted session/world/load'}
            if($stage -eq 'baseline' -and ($f.away -cne '0' -or $f.returned -cne '0' -or $f.unloaded -cne '0' -or $f.reloaded -cne '0')){throw 'baseline streaming wait substituted later native lifecycle proof'}
            if($stage -eq 'reload' -and $f.unloaded -cne '1'){throw 'return streaming wait lacks original native unload proof'}
            if($f.phase -eq 'streaming_wait'){
                if($f.ready -cne '0'){throw 'streaming wait did not observe actual reconciliation loss'}
                if($null -eq $waiting){$waiting=[pscustomobject]@{Start=$r;End=$null;Stage=$stage}}
                elseif($waiting.Stage -cne $stage -or $r.Ms-$lastWait.Ms -gt 3000){throw 'unbounded or cross-phase scalar streaming wait'}
                $lastWait=$r
            }else{
                if($null -eq $waiting -or $waiting.Stage -cne $stage -or $f.ready -cne '1' -or $r.Ms-$lastWait.Ms -gt 3000){throw 'streaming resume lacks current safe scope or bounded wait'}
                $waiting.End=$r;$waits+=,$waiting;$waiting=$null
            }
            continue
        }
        if($null -ne $waiting){
            # A peer can reconnect immediately after both real reload proofs.
            # This boundary cancels a reload wait without pretending native
            # reconciliation resumed. All actual disconnect/new-load gates stay.
            if($r.Kind -eq 'STATE' -and $f.phase -eq 'reconnect_required' -and $waiting.Stage -eq 'reload' -and $f.reloaded -ceq '1' -and $r.Ms-$lastWait.Ms -le 3000){
                $waiting.End=$r;$waits+=,$waiting;$waiting=$null
            }elseif($r.Kind -ne 'BARRIER' -or $f.phase -cne '2' -or $f.peer -cne '1'){
                throw 'native access or unrelated phase during scalar-only streaming wait'
            }
        }
    }
    if($null -ne $waiting){throw 'streaming wait never resumed or reached controlled reconnect'}
    foreach($wait in @($waits|Where-Object {$_.Stage -eq 'baseline'})){
        $resume=$wait.End
        $hold=@($reads|Where-Object {$_.F.phase -eq 'baseline_hold' -and $_.Index -gt $resume.Index -and $_.Index -lt $p.run.Index -and $_.T -eq $resume.T -and $_.Ms-$resume.Ms -le 1500})
        if(-not $hold.Count){throw 'baseline streaming resume lacks fresh current native unlocked root readback'}
    }
    foreach($r in @($Side.Rows|Where-Object {$_.Kind -eq 'STATE' -and $_.Index -ge $p.basic_complete.Index})){
        $f=$r.F
        if($f.basic -cne '1' -or $f.roster -cne [string]$roster -or $f.region -cne $region -or $f.boundWorld -cne $world -or ($f.world -ne '0' -and $f.world -cne $world)){throw 'lifecycle state lost pinned world/roster/region'}
        $transition=$f.phase -in @('reconnect_required','reconnect_run')
        $stream=$f.phase -in @('streaming_wait','streaming_resume')
        $unsafe=$f.live -cne '1' -or $f.ready -cne '1' -or $f.session -cne '1' -or $f.world -cne $world -or $f.load -eq '0'
        if($f.phase -eq 'disconnected'){
            if(-not $unsafe){throw 'callback without actual current-scope loss'}
        }elseif($transition -and $unsafe){
            if($Side.Role -ne 'HOST' -or $f.reloaded -cne '1' -or $f.returned -cne '1' -or $f.disconnected -cne '0' -or $f.boundLoad -cne $load -or $p.disconnected.T -ne $r.T -or $p.disconnected.Ms-$r.Ms -gt 1500){throw 'unsafe scalar transition not the controlled peer reconnect boundary'}
            $ack=@($Side.Rows|Where-Object {$_.Kind -eq 'BARRIER' -and $_.F.phase -ceq '2' -and $_.F.peer -ceq '1'})
            if($ack.Count -ne 1 -or $ack[0].T -ne $r.T -or $ack[0].Index -ge $p.reconnect_required.Index -or $r.Ms-$ack[0].Ms -gt 1500){throw 'unsafe scalar transition lacks contemporaneous paired native reload barrier'}
            foreach($field in 'world','load','live','ready','session'){
                if($p.reconnect_required.F[$field] -cne $p.reconnect_run.F[$field]){throw 'controlled scalar transition changed current scope within its boundary'}
            }
            $native=@($Side.Rows|Where-Object {$_.Index -gt $ack[0].Index -and $_.Index -lt $p.disconnected.Index -and $_.Kind -in @('READ','REGION','MOVE','POSE','ROSTER')})
            if($native.Count){throw 'native access after unsafe scalar reconnect boundary'}
        }elseif(-not $stream -and $unsafe){throw 'unsafe lifecycle phase outside controlled disconnect'}
        if($r.Index -lt $p.disconnected.Index -and ($f.boundLoad -cne $load -or ($f.load -cne $load -and -not($transition -and $unsafe -and $f.load -ceq '0')))){throw 'early/unrelated current load change'}
        if($r.Index -ge $p.reconnected.Index -and ($f.load -cne $newLoad -or $f.boundLoad -cne $newLoad -or $f.oldLoad -cne $load -or $f.disconnected -cne '1' -or $f.reconnected -cne '1')){throw 'new-load native rebind not current'}
        if($r.Index -ge $p.unloaded.Index -and ($f.away -cne '1' -or $f.unloaded -cne '1')){throw 'native unload proof regressed'}
        if($r.Index -ge $p.reloaded.Index -and ($f.returned -cne '1' -or $f.reloaded -cne '1')){throw 'native reload proof regressed'}
        if($Side.Role -eq 'HOST' -and $f.requested -cne '0'){throw 'HOST substituted reconnect callback'}
        if($Side.Role -eq 'JOIN' -and $r.Index -ge $p.reconnect_requested.Index -and $f.requested -cne '1'){throw 'missing actual JOIN reconnect request'}
    }
    $saved=@{};$members=@($Side.Rows|Where-Object {$_.Kind -eq 'ROSTER'})
    if($members.Count -ne $roster){throw 'missing/duplicate baseline native roster membership'}
    $memberIndices=@{}
    foreach($r in $members){
        if($r.Index -ge $base.Index -or $r.Index -le $p.required.Index -or $r.F.world -cne $world -or $r.F.load -cne $load -or $r.F.complete -cne '1' -or $r.F.source -cne 'native_player_registry' -or $r.F.count -cne [string]$roster -or [long]$r.F.index -ge $roster -or $saved.ContainsKey($r.F.hand) -or $memberIndices.ContainsKey($r.F.index)){throw 'invalid complete saved native roster'}
        $saved[$r.F.hand]=Get-ChestLockLifeVector $r.F.pos;$memberIndices[$r.F.index]=$true
    }
    if(-not $saved.ContainsKey($base.F.actor)){throw 'original native lock actor absent from complete saved roster'}
    $moves=Get-ChestLockLifeBatches $Side.Rows MOVE;$poses=Get-ChestLockLifeBatches $Side.Rows POSE;$goodMoves=@(@(),@());$goodPoses=@(@(),@())
    foreach($kind in 'MOVE','POSE'){
        $batches=@(if($kind -eq 'MOVE'){$moves}else{$poses})
        foreach($batch in $batches){
            if($batch.Count -ne $roster){throw 'incomplete whole-roster native movement/readback batch'}
            $unique=@{};$good=$true;$away=$batch[0].F.away -eq '1';$direction=if($away){1}else{0}
            foreach($r in $batch){
                $f=$r.F
                if(-not $saved.ContainsKey($f.hand) -or $unique.ContainsKey($f.hand)){throw 'duplicate/substituted saved native roster member'};$unique[$f.hand]=$true
                $target=Get-ChestLockLifeVector $f.target;$want=@($saved[$f.hand]);if($away){$want[0]+=60000}
                if([Math]::Abs($target[0]-$want[0]) -gt 0.01 -or [Math]::Abs($target[2]-$want[2]) -gt 0.01 -or (-not $away -and [Math]::Abs($target[1]-$want[1]) -gt 0.01)){throw 'movement target differs from original saved whole roster'}
                if($away -and ($r.Index -le $p.unload_run.Index -or $r.Index -ge $p.reload_run.Index)){throw 'away movement/readback outside unload phase'}
                $returnEnd=if($kind -eq 'MOVE'){$p.reloaded.Index}else{$p.reconnect_required.Index}
                if(-not $away -and ($r.Index -le $p.reload_run.Index -or $r.Index -ge $returnEnd)){throw 'return movement/readback outside reload phase'}
                if($kind -eq 'MOVE'){if($f.applied -cne '1' -or $f.terrain -cne '1'){$good=$false}}
                else{
                    $observed=Get-ChestLockLifeVector $f.observed;$d2=0.0;for($i=0;$i -lt 3;$i++){$d2+=[Math]::Pow($observed[$i]-$target[$i],2)}
                    if($f.read -cne '1' -or $f.terrain -cne '1' -or $f.matches -cne '1' -or $f.ok -cne '1' -or $d2 -gt 25 -or ($away -and $f.region -ceq $region)){$good=$false}
                }
            }
            if($good){if($kind -eq 'MOVE'){$goodMoves[$direction]+=,$batch}else{$goodPoses[$direction]+=,$batch}}
        }
    }
    foreach($direction in 0,1){if(-not $goodMoves[$direction].Count -or -not $goodPoses[$direction].Count){throw 'missing actual complete native relocation and independent roster poses'}}
    foreach($name in 'move_away','move_return'){
        if(-not $Side.Phases.ContainsKey($name) -or -not @($Side.Phases[$name]|Where-Object {$_.F.ok -eq '1' -and $_.F.reason -ceq 'native_relocation_and_camera_applied'}).Count){throw 'missing successful native camera/whole-roster movement'}
    }
    foreach($wait in @($waits|Where-Object {$_.Stage -eq 'reload' -and $_.End.F.phase -eq 'streaming_resume' -and $_.End.F.returned -ceq '1'})){
        $resume=$wait.End
        $pose=@($goodPoses[0]|Where-Object {$_[0].Index -gt $resume.Index -and $_[0].T -eq $resume.T -and $_[-1].Ms-$resume.Ms -le 1500})
        if(-not $pose.Count){throw 'streaming return resume lacks fresh complete native roster'}
    }
    $regions=@($Side.Rows|Where-Object {$_.Kind -eq 'REGION'});$absent=@();$lastRegion=$null
    foreach($r in $regions){
        $f=$r.F;$wantLoad=if($r.Index -ge $rebind[1].Index -or ($r.Index -gt $p.disconnected.Index)){$newLoad}else{$load}
        if($f.world -cne $world -or $f.load -cne $wantLoad -or $f.region -cne $region -or $f.source -cne 'native_active_zone_registry' -or [long]$f.count -gt 4096 -or [long]$f.matches -gt 1 -or $f.present -cne $f.matches){throw 'stale/malformed native active-region observation'}
        if($null -ne $lastRegion -and $r.Index -eq $lastRegion.Index+1 -and $r.Line -ceq $lastRegion.Line){throw 'duplicated native region snapshot'};$lastRegion=$r
        if($r.Index -gt $p.unload_run.Index -and $r.Index -lt $p.unloaded.Index){
            $pose=@($goodPoses[1]|Where-Object {$_[0].T -eq $r.T -and $_[0].Index -gt $r.Index -and $_[-1].Ms-$r.Ms -le 1500}|Select-Object -First 1)
            if($f.complete -eq '1' -and [long]$f.count -gt 0 -and $f.present -eq '0' -and $pose.Count){
                $interrupted=if($absent.Count){@($waits|Where-Object {$_.Start.Index -gt $absent[-1].Index -and $_.Start.Index -lt $r.Index}).Count}else{0}
                if($absent.Count -and ($interrupted -or $r.Ms -le $absent[-1].Ms -or $r.Ms-$absent[-1].Ms -gt 3000)){$absent=@()};$absent+=,$r
            }else{$absent=@()}
        }
        if($r.Index -gt $p.unloaded.Index -and $r.Index -lt $p.reload_run.Index){
            $pose=@($goodPoses[1]|Where-Object {$_[0].T -eq $r.T -and $_[0].Index -gt $r.Index -and $_[-1].Ms-$r.Ms -le 1500}|Select-Object -First 1)
            if($f.complete -ne '1' -or [long]$f.count -eq 0 -or $f.present -ne '0' -or -not $pose.Count){throw 'native absence/whole-roster-away proof regressed before both peers unloaded'}
        }
    }
    if($absent.Count -lt 6 -or $absent[-1].Ms-$absent[0].Ms -lt 5000 -or $absent[-1].T -ne $p.unloaded.T){throw 'missing sustained six-sample native absence and complete roster-away proof'}
    # A gap explicitly observed as scalar-only unready time cannot extend old
    # absence proof. Re-establish six complete native registry/whole-roster
    # samples over five seconds before the peer barrier permits return.
    foreach($wait in @($waits|Where-Object {$_.Stage -eq 'away' -and $_.Start.Index -gt $p.unloaded.Index})){
        $next=@($waits|Where-Object {$_.Stage -eq 'away' -and $_.Start.Index -gt $wait.End.Index}|Select-Object -First 1)
        $end=if($next.Count){$next[0].Start.Index}else{$p.reload_run.Index}
        $fresh=@()
        foreach($r in @($regions|Where-Object {$_.Index -gt $wait.End.Index -and $_.Index -lt $end})){
            $pose=@($goodPoses[1]|Where-Object {$_[0].T -eq $r.T -and $_[0].Index -gt $r.Index -and $_[-1].Ms-$r.Ms -le 1500}|Select-Object -First 1)
            if($r.F.complete -cne '1' -or [long]$r.F.count -eq 0 -or $r.F.present -cne '0' -or -not $pose.Count){throw 'resumed native absence/whole-roster proof failed'}
            if($fresh.Count -and $r.Ms-$fresh[-1].Ms -gt 3000){$fresh=@()};$fresh+=,$r
        }
        if($end -eq $p.reload_run.Index -and ($fresh.Count -lt 6 -or $fresh[-1].Ms-$fresh[0].Ms -lt 5000)){throw 'old unload marker substituted for fresh post-wait native absence'}
    }
    $awayHold=@($absent[-1])+@($regions|Where-Object {$_.Index -gt $p.unloaded.Index -and $_.Index -lt $p.reload_run.Index})
    for($i=1;$i -lt $awayHold.Count;$i++){
        $bridged=@($waits|Where-Object {$_.Stage -eq 'away' -and $_.Start.Index -gt $awayHold[$i-1].Index -and $_.End.Index -lt $awayHold[$i].Index})
        if($awayHold[$i].Ms-$awayHold[$i-1].Ms -gt 3000 -and -not $bridged.Count){throw 'missing sustained away proof while awaiting peer unload'}
    }
    if($p.reload_run.Ms-$awayHold[-1].Ms -gt 3000 -or $goodMoves[1][0][-1].Index -ge $absent[0].Index -or $goodMoves[0][0][-1].Index -ge $goodPoses[0][0][0].Index){throw 'native motion/away continuity not ordered before actual observations'}
    foreach($read in @($base)+@($rebind)+@($final)){
        $r=@($regions|Where-Object {$_.Index -lt $read.Index -and $_.T -eq $read.T}|Select-Object -Last 1)
        if($r.Count -ne 1 -or $r[0].F.complete -cne '1' -or [long]$r[0].F.count -eq 0 -or $r[0].F.present -cne '1' -or $r[0].F.load -cne $read.F.load -or $read.Ms-$r[0].Ms -gt 1500){throw 'native chest read lacks contemporaneous complete loaded-region proof'}
    }
    if($final.Count -lt 31 -or $final[-1].Ms-$final[0].Ms -lt 30000){throw 'missing sustained thirty-second 31-readback final native hold'}
    for($i=1;$i -lt $final.Count;$i++){if($final[$i].Ms -le $final[$i-1].Ms -or $final[$i].T -le $final[$i-1].T -or $final[$i].Ms-$final[$i-1].Ms -gt 3000){throw 'duplicated/stale/gapped final native readbacks'}}
    foreach($name in 'final_complete','complete'){if([long]$p[$name].F.samples -ne $final.Count -or $p[$name].Ms -lt $final[-1].Ms){throw 'final counter/terminal marker lacks actual native hold'}}
    if(@($Side.Rows|Where-Object {$_.Index -gt $p.complete.Index}).Count){throw 'native lifecycle evidence continued after terminal completion'}
    $barriers=@{};$nonce=$null
    for($phase=0;$phase -lt 5;$phase++){
        $b=@($Side.Rows|Where-Object {$_.Kind -eq 'BARRIER' -and $_.F.phase -ceq [string]$phase})
        if($b.Count -ne 2 -or $b[0].F.own -cne '1' -or $b[0].F.peer -cne '0' -or $b[1].F.own -cne '1' -or $b[1].F.peer -cne '1'){throw 'missing/duplicate/reordered private timing barrier'}
        foreach($r in $b){
            if($r.F.nonce -cnotmatch '^[0-9a-fA-F]{32}$' -or $r.F.nonce -match '^0{32}$' -or $r.F.world -cne $world -or $r.F.load -cne $load -or $r.F.canonical -cne $root -or $r.F.source -cne 'private_pair_timing_only'){throw 'stale/wrong-key timing barrier'}
            if($null -eq $nonce){$nonce=$r.F.nonce}elseif($nonce -cne $r.F.nonce){throw 'timing nonce changed within run'}
        }
        $proof=if($phase -eq 0){$p.basic_complete}elseif($phase -eq 1){$p.unload_complete}elseif($phase -eq 2){$p.reload_complete}elseif($phase -eq 3){$p.reconnect_complete}else{
            $prior=@($final|Where-Object {$_.Index -lt $b[0].Index})
            if($prior.Count -lt 31 -or $prior[-1].Ms-$prior[0].Ms -lt 30000){throw 'final own signal preceded actual thirty-second native hold'}
            $prior[-1]
        }
        if($b[0].Index -le $proof.Index -or $b[0].Ms -lt $proof.Ms -or $b[1].Index -le $b[0].Index){throw 'barrier preceded genuine local native proof'}
        $barriers[$phase]=$b
    }
    if(@($Side.Rows|Where-Object {$_.Kind -eq 'BARRIER'}).Count -ne 10){throw 'unknown timing barrier phase'}
    return @{Side=$Side;P=$p;Base=$base;Root=$root;World=$world;Load=$load;NewLoad=$newLoad;Roster=$roster;Nonce=$nonce;Barriers=$barriers;Final=$final}
}
function Assert-ChestLockLifeTransport($HostProof,$JoinProof) {
    $h=$HostProof.Side;$j=$JoinProof.Side;$hp=$HostProof.P;$jp=$JoinProof.P
    $joinWindow=@($j.Lines[($jp.reconnect_run.Index+1)..($jp.reconnected.Index-1)])
    $hostWindow=@($h.Lines[($hp.reconnect_run.Index+1)..($hp.reconnected.Index-1)])
    $disconnect=@(for($i=0;$i -lt $joinWindow.Count;$i++){if($joinWindow[$i] -match '\[coop-ui\] disconnect\s*$'){$i}})
    $connect=@(for($i=0;$i -lt $joinWindow.Count;$i++){if($joinWindow[$i] -match '\[coop-ui\] connect: role=JOIN transport=(?:steam|udp) '){$i}})
    $stop=@(for($i=0;$i -lt $joinWindow.Count;$i++){if($joinWindow[$i] -match 'NATIVE_DROP .*\bpath=stop-request\b'){$i}})
    if($disconnect.Count -ne 1 -or $connect.Count -ne 1 -or $stop.Count -ne 1 -or $disconnect[0] -ge $stop[0] -or $stop[0] -ge $connect[0]){throw 'missing actual ordered UI disconnect/native stop/UI reconnect'}
    $drop=ConvertFrom-EnvironmentFields (($joinWindow[$stop[0]] -split ' detail=')[0])
    if($drop.role -cne 'join' -or $drop.player -cne '0' -or $drop.admitted -cne '1' -or $drop.world -cne $JoinProof.World -or $drop.load -cne $JoinProof.Load -or $drop.reason -cne '1000' -or (Get-ChestLockLifeNumber $drop.conn 4294967295) -eq 0){throw 'native stop belongs to another live transport scope'}
    if($jp.reconnect_requested.Index -le $jp.reconnect_run.Index+1+$connect[0]){throw 'callback acceptance echo preceded actual UI reconnect'}
    $welcome=@(for($i=$connect[0]+1;$i -lt $joinWindow.Count;$i++){if($joinWindow[$i] -match 'peer connected id=([1-3]) \(proto v\d+\) - received WELCOME'){$i}})
    if($welcome.Count -ne 1){throw 'missing unique actual new WELCOME'}
    [void]($joinWindow[$welcome[0]] -match 'peer connected id=([1-3]) ');$newPeer=$Matches[1]
    $depart=@($hostWindow|Where-Object {$_ -match 'NATIVE_DROP .*\bpath=provider-disconnected\b'}|ForEach-Object {ConvertFrom-EnvironmentFields (($_ -split ' detail=')[0])})
    if($depart.Count -ne 1 -or $depart[0].role -cne 'host' -or $depart[0].admitted -cne '1' -or $depart[0].world -cne $HostProof.World -or $depart[0].expectedWorld -cne $HostProof.World -or $depart[0].expectedLoad -cne $HostProof.Load -or $depart[0].reason -cne '1000' -or (Get-ChestLockLifeNumber $depart[0].conn 4294967295) -eq 0 -or $depart[0].player -notmatch '^[1-3]$'){throw 'missing actual original-scope HOST provider departure'}
    $left=@($hostWindow|Where-Object {$_ -match 'handshake: peer left id=([1-3])\s*$'})
    if($left.Count -ne 1 -or $left[0] -notmatch ("peer left id="+[regex]::Escape($depart[0].player)+'\s*$')){throw 'missing actual departed membership'}
    $new=[regex]::Escape($JoinProof.NewLoad)
    $go=@($joinWindow|Where-Object {$_ -match "\[load\] GO id=$new "})
    $worldLive=@($joinWindow|Where-Object {$_ -match '\[boot\] WORLD-LIVE: waiting for complete procedural region reconciliation'})
    $ready=@($joinWindow|Where-Object {$_ -match "\[boot\] READY->host loadId=$new completed-world-live procedural-regions-reconciled"})
    if($go.Count -ne 1 -or $worldLive.Count -ne 1 -or $ready.Count -ne 1){throw 'new callback lacked actual JOIN load/world-live/READY'}
    $goIndex=[Array]::IndexOf($joinWindow,$go[0]);$worldIndex=[Array]::IndexOf($joinWindow,$worldLive[0]);$readyIndex=[Array]::IndexOf($joinWindow,$ready[0])
    if($goIndex -le $welcome[0] -or $worldIndex -le $goIndex -or $readyIndex -le $worldIndex){throw 'actual new WELCOME/load/world-live/READY reordered'}
    if($go[0] -notmatch 'MATCH -> loading'){
        $transfer=@($joinWindow|Where-Object {$_ -match '\[load\] transfer committed -> loading '})
        if($go[0] -notmatch '-> NACK \(transfer\)' -or $transfer.Count -ne 1 -or [Array]::IndexOf($joinWindow,$transfer[0]) -le $goIndex -or [Array]::IndexOf($joinWindow,$transfer[0]) -ge $worldIndex){throw 'new GO was not actually loaded'}
    }
    $hostGo=@($hostWindow|Where-Object {$_ -match "\[(?:boot|load)\] GO->join id=$new "})
    $hostReady=@($hostWindow|Where-Object {$_ -match "\[boot\] READY<-join id=$newPeer loadId=$new(?:\s|$)"})
    if($hostGo.Count -ne 1 -or $hostReady.Count -ne 1 -or [Array]::IndexOf($hostWindow,$hostGo[0]) -le [Array]::IndexOf($hostWindow,$left[0]) -or [Array]::IndexOf($hostWindow,$hostReady[0]) -le [Array]::IndexOf($hostWindow,$hostGo[0])){throw 'new current load lacks ordered HOST membership departure/GO/actual new peer READY'}
    foreach($side in @($HostProof,$JoinProof)){
        $tail=@($side.Side.Lines[($side.P.reconnect_run.Index+1)..($side.P.complete.Index-1)])
        if($side.Side.Role -eq 'JOIN' -and (@($tail|Where-Object {$_ -match '\[coop-ui\] disconnect\s*$'}).Count -ne 1 -or @($tail|Where-Object {$_ -match '\[coop-ui\] connect: role=JOIN '}).Count -ne 1)){throw 'JOIN callback repeated during native lifecycle'}
        if($side.Side.Role -eq 'HOST' -and @($tail|Where-Object {$_ -match '\[coop-ui\] (?:disconnect|connect:)'}).Count){throw 'HOST must remain the original live session'}
    }
}
function Test-ChestLockNativeLifecycle {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@();$proofs=@();$temp=$null
    try {
        if(-not(Test-Path -LiteralPath $HostFile) -or -not(Test-Path -LiteralPath $JoinFile)){throw 'both real native lifecycle logs are required'}
        $h=Get-ChestLockLifeEvidence @(Get-Content -LiteralPath $HostFile) HOST
        $j=Get-ChestLockLifeEvidence @(Get-Content -LiteralPath $JoinFile) JOIN
        # Freeze only the retained original basic prefix for the UNCHANGED oracle.
        # Current-scope lifecycle observations must not be mistaken for basic rows.
        $temp=Join-Path ([IO.Path]::GetTempPath()) ('KenshiCoop-LockLife-'+[guid]::NewGuid().ToString('N'))
        [void](New-Item -ItemType Directory -Path $temp)
        $paths=@();foreach($side in @($h,$j)){
            $end=Get-ChestLockLifePhase $side basic_complete;$path=Join-Path $temp ($side.Role+'.log')
            [IO.File]::WriteAllLines($path,[string[]]@($side.Lines[0..$end.Index]));$paths+=,$path
        }
        if((Test-ChestLockNative -HostFile $paths[0] -JoinFile $paths[1]) -cne 'PASS'){throw 'original unchanged two-pick/relock/native-hold gate failed'}
        $proofs=@((Assert-ChestLockLifeSide $h),(Assert-ChestLockLifeSide $j));$a=$proofs[0];$b=$proofs[1]
        foreach($key in 'Root','World','Load','NewLoad','Nonce','Roster'){if($a[$key] -cne $b[$key]){throw "paired native identity/scope differs: $key"}}
        foreach($field in 'actorCanonical','sid','floor','class','outside','ownerPresent','chestOwner','parentOwner','parentSid'){
            if($a.Base.F[$field] -cne $b.Base.F[$field]){throw "paired original protected descriptor differs: $field"}
        }
        Assert-ChestLockLifePosition (Get-ChestLockLifeVector $a.Base.F.pos) (Get-ChestLockLifeVector $b.Base.F.pos)
        Assert-ChestLockLifePosition (Get-ChestLockLifeVector $a.Base.F.parentPos) (Get-ChestLockLifeVector $b.Base.F.parentPos)
        if([Math]::Abs([Math]::IEEERemainder((Get-ChestLockLifeFloat $a.Base.F.heading)-(Get-ChestLockLifeFloat $b.Base.F.heading),2*[Math]::PI)) -gt 0.05){throw 'paired original native headings differ'}
        foreach($side in $proofs){
            $peer=if($side.Side.Role -eq 'HOST'){$b}else{$a}
            for($phase=0;$phase -lt 5;$phase++){if($side.Barriers[$phase][1].Ms -lt $peer.Barriers[$phase][0].Ms){throw 'peer timing ACK predates peer actual proof'}}
            foreach($edge in @(@('unload_run','basic_complete',0),@('reload_run','unload_complete',1),@('reconnect_run','reload_complete',2),@('final_run','reconnect_complete',3),@('complete','final_complete',4))){
                $entry=$side.P[$edge[0]]
                if($entry.Ms -lt $peer.Barriers[$edge[2]][0].Ms -or $entry.Index -lt $side.Barriers[$edge[2]][1].Index){throw 'phase advanced before both independent native proofs and timing ACKs'}
            }
        }
        if($b.P.reconnect_requested.Ms -lt $a.P.reload_complete.Ms -or $b.P.reconnect_requested.Ms -lt $b.P.reload_complete.Ms -or
            $a.P.disconnected.Ms -lt $b.P.reconnect_run.Ms -or $b.P.disconnected.Index -le $b.P.reconnect_requested.Index){throw 'actual scope loss not ordered after deliberate real reconnect'}
        $start=[Math]::Max($a.Final[0].Ms,$b.Final[0].Ms);$end=[Math]::Min($a.Final[-1].Ms,$b.Final[-1].Ms)
        if($end-$start -lt 30000){throw 'both native final holds lack thirty seconds of common observation'}
        foreach($side in $proofs){
            $peer=if($side.Side.Role -eq 'HOST'){$b}else{$a};$paired=@()
            foreach($row in $side.Final){if(@($peer.Final|Where-Object {[Math]::Abs($_.Ms-$row.Ms) -le 1500}).Count){$paired+=,$row}}
            if($paired.Count -lt 31 -or $paired[-1].Ms-$paired[0].Ms -lt 30000){throw 'missing sustained paired current-native final readbacks'}
        }
        Assert-ChestLockLifeTransport $a $b
    }catch{$errors+=,$_.Exception.Message}
    finally{if($temp -and (Test-Path -LiteralPath $temp)){Remove-Item -LiteralPath $temp -Recurse -Force}}
    return (Add-GateResult -Name chest_lock_native_lifecycle -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics @{nativeBasicRequired=$true;nativeUnloadRequired=$true;actualReconnectRequired=$true;finalHoldMs=30000;minimumFinalReadbacks=31;maximumGapMs=3000;lifecycleDeadlineMs=255000;evidenceSchema='LOCKLIFE-native-lifecycle-2'} -Detail ($errors -join '; '))
}
