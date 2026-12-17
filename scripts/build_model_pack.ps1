<#
.SYNOPSIS
    Packages Apollo Offline AI Models (Gemma 4 GGUF + ACE-Step v1) for R2 CDN delivery.

.DESCRIPTION
    Discovers local Gemma 4 GGUF checkpoints and ACE-Step v1 neural stem weights
    (~/.apollo/models/ace-step-v1 + discovered *.gguf models), packages them into
    a ZIP64 archive (dist\release\Apollo-Offline-Models-v<Version>.zip, or optional
    2 GB split parts), and emits model_pack_manifest.json with exact relative POSIX
    paths, byte sizes, and SHA-256 checksums for Cloudflare R2 (apollo-downloads)
    upload and resumable in-app verification.

.PARAMETER Version
    Semantic model pack version (default: "1.0.0").

.PARAMETER SourceDir
    Optional single source directory containing model files to package (preserves exact
    relative paths; ideal for custom packs and fast automated tests without copying 8.3 GB).

.PARAMETER OutputDir
    Output directory for zip archive(s), .sha256 file, and model_pack_manifest.json
    (defaults to <RepoRoot>\dist\release).

.PARAMETER RepoRoot
    Repository root directory (defaults to parent of scripts\).

.PARAMETER AceStepDir
    Optional explicit path to ACE-Step v1 checkpoint folder
    (defaults to ~/.apollo/models/ace-step-v1 when -SourceDir is not provided).

.PARAMETER GgufSearchDirs
    Optional list of directories searched for *.gguf model files when -SourceDir is not provided
    (defaults to ~/.apollo/models and <RepoRoot>\models).

.PARAMETER SplitPartSizeBytes
    Optional split part size in bytes (0 = single monolithic ZIP64 archive; e.g. 2147483648
    for 2 GiB parts named Apollo-Offline-Models-v<Version>.zip.part001, .part002, ...).

.PARAMETER KeepUnSplitArchive
    When -SplitPartSizeBytes > 0, keeps the monolithic .zip alongside the split .partNNN files.

.PARAMETER R2Bucket
    Target Cloudflare R2 bucket name recorded in model_pack_manifest.json (default: "apollo-downloads").

.PARAMETER DryRun
    Discovers model files, validates exclusions, and prints a packaging summary without
    writing zip archives or modifying release manifests.
#>
[CmdletBinding()]
param(
    [string]$Version = '1.0.0',
    [string]$SourceDir = '',
    [string]$OutputDir = '',
    [string]$RepoRoot = '',
    [string]$AceStepDir = '',
    [string[]]$GgufSearchDirs = @(),
    [long]$SplitPartSizeBytes = 0,
    [switch]$KeepUnSplitArchive,
    [string]$R2Bucket = 'apollo-downloads',
    [switch]$DryRun
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = Split-Path -Parent $PSScriptRoot
}

if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+([\-+][0-9A-Za-z\.\-]+)?$') {
    throw "Invalid -Version '$Version'. Expected semantic version like '1.0.0'."
}
if ($SplitPartSizeBytes -lt 0) {
    throw "-SplitPartSizeBytes must be >= 0 (received $SplitPartSizeBytes)."
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$resolvedRepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $resolvedRepoRoot 'dist\release'
}

$buildTimestampUtc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')

$ExcludedDirNames = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($d in @('.cache', '__pycache__', '.git', '.venv', '.pytest_cache', '.mypy_cache', '.ruff_cache')) {
    [void]$ExcludedDirNames.Add($d)
}

$ExcludedExtensions = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($e in @('.tmp', '.part', '.pyc', '.pyo', '.lock', '.metadata', '.log')) {
    [void]$ExcludedExtensions.Add($e)
}

$StoreOnlyExtensions = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($e in @('.safetensors', '.gguf', '.bin', '.pt', '.pth', '.ckpt', '.onnx', '.zip', '.gz', '.zst')) {
    [void]$StoreOnlyExtensions.Add($e)
}

