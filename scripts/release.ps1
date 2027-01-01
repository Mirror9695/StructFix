<#
.SYNOPSIS
    StructFix build, check, optional deploy and package script (ASCII-only for Windows PowerShell 5.1).

.DESCRIPTION
    - Must run in PowerShell (xmake -P in Git Bash misdetects mingw).
    - Default: xmake -y -> verify version/build output. Deployment only happens with -DeployDir.
    - -DeployDir <path>: copy structfix.dll / manifest.json / structfix.pdb into a mods\structfix directory
      and verify the deployed SHA-256 and manifest version. If Minecraft.Windows is still running it is
      terminated first (Stop-Process -Force) so the DLL can be replaced.
    - -Package (explicit approval): creates bin\structfix-<version>.zip importable in LeviLauncher
      (top-level manifest.json + structfix.dll only; no PDB / config / shots). Prints ZIP SHA-256,
      record it in CHANGELOG.md.
    - -Check: read-only consistency check (version sync in VERSION / xmake.lua / manifest.json /
      StructFixMod.cpp / README.md / CHANGELOG.md, release zip + recorded SHA-256 if present).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1
    powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Check
    powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -DeployDir "D:\MCBE\LeviLauncher\versions\Instances\1.26.60.05\mods\structfix"
    powershell -ExecutionPolicy Bypass -File .\scripts\release.ps1 -Package
#>
param(
    [string]$Version,     # optional: expected version, must match manifest.json
    [switch]$Package,     # optional: create release zip (default off; requires user approval)
    [switch]$NoBuild,     # optional: skip xmake -y, use current build output
    [switch]$Check,       # optional: read-only checks only, no build/deploy/package
    [string]$DeployDir = '' # optional: mods\structfix directory to deploy into (default: no deploy; stops a running game)
)

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }
$project = Split-Path -Parent $PSScriptRoot
$buildDir = Join-Path $project 'bin\structfix'
$binRoot = Join-Path $project 'bin'
$dst = $DeployDir

