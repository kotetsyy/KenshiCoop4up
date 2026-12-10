# Coverage only. These witnesses do not certify native graph repair or bed parity.
function Get-NativeNestRegionsCoverage([string]$Path,[string]$Role) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) { throw "$Role missing native route log" }
    $names=@('first_22_32','first_34_33','second_22_32','original','reconnect_22_32','reconnect_34_33','final_original')
    $starts=@(0,50000,100000,145000,240000,280000,320000)
    $ends=@(50000,100000,145000,240000,280000,320000,360000)
    $events=@(); $actors=@(); $begin=0; $lastT=-1L; $lastPhase=0
    $world=''; $initial=''; $newLoad=''; $terminal=$false
    foreach ($line in Get-Content -LiteralPath $Path -ErrorAction Stop) {
        if ($line -notmatch '\bSCENARIO NESTREGIONS(?:_ACTOR|_BEGIN)?\b') { continue }
        if ($terminal) { throw "$Role route records after terminal" }
        $kind=if($line -match '\bSCENARIO NESTREGIONS_ACTOR\b'){'actor'}elseif($line -match '\bSCENARIO NESTREGIONS_BEGIN\b'){'begin'}else{'event'}
        $f=ConvertFrom-ProceduralEvidenceFields $line
        foreach($key in @('diagnosticOnly','graphRepair','graphPass')) {
            $expected=if($key -ceq 'diagnosticOnly'){'1'}else{'0'}
            if($f[$key] -cne $expected){throw "$Role non-coverage diagnostic flags"}
        }
        if($kind -ceq 'begin') {
            if(++$begin -ne 1 -or $f.durationMs -cne '355000' -or $f.dwellMs -cne '12000'){throw "$Role malformed/duplicate route begin"}
            continue
        }
        foreach($key in @('role','phase','world','load','t','gameplayLive','nativeLoadLive','peerReady','sessionReady','regionsReady')) {
            if(-not $f.ContainsKey($key)){throw "$Role missing $kind $key"}
        }
        if($f.role -cne $Role){throw "$Role wrong-role route record"}
        foreach($key in @('world','load','t')) {
            $number=[UInt64]0
            if($f[$key] -cnotmatch '^(0|[1-9]\d*)$' -or -not [UInt64]::TryParse($f[$key],[ref]$number) -or ($key -cne 't' -and $number -eq 0)){throw "$Role invalid $key"}
        }
        $p=[array]::IndexOf($names,[string]$f.phase); $t=[UInt64]$f.t
        if($p -lt 0 -or $p -lt $lastPhase -or $t -lt $lastT -or $t -lt $starts[$p] -or $t -ge $ends[$p]){throw "$Role route phase/time order or bounds"}
        $lastT=$t; $lastPhase=$p
        if(-not $world){$world=$f.world}
        if($f.world -cne $world){throw "$Role route world changed"}
        foreach($key in @('gameplayLive','nativeLoadLive','peerReady','sessionReady','regionsReady')) {
            if($f[$key] -cnotmatch '^[01]$'){throw "$Role invalid safety flag $key"}
        }
        $rowSafe=$f.gameplayLive -ceq '1' -and $f.nativeLoadLive -ceq '1' -and $f.peerReady -ceq '1' -and $f.sessionReady -ceq '1'
        if($kind -ceq 'event') {
            foreach($key in @('event','initialLoad','currentWorld','currentLoad','reason')) {if(-not $f.ContainsKey($key) -or -not $f[$key]){throw "$Role missing event $key"}}
            foreach($key in @('initialLoad','currentWorld','currentLoad')) {
                $number=[UInt64]0
                if($f[$key] -cnotmatch '^(0|[1-9]\d*)$' -or -not [UInt64]::TryParse($f[$key],[ref]$number)){throw "$Role invalid event $key"}
            }
            if(-not $initial){$initial=$f.initialLoad}
            if($initial -ceq '0' -or $f.initialLoad -cne $initial){throw "$Role initial load changed"}
            if($f.event -cnotin @('clock','terrain_wait','relocated','dwell_complete','unavailable','reconnect_requested','reconnected','terminal')){throw "$Role unexpected/error route event $($f.event)"}
            if($f.event -cne 'unavailable' -and
                (-not $rowSafe -or $f.currentWorld -cne $world -or $f.currentLoad -cne $f.load)){throw "$Role unsafe event scope"}
            if($f.event -ceq 'reconnected') {
                $reconnectFloor=if($Role -ceq 'HOST'){175000}else{180000}
                if($newLoad -or $p -ne 3 -or $t -lt $reconnectFloor -or $t -ge 240000 -or $f.load -ceq $initial -or $f.reason -cne 'new_completed_load_same_host_world_exact_roster_regions_unproven'){throw "$Role invalid new completed reconnect scope"}
                $newLoad=$f.load
            }
            if($f.event -ceq 'reconnect_requested' -and ($Role -cne 'JOIN' -or $p -ne 3 -or $t -lt 180000 -or $newLoad -or $f.reason -cne 'real_join_disconnect_connect_once')){throw "$Role invalid real JOIN reconnect request"}
            if($f.event -ceq 'terminal') {
                if($p -ne 6 -or $t -lt 355000 -or $f.reason -cne 'route_coverage_only_not_graph_repair'){throw "$Role invalid route terminal"}
                $terminal=$true
            }
            $events+=,$f
        } else {
            if(-not $rowSafe -or -not $initial){throw "$Role unsafe actor scope"}
            foreach($key in @('hand','rosterCount','targetCell','actualCell','actualXYZ','fixtureXYZ','read','inTarget','allRosterComplete','allActorsInTarget','loadedRegistryComplete','nativeMember','dwellMs','observations')) {
                if(-not $f.ContainsKey($key)){throw "$Role missing actor $key"}
            }
            if(-not (Test-ParentLifecycleHand $f.hand)){throw "$Role invalid full actor hand"}
            foreach($key in @('rosterCount','dwellMs','observations')) {
                $number=[UInt32]0
                if($f[$key] -cnotmatch '^(0|[1-9]\d*)$' -or -not [UInt32]::TryParse($f[$key],[ref]$number)){throw "$Role invalid actor $key"}
            }
            if([UInt32]$f.rosterCount -eq 0){throw "$Role empty roster"}
            foreach($key in @('read','inTarget','allRosterComplete','allActorsInTarget','loadedRegistryComplete')) {
                if($f[$key] -cnotmatch '^[01]$'){throw "$Role malformed actor flag $key"}
            }
            if([UInt32]$f.dwellMs -gt $t-$starts[$p] -or
                ($f.allActorsInTarget -ceq '0' -and ($f.dwellMs -cne '0' -or $f.observations -cne '0')) -or
                ($f.allActorsInTarget -ceq '1' -and $f.observations -ceq '0')){throw "$Role conflicting dwell counters"}
            if($f.nativeMember -cnotmatch '^(-1|0|1)$'){throw "$Role malformed native membership"}
            foreach($key in @('targetCell','actualCell')) {
                if($f[$key] -cnotmatch '^(-1|[0-9]|[1-5][0-9]|6[0-3]),(-1|[0-9]|[1-5][0-9]|6[0-3])$' -or
                    ($key -ceq 'targetCell' -and $f[$key].Contains('-1')) -or ($key -ceq 'actualCell' -and $f.read -ceq '1' -and $f[$key].Contains('-1'))){throw "$Role invalid actor $key"}
            }
            $xyz=ConvertTo-ProceduralPosition $f.actualXYZ
            $fixture=ConvertTo-ProceduralPosition $f.fixtureXYZ
            if($p -in @(0,2,4) -and $f.targetCell -cne '22,32'){throw "$Role wrong 22,32 target"}
            if($p -in @(1,5) -and $f.targetCell -cne '34,33'){throw "$Role wrong 34,33 target"}
            $atTarget=$f.read -ceq '1' -and $f.actualCell -ceq $f.targetCell
            if($p -in @(3,6)) {
                $distance=0.0
                for($axis=0;$axis -lt 3;$axis++){ $delta=$xyz[$axis]-$fixture[$axis]; $distance+=$delta*$delta }
                $atTarget=$atTarget -and $distance -le 25.0
            }
            if(($f.inTarget -ceq '1') -ne $atTarget){throw "$Role conflicting actual actor position"}
            $good=$atTarget -and $f.allRosterComplete -ceq '1' -and $f.loadedRegistryComplete -ceq '1' -and $f.nativeMember -ceq '1'
            if($f.allActorsInTarget -ceq '1' -and -not $good){throw "$Role conflicting loaded roster completeness"}
            if($f.loadedRegistryComplete -ceq '0' -and $f.nativeMember -cne '-1'){throw "$Role conflicting incomplete registry membership"}
            $actors+=,$f
        }
        $expectedLoad=if($newLoad){$newLoad}else{$initial}
        if($f.load -cne $expectedLoad){throw "$Role actor/event load not current completed scope"}
    }
    if($begin -ne 1 -or -not $terminal -or -not $newLoad -or -not $actors.Count){throw "$Role incomplete native route records"}
    if(@($events|Where-Object {$_.event -ceq 'clock' -and $_.phase -ceq $names[0] -and $_.load -ceq $initial}).Count -ne 1){throw "$Role missing/duplicate initial clock"}
    $requests=@($events|Where-Object {$_.event -ceq 'reconnect_requested'})
    if($requests.Count -ne $(if($Role -ceq 'JOIN'){1}else{0})){throw "$Role real JOIN reconnect cardinality"}
    $reconnect=@($events|Where-Object {$_.event -ceq 'reconnected'})[0]
    if($Role -ceq 'JOIN' -and [UInt64]$reconnect.t -le [UInt64]$requests[0].t){throw "$Role completed reconnect did not follow request"}
    $originalDwell=@($events|Where-Object {$_.phase -ceq 'original' -and $_.event -ceq 'dwell_complete'})
    if($originalDwell.Count -ne 1 -or [UInt64]$originalDwell[0].t -ge 180000 -or
        [UInt64]$originalDwell[0].t -ge [UInt64]$reconnect.t -or
        ($Role -ceq 'JOIN' -and [UInt64]$originalDwell[0].t -ge [UInt64]$requests[0].t)){throw "$Role reconnect preceded original dwell"}
    $hands=@{}; $originalCells=@{}
    $groups=@($actors|Group-Object {$_.phase},{$_.t},{$_.load}|Sort-Object {[UInt64]$_.Group[0].t})
    $covered=@{}; $qualified=@{}; $streak=@{}; $previous=@{}; $counts=@{}
    foreach($group in $groups) {
        $rows=@($group.Group); $first=$rows[0]; $phase=$first.phase; $t=[UInt64]$first.t
        $relocation=@($events|Where-Object {$_.phase -ceq $phase -and $_.event -ceq 'relocated'})
        if($relocation.Count -ne 1 -or $t -lt [UInt64]$relocation[0].t){throw "$Role actor sample before native relocation"}
        if($rows.Count -ne [UInt32]$first.rosterCount){throw "$Role partial native roster sample"}
        $seen=@{}; $all=$true
        foreach($f in $rows) {
            if($seen.ContainsKey($f.hand)){throw "$Role duplicate hand in native sample"}; $seen[$f.hand]=$true
            foreach($key in @('rosterCount','dwellMs','observations','allRosterComplete','allActorsInTarget','loadedRegistryComplete')) {
                if($f[$key] -cne $first[$key]){throw "$Role conflicting full-roster sample $key"}
            }
            if($hands.ContainsKey($f.hand)) {
                $left=ConvertTo-ProceduralPosition $hands[$f.hand]; $right=ConvertTo-ProceduralPosition $f.fixtureXYZ
                for($axis=0;$axis -lt 3;$axis++){if($left[$axis] -ne $right[$axis]){throw "$Role immutable saved fixture changed"}}
            } elseif($hands.Count -gt 0){throw "$Role native roster hand changed"}
            if($phase -ceq 'original') {
                if($originalCells.ContainsKey($f.hand) -and $originalCells[$f.hand] -cne $f.targetCell){throw "$Role original target changed"}
                $originalCells[$f.hand]=$f.targetCell
            }
            if($phase -ceq 'final_original' -and $originalCells[$f.hand] -cne $f.targetCell){throw "$Role final original cell changed"}
            if($f.inTarget -cne '1' -or $f.allRosterComplete -cne '1' -or $f.loadedRegistryComplete -cne '1' -or $f.nativeMember -cne '1'){$all=$false}
        }
        if(($first.allActorsInTarget -ceq '1') -ne $all){throw "$Role conflicting full-roster target assertion"}
        if($hands.Count -eq 0){foreach($f in $rows){$hands[$f.hand]=$f.fixtureXYZ}}
        if($seen.Count -ne $hands.Count){throw "$Role native roster cardinality changed"}
        $interruption=@($events|Where-Object {$_.phase -ceq $phase -and $_.event -in @('unavailable','reconnected') -and [UInt64]$_.t -gt $previous[$phase] -and [UInt64]$_.t -le $t}).Count -gt 0
        if(-not $all -or -not $previous.ContainsKey($phase) -or $t-$previous[$phase] -gt 2000 -or $interruption -or
            ($first.dwellMs -ceq '0' -and $first.observations -ceq '1')) {
            $streak[$phase]=$t; $counts[$phase]=0
        }
        $previous[$phase]=$t
        if($all){$counts[$phase]++}else{continue}
        if($t-$streak[$phase] -ge 12000 -and $counts[$phase] -ge 13 -and [UInt32]$first.dwellMs -ge 12000 -and [UInt32]$first.observations -ge 13) {
            if($phase -cne 'original' -or $t -lt 180000){$covered[$phase]=$true}
            $qualified[$phase+'/'+$first.t]=$true
        }
    }
    foreach($phase in $names) {
        $relocated=@($events|Where-Object {$_.phase -ceq $phase -and $_.event -ceq 'relocated'})
        $dwells=@($events|Where-Object {$_.phase -ceq $phase -and $_.event -ceq 'dwell_complete'})
        if(-not $covered[$phase] -or $relocated.Count -ne 1 -or $dwells.Count -ne 1 -or [UInt64]$relocated[0].t -ge [UInt64]$dwells[0].t){throw "$Role incomplete $phase route dwell"}
        if(-not $qualified[$phase+'/'+$dwells[0].t]){throw "$Role dwell event lacks independently sustained actor observations"}
        $witness=@($actors|Where-Object {$_.phase -ceq $phase -and $_.t -ceq $dwells[0].t -and $_.allActorsInTarget -ceq '1' -and [UInt32]$_.dwellMs -ge 12000 -and [UInt32]$_.observations -ge 13})
        if($witness.Count -ne $hands.Count){throw "$Role dwell event without full native sample"}
    }
    $final=@($actors|Where-Object {$_.phase -ceq 'final_original' -and $_.t -ceq [string]$lastT -and $_.allActorsInTarget -ceq '1' -and [UInt32]$_.dwellMs -ge 12000 -and [UInt32]$_.observations -ge 13})
    if($final.Count -ne $hands.Count -or $lastT-$streak.final_original -lt 12000 -or $counts.final_original -lt 13){throw "$Role terminal lacks sustained final original return"}
    return @{World=$world; InitialLoad=$initial; NewLoad=$newLoad; Actors=$hands.Count; Phases=$covered.Count}
}

