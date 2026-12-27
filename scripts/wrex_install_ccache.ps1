# Install a pinned Windows x64 ccache release without Git Bash or unzip.
# SHA-256 independently recorded in Chocolatey's v4.13.6 package verification:
# https://gist.github.com/choco-bot/9bc0a8d1b6d626c57e3bebbab566b75e
$ErrorActionPreference = 'Stop'
$version = '4.13.6'
$expectedHash = '3d7cebb05850ad704e197b3f1d3f0f924ab6c9fdfc561578e146184fe9d89380'
if (-not $env:RUNNER_TEMP -or -not $env:GITHUB_PATH -or -not $env:GITHUB_ENV) {
    throw 'This installer is intended for a GitHub Actions Windows runner.'
}
$root = Join-Path $env:RUNNER_TEMP "wrex-ccache-$version-$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Path $root | Out-Null
$archive = Join-Path $root "ccache-$version-windows-x86_64.zip"
$url = "https://github.com/ccache/ccache/releases/download/v$version/ccache-$version-windows-x86_64.zip"
Invoke-WebRequest -Uri $url -OutFile $archive
$actualHash = (Get-FileHash $archive -Algorithm SHA256).Hash.ToLowerInvariant()
if ($actualHash -ne $expectedHash) {
    throw "ccache archive SHA-256 mismatch: $actualHash"
}
$destination = Join-Path $root 'bin'
Expand-Archive -LiteralPath $archive -DestinationPath $destination
$executables = @(Get-ChildItem -LiteralPath $destination -Recurse -File -Filter 'ccache.exe')
if ($executables.Count -ne 1) {
    throw "Expected exactly one ccache.exe, found $($executables.Count)."
}
$exe = $executables[0]
$reported = & $exe.FullName --version
if ($LASTEXITCODE -ne 0 -or (@($reported)[0]).Trim() -ne "ccache version $version") {
    throw "Unexpected ccache version: $reported"
}
$reported | Write-Host
Write-Host "Verified archive SHA-256: $actualHash"
Write-Host "Executable SHA-256: $((Get-FileHash $exe.FullName -Algorithm SHA256).Hash.ToLowerInvariant())"
$exe.Directory.FullName | Out-File -Append -Encoding utf8 $env:GITHUB_PATH
"WREX_CCACHE_EXE=$($exe.FullName)" | Out-File -Append -Encoding utf8 $env:GITHUB_ENV
