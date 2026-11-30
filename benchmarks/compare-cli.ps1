# Windows full-process comparison. Use two release binaries and the same sources.
param([Parameter(Mandatory)][string]$Baseline,[Parameter(Mandatory)][string]$Candidate,
      [ValidateSet('numeric','calls','records','wide','ivars')][string[]]$Workload=@('numeric','calls','records','wide'))
$ErrorActionPreference='Stop'
$arms=@((Resolve-Path $Baseline).Path,(Resolve-Path $Candidate).Path)
$expected=@{numeric=245382;calls=269037;records=165370;wide=935003;ivars=450314970}
function Sample([string]$exe,[string]$source,[int]$want) {
    $p=New-Object System.Diagnostics.Process
    $p.StartInfo.FileName=$exe
    $p.StartInfo.Arguments='"'+$source+'"'
    $p.StartInfo.UseShellExecute=$false
    $p.StartInfo.RedirectStandardOutput=$true
    $p.StartInfo.RedirectStandardError=$true
    try {
        $watch=[Diagnostics.Stopwatch]::StartNew()
        if (!$p.Start()) {throw "Cannot start $exe"}
        $out=$p.StandardOutput.ReadToEndAsync(); $err=$p.StandardError.ReadToEndAsync()
        $p.WaitForExit(); $watch.Stop()
        $text=$out.GetAwaiter().GetResult(); $errorText=$err.GetAwaiter().GetResult()
        if ($p.ExitCode -ne 0 -or $errorText -or $text -cnotmatch "\A$want\r?\n\z") {
            throw "$exe $source : exit=$($p.ExitCode), stdout=$text, stderr=$errorText"
        }
        [pscustomobject]@{Wall=$watch.Elapsed.TotalMilliseconds; CPU=$p.TotalProcessorTime.TotalMilliseconds}
    } finally {$p.Dispose()}
}
foreach ($name in $Workload) {
    $path=switch ($name) {
        'wide'  { 'bytecode/wide.rb' }
        'ivars' { 'ivars.rb' }
        default { "lua_compare/$name.rb" }
    }
    $src=Join-Path $PSScriptRoot $path
    $samples=@(foreach ($arm in 0,1,1,0,1,0,0,1) { # four checked pairs: AB, BA, BA, AB
        $s=Sample $arms[$arm] $src $expected[$name]; $s | Add-Member -NotePropertyName Arm -NotePropertyValue $arm -PassThru
    })
    $samples | ForEach-Object {"sample workload=$name arm=$($_.Arm) wall_ms=$($_.Wall) cpu_ms=$($_.CPU)"}
    foreach ($arm in 0,1) {
        $group=@($samples | Where-Object Arm -eq $arm)
        foreach ($metric in 'Wall','CPU') {
            $v=@($group.$metric | Sort-Object)
            "summary workload=$name arm=$arm metric=$metric median_ms=$(($v[1]+$v[2])/2) min_ms=$($v[0]) max_ms=$($v[3])"
        }
    }
}
