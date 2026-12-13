<#
.SYNOPSIS
Compare paired observe-only native NEST registry streams, without granting graph authority.
.DESCRIPTION
Standalone, independent of the existing oracle gates. Direct invocation returns an object;
-AsJson emits JSON. Dot-source without arguments to load Compare-NativeNestGraph.

Examples:
  & ./scripts/oracles/NativeNestGraph.ps1 -HostLog host.log -JoinLog join.log -AsJson
  . ./scripts/oracles/NativeNestGraph.ps1
  $result = Compare-NativeNestGraph -HostLog host.log -JoinLog join.log

rootAgreement is the CURRENT, newest attempted witness on each peer, never an older
successful fallback. sampledEvidence reports independent nearest complete phase/time
pairs and every unpaired/incomplete observation; it does not union roots over time.
Generation numbers and handles are local provenance, NOT cross-peer identity.
fullGraphAgreement remains INCONCLUSIVE: this row contract does not describe dependent
buildings, zones, inventories, ownership, population, or batcher contents. Counts and
presence flags are root descriptor evidence, not observations of those contents.

Times use the existing oracle convention: minimum-RTT CLOCKSYNC offset, otherwise zero
(shared wall-clock assumption), midnight unwrapping, and nearest-day peer alignment.
MaxTimeDeltaMs bounds BEGIN and END skew; MaxWitnessDurationMs bounds each observation.
Bounds are safety limits, never expected root counts; reaching one invalidates the stream.
Malformed events, missing END, duplicate slots/handles, unresolved/cyclic parent links,
non-finite floats, unsupported rows and incomplete latest events cannot yield root PASS.
Only same-witness root handles may resolve parents; external/unknown types are unsupported.

Integration checks to run with semantic fixtures (not source-text/echo tests): empty
registries; arbitrary counts; duplicate semantic roots and unequal multiplicity; shuffled
slots; different local handles; SID/UID case and punctuation; signed zero; q versus -q;
NaN/infinity/zero quaternion; missing/duplicate BEGIN/ROOT/END; wrong event/generation;
slot gaps/count disagreement; unstable/faulted/truncated rows; unknown/cyclic parents;
parent chains versus changed parent semantics; latest incomplete/new generation after an
older match; phase/time mismatch; midnight/CLOCKSYNC; resource bounds; graphComplete=0
and falsely asserted graphComplete=1; real native HOST/JOIN logs.
#>
[CmdletBinding()]
param(
    [string]$HostLog,
    [string]$JoinLog,
    [switch]$AsJson,
    [ValidateRange(0, 3600000)][long]$MaxTimeDeltaMs = 5000,
    [ValidateRange(1, 3600000)][long]$MaxWitnessDurationMs = 5000,
    [ValidateRange(1, 1000000)][int]$MaxRoots = 65536,
    [ValidateRange(1, 100000)][int]$MaxObservations = 8192,
    [ValidateRange(1, 10000000)][int]$MaxTotalRows = 262144
)

function Get-NativeNestUInt([string]$Text) {
    $value = [UInt64]0
    if ($Text -cnotmatch '^\d+$' -or -not [UInt64]::TryParse($Text, [ref]$value)) {
        throw "invalid unsigned integer '$Text'"
    }
    return $value
}

function Get-NativeNestFields([string]$Text, [string[]]$Names, [string[]]$OptionalNames = @()) {
    $fields = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
    $offset = 0
    while ($offset -lt $Text.Length) {
        $match = [regex]::Match($Text.Substring($offset), "^\s+([A-Za-z][A-Za-z0-9]*)=(?:'([^'\r\n]*)'|([^\s']+))(?=\s|$)")
        if (-not $match.Success) { throw 'malformed fields/quoted string' }
        $name = $match.Groups[1].Value
        if (($name -cnotin $Names -and $name -cnotin $OptionalNames) -or $fields.ContainsKey($name)) { throw "unknown/duplicate field $name" }
        if (($name -cin @('sid', 'uid')) -ne $match.Groups[2].Success) { throw "invalid quoting for $name" }
        $value = if ($match.Groups[2].Success) { $match.Groups[2].Value } else { $match.Groups[3].Value }
        $fields.Add($name, $value)
        $offset += $match.Length
    }
    foreach ($name in $Names) {
        if (-not $fields.ContainsKey($name)) { throw "missing field $name" }
    }
    return ,$fields
}

function Get-NativeNestHand([string]$Text, [switch]$Nonzero) {
    $parts = $Text.Split(',')
    if ($parts.Count -ne 5) { throw 'handle must contain five uint32 values' }
    $canonical = foreach ($part in $parts) {
        $value = Get-NativeNestUInt $part
        if ($value -gt [UInt32]::MaxValue) { throw 'handle uint32 overflow' }
        $value.ToString([Globalization.CultureInfo]::InvariantCulture)
    }
    $hand = $canonical -join ','
    if ($Nonzero -and $hand -ceq '0,0,0,0,0') { throw 'null registered root handle' }
    return $hand
}

