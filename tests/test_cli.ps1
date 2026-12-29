param(
    [Parameter(Mandatory=$true)][string]$Desktop,
    [string]$Standalone
)

# Keep live process, startup and connection details out of the test log.
$ErrorActionPreference = 'Stop'
function Assert-Query([bool]$ok, [string]$description) {
    if (-not $ok) { throw "CLI regression: $description" }
}
function Invoke-Query([string]$options, [string]$binary=$Desktop, [string]$inputLine='', [switch]$AllowError) {
    $start = [Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $binary
    $start.Arguments = $options
    $start.CreateNoWindow = $true
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.StandardOutputEncoding = [Text.UTF8Encoding]::new($false, $true)
    $proc = [Diagnostics.Process]::Start($start)
    try {
        $out = $proc.StandardOutput.ReadToEndAsync()
        $err = $proc.StandardError.ReadToEndAsync()
        if ($inputLine) { $proc.StandardInput.WriteLine($inputLine) }
        $proc.StandardInput.Close()
        if (-not $proc.WaitForExit(30000)) {
            $proc.Kill()
            throw 'CLI query timed out'
        }
        $response = $out.GetAwaiter().GetResult()
        $diagnostic = $err.GetAwaiter().GetResult()
        if (-not $AllowError) {
            Assert-Query ($proc.ExitCode -eq 0) "exit code $($proc.ExitCode)"
        }
        return [pscustomobject]@{Code=$proc.ExitCode; Output=$response; Diagnostic=$diagnostic}
    } finally { $proc.Dispose() }
}

Assert-Query ((Invoke-Query '--help').Output.Contains('--summary')) 'help'
foreach ($argsLine in '--top-processes 0','--top-processes -1','--limit','--limit 1a','--limit 4294967296','--top-processes 1 --sort nosuch') {
    foreach ($suffix in '', ' --json') {
        $r = Invoke-Query ($argsLine + $suffix) -AllowError
        Assert-Query ($r.Code -ne 0 -and !$r.Output -and $r.Diagnostic.Length -gt 0) 'invalid CLI input accepted'
    }
}
foreach ($argsLine in '--startup --search --json', '--top-processes 1 --search --json', '--search --mcp', '--search --help', '--search') {
    $r = Invoke-Query $argsLine -AllowError
    Assert-Query ($r.Code -eq 2 -and !$r.Output -and $r.Diagnostic.Contains('--search')) 'missing search value'
}
$data = (Invoke-Query '--top-processes 1 --search=--json --json').Output | ConvertFrom-Json
Assert-Query ($null -ne $data.processes) 'literal option search'
foreach ($argsLine in '--summary --performance', '--performance --summary', '--top-processes 1 --performance --summary --startup --services --connections') {
    $data = (Invoke-Query ($argsLine + ' --json')).Output | ConvertFrom-Json
    Assert-Query ($null -ne $data.summary.cpu.utilization_percent -and
        $data.summary.cpu.utilization_percent -eq $data.performance.cpu.total_utilization -and
        $data.summary.cpu.kernel_percent -eq $data.performance.cpu.kernel_utilization -and
        $data.summary.memory.in_use_bytes -eq $data.performance.memory.in_use_bytes -and
        $data.summary.memory.available_bytes -eq $data.performance.memory.available_bytes) 'one snapshot per command'
    if ($argsLine.Contains('--top-processes')) {
        Assert-Query ($null -ne $data.top_processes -and $null -ne $data.startup -and
            $null -ne $data.services -and $null -ne $data.connections) 'all requested groups'
    }
}
foreach ($argsLine in '--services --summary', '--summary --services','--services --startup') {
    $data = (Invoke-Query ($argsLine + ' --limit 1 --json')).Output | ConvertFrom-Json
    Assert-Query ($null -ne $data.services -and $data.services.returned -le 1) 'services group'
    if ($argsLine.Contains('--summary')) {
        Assert-Query ($null -ne $data.summary.cpu) 'summary group'
    } else {
        Assert-Query ($data.startup.count -le 1 -and $data.startup.startup_apps.Count -eq $data.startup.count) 'startup group'
    }
}
$data = (Invoke-Query '--startup --limit 1 --json').Output | ConvertFrom-Json
Assert-Query ($null -ne $data.startup_apps -and $data.count -le 1 -and $data.startup_apps.Count -eq $data.count) 'single startup schema'
$text = (Invoke-Query '--startup --limit 1').Output.Trim() -split '\r?\n'
Assert-Query ($text.Count -le 2 -and $text[0] -match 'Startup Apps \([01]\)') 'startup text'
if ($Standalone) {
    $text = (Invoke-Query '--startup --limit 1' -binary $Standalone).Output.Trim() -split '\r?\n'
    Assert-Query ($text.Count -le 3 -and $text[0] -match 'Startup Apps \([01]\)') 'standalone startup text'
}
foreach ($suffix in '', ' --json') {
    $r = Invoke-Query ('--top-processes 2 --sort net' + $suffix) -AllowError
    if ($r.Code -ne 0) {
        Assert-Query (!$r.Output -and $r.Diagnostic.Contains('Network rates unavailable')) 'ETW unavailable status'
    } elseif ($suffix) {
        $data = $r.Output | ConvertFrom-Json
        Assert-Query ($data.returned -le 2 -and $null -ne $data.processes) 'network ranking'
    }
}
$reply = Invoke-Query '--mcp' -inputLine '{"jsonrpc":"2.0","id":9223372036854775809,"method":"ping"}'
Assert-Query ($reply.Output -match '"id"\s*:\s*9223372036854775809[,}]') 'exact JSON-RPC id'

# Assemble non-ASCII characters at runtime so Windows PowerShell 5.1 can read this script.
$unicode = [string][char]0x6D4B + [char]0x8BD5 + [char]0x6587 + [char]0x4EF6
foreach ($name in @('plain file', $unicode, ($unicode + ' ' + [char]::ConvertFromUtf32(0x1F642)))) {
    $file = Join-Path ([IO.Path]::GetTempPath()) ("ktm " + [guid]::NewGuid().ToString('N') + " $name.txt")
    $handle = [IO.File]::Open($file, 'CreateNew', 'ReadWrite', 'None')
    try {
        $data = (Invoke-Query ('--find-lock "' + $file + '" --json')).Output | ConvertFrom-Json
        Assert-Query ($data.file_path -ceq $file -and $data.locking_pids -contains $PID) 'UTF-8 lock path and owner'
    } finally {
        $handle.Dispose()
        [IO.File]::Delete($file)
    }
}
'CLI checks passed'