function Test-NativeNestRegions {
    param([string]$HostFile,[string]$JoinFile)
    $errors=@(); $coverage=@{}
    foreach($role in @('HOST','JOIN')) {
        try {$coverage[$role]=Get-NativeNestRegionsCoverage $(if($role -ceq 'HOST'){$HostFile}else{$JoinFile}) $role}
        catch {$errors+="$role $($_.Exception.Message)"}
    }
    if($coverage.Count -eq 2 -and ($coverage.HOST.World -cne $coverage.JOIN.World -or $coverage.HOST.InitialLoad -cne $coverage.JOIN.InitialLoad -or $coverage.HOST.NewLoad -cne $coverage.JOIN.NewLoad)){$errors+='HOST/JOIN completed route scopes disagree'}
    $metrics=@{diagnosticOnly=1;graphRepair=0;graphPass=0;coverageOnly=1;hostActors=0;joinActors=0;phasesPerRole=7;minimumDwellMs=12000;minimumSamples=13;maximumSampleGapMs=2000}
    if($coverage.HOST){$metrics.hostActors=$coverage.HOST.Actors}; if($coverage.JOIN){$metrics.joinActors=$coverage.JOIN.Actors}
    $detail='Native actor route coverage only; no root/full-graph agreement, graph repair, or bed parity certified.'
    if($errors.Count){$detail+=' '+($errors -join '; ')}
    return (Add-GateResult -Name native_nest_regions -Status $(if($errors.Count){'FAIL'}else{'PASS'}) -Metrics $metrics -Detail $detail)
}