function Get-NativeNestFloatBits([string]$Text, [int]$Count) {
    $words = $Text.Split(',')
    if ($words.Count -ne $Count) { throw "expected $Count float words" }
    $bits = [Collections.Generic.List[string]]::new()
    $values = [Collections.Generic.List[double]]::new()
    foreach ($word in $words) {
        if ($word -cnotmatch '^[0-9a-fA-F]{8}$') { throw 'invalid float hex word' }
        $raw = [UInt32]::Parse($word, [Globalization.NumberStyles]::HexNumber, [Globalization.CultureInfo]::InvariantCulture)
        $value = [BitConverter]::ToSingle([BitConverter]::GetBytes($raw), 0)
        if ([Single]::IsNaN($value) -or [Single]::IsInfinity($value)) { throw 'non-finite float descriptor' }
        # Numeric exact equality treats the two IEEE zero representations alike.
        $bits.Add($(if ($value -eq 0) { '00000000' } else { $raw.ToString('x8') }))
        $values.Add([double]$value)
    }
    return [pscustomobject]@{ Bits = $bits.ToArray(); Values = $values.ToArray() }
}

function ConvertTo-NativeNestRoot($Fields) {
    $slot = Get-NativeNestUInt $Fields['slot']
    $hand = Get-NativeNestHand $Fields['hand'] -Nonzero
    $inside = Get-NativeNestHand $Fields['inside']
    foreach ($name in @('sid', 'uid')) {
        $text = $Fields[$name]
        if (($name -ceq 'sid' -and $text.Length -eq 0) -or
            [Text.Encoding]::UTF8.GetByteCount($text) -gt 127 -or $text -cmatch '[\x00-\x1f\x7f]') {
            throw "invalid bounded $name"
        }
    }
    $position = Get-NativeNestFloatBits $Fields['posBits'] 3
    $rotation = Get-NativeNestFloatBits $Fields['rotBits'] 4
    if (@($rotation.Values | Where-Object { $_ -ne 0 }).Count -eq 0) { throw 'zero quaternion' }
    $opposite = foreach ($word in $rotation.Bits) {
        if ($word -ceq '00000000') { '00000000'; continue }
        $raw = [UInt32]::Parse($word, [Globalization.NumberStyles]::HexNumber, [Globalization.CultureInfo]::InvariantCulture)
        ([UInt32]($raw -bxor [UInt32]2147483648)).ToString('x8')
    }
    $rotKey = $rotation.Bits -join ','
    $oppositeKey = $opposite -join ','
    if ([StringComparer]::Ordinal.Compare($oppositeKey, $rotKey) -lt 0) { $rotKey = $oppositeKey }
    $floor = [Int32]0
    if ($Fields['floor'] -cnotmatch '^-?\d+$' -or -not [Int32]::TryParse($Fields['floor'], [ref]$floor)) {
        throw 'invalid floor'
    }
    $state = [ordered]@{}
    foreach ($name in @('buildings', 'populatedZones', 'zoneCoverage')) {
        $state[$name] = Get-NativeNestUInt $Fields[$name]
    }
    foreach ($name in @('inventoryPresent', 'ownershipPresent', 'populationPresent', 'batcherPresent')) {
        if ($Fields[$name] -cnotin @('0', '1')) { throw "invalid $name" }
        $state[$name] = [int]$Fields[$name]
    }
    $descriptor = [ordered]@{
        sid = $Fields['sid']; uid = $Fields['uid']; positionBits = $position.Bits
        quaternionBits = $rotKey.Split(','); floor = $floor; state = $state
    }
    return [pscustomobject]@{
        slot = $slot; hand = $hand; inside = $inside; descriptor = $descriptor
        position = $position.Values; rotation = $rotation.Values
        baseKey = (ConvertTo-Json -InputObject $descriptor -Compress -Depth 8)
        semanticKey = $null; parentPath = @()
    }
}

