# Windows steady-state comparison of two uninstrumented ruby-steady drivers.
param([Parameter(Mandatory)][string]$Baseline,[Parameter(Mandatory)][string]$Candidate,
      [ValidateSet('numeric','calls','records','wide','ivars','numeric_while')][string[]]$Workload=@('numeric','calls','records','wide','ivars'),
      [ValidateRange(4,64)][int]$Pairs=8,
      [ValidateRange(1500,30000)][int]$TargetMs=1800)

$ErrorActionPreference='Stop'
if ($Pairs % 4) { throw 'Pairs must be a multiple of four for AB, BA, BA, AB ordering.' }
$arms=@((Resolve-Path -LiteralPath $Baseline).Path,(Resolve-Path -LiteralPath $Candidate).Path)
$culture=[Globalization.CultureInfo]::InvariantCulture
$expected=@{numeric=245382;calls=269037;records=165370;wide=935003;ivars=450314970;numeric_while=245382}

function Sample([int]$arm,[string]$source,[string]$marker,[int]$want,[int]$count) {
    $lines=@(& $arms[$arm] $source $marker $want $count)
    if ($LASTEXITCODE -ne 0 -or $lines.Count -ne 1 -or
        $lines[0] -cnotmatch "^checksum=$want iterations=$count warmups=2 compile_ms=([0-9.]+) setup_ms=([0-9.]+) wall_ms=([0-9.]+) cpu_ms=([0-9.]+) thread_cycles=([0-9]+) vm_steps=[0-9]+ collections=[0-9]+ gc_units=[0-9]+$") {
        throw "Invalid steady run on arm $arm, exit=$LASTEXITCODE, output=$lines"
    }
    [pscustomobject]@{
        Arm=$arm
        Wall=[double]::Parse($Matches[3],$culture)
        CPU=[double]::Parse($Matches[4],$culture)
        Cycles=[uint64]::Parse($Matches[5],$culture)
        Text=$lines[0]
    }
}

foreach ($name in $Workload) {
    $relative=switch ($name) {
        'wide' { 'bytecode/wide.rb' }
        'ivars' { 'ivars.rb' }
        default { "lua_compare/$name.rb" }
    }
    $marker=switch ($name) {
        'wide' { 'wide_sum(' }
        'ivars' { 'records = []' }
        default { 'checksum = 0' }
    }
    $source=Join-Path $PSScriptRoot $relative
    $calibration=@(Sample 0 $source $marker $expected[$name] 2; Sample 1 $source $marker $expected[$name] 2)
    $fastest=[Math]::Min($calibration[0].CPU,$calibration[1].CPU)
    if ($fastest -le 0) { throw "CPU clock did not advance during calibration for $name" }
    $iterations=[int][Math]::Max(2,[Math]::Ceiling(2*$TargetMs/$fastest))
    foreach ($row in $calibration) { "calibration workload=$name arm=$($row.Arm) $($row.Text)" }
    $samples=@()
    foreach ($arm in (0,1,1,0,1,0,0,1)*($Pairs/4)) {
        $row=Sample $arm $source $marker $expected[$name] $iterations
        $contended=$row.CPU -le 0 -or $row.Wall/$row.CPU -gt 1.15
        $short=$row.CPU -lt 1500
        "sample workload=$name arm=$($row.Arm) wall_over_cpu_flag=$contended short_cpu_sample=$short $($row.Text)"
        $samples+=$row
    }
    foreach ($arm in 0,1) {
        $group=@($samples | Where-Object Arm -eq $arm)
        foreach ($metric in 'Wall','CPU','Cycles') {
            $v=@($group.$metric | Sort-Object)
            $mid=$v.Count/2
            "summary workload=$name arm=$arm metric=$metric median=$(($v[$mid-1]+$v[$mid])/2) min=$($v[0]) max=$($v[-1])"
        }
    }
}
