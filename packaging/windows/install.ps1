#Requires -RunAsAdministrator
<#
.SYNOPSIS
Installs livepulser-agent as a Windows service running under its own virtual account.

.EXAMPLE
.\install.ps1 -MonitorId 00000000-0000-4000-8000-000000000000

Running it again upgrades the agent. Press Enter at the key prompt to keep the current key.
A new installation first shows a chooser for the disk and the network adapter to report
(or Overall: all of them as one); -Choose shows it on an upgrade too, and -Disk and
-Network choose without it. The dashboard can change the choice later.
#>
param(
    [Parameter(Mandatory = $true)][string]$MonitorId,
    [string]$Endpoint = 'https://rs.livepulser.com',
    [string]$Binary = (Join-Path $PSScriptRoot 'livepulser-agent.exe'),
    [string]$Disk,
    [string]$Network,
    [switch]$Choose
)

$ErrorActionPreference = 'Stop'
$Service = 'LivePulserAgent'
$Account = "NT SERVICE\$Service"
$InstallDir = Join-Path $env:ProgramFiles 'LivePulser Agent'
$DataDir = Join-Path $env:ProgramData 'LivePulser'
$StateDir = Join-Path $DataDir 'state'
$Config = Join-Path $DataDir 'agent.conf'
$KeyFile = Join-Path $DataDir 'api-key'
$Exe = Join-Path $InstallDir 'livepulser-agent.exe'
$Utf8 = New-Object System.Text.UTF8Encoding $false
# The choice file's path reaches the agent as an ANSI argument: a profile folder named
# outside the code page (the usual %TEMP%) would not open, the Windows folder always does.
$ChoiceDir = Join-Path $env:SystemRoot 'Temp'