function Complete-NativeNestObservation($Observation) {
    if ($null -eq $Observation.endLine) { $Observation.reasons.Add('missing END') }
    if ($null -ne $Observation.expected -and
        ($Observation.expected -ne $Observation.registryCount -or
         $Observation.reportedRows -ne $Observation.registryCount -or
         $Observation.roots.Count -ne $Observation.registryCount)) {
        $Observation.reasons.Add('BEGIN/END/observed row count disagreement')
    }
    if ($Observation.roots.Count -eq $Observation.registryCount) {
        for ($slot = 0; $slot -lt $Observation.roots.Count; $slot++) {
            if (-not $Observation.slots.Contains([UInt64]$slot)) { $Observation.reasons.Add('missing contiguous registry slot'); break }
        }
    }
    $byHand = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::Ordinal)
    $descriptorCounts = [Collections.Generic.Dictionary[string,int]]::new([StringComparer]::Ordinal)
    foreach ($root in $Observation.roots) {
        if ($byHand.ContainsKey($root.hand)) { $Observation.reasons.Add('duplicate local root handle') }
        else { $byHand.Add($root.hand, $root) }
        if (-not $descriptorCounts.ContainsKey($root.baseKey)) { $descriptorCounts.Add($root.baseKey, 0) }
        $descriptorCounts[$root.baseKey]++
    }
    foreach ($root in $Observation.roots) {
        $path = [Collections.Generic.List[string]]::new()
        $seen = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        [void]$seen.Add($root.hand)
        $parent = $root.inside
        $resolved = $true
        while ($parent -cne '0,0,0,0,0') {
            if (-not $byHand.ContainsKey($parent)) {
                $Observation.reasons.Add("slot $($root.slot): unsupported/unobserved parent type or handle")
                $resolved = $false; break
            }
            if (-not $seen.Add($parent)) {
                $Observation.reasons.Add("slot $($root.slot): cyclic parent relation")
                $resolved = $false; break
            }
            if ($path.Count -ge 64) {
                $Observation.reasons.Add("slot $($root.slot): parent resolution depth exceeds 64")
                $resolved = $false; break
            }
            $ancestor = $byHand[$parent]
            # A descriptor path cannot establish shared-parent identity among twins.
            if ($descriptorCounts[$ancestor.baseKey] -gt 1) {
                $Observation.reasons.Add("slot $($root.slot): ambiguous equal-descriptor parent")
                $resolved = $false; break
            }
            $path.Add($ancestor.baseKey)
            $parent = $ancestor.inside
        }
        if ($resolved) {
            $root.parentPath = $path.ToArray()
            $root.semanticKey = ConvertTo-Json -InputObject @($root.baseKey, $root.parentPath) -Compress -Depth 8
        }
    }
    $Observation.complete = $Observation.reasons.Count -eq 0
}

