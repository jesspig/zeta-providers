# Regenerates certs/ca-bundle.pem from the local machine root CA
# store. The bundle is embedded into the zeta_providers library at
# build time (see cmake/embed_pem.cmake); it contains public CA
# certificates only. Run from the repository root:
#   pwsh -File scripts/generate_ca_bundle.ps1
$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$outDir = Join-Path $repoRoot "certs"
$outFile = Join-Path $outDir "ca-bundle.pem"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$certs = Get-ChildItem Cert:\LocalMachine\Root
$builder = [System.Text.StringBuilder]::new()
$count = 0
foreach ($cert in $certs) {
  $bytes = $cert.Export([System.Security.Cryptography.X509Certificates.X509ContentType]::Cert)
  $base64 = [Convert]::ToBase64String($bytes)
  [void]$builder.AppendLine("-----BEGIN CERTIFICATE-----")
  for ($i = 0; $i -lt $base64.Length; $i += 64) {
    $len = [Math]::Min(64, $base64.Length - $i)
    [void]$builder.AppendLine($base64.Substring($i, $len))
  }
  [void]$builder.AppendLine("-----END CERTIFICATE-----")
  $count++
}
[IO.File]::WriteAllText($outFile, $builder.ToString())
Write-Output "wrote $count certificates to $outFile"