$ErrorActionPreference = 'Stop'
$areas = @{}
Get-Content obj/out.map | ForEach-Object {
    if ($_ -match '^(_\w+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=') {
        $start = [Convert]::ToInt32($Matches[2], 16)
        $size = [Convert]::ToInt32($Matches[3], 16)
        # ASxxxx reports the absolute .org 0x8000 header as base zero.
        if ($size -and $Matches[1] -ne '_HEADER0') {
            $areas[$Matches[1]] = [PSCustomObject]@{Name=$Matches[1]; Start=$start; End=$start+$size}
        }
    }
}
if (!$areas.ContainsKey('_CODE') -or !$areas.ContainsKey('_DATA')) { throw 'Missing linker areas' }
$end = 0x8003
foreach ($area in ($areas.Values | Sort-Object Start)) {
    if ($area.Start -lt $end -or $area.End -gt 0xC000) {
        throw ('Plugin area {0} overlaps or exceeds its 16K page: {1:X4}..{2:X4}' -f $area.Name,$area.Start,$area.End)
    }
    $end = $area.End
}
Write-Host ('Layout OK: end 0x{0:X4}, {1} bytes spare' -f $end,(0xC000-$end))
