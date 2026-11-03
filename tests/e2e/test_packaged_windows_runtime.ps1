# Verify a packaged process actually loads its own redistributable DLLs.
param([Parameter(Mandatory)][string]$RuntimeDirectory)
$ErrorActionPreference = 'Stop'
$runtime = (Resolve-Path -LiteralPath $RuntimeDirectory).Path
$required = @('msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll')
foreach ($name in $required) {
    if (!(Test-Path -LiteralPath (Join-Path $runtime $name))) { throw "Missing packaged runtime: $name" }
}
$scratch = Join-Path $env:TEMP ('Tocco-runtime-check-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $scratch | Out-Null
$process = [Diagnostics.Process]::new()
$process.StartInfo.FileName = Join-Path $runtime 'Tocco.exe'
$process.StartInfo.ArgumentList.Add('--headless')
$process.StartInfo.WorkingDirectory = $scratch
$process.StartInfo.UseShellExecute = $false
$process.StartInfo.CreateNoWindow = $true
$process.StartInfo.RedirectStandardInput = $true
$process.StartInfo.RedirectStandardOutput = $true
$process.StartInfo.RedirectStandardError = $true
[void]$process.Start()
$process.BeginOutputReadLine()
$process.BeginErrorReadLine()
try {
    $deadline = [DateTime]::UtcNow.AddSeconds(20)
    do {
        if ($process.HasExited) { throw "Packaged app exited before runtime verification: $($process.ExitCode); logs: $scratch" }
        $modules = @((Get-Process -Id $process.Id).Modules)
        $missing = @($required | Where-Object { $_ -notin $modules.ModuleName })
        if (!$missing.Count) { break }
        Start-Sleep -Milliseconds 100
    } while ([DateTime]::UtcNow -lt $deadline)
    if ($missing.Count) { throw "Runtime modules did not load: $missing" }
    foreach ($name in $required) {
        $module = $modules | Where-Object ModuleName -eq $name
        if ($module.FileName -ne (Join-Path $runtime $name)) { throw "App used an external runtime instead of its packaged copy: $($module.FileName)" }
    }
    Write-Output 'PASS: packaged Tocco loads all three required Visual C++ runtime DLLs from its own folder.'
} finally {
    if (!$process.HasExited) { $process.Kill($true); [void]$process.WaitForExit(5000) }
    $process.Dispose()
}