# Creates the service. The service command line holds quoted paths, and Windows
# PowerShell 5.1 doesn't escape quotes inside a native command's arguments, so passed
# as one argument it reaches sc.exe split at the first space (sc.exe exits with 1639).
# ProcessStartInfo.Arguments hands the command line to sc.exe exactly as written.
function New-AgentService([string]$Name, [string]$Exe, [string]$Config, [string]$Account) {
    $bin = "\`"$Exe\`" --service --config \`"$Config\`""
    $psi = New-Object Diagnostics.ProcessStartInfo 'sc.exe', "create $Name binPath= `"$bin`" start= delayed-auto obj= `"$Account`" DisplayName= `"LivePulser Agent`""
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $p = [Diagnostics.Process]::Start($psi)
    $out = $p.StandardOutput.ReadToEnd()
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) { throw "sc.exe create failed ($($p.ExitCode)): $($out.Trim())" }
}

if ($MonitorId -notmatch '^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$') {
    throw 'MonitorId must be the monitor UUID shown in the dashboard.'
}
if (-not (Test-Path $Binary)) { throw "Binary not found: $Binary" }
if ($Choose -and ($Disk -or $Network)) { throw 'Use -Choose or -Disk/-Network, not both.' }
if ("$Disk$Network" -match '[\x00-\x1f\x7f]') { throw '-Disk and -Network cannot contain control characters.' }

# The current key is only worth keeping for the same monitor.
$installedId = $null
if (Test-Path $Config) {
    $m = Select-String -Path $Config -Pattern '^\s*monitor_id\s*=\s*(\S+)' | Select-Object -Last 1
    if ($m) { $installedId = $m.Matches[0].Groups[1].Value }
}
$keepKey = (Test-Path $KeyFile) -and ((Get-Item $KeyFile).Length -gt 0) -and ($installedId -eq $MonitorId)

# The disk and network chooser: before the key, on a new installation or with -Choose.
# The choice travels in a file, never as a native argument: Windows PowerShell 5.1
# would mangle a quoted path that ends in a backslash, such as "D:\My Disk\".
$interactive = [Environment]::UserInteractive -and -not [Console]::IsInputRedirected
if ($Choose -and -not $interactive) { throw '-Choose needs an interactive console (or pass -Disk and -Network).' }
$choiceFile = $null
$choiceTemp = Join-Path $ChoiceDir ('livepulser-choice-' + [Guid]::NewGuid().ToString('N'))
try {
    if ($Choose -or ($interactive -and -not $keepKey -and -not $Disk -and -not $Network)) {
        $choiceFile = $choiceTemp
        # On an upgrade the list starts on what the server measures now, so going through
        # it with Enter changes nothing. --choose reads the current choice from the file.
        if ($keepKey -and (Test-Path $Config)) {
            $now = @()
            try {
                $ErrorActionPreference = 'Continue'
                $now = @(& $Binary --config $Config --check 2>$null)
                if ($LASTEXITCODE -ne 0) { $now = @() }
            } catch { $now = @() } finally { $ErrorActionPreference = 'Stop' }
            $cur = @()
            foreach ($l in $now) {
                if ($l -like 'disk path overall *') { $cur += 'disk=overall' }
                elseif ($l -match '^disk path (.+)$' -and $Matches[1] -ne '(invalid)') { $cur += "disk=$($Matches[1])" }
                elseif ($l -like 'network interface overall *') { $cur += 'network=overall' }
                elseif ($l -eq 'network interface (default route)') { $cur += 'network=auto' }
                elseif ($l -match '^network interface (.+)$' -and $Matches[1] -ne '(invalid)') { $cur += "network=$($Matches[1])" }
            }
            if ($cur.Count -gt 0) { [IO.File]::WriteAllText($choiceFile, (($cur -join "`n") + "`n"), $Utf8) }
        }
        & $Binary --choose --choice-file $choiceFile
        $rc = $LASTEXITCODE
        if ($rc -eq 2 -or $rc -eq 130) {
            throw 'Cancelled. Nothing was changed.'
        } elseif ($rc -ne 0) {
            if ($Choose) { throw "The disk and network chooser could not start (exit code $rc). Nothing was changed." }
            Write-Warning 'The disk and network chooser could not start; the agent reports C:\ and the default network adapter. Change them in the dashboard.'
            $choiceFile = $null
        }
    } elseif ($Disk -or $Network) {
        $choiceFile = $choiceTemp
        $lines = @()
        if ($Disk) { $lines += "disk=$Disk" }
        if ($Network) { $lines += "network=$Network" }
        [IO.File]::WriteAllText($choiceFile, (($lines -join "`n") + "`n"), $Utf8)
    }

    $prompt = if ($keepKey) { 'Resource monitor API key (press Enter to keep the current key)' } else { 'Resource monitor API key' }
    $secure = Read-Host $prompt -AsSecureString
    $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
    try { $key = [Runtime.InteropServices.Marshal]::PtrToStringBSTR($bstr).Trim() }
    finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr) }
    if ($key -eq '' -and $keepKey) {
        $key = $null
        Write-Host 'Keeping the current API key.'
    } elseif ($key -notmatch '^[A-Za-z0-9_-]{43}$') {
        throw 'That does not look like a resource monitor API key.'
    }

    if (Get-Service $Service -ErrorAction SilentlyContinue) {
        Stop-Service $Service -ErrorAction SilentlyContinue
    } else {
        New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
        New-AgentService $Service $Exe $Config $Account
        & sc.exe description $Service 'Reports server resource usage to LivePulser.' | Out-Null
        & sc.exe sidtype $Service unrestricted | Out-Null
        & sc.exe failure $Service reset= 86400 actions= restart/30000/restart/60000/restart/300000 | Out-Null
    }

    New-Item -ItemType Directory -Force -Path $InstallDir, $DataDir, $StateDir | Out-Null
    Copy-Item -Force $Binary $Exe

    & icacls.exe $DataDir /inheritance:r /grant:r 'SYSTEM:(OI)(CI)F' 'Administrators:(OI)(CI)F' "${Account}:(RX)" | Out-Null
    if (Test-Path $Config) {
        # Keep everything else in the file; point it at this monitor and endpoint.
        $lines = [IO.File]::ReadAllLines($Config) | Where-Object { $_ -notmatch '^\s*(monitor_id|endpoint)\s*=' }
        $lines = @("endpoint=$Endpoint", "monitor_id=$MonitorId") + $lines
        [IO.File]::WriteAllText($Config, (($lines -join "`r`n") + "`r`n"), $Utf8)
    } else {
        [IO.File]::WriteAllText($Config, "endpoint=$Endpoint`r`nmonitor_id=$MonitorId`r`napi_key_file=$KeyFile`r`nstate_dir=$StateDir`r`n", $Utf8)
    }
    if ($key) { [IO.File]::WriteAllText($KeyFile, "$key`r`n", $Utf8) }
    $key = $null
    & icacls.exe $Config /grant "${Account}:(R)" | Out-Null
    & icacls.exe $KeyFile /grant "${Account}:(R)" | Out-Null
    & icacls.exe $StateDir /grant "${Account}:(OI)(CI)M" | Out-Null

    & $Exe --config $Config --check
    if ($LASTEXITCODE -ne 0) { throw "Configuration check failed (exit code $LASTEXITCODE); the service was not started." }

    # Saved like a dashboard edit, before the service starts. A refusal leaves the installation alone.
    if ($choiceFile) {
        Write-Host '==> Saving the disk and network choice'
        & $Exe --config $Config --save-choice --choice-file $choiceFile
        if ($LASTEXITCODE -ne 0) { Write-Warning "The disk and network choice was not saved (exit code $LASTEXITCODE)." }
    }

    Start-Service $Service
    Write-Host "LivePulser Agent is running. Logs: $(Join-Path $StateDir 'agent.log')"
} finally {
    # Also when the key prompt or the check stops the installation.
    Remove-Item -Force $choiceTemp -ErrorAction SilentlyContinue
}
