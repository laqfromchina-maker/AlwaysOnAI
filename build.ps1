[CmdletBinding()]
param([switch]$Test,[switch]$Rebuild,[switch]$Live,[switch]$Bench,[switch]$Cert)
$ErrorActionPreference='Stop'
& "$PSScriptRoot\native\build.ps1" -Test:($Test -or $Cert) -Rebuild:$Rebuild -Live:$Live
if($Test){& "$PSScriptRoot\tests\native-loop.ps1"; & "$PSScriptRoot\tests\native-delegate.ps1"; & "$PSScriptRoot\tests\native-context.ps1"}
if($Cert){& "$PSScriptRoot\tests\native-cert.ps1"}
if($Bench){& "$PSScriptRoot\tests\native-ui.ps1"}
