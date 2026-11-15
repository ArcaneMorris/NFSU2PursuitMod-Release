# Dumps MW speed.exe disassembly for the given addresses: dumpasm.ps1 <out.txt> 0x... 0x...
param([string]$out, [Parameter(ValueFromRemainingArguments = $true)][string[]]$addrs)
$env:JAVA_HOME = "$env:USERPROFILE\Tools\jdk-21.0.12.1+1"
$here = $PSScriptRoot
& "$env:USERPROFILE\Tools\ghidra_12.1.4_PUBLIC\support\analyzeHeadless.bat" "$env:USERPROFILE\Tools\ghidra_projects" MW_speed -process speed.exe -noanalysis -readOnly -scriptPath $here -postScript DumpAsm.java (Join-Path $here $out) @addrs *> $null
Get-Content (Join-Path $here $out) | ForEach-Object { $_.Substring(0, [Math]::Min(80, $_.Length)) }
