# Downloads a file and keeps it only when its SHA-256 is the one named here: what is built with it is signed and released.
#   fetch.ps1 URL FILE SHA256
param([Parameter(Mandatory)][string]$Url, [Parameter(Mandatory)][string]$File, [Parameter(Mandatory)][string]$Sha256)
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'   # (Windows PowerShell draws its bar more slowly than it downloads)
foreach ($try in 1..6) {   # (a server turns a request away now and then)
    try { Invoke-WebRequest $Url -OutFile $File -UseBasicParsing; break } catch { if ($try -eq 6) { throw } }
    Start-Sleep -Seconds 10
}
$got = (Get-FileHash $File -Algorithm SHA256).Hash.ToLower()
if ($got -ne $Sha256) {
    Remove-Item $File
    throw "$(Split-Path $File -Leaf): sha256 $got is not the pinned $Sha256"
}