function Read-NativeNestLog([string]$Path, [int]$RootBound, [int]$ObservationBound, [int]$RowBound) {
    $evidence = [pscustomobject]@{
        path = $Path; observations = [Collections.Generic.List[object]]::new()
        reasons = [Collections.Generic.List[string]]::new(); clockOffsetMs = [long]0
        clockSamples = 0; timeBasis = 'shared-wall-clock-assumption'; dayAlignmentMs = [long]0
    }
    $beginNames = @('observeOnly', 'event', 'generation', 'phase', 'registryCount', 'graphComplete', 'authority')
    $rootNames = @('event', 'generation', 'slot', 'hand', 'sid', 'uid', 'posBits', 'rotBits', 'floor', 'inside',
        'buildings', 'populatedZones', 'zoneCoverage', 'inventoryPresent', 'ownershipPresent', 'populationPresent', 'batcherPresent')
    $endNames = @('event', 'generation', 'expected', 'rows', 'registryReadStable', 'fault', 'truncated', 'graphComplete', 'authority')
    $endDiagnostics = @('countKnown', 'shapeValid', 'typeValid', 'accessorValid', 'rowsStable', 'overflow', 'reason')
    $active = $null; $lastEvent = $null; $lastGeneration = $null
    $reader = $null; $lineNumber = 0; $totalRows = 0; $bestRtt = [UInt64]::MaxValue
    $previousTime = $null; [long]$day = 0
    try {
        $reader = [IO.StreamReader]::new([IO.Path]::GetFullPath($Path), [Text.Encoding]::UTF8, $true)
        while ($null -ne ($line = $reader.ReadLine())) {
            $lineNumber++
            if ($line.Length -gt 16384) { throw "line $lineNumber exceeds 16384 characters" }
            if ($evidence.reasons.Count -ge 1024 -or ($null -ne $active -and $active.reasons.Count -ge 1024)) {
                throw 'diagnostic resource bound exceeded'
            }
            $clock = [regex]::Match($line, '^\[\d{2}:\d{2}:\d{2}\.\d{3}\] \[(?:HOST|JOIN)\] INFO: \[net\] CLOCKSYNC offset=(-?\d+) rtt=(\d+)(?=\s|$)')
            if ($clock.Success) {
                $offset = [long]0; $rtt = [UInt64]0
                if ([long]::TryParse($clock.Groups[1].Value, [ref]$offset) -and
                    [UInt64]::TryParse($clock.Groups[2].Value, [ref]$rtt) -and $offset -ge -86400000 -and $offset -le 86400000) {
                    $evidence.clockSamples++
                    if ($rtt -le $bestRtt) { $bestRtt = $rtt; $evidence.clockOffsetMs = $offset }
                }
            }
            $time = $null
            $stamp = [regex]::Match($line, '^\[(\d\d):(\d\d):(\d\d)\.(\d\d\d)\]')
            if ($stamp.Success) {
                $h = [int]$stamp.Groups[1].Value; $m = [int]$stamp.Groups[2].Value
                $s = [int]$stamp.Groups[3].Value; $ms = [int]$stamp.Groups[4].Value
                if ($h -lt 24 -and $m -lt 60 -and $s -lt 60) {
                    [long]$raw = (($h * 60 + $m) * 60 + $s) * 1000L + $ms
                    if ($null -ne $previousTime -and $raw -lt ($previousTime - 43200000)) { $day += 86400000 }
                    if ($null -eq $previousTime -or $raw -ge $previousTime -or $raw -lt ($previousTime - 43200000)) {
                        $time = $raw + $day
                    }
                    $previousTime = $raw
                }
            }
            $marker = [regex]::Match($line, '\[environment-native\] NEST-GRAPH-([A-Z-]+)(.*)$')
            if (-not $marker.Success) {
                if ($line.Contains('NEST-GRAPH-')) { $evidence.reasons.Add("line ${lineNumber}: unrecognized native graph row") }
                continue
            }
            $kind = $marker.Groups[1].Value
            if ($kind -ceq 'BEGIN') {
                if ($null -ne $active) { Complete-NativeNestObservation $active; $active = $null }
                if ($evidence.observations.Count -ge $ObservationBound) { throw 'observation resource bound exceeded' }
                $active = [pscustomobject]@{
                    event = $null; generation = $null; phase = $null; registryCount = $null
                    beginLine = $lineNumber; endLine = $null; beginTimeMs = $time; endTimeMs = $null
                    expected = $null; reportedRows = $null; graphComplete = $null; complete = $false
                    endFlags = $null
                    roots = [Collections.Generic.List[object]]::new()
                    slots = [Collections.Generic.HashSet[UInt64]]::new()
                    reasons = [Collections.Generic.List[string]]::new()
                }
                $evidence.observations.Add($active)
            } elseif ($null -eq $active) {
                $evidence.reasons.Add("line ${lineNumber}: orphan $kind without active BEGIN")
                continue
            }
            try {
                switch -CaseSensitive ($kind) {
                    'BEGIN' {
                        $fields = Get-NativeNestFields $marker.Groups[2].Value $beginNames
                        $active.event = Get-NativeNestUInt $fields['event']
                        $eventRegressed = $null -ne $lastEvent -and $active.event -le $lastEvent
                        if ($null -eq $lastEvent -or $active.event -gt $lastEvent) { $lastEvent = $active.event }
                        $active.generation = Get-NativeNestUInt $fields['generation']
                        $generationRegressed = $null -ne $lastGeneration -and $active.generation -lt $lastGeneration
                        if ($null -eq $lastGeneration -or $active.generation -gt $lastGeneration) { $lastGeneration = $active.generation }
                        if ($eventRegressed) { throw 'nonmonotonic/reused event' }
                        if ($generationRegressed) { throw 'native generation regressed' }
                        $active.registryCount = Get-NativeNestUInt $fields['registryCount']
                        $active.phase = $fields['phase']; $active.graphComplete = $fields['graphComplete']
                        if ($active.registryCount -gt $RootBound) { throw 'registry count exceeds root resource bound' }
                        if ($fields['observeOnly'] -cne '1' -or $fields['authority'] -cne 'none' -or
                            $fields['graphComplete'] -cnotin @('0', '1')) { throw 'invalid observe-only BEGIN flags' }
                        if ($active.phase -cnotmatch '^[A-Za-z0-9_.:-]{1,127}$') { throw 'invalid bounded phase' }
                    }
                    'ROOT' {
                        $totalRows++
                        if ($totalRows -gt $RowBound) { throw 'total root row resource bound exceeded' }
                        if ($active.roots.Count -ge $RootBound) { throw 'event root resource bound exceeded' }
                        $fields = Get-NativeNestFields $marker.Groups[2].Value $rootNames
                        if ((Get-NativeNestUInt $fields['event']) -ne $active.event -or
                            (Get-NativeNestUInt $fields['generation']) -ne $active.generation) { throw 'ROOT event/generation mismatch' }
                        $root = ConvertTo-NativeNestRoot $fields
                        if ($root.slot -ge $active.registryCount) { throw 'ROOT slot outside registryCount' }
                        if (-not $active.slots.Add($root.slot)) { throw 'duplicate ROOT slot' }
                        $active.roots.Add($root)
                    }
                    'END' {
                        $active.endLine = $lineNumber; $active.endTimeMs = $time
                        $fields = Get-NativeNestFields $marker.Groups[2].Value $endNames $endDiagnostics
                        $active.endFlags = $fields
                        if (@($endDiagnostics | Where-Object { $fields.ContainsKey($_) }).Count -gt 0) {
                            foreach ($name in $endDiagnostics) {
                                if (-not $fields.ContainsKey($name)) { throw "partial END diagnostic group: missing $name" }
                            }
                            foreach ($name in @('countKnown', 'shapeValid', 'typeValid', 'accessorValid', 'rowsStable')) {
                                if ($fields[$name] -cne '1') { throw "END $name=$($fields[$name]) reason=$($fields['reason'])" }
                            }
                            if ($fields['overflow'] -cne '0' -or $fields['reason'] -cne 'ok') {
                                throw "END overflow=$($fields['overflow']) reason=$($fields['reason'])"
                            }
                        }
                        if ((Get-NativeNestUInt $fields['event']) -ne $active.event -or
                            (Get-NativeNestUInt $fields['generation']) -ne $active.generation) { throw 'END event/generation mismatch' }
                        $active.expected = Get-NativeNestUInt $fields['expected']
                        $active.reportedRows = Get-NativeNestUInt $fields['rows']
                        if ($fields['registryReadStable'] -cne '1' -or $fields['fault'] -cne '0' -or
                            $fields['truncated'] -cne '0') { throw 'END unstable, faulted, truncated, or malformed flags' }
                        if ($fields['authority'] -cne 'none' -or $fields['graphComplete'] -cne $active.graphComplete) {
                            throw 'END authority/graph completeness mismatch'
                        }
                    }
                    default { throw "unsupported native graph row $kind" }
                }
            } catch {
                $active.reasons.Add("line ${lineNumber}: $($_.Exception.Message)")
                if ($kind -ceq 'BEGIN' -and ($null -eq $active.event -or $null -eq $active.generation)) {
                    $evidence.reasons.Add("line ${lineNumber}: malformed BEGIN identity prevents establishing attempted event/generation order")
                }
                if ($totalRows -gt $RowBound) { throw }
            }
            if ($kind -ceq 'END') { Complete-NativeNestObservation $active; $active = $null }
        }
    } catch {
        $evidence.reasons.Add("log read/assembly incomplete: $($_.Exception.Message)")
    } finally {
        if ($null -ne $reader) { $reader.Dispose() }
        if ($null -ne $active) { Complete-NativeNestObservation $active }
    }
    if ($evidence.observations.Count -eq 0) { $evidence.reasons.Add('no native registry BEGIN witness') }
    if ($evidence.clockSamples -gt 0) { $evidence.timeBasis = 'minimum-RTT-CLOCKSYNC' }
    foreach ($observation in $evidence.observations) {
        if ($null -ne $observation.beginTimeMs) { $observation.beginTimeMs += $evidence.clockOffsetMs }
        if ($null -ne $observation.endTimeMs) { $observation.endTimeMs += $evidence.clockOffsetMs }
    }
    return $evidence
}

