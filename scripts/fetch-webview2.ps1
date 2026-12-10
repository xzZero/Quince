# Fetches the pinned Microsoft.Web.WebView2 SDK and extracts it to -Destination.
# Exits non-zero on download failure or SHA-256 mismatch.
param([string]$Destination = (Join-Path (Split-Path $PSScriptRoot -Parent) 'third_party/webview2'))
$ErrorActionPreference = 'Stop'
$Version = '1.0.4370.26'
# Verified 2026-12-06 against the NuGet catalog packageHash (SHA-512, 6y+vmgBD...W5FZ5w==).
$ExpectedSha256 = '1c0dacac84b70109b3fd42f90c53a0ba942abc3a87590d7a4e0ccd86e4a06cf4'
$Url = "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/$Version/microsoft.web.webview2.$Version.nupkg"

$tmp = Join-Path ([IO.Path]::GetTempPath()) "webview2-$([guid]::NewGuid()).zip"
try {
    Invoke-WebRequest -Uri $Url -OutFile $tmp
    $actual = (Get-FileHash -LiteralPath $tmp -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $ExpectedSha256) {
        Write-Error "WebView2 SHA-256 mismatch: expected $ExpectedSha256, got $actual"
        exit 1
    }
    if (Test-Path -LiteralPath $Destination) { Remove-Item -LiteralPath $Destination -Recurse -Force }
    Expand-Archive -LiteralPath $tmp -DestinationPath $Destination
    Write-Host "WebView2 $Version extracted to $Destination"
} finally {
    Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
}