function Get-Sha256([string]$path) {
    return (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Get-Version([string]$path) {
    $m = Get-Content -LiteralPath $path -Raw -Encoding UTF8 | ConvertFrom-Json
    return [string]$m.version
}

function Get-VersionFile() {
    $vf = Join-Path $project 'VERSION'
    if (-not (Test-Path -LiteralPath $vf)) { return $null }
    return ((Get-Content -LiteralPath $vf -Raw -Encoding UTF8).Trim())
}

function Invoke-ConsistencyCheck([string]$expectedVer) {
    $problems = @()
    $warn = @()

    # 1) version sync: xmake.lua / StructFixMod.cpp / CHANGELOG.md / VERSION / README.md
    $xmake = Get-Content -LiteralPath (Join-Path $project 'xmake.lua') -Raw -Encoding UTF8
    if ($xmake -notmatch ('modVersion\s*=\s*"' + [regex]::Escape($expectedVer) + '"')) {
        $problems += "xmake.lua modVersion != $expectedVer"
    }
    $cpp = Get-Content -LiteralPath (Join-Path $project 'src\mod\StructFixMod.cpp') -Raw -Encoding UTF8
    $cppCount = ([regex]::Matches($cpp, [regex]::Escape($expectedVer))).Count
    if ($cppCount -lt 2) { $problems += "StructFixMod.cpp mentions $expectedVer only $cppCount time(s) (expect >= 2 load logs)" }
    $chg = Get-Content -LiteralPath (Join-Path $project 'CHANGELOG.md') -Raw -Encoding UTF8
    if ($chg -notmatch ('(?m)^##\s+' + [regex]::Escape($expectedVer) + '\b')) {
        $problems += "CHANGELOG.md has no top entry for $expectedVer"
    }
    $verFile = Get-VersionFile
    if (-not $verFile) { $problems += 'VERSION file missing' }
    elseif ($verFile -ne $expectedVer) { $problems += "VERSION file is '$verFile', expected $expectedVer" }
    $readme = Get-Content -LiteralPath (Join-Path $project 'README.md') -Raw -Encoding UTF8
    if ($readme -notmatch ('[\u7248\u672c][\uff1a:]\s*`' + [regex]::Escape($expectedVer) + '`')) {
        $problems += "README.md version line != $expectedVer"
    }

    # 2) bin root zip must be the current release (only one structfix-*.zip)
    $zips = @(Get-ChildItem -LiteralPath $binRoot -Filter 'structfix-*.zip' -File -ErrorAction SilentlyContinue)
    if ($zips.Count -eq 0) {
        $warn += 'bin root has no release zip yet (run with -Package after approval)'
    }
    elseif ($zips.Count -gt 1) {
        $problems += "bin root has $($zips.Count) zips (rule: only the current release zip)"
    }
    else {
        $zip = $zips[0]
        $wantName = "structfix-$expectedVer.zip"
        if ($zip.Name -ne $wantName) {
            $problems += "bin root zip is $($zip.Name), current version is $expectedVer (expected $wantName)"
        }
        else {
            $zipHash = Get-Sha256 $zip.FullName
            if ($chg -notmatch [regex]::Escape($zipHash)) {
                $problems += "zip SHA-256 $zipHash not recorded in CHANGELOG.md"
            }
            Add-Type -AssemblyName System.IO.Compression.FileSystem
            $za = [System.IO.Compression.ZipFile]::OpenRead($zip.FullName)
            try {
                $names = @($za.Entries | ForEach-Object { $_.FullName -replace '\\', '/' })
                if (($names -contains 'manifest.json') -eq $false -or ($names -contains 'structfix.dll') -eq $false) {
                    $problems += "zip $($zip.Name) missing top-level manifest.json or structfix.dll"
                }
                $extra = @($names | Where-Object { $_ -ne 'manifest.json' -and $_ -ne 'structfix.dll' })
                if ($extra.Count -gt 0) { $problems += "zip $($zip.Name) has extra entries: $($extra -join ', ')" }
                $me = $za.GetEntry('manifest.json')
                if ($me) {
                    $sr = New-Object System.IO.StreamReader($me.Open())
                    try { $zm = $sr.ReadToEnd() | ConvertFrom-Json } finally { $sr.Close() }
                    if ([string]$zm.version -ne $expectedVer) {
                        $problems += "zip manifest version is $($zm.version), expected $expectedVer"
                    }
                }
            }
            finally { $za.Dispose() }
        }
    }

    # 3) deployed PDB should not be older than the deployed DLL (advisory, only if a deploy dir exists)
    if ($dst) {
        $dstPdb = Join-Path $dst 'structfix.pdb'
        $dstDll = Join-Path $dst 'structfix.dll'
        if ((Test-Path -LiteralPath $dstPdb) -and (Test-Path -LiteralPath $dstDll)) {
            $pd = (Get-Item -LiteralPath $dstPdb).LastWriteTime
            $dd = (Get-Item -LiteralPath $dstDll).LastWriteTime
            if ($pd -lt $dd.AddSeconds(-2)) {
                $warn += "deployed structfix.pdb ($($pd.ToString('yyyy-MM-dd HH:mm'))) is older than deployed DLL ($($dd.ToString('yyyy-MM-dd HH:mm'))): symbols will not match"
            }
        }
    }

    Write-Host "[Check] expected version: $expectedVer"
    foreach ($w in $warn) { Write-Host "  WARN: $w" }
    if ($problems.Count -eq 0) {
        Write-Host '  OK: version sync, release zip and CHANGELOG hash are consistent.'
    }
    else {
        foreach ($p in $problems) { Write-Host "  FAIL: $p" }
        throw 'consistency check failed'
    }
    return $true
}

Set-Location -LiteralPath $project

if ($Check) {
    $vf = Get-VersionFile
    $ver = if ($vf) { $vf } else { Get-Version (Join-Path $buildDir 'manifest.json') }
    if ($Version -and $Version -ne $ver) { throw "version mismatch: expected $Version, current is $ver" }
    $null = Invoke-ConsistencyCheck $ver
    exit 0
}

# xmake invokes prelink.exe by bare name during linking; its package bin dir
# is not added to PATH by the xmake installer. Discover it from the xmake
# package cache so `release.ps1` works when run directly from PowerShell.
function Ensure-PrelinkInPath() {
    if (Get-Command prelink.exe -ErrorAction SilentlyContinue) { return }
    $pkgRoot = Join-Path $env:LOCALAPPDATA '.xmake\packages\p\prelink'
    if (-not (Test-Path -LiteralPath $pkgRoot)) { return }
    $exe = Get-ChildItem -LiteralPath $pkgRoot -Filter 'prelink.exe' -File -Recurse -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($exe) {
        $dir = Split-Path -Parent $exe.FullName
        $env:PATH = "$dir;$env:PATH"
        Write-Host "      Added prelink dir to PATH: $dir"
    }
}

if (-not $NoBuild) {
    Write-Host '[1/4] Building with xmake -y ...'
    if (-not (Get-Command xmake -ErrorAction SilentlyContinue)) { throw 'xmake not found in PATH' }
    Ensure-PrelinkInPath
    & xmake -y
    if ($LASTEXITCODE -ne 0) { throw "xmake failed with exit code $LASTEXITCODE" }
}

$srcDll = Join-Path $buildDir 'structfix.dll'
$srcManifest = Join-Path $buildDir 'manifest.json'
$srcPdb = Join-Path $buildDir 'structfix.pdb'
if (-not (Test-Path -LiteralPath $srcDll)) { throw "missing $srcDll" }
if (-not (Test-Path -LiteralPath $srcManifest)) { throw "missing $srcManifest" }

$ver = Get-Version $srcManifest
$verFile = Get-VersionFile
if ($verFile -and $verFile -ne $ver) {
    throw "VERSION file says '$verFile' but built manifest says '$ver': bump VERSION and rebuild"
}
if ($Version -and $Version -ne $ver) {
    throw "version mismatch: expected $Version, manifest is $ver"
}
$srcHash = Get-Sha256 $srcDll
Write-Host "[2/4] Version: $ver | DLL SHA256: $srcHash"

if ($dst) {
    $running = Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue
    if ($running) {
        Write-Host '      Minecraft.Windows is running: terminating it before deploy...'
        Stop-Process -Name 'Minecraft.Windows' -Force -ErrorAction SilentlyContinue
        # Poll until the terminated process is really gone (Wait-Process can race with teardown).
        $deadline = (Get-Date).AddSeconds(20)
        while ((Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue) -and ((Get-Date) -lt $deadline)) {
            Start-Sleep -Milliseconds 300
        }
        if (Get-Process -Name 'Minecraft.Windows' -ErrorAction SilentlyContinue) {
            throw 'Minecraft.Windows is still running; cannot deploy'
        }
        # Give the OS a moment to release file handles of the terminated process.
        Start-Sleep -Milliseconds 500
    }
    if (-not (Test-Path -LiteralPath $dst)) { New-Item -ItemType Directory -Path $dst -Force | Out-Null }

    # Copy with a short retry: the OS may take a moment to release the old DLL handle.
    function Copy-WithRetry([string]$from, [string]$to) {
        for ($i = 0; $i -lt 20; $i++) {
            try { Copy-Item -LiteralPath $from -Destination $to -Force; return } catch {
                if ($i -eq 19) { throw }
                Start-Sleep -Milliseconds 250
            }
        }
    }
    Copy-WithRetry $srcDll (Join-Path $dst 'structfix.dll')
    Copy-WithRetry $srcManifest (Join-Path $dst 'manifest.json')
    # Keep deployed PDB in sync with the DLL so stack traces match (not part of the release zip)
    if (Test-Path -LiteralPath $srcPdb) {
        Copy-WithRetry $srcPdb (Join-Path $dst 'structfix.pdb')
    }
    else {
        Write-Host "      WARN: $srcPdb not found; deployed PDB (if any) may not match the new DLL"
    }

    $dstHash = Get-Sha256 (Join-Path $dst 'structfix.dll')
    $dstVer = Get-Version (Join-Path $dst 'manifest.json')
    if ($dstHash -ne $srcHash -or $dstVer -ne $ver) {
        throw "deploy verification failed (hash $dstHash / version $dstVer)"
    }
    Write-Host "[3/4] Deployed to $dst | verified OK"
}
else {
    Write-Host '[3/4] Deploy skipped (pass -DeployDir <mods\structfix> to deploy).'
}

if ($Package) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zipName = "structfix-$ver.zip"
    $zipPath = Join-Path $binRoot $zipName
    # Stage only top-level manifest.json + structfix.dll (LeviLauncher importable mod zip; exclude .pdb/config)
    $stage = Join-Path $binRoot '.zip_stage'
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
    New-Item -ItemType Directory -Path $stage -Force | Out-Null
    Copy-Item -LiteralPath $srcManifest -Destination (Join-Path $stage 'manifest.json') -Force
    Copy-Item -LiteralPath $srcDll -Destination (Join-Path $stage 'structfix.dll') -Force
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    [System.IO.Compression.ZipFile]::CreateFromDirectory($stage, $zipPath, [System.IO.Compression.CompressionLevel]::Optimal, $false)
    Remove-Item -LiteralPath $stage -Recurse -Force

    # Move older release zips from bin root into bin\archive\<x.y.z>\versions\
    foreach ($old in (Get-ChildItem -LiteralPath $binRoot -Filter 'structfix-*.zip' -File)) {
        if ($old.Name -eq $zipName) { continue }
        $oldVer = $old.BaseName.Substring('structfix-'.Length)
        $xy = ($oldVer.Split('-')[0].Split('.')[0..2]) -join '.'
        $archiveDir = Join-Path $project "bin\archive\$xy\versions"
        if (-not (Test-Path -LiteralPath $archiveDir)) { New-Item -ItemType Directory -Path $archiveDir -Force | Out-Null }
        Move-Item -LiteralPath $old.FullName -Destination (Join-Path $archiveDir $old.Name) -Force
        Write-Host "      Archived old zip: $($old.Name) -> bin\archive\$xy\versions\"
    }
    Write-Host "[4/4] Packaged: $zipPath"
    Write-Host "      ZIP SHA256: $(Get-Sha256 $zipPath)  (record this line in CHANGELOG.md)"
}
else {
    Write-Host '[4/4] Packaging skipped (pass -Package only when the user approves).'
}
