param(
    [string]$Manifest = (Join-Path (Split-Path -Parent $PSScriptRoot) 'tools\daily_corpus_sources.json'),
    [string]$RawDirectory = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build\daily-corpus-evaluation\corpus\raw'),
    [switch]$UpdateLock
)

$ErrorActionPreference = 'Stop'
$sources = Get-Content -LiteralPath $Manifest -Raw -Encoding utf8 | ConvertFrom-Json
New-Item -ItemType Directory -Force -Path $RawDirectory | Out-Null
foreach ($source in $sources.documents) {
    $uri = [uri]$source.url
    if ($uri.Scheme -ne 'https' -or $uri.Host -notin @('www.maff.go.jp', 'www.mhlw.go.jp', 'www.jma.go.jp')) {
        throw "Unexpected source: $uri"
    }
    $filename = $source.cache_filename
    if ([IO.Path]::GetFileName($filename) -ne $filename) { throw 'Invalid cache filename' }
    $destination = Join-Path $RawDirectory $filename
    if (-not (Test-Path -LiteralPath $destination)) {
        $response = Invoke-WebRequest -Uri $uri -TimeoutSec 30 -MaximumRedirection 0
        if ($response.StatusCode -ne 200 -or $response.RawContentLength -lt 100 -or $response.RawContentLength -gt 2000000) {
            throw "Unexpected response for $uri"
        }
        [IO.File]::WriteAllBytes($destination, $response.RawContentStream.ToArray())
    }
    $digest = (Get-FileHash -LiteralPath $destination -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($source.sha256 -ne $digest -and -not $UpdateLock) { throw "SHA-256 mismatch: $filename" }
    $source | Add-Member -NotePropertyName sha256 -NotePropertyValue $digest -Force
    Write-Output "$filename $digest"
}
if ($UpdateLock) {
    $json = ($sources | ConvertTo-Json -Depth 20).Replace("`r`n", "`n") + "`n"
    [IO.File]::WriteAllText($Manifest, $json, [Text.UTF8Encoding]::new($false))
}