function Write-Utf8NoBom {
    param(
        [Parameter(Mandatory = $true)][string]$Path,
        [Parameter(Mandatory = $true)][string]$Content
    )
    $parent = Split-Path -Parent $Path
    if ($parent -and -not (Test-Path -LiteralPath $parent)) {
        New-Item -ItemType Directory -Path $parent -Force | Out-Null
    }
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText($Path, $Content, $utf8NoBom)
}

function Convert-BytesToHexLower {
    param([Parameter(Mandatory = $true)][byte[]]$Bytes)
    return ([System.BitConverter]::ToString($Bytes) -replace '-', '').ToLowerInvariant()
}

function Get-ComponentInfo {
    param([Parameter(Mandatory = $true)][string]$RelativePosixPath)
    $lower = $RelativePosixPath.ToLowerInvariant()
    if ($lower.StartsWith('ace-step-v1/')) {
        return @{ Id = 'ace-step-v1'; Kind = 'neural_stems' }
    }
    if ($lower.EndsWith('.gguf')) {
        if ($lower -match 'gemma') {
            return @{ Id = 'gemma-4-gguf'; Kind = 'local_llm' }
        }
        return @{ Id = 'local-gguf'; Kind = 'local_llm' }
    }
    return @{ Id = 'offline-models'; Kind = 'model_asset' }
}

function Add-FilteredDirectoryEntries {
    param(
        [Parameter(Mandatory = $true)][string]$RootDir,
        [AllowEmptyString()][string]$ArchivePrefix = '',
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.List[object]]$Sink,
        [Parameter(Mandatory = $true)][AllowEmptyCollection()][System.Collections.Generic.HashSet[string]]$SeenRelPaths
    )

    if (-not (Test-Path -LiteralPath $RootDir -PathType Container)) {
        return
    }

    $resolvedRoot = (Resolve-Path -LiteralPath $RootDir).Path
    $queue = New-Object 'System.Collections.Generic.Queue[string]'
    $queue.Enqueue($resolvedRoot)

    while ($queue.Count -gt 0) {
        $current = $queue.Dequeue()
        foreach ($entry in Get-ChildItem -LiteralPath $current -Force) {
            if ($entry.PSIsContainer) {
                if (-not $ExcludedDirNames.Contains($entry.Name)) {
                    $queue.Enqueue($entry.FullName)
                }
                continue
            }

            if ($ExcludedExtensions.Contains($entry.Extension)) {
                continue
            }

            $relInside = $entry.FullName.Substring($resolvedRoot.Length).TrimStart('\', '/')
            $relPosix = ($relInside -replace '\\', '/')
            if (-not [string]::IsNullOrWhiteSpace($ArchivePrefix)) {
                $relPosix = "$($ArchivePrefix.TrimEnd('/'))/$relPosix"
            }

            if ($SeenRelPaths.Add($relPosix)) {
                $comp = Get-ComponentInfo -RelativePosixPath $relPosix
                $Sink.Add([PSCustomObject]@{
                    SourcePath  = $entry.FullName
                    ArchivePath = $relPosix
                    Bytes       = [long]$entry.Length
                    Extension   = $entry.Extension
                    ComponentId = $comp.Id
                    ComponentKind = $comp.Kind
                })
            }
        }
    }
}