function Get-NativeNestWitnessSummary($Observation) {
    if ($null -eq $Observation) { return $null }
    return [pscustomobject]@{
        event = $Observation.event; generation = $Observation.generation; phase = $Observation.phase
        beginLine = $Observation.beginLine; endLine = $Observation.endLine
        beginTimeMs = $Observation.beginTimeMs; endTimeMs = $Observation.endTimeMs
        registryCount = $Observation.registryCount; observedRows = $Observation.roots.Count
        complete = $Observation.complete; graphComplete = $Observation.graphComplete
        endFlags = $Observation.endFlags
        roots = @($Observation.roots | ForEach-Object {
            [pscustomobject]@{ slot = $_.slot; descriptor = $_.descriptor
                parentResolved = $null -ne $_.semanticKey
                semanticParentPath = @($_.parentPath | ForEach-Object { ConvertFrom-Json $_ }) }
        })
        reasons = @($Observation.reasons.ToArray())
    }
}

function Compare-NativeNestWitness($HostWitness, $JoinWitness, [long]$TimeBound, [string[]]$StreamReasons = @()) {
    $reasons = [Collections.Generic.List[string]]::new()
    foreach ($reason in $StreamReasons) { $reasons.Add($reason) }
    if ($null -eq $HostWitness -or $null -eq $JoinWitness) { $reasons.Add('missing paired witness') }
    else {
        if (-not $HostWitness.complete -or -not $JoinWitness.complete) { $reasons.Add('one or both registry witnesses incomplete; see witness reasons') }
        if ($HostWitness.phase -cne $JoinWitness.phase) { $reasons.Add('phase mismatch') }
        if ($null -eq $HostWitness.beginTimeMs -or $null -eq $JoinWitness.beginTimeMs -or
            $null -eq $HostWitness.endTimeMs -or $null -eq $JoinWitness.endTimeMs) { $reasons.Add('missing valid timestamp witness') }
        elseif ([Math]::Abs($HostWitness.beginTimeMs - $JoinWitness.beginTimeMs) -gt $TimeBound -or
                [Math]::Abs($HostWitness.endTimeMs - $JoinWitness.endTimeMs) -gt $TimeBound) { $reasons.Add('phase witnesses outside time window') }
    }
    $differences = [Collections.Generic.List[object]]::new()
    $matched = 0
    if ($reasons.Count -eq 0) {
        $hostCounts = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::Ordinal)
        $joinCounts = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::Ordinal)
        foreach ($pair in @(@{ witness = $HostWitness; counts = $hostCounts }, @{ witness = $JoinWitness; counts = $joinCounts })) {
            foreach ($root in $pair.witness.roots) {
                if (-not $pair.counts.ContainsKey($root.semanticKey)) {
                    $pair.counts.Add($root.semanticKey, [pscustomobject]@{ count = 0; root = $root })
                }
                $pair.counts[$root.semanticKey].count++
            }
        }
        $keys = [Collections.Generic.HashSet[string]]::new($hostCounts.Keys, [StringComparer]::Ordinal)
        $keys.UnionWith($joinCounts.Keys)
        foreach ($key in $keys) {
            $h = 0; $j = 0; $example = $null
            if ($hostCounts.ContainsKey($key)) { $h = $hostCounts[$key].count; $example = $hostCounts[$key].root }
            if ($joinCounts.ContainsKey($key)) { $j = $joinCounts[$key].count; $example = $joinCounts[$key].root }
            $matched += [Math]::Min($h, $j)
            if ($h -ne $j) {
                $differences.Add([pscustomobject]@{
                    descriptor = $example.descriptor; semanticParentPath = @($example.parentPath | ForEach-Object { ConvertFrom-Json $_ })
                    hostMultiplicity = $h; joinMultiplicity = $j
                })
            }
        }
    }
    $status = if ($reasons.Count -gt 0) { 'INCONCLUSIVE' } elseif ($differences.Count -gt 0) { 'FAIL' } else { 'PASS' }
    if ($status -ceq 'FAIL') { $reasons.Add('one-to-one semantic root descriptor multiplicity mismatch') }
    return [pscustomobject]@{
        rootAgreement = $status; fullGraphAgreement = 'INCONCLUSIVE'
        fullGraphReasons = @('dependent categories are unobserved by this root-only row contract; no whole-world authority')
        host = Get-NativeNestWitnessSummary $HostWitness; join = Get-NativeNestWitnessSummary $JoinWitness
        matchedRoots = $matched; differences = $differences.ToArray(); reasons = $reasons.ToArray()
    }
}

