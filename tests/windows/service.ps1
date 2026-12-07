# Creates a service with install.ps1's New-AgentService and checks what Windows stored.
# Run elevated, under both Windows PowerShell 5.1 and PowerShell 7: they pass native
# command arguments differently.
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot '..\..\packaging\windows\install.ps1'
$ast = [Management.Automation.Language.Parser]::ParseFile((Resolve-Path $script).Path, [ref]$null, [ref]$null)
$fn = $ast.Find({ param($n) $n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'New-AgentService' }, $true)
if (-not $fn) { throw 'install.ps1 has no New-AgentService' }
. ([scriptblock]::Create($fn.Extent.Text))

$name = 'LivePulserAgentTest'
$exe = Join-Path $env:ProgramFiles 'LivePulser Agent Test\livepulser-agent.exe'
$config = Join-Path $env:ProgramData 'LivePulser Test\agent.conf'
New-AgentService $name $exe $config "NT SERVICE\$name"
try {
    $reg = Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Services\$name"
    $want = "`"$exe`" --service --config `"$config`""
    if ($reg.ImagePath -ne $want) { throw "ImagePath is [$($reg.ImagePath)], want [$want]" }
    if ($reg.ObjectName -ne "NT SERVICE\$name") { throw "ObjectName is [$($reg.ObjectName)]" }
    if ($reg.Start -ne 2 -or $reg.DelayedAutostart -ne 1) { throw "Start is $($reg.Start), DelayedAutostart $($reg.DelayedAutostart)" }
    if ($reg.DisplayName -ne 'LivePulser Agent') { throw "DisplayName is [$($reg.DisplayName)]" }
    Write-Host "PowerShell $($PSVersionTable.PSVersion): $($reg.ImagePath)"
} finally {
    & sc.exe delete $name | Out-Null
}
