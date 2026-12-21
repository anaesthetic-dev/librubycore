# Keep the native Windows runners: only workload definitions are shared here.
function Get-BenchmarkCases([string]$Mode,[string[]]$Names) {
    $path=Join-Path $PSScriptRoot 'workloads.json'
    $manifest=Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
    if ($manifest.schema -ne 1 -or $manifest.warmups -ne 2) { throw "Unsupported benchmark manifest: $path" }
    if (!$Names) { $Names=@($manifest.windows_default.PSObject.Properties[$Mode].Value) }
    foreach ($name in $Names) {
        $property=$manifest.workloads.PSObject.Properties[$name]
        # Windows comparison drivers take the legacy steady-capable corpus; the
        # standalone portable check can validate the same inputs without timing.
        if (!$property -or !$property.Value.marker) { throw "Unknown workload: $name" }
        $entry=$property.Value
        $relative=[string]$entry.source
        if ($relative -cnotmatch '\A[A-Za-z0-9_-]+(/[A-Za-z0-9_-]+)*\.rb\z') {
            throw "Invalid source path for $name"
        }
        [pscustomobject]@{
            Name=$property.Name
            Source=(Join-Path $PSScriptRoot $relative)
            Marker=[string]$entry.marker
            Checksum=[long]$entry.checksum
            Warmups=[int]$manifest.warmups
        }
    }
}