function Discover-ModelPackEntries {
    $discovered = New-Object 'System.Collections.Generic.List[object]'
    $seen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)

    if (-not [string]::IsNullOrWhiteSpace($SourceDir)) {
        if (-not (Test-Path -LiteralPath $SourceDir -PathType Container)) {
            throw "Specified -SourceDir does not exist: $SourceDir"
        }
        Add-FilteredDirectoryEntries -RootDir $SourceDir -ArchivePrefix '' -Sink $discovered -SeenRelPaths $seen
    }
    else {
        $homeApolloModels = Join-Path $env:USERPROFILE '.apollo\models'
        $effectiveAceStep = if ([string]::IsNullOrWhiteSpace($AceStepDir)) {
            Join-Path $homeApolloModels 'ace-step-v1'
        }
        else {
            $AceStepDir
        }

        if (Test-Path -LiteralPath $effectiveAceStep -PathType Container) {
            Add-FilteredDirectoryEntries -RootDir $effectiveAceStep -ArchivePrefix 'ace-step-v1' -Sink $discovered -SeenRelPaths $seen
        }

        $effectiveGgufDirs = if ($GgufSearchDirs.Count -gt 0) {
            $GgufSearchDirs
        }
        else {
            @(
                $homeApolloModels,
                (Join-Path $resolvedRepoRoot 'models')
            )
        }

        foreach ($gDir in $effectiveGgufDirs) {
            if ([string]::IsNullOrWhiteSpace($gDir) -or -not (Test-Path -LiteralPath $gDir -PathType Container)) {
                continue
            }
            foreach ($gguf in Get-ChildItem -LiteralPath $gDir -Filter '*.gguf' -File -ErrorAction SilentlyContinue) {
                $relPosix = $gguf.Name
                if ($seen.Add($relPosix)) {
                    $comp = Get-ComponentInfo -RelativePosixPath $relPosix
                    $discovered.Add([PSCustomObject]@{
                        SourcePath    = $gguf.FullName
                        ArchivePath   = $relPosix
                        Bytes         = [long]$gguf.Length
                        Extension     = $gguf.Extension
                        ComponentId   = $comp.Id
                        ComponentKind = $comp.Kind
                    })
                }
            }
        }
    }

    return @($discovered | Sort-Object ArchivePath)
}

function Split-ArchiveFile {
    param(
        [Parameter(Mandatory = $true)][string]$ArchivePath,
        [Parameter(Mandatory = $true)][long]$PartSizeBytes
    )

    $baseName = Split-Path -Leaf $ArchivePath
    $parentDir = Split-Path -Parent $ArchivePath
    $parts = New-Object 'System.Collections.Generic.List[object]'
    $bufferSize = 4 * 1024 * 1024
    $buffer = New-Object byte[] $bufferSize

    $inStream = [System.IO.File]::OpenRead($ArchivePath)
    try {
        $partIndex = 0
        while ($inStream.Position -lt $inStream.Length) {
            $partIndex++
            $partFileName = "{0}.part{1:D3}" -f $baseName, $partIndex
            $partFullPath = Join-Path $parentDir $partFileName
            $hasher = [System.Security.Cryptography.IncrementalHash]::CreateHash([System.Security.Cryptography.HashAlgorithmName]::SHA256)
            [long]$partWritten = 0

            $outStream = [System.IO.File]::Create($partFullPath)
            try {
                while ($partWritten -lt $PartSizeBytes) {
                    $remaining = $PartSizeBytes - $partWritten
                    $toRead = [int][Math]::Min([long]$bufferSize, $remaining)
                    $read = $inStream.Read($buffer, 0, $toRead)
                    if ($read -le 0) {
                        break
                    }
                    $outStream.Write($buffer, 0, $read)
                    $hasher.AppendData($buffer, 0, $read)
                    $partWritten += $read
                }
            }
            finally {
                $outStream.Dispose()
            }

            $partHash = Convert-BytesToHexLower -Bytes $hasher.GetHashAndReset()
            $hasher.Dispose()

            $parts.Add([ordered]@{
                index    = $partIndex
                filename = $partFileName
                bytes    = $partWritten
                sha256   = $partHash
            })
        }
    }
    finally {
        $inStream.Dispose()
    }

    return @($parts.ToArray())
}

# =============================================================================
# Step 1: Discover model pack files
# =============================================================================
Write-Host "============================================================================="
Write-Host " Apollo Offline Model Pack Builder (v$Version)"
Write-Host "============================================================================="

$entries = @(Discover-ModelPackEntries)
if ($entries.Count -eq 0) {
    throw 'No offline model files discovered. Populate ~/.apollo/models/ace-step-v1 or models/*.gguf, or specify -SourceDir.'
}

