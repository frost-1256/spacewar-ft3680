# Build + sign in one go. Run INSIDE the EWDK shell (after LaunchBuildEnv):
#   powershell -ExecutionPolicy Bypass -File build_and_sign.ps1
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
$pkg = "$PSScriptRoot\ARM64\Release"
$kit = if ($env:EWDK) { "$env:EWDK\Program Files\Windows Kits\10\bin\10.0.28000.0" } else { 'H:\Program Files\Windows Kits\10\bin\10.0.28000.0' }
$signtool = "$kit\x64\signtool.exe"
$inf2cat  = "$kit\x86\inf2cat.exe"

Write-Host '=== BUILD ==='
& msbuild FT3680Touch.vcxproj /t:Rebuild /p:Configuration=Release /p:Platform=ARM64 /p:SignMode=Off /p:LinkIntegrityCheck=false /v:minimal
if ($LASTEXITCODE -ne 0) { throw 'build failed' }

Write-Host '=== SIGN ==='
if ($env:CERT) {
    & $signtool sign /fd sha256 /s My /sha1 $env:CERT "$pkg\FT3680Touch.sys"
} else {
    $cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq 'CN=spacewar test' } | Select-Object -First 1
    if (-not $cert) {
        $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=spacewar test' `
            -CertStoreLocation Cert:\CurrentUser\My -NotAfter (Get-Date).AddYears(5)
    }
    & $signtool sign /fd sha256 /s My /n 'spacewar test' "$pkg\FT3680Touch.sys"
}
if ($LASTEXITCODE -ne 0) { throw 'signtool failed' }

Remove-Item "$pkg\FT3680Touch.cat" -ErrorAction SilentlyContinue
& $inf2cat /driver:$pkg /os:10_NI_ARM64 /uselocaltime
if ($LASTEXITCODE -ne 0) { throw 'inf2cat failed' }
if ($env:CERT) {
    & $signtool sign /fd sha256 /s My /sha1 $env:CERT "$pkg\FT3680Touch.cat"
} else {
    & $signtool sign /fd sha256 /s My /n 'spacewar test' "$pkg\FT3680Touch.cat"
}
if ($LASTEXITCODE -ne 0) { throw 'signtool failed on .cat' }
if (Test-Path "$pkg\FT3680Touch") {
    Copy-Item -LiteralPath "$pkg\FT3680Touch.sys","$pkg\FT3680Touch.cat","$pkg\FT3680Touch.inf" -Destination "$pkg\FT3680Touch" -Force
}

$f = Get-Item "$pkg\FT3680Touch.sys"
Write-Host ("DONE: signed .sys = {0} bytes ({1})" -f $f.Length, $f.LastWriteTime)
Write-Host 'Next: copy_driver.bat (admin), then boot.'