function Compare-NativeNestGraph {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory = $true)][string]$HostLog,
        [Parameter(Mandatory = $true)][string]$JoinLog,
        [ValidateRange(0, 3600000)][long]$MaxTimeDeltaMs = 5000,
        [ValidateRange(1, 3600000)][long]$MaxWitnessDurationMs = 5000,
        [ValidateRange(1, 1000000)][int]$MaxRoots = 65536,
        [ValidateRange(1, 100000)][int]$MaxObservations = 8192,
        [ValidateRange(1, 10000000)][int]$MaxTotalRows = 262144
    )
    $hostEvidence = Read-NativeNestLog $HostLog $MaxRoots $MaxObservations $MaxTotalRows
    $joinEvidence = Read-NativeNestLog $JoinLog $MaxRoots $MaxObservations $MaxTotalRows
    $firstHost = @($hostEvidence.observations | Where-Object { $null -ne $_.beginTimeMs } | Select-Object -First 1)
    $firstJoin = @($joinEvidence.observations | Where-Object { $null -ne $_.beginTimeMs } | Select-Object -First 1)
    if ($firstHost.Count -gt 0 -and $firstJoin.Count -gt 0) {
        $shift = [long]([Math]::Floor(($firstHost[0].beginTimeMs - $firstJoin[0].beginTimeMs + 43200000.0) / 86400000.0)) * 86400000
        $joinEvidence.dayAlignmentMs = $shift
        foreach ($observation in $joinEvidence.observations) {
            if ($null -ne $observation.beginTimeMs) { $observation.beginTimeMs += $shift }
            if ($null -ne $observation.endTimeMs) { $observation.endTimeMs += $shift }
        }
    }
    $streamReasons = [Collections.Generic.List[string]]::new()
    foreach ($role in @(@{ name = 'host'; evidence = $hostEvidence }, @{ name = 'join'; evidence = $joinEvidence })) {
        foreach ($reason in $role.evidence.reasons) { $streamReasons.Add("$($role.name): $reason") }
        foreach ($observation in $role.evidence.observations) {
            if ($null -eq $observation.beginTimeMs -or $null -eq $observation.endTimeMs) {
                $observation.reasons.Add('missing/invalid BEGIN or END timestamp')
            } elseif ($observation.endTimeMs -lt $observation.beginTimeMs -or
                      $observation.endTimeMs - $observation.beginTimeMs -gt $MaxWitnessDurationMs) {
                $observation.reasons.Add('negative/excessive witness duration')
            }
            $observation.complete = $observation.reasons.Count -eq 0
        }
    }
    $latestHost = $null; $latestJoin = $null
    if ($hostEvidence.observations.Count -gt 0) { $latestHost = $hostEvidence.observations[$hostEvidence.observations.Count - 1] }
    if ($joinEvidence.observations.Count -gt 0) { $latestJoin = $joinEvidence.observations[$joinEvidence.observations.Count - 1] }
    $current = Compare-NativeNestWitness $latestHost $latestJoin $MaxTimeDeltaMs $streamReasons.ToArray()

    # Each observation chooses its closest complete same-phase witness independently.
    # This is sampled evidence, not a fabricated simultaneous union or generation mapping.
    $pairs = [Collections.Generic.List[object]]::new()
    $paired = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $coveredHost = [Collections.Generic.HashSet[int]]::new(); $coveredJoin = [Collections.Generic.HashSet[int]]::new()
    # Bound repeated output materialization as well as input rows: a single large
    # witness must not be expanded once for every witness on the other peer.
    [long]$pairedRootVisits = 0
    $pairBudgetExceeded = $false
    foreach ($direction in @(0, 1)) {
        $sources = if ($direction -eq 0) { $hostEvidence.observations } else { $joinEvidence.observations }
        $targets = if ($direction -eq 0) { $joinEvidence.observations } else { $hostEvidence.observations }
        $phases = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::Ordinal)
        foreach ($target in $targets) {
            if (-not $target.complete) { continue }
            if (-not $phases.ContainsKey($target.phase)) { $phases.Add($target.phase, [Collections.Generic.List[object]]::new()) }
            $phases[$target.phase].Add($target)
        }
        foreach ($phase in @($phases.Keys)) { $phases[$phase] = @($phases[$phase] | Sort-Object beginTimeMs, beginLine) }
        foreach ($source in $sources) {
            if (-not $source.complete -or -not $phases.ContainsKey($source.phase)) { continue }
            $candidates = $phases[$source.phase]
            $lo = 0; $hi = $candidates.Count
            while ($lo -lt $hi) {
                $mid = $lo + [int][Math]::Floor(($hi - $lo) / 2.0)
                if ($candidates[$mid].beginTimeMs -lt $source.beginTimeMs) { $lo = $mid + 1 } else { $hi = $mid }
            }
            $best = $null; $bestDelta = [double]::PositiveInfinity
            # All candidates inside the bounded BEGIN window participate: END skew can
            # disqualify the nearest BEGIN. Tie-break by END skew, then later event line.
            for ($i = $lo - 1; $i -ge 0; $i--) {
                if ($source.beginTimeMs - $candidates[$i].beginTimeMs -gt $MaxTimeDeltaMs) { break }
                $delta = [Math]::Max([Math]::Abs($source.beginTimeMs - $candidates[$i].beginTimeMs), [Math]::Abs($source.endTimeMs - $candidates[$i].endTimeMs))
                if ($delta -le $MaxTimeDeltaMs -and ($delta -lt $bestDelta -or ($delta -eq $bestDelta -and $candidates[$i].beginLine -gt $best.beginLine))) { $best = $candidates[$i]; $bestDelta = $delta }
            }
            for ($i = $lo; $i -lt $candidates.Count; $i++) {
                if ($candidates[$i].beginTimeMs - $source.beginTimeMs -gt $MaxTimeDeltaMs) { break }
                $delta = [Math]::Max([Math]::Abs($source.beginTimeMs - $candidates[$i].beginTimeMs), [Math]::Abs($source.endTimeMs - $candidates[$i].endTimeMs))
                if ($delta -le $MaxTimeDeltaMs -and ($delta -lt $bestDelta -or ($delta -eq $bestDelta -and $candidates[$i].beginLine -gt $best.beginLine))) { $best = $candidates[$i]; $bestDelta = $delta }
            }
            if ($null -eq $best) { continue }
            $h = if ($direction -eq 0) { $source } else { $best }
            $j = if ($direction -eq 0) { $best } else { $source }
            if ($paired.Add("$($h.beginLine)/$($j.beginLine)")) {
                $cost = [long]$h.roots.Count + [long]$j.roots.Count
                if ($cost -gt ([long]$MaxTotalRows - $pairedRootVisits)) {
                    $pairBudgetExceeded = $true
                    $streamReasons.Add('sampled paired-root output resource bound exceeded')
                    break
                }
                $pairedRootVisits += $cost
                [void]$coveredHost.Add($h.beginLine); [void]$coveredJoin.Add($j.beginLine)
                $pairs.Add((Compare-NativeNestWitness $h $j $MaxTimeDeltaMs $streamReasons.ToArray()))
            }
        }
        if ($pairBudgetExceeded) { break }
    }
    if ($pairBudgetExceeded) {
        $current = Compare-NativeNestWitness $latestHost $latestJoin $MaxTimeDeltaMs $streamReasons.ToArray()
    }
    $unpaired = [Collections.Generic.List[object]]::new()
    foreach ($role in @(@{ name = 'host'; evidence = $hostEvidence; covered = $coveredHost }, @{ name = 'join'; evidence = $joinEvidence; covered = $coveredJoin })) {
        foreach ($observation in $role.evidence.observations) {
            if (-not $role.covered.Contains($observation.beginLine)) {
                $unpaired.Add([pscustomobject]@{ role = $role.name; witness = Get-NativeNestWitnessSummary $observation
                    reason = $(if ($observation.complete) { 'no complete same-phase witness within time window' } else { 'incomplete witness' }) })
            }
        }
    }
    $sampleStatus = 'INCONCLUSIVE'
    if (@($pairs | Where-Object { $_.rootAgreement -ceq 'FAIL' }).Count -gt 0) { $sampleStatus = 'FAIL' }
    elseif ($pairs.Count -gt 0 -and $unpaired.Count -eq 0 -and $streamReasons.Count -eq 0 -and
            @($pairs | Where-Object { $_.rootAgreement -cne 'PASS' }).Count -eq 0) { $sampleStatus = 'PASS' }
    return [pscustomobject]@{
        schema = 'native-nest-graph-observer-v1'; observationOnly = $true; authority = 'none'
        scope = 'root-only'; rootAgreement = $current.rootAgreement; fullGraphAgreement = 'INCONCLUSIVE'
        fullGraphReasons = $current.fullGraphReasons; current = $current
        generationPolicy = 'newest attempted event per peer; generations are local and never equated across peers; sampled pairs retain both generations'
        sampledEvidence = [pscustomobject]@{ rootAgreement = $sampleStatus; pairs = $pairs.ToArray(); unpaired = $unpaired.ToArray() }
        host = [pscustomobject]@{ path = $hostEvidence.path; clockOffsetMs = $hostEvidence.clockOffsetMs; clockSamples = $hostEvidence.clockSamples
            timeBasis = $hostEvidence.timeBasis; reasons = $hostEvidence.reasons.ToArray()
            observations = @($hostEvidence.observations | ForEach-Object { Get-NativeNestWitnessSummary $_ }) }
        join = [pscustomobject]@{ path = $joinEvidence.path; clockOffsetMs = $joinEvidence.clockOffsetMs; clockSamples = $joinEvidence.clockSamples
            timeBasis = $joinEvidence.timeBasis; dayAlignmentMs = $joinEvidence.dayAlignmentMs; reasons = $joinEvidence.reasons.ToArray()
            observations = @($joinEvidence.observations | ForEach-Object { Get-NativeNestWitnessSummary $_ }) }
        limits = [pscustomobject]@{ maxTimeDeltaMs = $MaxTimeDeltaMs; maxWitnessDurationMs = $MaxWitnessDurationMs
            maxRoots = $MaxRoots; maxObservations = $MaxObservations; maxTotalRows = $MaxTotalRows
            maxParentDepth = 64; maxLineCharacters = 16384; maxDiagnosticsPerScope = 1024 }
    }
}

if ($PSBoundParameters.ContainsKey('HostLog') -or $PSBoundParameters.ContainsKey('JoinLog')) {
    if ([string]::IsNullOrWhiteSpace($HostLog) -or [string]::IsNullOrWhiteSpace($JoinLog)) { throw 'Supply both -HostLog and -JoinLog.' }
    $result = Compare-NativeNestGraph -HostLog $HostLog -JoinLog $JoinLog -MaxTimeDeltaMs $MaxTimeDeltaMs `
        -MaxWitnessDurationMs $MaxWitnessDurationMs -MaxRoots $MaxRoots -MaxObservations $MaxObservations -MaxTotalRows $MaxTotalRows
    if ($AsJson) { $result | ConvertTo-Json -Depth 24 } else { $result }
} elseif ($AsJson) {
    throw '-AsJson requires -HostLog and -JoinLog.'
}