[long]$totalPayloadBytes = 0
$componentStats = @{}
foreach ($e in $entries) {
    $totalPayloadBytes += [long]$e.Bytes
    if (-not $componentStats.ContainsKey($e.ComponentId)) {
        $componentStats[$e.ComponentId] = @{
            id          = $e.ComponentId
            kind        = $e.ComponentKind
            file_count  = 0
            total_bytes = [long]0
        }
    }
    $componentStats[$e.ComponentId].file_count++
    $componentStats[$e.ComponentId].total_bytes += [long]$e.Bytes
}

$archiveFileName = "Apollo-Offline-Models-v$Version.zip"
$archiveFullPath = Join-Path $OutputDir $archiveFileName
$manifestFullPath = Join-Path $OutputDir 'model_pack_manifest.json'
$sha256FullPath = "$archiveFullPath.sha256"

$totalGb = [Math]::Round($totalPayloadBytes / 1GB, 3)
Write-Host "[Model Pack] Discovered $($entries.Count) files ($totalPayloadBytes bytes / $totalGb GB):"
foreach ($cid in ($componentStats.Keys | Sort-Object)) {
    $c = $componentStats[$cid]
    $cMb = [Math]::Round($c.total_bytes / 1MB, 2)
    Write-Host ("  - {0} ({1}): {2} files, {3} MB" -f $c.id, $c.kind, $c.file_count, $cMb)
}

if ($DryRun) {
    Write-Host "[Model Pack] -DryRun enabled: no archives or manifests written."
    Write-Host "[Model Pack] Planned archive:  $archiveFullPath"
    Write-Host "[Model Pack] Planned manifest: $manifestFullPath"
    if ($SplitPartSizeBytes -gt 0) {
        $plannedParts = [Math]::Ceiling([double]$totalPayloadBytes / [double]$SplitPartSizeBytes)
        Write-Host "[Model Pack] Planned split:    $plannedParts part(s) of max $SplitPartSizeBytes bytes"
    }
    return
}

# =============================================================================
# Step 2: Stream files into ZIP64 archive while hashing each file in single pass
# =============================================================================
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null

# Clean any stale archive or split parts from an earlier run of the same version
if (Test-Path -LiteralPath $archiveFullPath) {
    Remove-Item -LiteralPath $archiveFullPath -Force
}
Get-ChildItem -LiteralPath $OutputDir -Filter "$archiveFileName.part*" -File -ErrorAction SilentlyContinue |
    Remove-Item -Force

$fileManifestEntries = New-Object 'System.Collections.Generic.List[object]'
$chunkSize = 4 * 1024 * 1024
$chunkBuffer = New-Object byte[] $chunkSize

Write-Host "[Model Pack] Creating ZIP64 archive: $archiveFullPath"
$zipFileStream = [System.IO.File]::Create($archiveFullPath)
$zipArchive = New-Object System.IO.Compression.ZipArchive($zipFileStream, [System.IO.Compression.ZipArchiveMode]::Create, $false)

try {
    foreach ($entry in $entries) {
        $compLevel = if ($StoreOnlyExtensions.Contains($entry.Extension)) {
            [System.IO.Compression.CompressionLevel]::NoCompression
        }
        else {
            [System.IO.Compression.CompressionLevel]::Optimal
        }

        $zipEntry = $zipArchive.CreateEntry($entry.ArchivePath, $compLevel)
        $hasher = [System.Security.Cryptography.IncrementalHash]::CreateHash([System.Security.Cryptography.HashAlgorithmName]::SHA256)
        [long]$copiedBytes = 0

        $srcStream = [System.IO.File]::OpenRead($entry.SourcePath)
        $dstStream = $zipEntry.Open()
        try {
            while ($true) {
                $bytesRead = $srcStream.Read($chunkBuffer, 0, $chunkSize)
                if ($bytesRead -le 0) {
                    break
                }
                $dstStream.Write($chunkBuffer, 0, $bytesRead)
                $hasher.AppendData($chunkBuffer, 0, $bytesRead)
                $copiedBytes += $bytesRead
            }
        }
        finally {
            $dstStream.Dispose()
            $srcStream.Dispose()
        }

        $fileSha256 = Convert-BytesToHexLower -Bytes $hasher.GetHashAndReset()
        $hasher.Dispose()

        $fileManifestEntries.Add([ordered]@{
            path      = $entry.ArchivePath
            component = $entry.ComponentId
            bytes     = $copiedBytes
            sha256    = $fileSha256
        })
    }
}
finally {
    $zipArchive.Dispose()
    $zipFileStream.Dispose()
}

