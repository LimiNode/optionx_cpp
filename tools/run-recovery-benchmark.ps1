param(
    [Parameter(Mandatory=$true)][string]$Executable,
    [Parameter(Mandatory=$true)][string]$OutputDirectory,
    [int]$ReadinessTimeoutSeconds = 300
)
$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path -LiteralPath $Executable).Path
$root = [System.IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Force -Path $root | Out-Null
foreach ($count in @(1000,10000,100000)) {
    $database = Join-Path $root "fixture-$count.mdbx"
    foreach ($mode in @('prepare','audit','recover','readiness','risk','series','valuation','outbox','migrate','shadow')) {
        $label = if ($mode -eq 'shadow') { 'shadow-enabled' } else { 'canonical-baseline' }
        $log = Join-Path $root "$count-$mode.jsonl"
        $err = Join-Path $root "$count-$mode.stderr"
        if (Test-Path -LiteralPath $log) {
            $existing = @(Get-Content -LiteralPath $log | ForEach-Object { $_ | ConvertFrom-Json })
            if ($existing.Count -gt 1 -and $existing[-1].mode -eq $mode -and
                ($existing[-1].elapsed_ms -ne $null -or $existing[-1].status -eq 'censored-timeout')) {
                Write-Output "Retaining completed evidence: $log"
                continue
            }
            throw "Refusing to overwrite incomplete benchmark evidence: $log"
        }
        $arguments = @(('"' + $database + '"'),$count,$mode,$label)
        $process = Start-Process -FilePath $exe -ArgumentList $arguments -WindowStyle Hidden -PassThru `
            -RedirectStandardOutput $log -RedirectStandardError $err
        $null = $process.Handle
        $limit = if ($mode -eq 'readiness') { $ReadinessTimeoutSeconds } else { 900 }
        if (-not $process.WaitForExit($limit * 1000)) {
            Stop-Process -Id $process.Id
            $process.WaitForExit()
            @{ completed=$count; mode=$mode; status='censored-timeout'; limit_seconds=$limit } |
                ConvertTo-Json -Compress | Add-Content -LiteralPath $log -Encoding utf8
            Write-Output "$count $mode exceeded ${limit}s; result is censored, not a latency measurement"
        } else {
            $process.Refresh()
            if ($process.ExitCode -ne 0) { throw "Benchmark $count/$mode failed: $(Get-Content -LiteralPath $err)" }
            Get-Content -LiteralPath $log
        }
    }
}