# =============================================================================
# Step 3: Hash archive + optional 2 GB split parts for R2 resumable delivery
# =============================================================================
$archiveItem = Get-Item -LiteralPath $archiveFullPath
$archiveBytes = [long]$archiveItem.Length
$archiveSha256 = (Get-FileHash -LiteralPath $archiveFullPath -Algorithm SHA256).Hash.ToLowerInvariant()

$isSplit = $false
$partEntries = @()
$sha256Lines = New-Object 'System.Collections.Generic.List[string]'
$sha256Lines.Add("$archiveSha256  $archiveFileName")

if ($SplitPartSizeBytes -gt 0 -and $archiveBytes -gt $SplitPartSizeBytes) {
    Write-Host "[Model Pack] Splitting archive into parts of max $SplitPartSizeBytes bytes..."
    $partEntries = @(Split-ArchiveFile -ArchivePath $archiveFullPath -PartSizeBytes $SplitPartSizeBytes)
    $isSplit = $true
    foreach ($p in $partEntries) {
        $sha256Lines.Add("$($p.sha256)  $($p.filename)")
    }
    if (-not $KeepUnSplitArchive) {
        Remove-Item -LiteralPath $archiveFullPath -Force
    }
}
else {
    $partEntries = @(
        [ordered]@{
            index    = 1
            filename = $archiveFileName
            bytes    = $archiveBytes
            sha256   = $archiveSha256
        }
    )
}

Write-Utf8NoBom -Path $sha256FullPath -Content (($sha256Lines -join "`n") + "`n")

# =============================================================================
# Step 4: Write model_pack_manifest.json
# =============================================================================
$componentArray = New-Object 'System.Collections.Generic.List[object]'
foreach ($cid in ($componentStats.Keys | Sort-Object)) {
    $c = $componentStats[$cid]
    $componentArray.Add([ordered]@{
        id          = $c.id
        kind        = $c.kind
        file_count  = $c.file_count
        total_bytes = $c.total_bytes
    })
}

$manifest = [ordered]@{
    schema_version     = 1
    contract           = 'model_pack_manifest_v1'
    product            = 'Apollo'
    publisher          = 'LikuLabs'
    bundle             = 'apollo-offline-models'
    version            = $Version
    build_date         = $buildTimestampUtc
    r2_bucket          = $R2Bucket
    target_install_dir = '~/.apollo/models'
    archive            = [ordered]@{
        filename        = $archiveFileName
        bytes           = $archiveBytes
        sha256          = $archiveSha256
        sha256_file     = "$archiveFileName.sha256"
        split           = $isSplit
        part_size_bytes = $SplitPartSizeBytes
        parts           = @($partEntries)
    }
    components         = @($componentArray.ToArray())
    total_files        = $fileManifestEntries.Count
    total_bytes        = $totalPayloadBytes
    files              = @($fileManifestEntries.ToArray())
}

Write-Utf8NoBom -Path $manifestFullPath -Content (($manifest | ConvertTo-Json -Depth 8) + "`n")

Write-Host "[Model Pack] Archive SHA-256: $archiveSha256 ($archiveBytes bytes, split=$isSplit, parts=$($partEntries.Count))"
Write-Host "[Model Pack] Manifest written: $manifestFullPath"
