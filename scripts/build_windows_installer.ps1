<#
.SYNOPSIS
    Stages Bundle 1 (Apollo Core) and builds the standalone Windows Inno Setup 6 installer.

.DESCRIPTION
    Creates a spotless dist\staging\apollo-core\ payload containing Release Apollo.exe,
    Option-B Apollo.ico, portable Python 3.13 embeddable runtime with minimal core CPU
    dependencies (no torch/CUDA/diffusers bloat), multimodal_gen, configs, skills,
    FluidSynth binaries, FluidR3_GM.sf2, legal notices, and apollo_bundle_manifest.json.

    When -StageOnly is not set, invokes Inno Setup 6 (ISCC.exe) against
    packaging\apollo_core.iss to produce dist\release\ApolloSetup-v<Version>.exe,
    optional Azure Artifact Signing / SignTool signatures, .sha256 sidecar, and
    release_manifest.json.

.PARAMETER Version
    Semantic release version (default: "1.0.0").

.PARAMETER SkipPythonDownload
    Skips downloading/configuring the embedded Python 3.13 zip (for offline or dry-run validation).

.PARAMETER StageOnly
    Stages dist\staging\apollo-core\ and writes apollo_bundle_manifest.json without running ISCC.exe.

.PARAMETER SignToolPath
    Optional path to signtool.exe for Authenticode / Azure Artifact Signing. When blank, signtool.exe is
    auto-discovered (PATH, newest Windows Kits 10 x64, ArtifactSigningClientTools). If no signing tools or
    metadata are available the build continues UNSIGNED; when signing succeeds the result is verified with
    Get-AuthenticodeSignature (Status must be Valid).

.PARAMETER AzureSigningMetadata
    Optional path to an Azure Artifact Signing JSON metadata file (.json). When blank, falls back to env
    APOLLO_AZURE_SIGNING_METADATA, then packaging\azure_signing_metadata.json (uncommitted; see
    packaging\azure_signing_metadata.example.json).
    When provided, signtool.exe is invoked with Azure.CodeSigning.Dlib.dll and the
    Microsoft ACS RFC 3161 timestamp server.

.PARAMETER AzureDlibPath
    Optional explicit path to Azure.CodeSigning.Dlib.dll (auto-detected if omitted).

.PARAMETER PythonVersion
    CPython 3.13 embeddable x64 release version to download (default: "3.13.3").

.PARAMETER PythonEmbedZipPath
    Optional path to a pre-downloaded python-<ver>-embed-amd64.zip for air-gapped builds.

.PARAMETER RepoRoot
    Repository root directory (defaults to parent of scripts\).

.PARAMETER StagingDir
    Staging output directory (defaults to <RepoRoot>\dist\staging\apollo-core).

.PARAMETER ReleaseDir
    Release installer output directory (defaults to <RepoRoot>\dist\release).

.PARAMETER CacheDir
    Download cache directory outside staging (defaults to <RepoRoot>\dist\cache).

.PARAMETER ApolloExePath
    Optional override for the compiled Release Apollo.exe binary.

.PARAMETER IsccPath
    Optional explicit path to Inno Setup 6 ISCC.exe.
#>
[CmdletBinding()]
param(
    [string]$Version = '1.0.0',
    [switch]$SkipPythonDownload,
    [switch]$StageOnly,
    [string]$SignToolPath = '',
    [string]$AzureSigningMetadata = '',
    [string]$AzureDlibPath = '',
    [string]$PythonVersion = '3.13.3',
    [string]$PythonEmbedZipPath = '',
    [string]$RepoRoot = '',
    [string]$StagingDir = '',
    [string]$ReleaseDir = '',
    [string]$CacheDir = '',
    [string]$ApolloExePath = '',
    [string]$IsccPath = ''
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

if ([string]::IsNullOrWhiteSpace($RepoRoot)) {
    $RepoRoot = Split-Path -Parent $PSScriptRoot
}

if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+([\-+][0-9A-Za-z\.\-]+)?$') {
    throw "Invalid -Version '$Version'. Expected semantic version like '1.0.0' or '1.0.0-rc.1'."
}

$resolvedRepoRoot = (Resolve-Path -LiteralPath $RepoRoot).Path
if ([string]::IsNullOrWhiteSpace($StagingDir)) {
    $StagingDir = Join-Path $resolvedRepoRoot 'dist\staging\apollo-core'
}
if ([string]::IsNullOrWhiteSpace($ReleaseDir)) {
    $ReleaseDir = Join-Path $resolvedRepoRoot 'dist\release'
}
if ([string]::IsNullOrWhiteSpace($CacheDir)) {
    $CacheDir = Join-Path $resolvedRepoRoot 'dist\cache'
}
if ([string]::IsNullOrWhiteSpace($ApolloExePath)) {
    $ApolloExePath = Join-Path $resolvedRepoRoot 'juce\build\MultimodalMusicGen_artefacts\Release\Apollo.exe'
}

$issScriptPath = Join-Path $resolvedRepoRoot 'packaging\apollo_core.iss'
$iconPath = Join-Path $resolvedRepoRoot 'juce\Resources\Apollo.ico'
$buildTimestampUtc = (Get-Date).ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ssZ')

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

function Get-RelativePosixPath {
    param(
        [Parameter(Mandatory = $true)][string]$BaseDir,
        [Parameter(Mandatory = $true)][string]$FullPath
    )
    $normalizedBase = $BaseDir.TrimEnd('\', '/')
    $normalizedFull = $FullPath
    if (-not $normalizedFull.StartsWith($normalizedBase, [System.StringComparison]::OrdinalIgnoreCase)) {
        throw "Path '$FullPath' is not inside base directory '$BaseDir'."
    }
    $rel = $normalizedFull.Substring($normalizedBase.Length).TrimStart('\', '/')
    return ($rel -replace '\\', '/')
}

function Copy-FilteredTree {
    param(
        [Parameter(Mandatory = $true)][string]$SourceDir,
        [Parameter(Mandatory = $true)][string]$DestinationDir,
        [string[]]$ExcludedDirNames = @('__pycache__', 'tests', '.git', '.venv', '.pytest_cache', '.mypy_cache', '.ruff_cache'),
        [string[]]$ExcludedExtensions = @('.pyc', '.pyo', '.pdb', '.tmp', '.log')
    )
    if (-not (Test-Path -LiteralPath $SourceDir -PathType Container)) {
        throw "Required source directory not found: $SourceDir"
    }

    $srcRoot = (Resolve-Path -LiteralPath $SourceDir).Path
    New-Item -ItemType Directory -Path $DestinationDir -Force | Out-Null

    $excludedDirSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($d in $ExcludedDirNames) {
        [void]$excludedDirSet.Add($d)
    }

    $excludedExtSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
    foreach ($e in $ExcludedExtensions) {
        [void]$excludedExtSet.Add($e)
    }

    $queue = New-Object 'System.Collections.Generic.Queue[string]'
    $queue.Enqueue($srcRoot)

    while ($queue.Count -gt 0) {
        $currentDir = $queue.Dequeue()
        $relDir = ''
        if ($currentDir.Length -gt $srcRoot.Length) {
            $relDir = $currentDir.Substring($srcRoot.Length).TrimStart('\', '/')
        }
        $targetDir = if ([string]::IsNullOrEmpty($relDir)) { $DestinationDir } else { Join-Path $DestinationDir $relDir }
        if (-not (Test-Path -LiteralPath $targetDir)) {
            New-Item -ItemType Directory -Path $targetDir -Force | Out-Null
        }

        foreach ($entry in Get-ChildItem -LiteralPath $currentDir -Force) {
            if ($entry.PSIsContainer) {
                if (-not $excludedDirSet.Contains($entry.Name)) {
                    $queue.Enqueue($entry.FullName)
                }
            }
            else {
                if (-not $excludedExtSet.Contains($entry.Extension)) {
                    $destFile = Join-Path $targetDir $entry.Name
                    Copy-Item -LiteralPath $entry.FullName -Destination $destFile -Force
                }
            }
        }
    }
}

function Write-ApolloLegalFiles {
    param(
        [Parameter(Mandatory = $true)][string]$TargetStagingDir,
        [Parameter(Mandatory = $true)][string]$AppVersion
    )

    $licenseText = @"
APOLLO DESKTOP SOFTWARE LICENSE AGREEMENT (EULA)
Version $AppVersion
Publisher: LikuLabs (https://likulabs-apollo.pages.dev)
Support:   support@likulabs.cloud

Copyright (c) 2026 LikuLabs. All rights reserved.

1. License Grant
   LikuLabs grants you a non-exclusive, non-transferable license to install and use
   Apollo Core on Windows desktop systems subject to the tier terms selected on
   https://likulabs-apollo.pages.dev/terms.html.

   - Apollo Core (Free): Full local DAW, studio mixer, MPC stem chopper, built-in
     synthesizers, and BYOK/ACP producer agent workflows.
   - Apollo Pro / Founder's Holiday Lifetime v1: Ad-free desktop experience,
     offline AI model pack access, and activation on up to 3 Windows devices with
     30-day offline license grace. Founder's Holiday Lifetime v1 covers Apollo
     Desktop v1 and excludes pooled cloud API credits.

2. Restrictions
   You may not redistribute, resell, sublicense, or reverse-engineer the Apollo
   installer or bypass licensing protections, except where expressly permitted by
   applicable law or third-party open-source licenses listed in THIRD_PARTY_NOTICES.txt.

3. Disclaimer & Refunds
   Software is provided "AS IS" without warranty of any kind. Paid purchases are
   covered by the 14-day refund policy at https://likulabs-apollo.pages.dev/refunds.html.
"@

    $noticesText = @"
THIRD-PARTY SOFTWARE NOTICES AND LICENSES
Apollo Core v$AppVersion - LikuLabs

This distribution bundles or links third-party components under their respective licenses:

1. CPython Embeddable Runtime (Python 3.13)
   License: Python Software Foundation License Version 2 (PSF-2.0)
   Website: https://www.python.org/

2. JUCE Application Framework
   License: JUCE Commercial / GPLv3 (used in accordance with applicable license terms)
   Website: https://juce.com/

3. FluidSynth Runtime Binaries
   License: GNU Lesser General Public License v2.1 or later (LGPL-2.1-or-later)
   Website: https://www.fluidsynth.org/

4. FluidR3_GM SoundFont (FluidR3_GM.sf2)
   License: MIT License (Frank Wen / FluidSynth General MIDI SoundFont)

5. Bundled Python Core Packages
   - mido (MIT License)
   - pydantic & pydantic-core (MIT License)
   - jsonschema (MIT License)
   - PyYAML (MIT License)
   - NumPy (BSD 3-Clause License)
   - SciPy (BSD 3-Clause License)
   - SoundFile / libsndfile (BSD 3-Clause / LGPL-2.1)
   - python-osc (Unlicense)
   - colorama (BSD 3-Clause License)
   - pygame (LGPL-2.1 License)

For license compliance inquiries, contact support@likulabs.cloud.
"@

    Write-Utf8NoBom -Path (Join-Path $TargetStagingDir 'LICENSE.txt') -Content $licenseText
    Write-Utf8NoBom -Path (Join-Path $TargetStagingDir 'THIRD_PARTY_NOTICES.txt') -Content $noticesText
}

function Install-EmbeddedPythonRuntime {
    param(
        [Parameter(Mandatory = $true)][string]$TargetStagingDir,
        [Parameter(Mandatory = $true)][string]$PyVersion,
        [Parameter(Mandatory = $true)][string]$DownloadCacheDir,
        [string]$LocalEmbedZipPath = ''
    )

    $pythonStageDir = Join-Path $TargetStagingDir 'python'
    New-Item -ItemType Directory -Path $pythonStageDir -Force | Out-Null
    New-Item -ItemType Directory -Path $DownloadCacheDir -Force | Out-Null

    $embedZip = $LocalEmbedZipPath
    if ([string]::IsNullOrWhiteSpace($embedZip)) {
        $embedFileName = "python-$PyVersion-embed-amd64.zip"
        $embedZip = Join-Path $DownloadCacheDir $embedFileName
        if (-not (Test-Path -LiteralPath $embedZip)) {
            $embedUrl = "https://www.python.org/ftp/python/$PyVersion/$embedFileName"
            Write-Host "[Apollo Installer] Downloading Python $PyVersion embeddable x64 runtime..."
            Invoke-WebRequest -Uri $embedUrl -OutFile $embedZip -UseBasicParsing
        }
        else {
            Write-Host "[Apollo Installer] Using cached Python embeddable archive: $embedZip"
        }
    }
    elseif (-not (Test-Path -LiteralPath $embedZip)) {
        throw "Specified -PythonEmbedZipPath not found: $embedZip"
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    [System.IO.Compression.ZipFile]::ExtractToDirectory($embedZip, $pythonStageDir)

    # Enable site-packages and parent Apollo install dir in python3XX._pth
    $pthFiles = @(Get-ChildItem -LiteralPath $pythonStageDir -Filter 'python*._pth' -File)
    if ($pthFiles.Count -eq 0) {
        throw "No python*._pth file found in extracted embeddable Python directory: $pythonStageDir"
    }

    foreach ($pthFile in $pthFiles) {
        $lines = Get-Content -LiteralPath $pthFile.FullName
        $updated = New-Object 'System.Collections.Generic.List[string]'
        $hasParent = $false
        $hasSitePackages = $false
        $hasImportSite = $false

        foreach ($line in $lines) {
            $trimmed = $line.Trim()
            if ($trimmed -eq '#import site' -or $trimmed -eq 'import site') {
                $updated.Add('import site')
                $hasImportSite = $true
                continue
            }
            if ($trimmed -eq '..') {
                $hasParent = $true
            }
            if ($trimmed -eq 'Lib\site-packages') {
                $hasSitePackages = $true
            }
            $updated.Add($line)
        }

        if (-not $hasParent) {
            $updated.Insert(0, '..')
        }
        if (-not $hasSitePackages) {
            $updated.Add('Lib\site-packages')
        }
        if (-not $hasImportSite) {
            $updated.Add('import site')
        }

        Write-Utf8NoBom -Path $pthFile.FullName -Content (($updated -join "`r`n") + "`r`n")
    }

    $embeddedPython = Join-Path $pythonStageDir 'python.exe'
    if (-not (Test-Path -LiteralPath $embeddedPython)) {
        throw "Embedded python.exe missing after extraction: $embeddedPython"
    }

    # Bootstrap pip cleanly inside the embedded runtime
    $getPipPath = Join-Path $DownloadCacheDir 'get-pip.py'
    if (-not (Test-Path -LiteralPath $getPipPath)) {
        Write-Host '[Apollo Installer] Downloading get-pip.py for embedded Python bootstrap...'
        Invoke-WebRequest -Uri 'https://bootstrap.pypa.io/get-pip.py' -OutFile $getPipPath -UseBasicParsing
    }

    Write-Host '[Apollo Installer] Bootstrapping pip in portable Python runtime...'
    $prevNoUserSite = $env:PYTHONNOUSERSITE
    $prevNoBytecode = $env:PYTHONDONTWRITEBYTECODE
    $env:PYTHONNOUSERSITE = '1'
    $env:PYTHONDONTWRITEBYTECODE = '1'
    try {
        & $embeddedPython -s -B $getPipPath --no-warn-script-location --no-cache-dir --ignore-installed
        if ($LASTEXITCODE -ne 0) {
            throw "Failed to bootstrap pip in embedded Python (exit code $LASTEXITCODE)."
        }

        # Minimal Apollo Core CPU runtime dependencies (strictly excludes torch, CUDA, diffusers, pytest, pyright)
        $corePackages = @(
            'mido>=1.3.0,<2.0.0',
            'pydantic>=2.0.0,<3.0.0',
            'jsonschema>=4.20.0,<5.0.0',
            'PyYAML>=6.0.0,<7.0.0',
            'numpy>=1.24.0,<3.0.0',
            'scipy>=1.11.0,<2.0.0',
            'soundfile>=0.12.0,<1.0.0',
            'python-osc>=1.8.0,<2.0.0',
            'colorama>=0.4.6,<1.0.0',
            'pygame>=2.0.0,<3.0.0'
        )

        Write-Host "[Apollo Installer] Installing $($corePackages.Count) minimal core runtime packages (isolated from host user-site)..."
        $pipArgs = @('-s', '-B', '-m', 'pip', 'install', '--no-cache-dir', '--prefer-binary', '--no-warn-script-location', '--ignore-installed', '--no-user') + $corePackages
        & $embeddedPython @pipArgs
        if ($LASTEXITCODE -ne 0) {
            throw "pip install of core runtime packages failed (exit code $LASTEXITCODE)."
        }

        # Guardrail: verify zero heavy ML/CUDA or dev bloat packages entered site-packages
        $blockedPackages = @('torch', 'torchvision', 'torchaudio', 'diffusers', 'transformers', 'accelerate', 'triton', 'pytest', 'pyright')
        $sitePackagesDir = Join-Path $pythonStageDir 'Lib\site-packages'
        if (Test-Path -LiteralPath $sitePackagesDir) {
            foreach ($blocked in $blockedPackages) {
                $blockedHit = @(Get-ChildItem -LiteralPath $sitePackagesDir -Filter "$blocked*" -ErrorAction SilentlyContinue)
                if ($blockedHit.Count -gt 0) {
                    throw "Blocked bloat package detected in bundled Python site-packages: $blocked"
                }
            }

            # Prune bytecode and embedded package tests to keep installer compact and spotless
            Get-ChildItem -LiteralPath $pythonStageDir -Recurse -Force -ErrorAction SilentlyContinue | Where-Object {
                $_.PSIsContainer -and ($_.Name -eq '__pycache__' -or $_.Name -eq 'tests')
            } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue

            Get-ChildItem -LiteralPath $pythonStageDir -Recurse -File -Force -ErrorAction SilentlyContinue | Where-Object {
                $_.Extension -in @('.pyc', '.pyo', '.pdb')
            } | Remove-Item -Force -ErrorAction SilentlyContinue
        }

        # Smoke-test bundled runtime imports strictly isolated from host user-site (-s -B)
        Write-Host '[Apollo Installer] Verifying isolated bundled Python imports...'
        & $embeddedPython -s -B -X utf8 -c "import sys; print('sys.path=', sys.path); import mido, pydantic, jsonschema, yaml, numpy, scipy, soundfile, pythonosc, colorama, pygame, main, apollo_colab_kit, multimodal_gen, multimodal_gen.server.worker, multimodal_gen.server.jsonrpc_server; assert all('AppData\\Roaming\\Python' not in str(getattr(m, '__file__', '')) for m in (mido, pydantic, numpy, scipy, soundfile, pygame)); print('apollo-core-python-ok')"
        if ($LASTEXITCODE -ne 0) {
            throw "Bundled Python smoke import check failed (exit code $LASTEXITCODE)."
        }
    }
    finally {
        $env:PYTHONNOUSERSITE = $prevNoUserSite
        $env:PYTHONDONTWRITEBYTECODE = $prevNoBytecode
    }

    # Final bytecode sweep across entire staging tree
    Get-ChildItem -LiteralPath $TargetStagingDir -Recurse -Force -ErrorAction SilentlyContinue | Where-Object {
        $_.PSIsContainer -and $_.Name -eq '__pycache__'
    } | Remove-Item -Recurse -Force -ErrorAction SilentlyContinue
    Get-ChildItem -LiteralPath $TargetStagingDir -Recurse -File -Force -ErrorAction SilentlyContinue | Where-Object {
        $_.Extension -in @('.pyc', '.pyo', '.pdb')
    } | Remove-Item -Force -ErrorAction SilentlyContinue
}

function Assert-SpotlessStagingTree {
    param(
        [Parameter(Mandatory = $true)][string]$TargetStagingDir
    )
    $resolvedRoot = (Resolve-Path -LiteralPath $TargetStagingDir).Path.TrimEnd('\', '/')
    $forbiddenDirsAnywhere = @('.git', '.venv', '__pycache__', '.pytest_cache', '.apollo')
    $forbiddenRootDirs = @('output', 'models')
    $forbiddenExts = @('.pdb', '.pyc', '.pyo', '.gguf', '.safetensors')

    $violations = New-Object 'System.Collections.Generic.List[string]'
    foreach ($item in Get-ChildItem -LiteralPath $TargetStagingDir -Recurse -Force) {
        if ($item.PSIsContainer) {
            if ($forbiddenDirsAnywhere -contains $item.Name) {
                $violations.Add("Forbidden directory in staging: $($item.FullName)")
            }
            elseif (($forbiddenRootDirs -contains $item.Name) -and ($item.Parent.FullName.TrimEnd('\', '/') -eq $resolvedRoot)) {
                $violations.Add("Forbidden root directory in staging: $($item.FullName)")
            }
        }
        elseif ($forbiddenExts -contains $item.Extension.ToLowerInvariant()) {
            $violations.Add("Forbidden file extension in staging: $($item.FullName)")
        }
    }

    if ($violations.Count -gt 0) {
        throw ("Staging hygiene audit failed:`n  - " + ($violations -join "`n  - "))
    }
}

function New-ApolloBundleManifest {
    param(
        [Parameter(Mandatory = $true)][string]$TargetStagingDir,
        [Parameter(Mandatory = $true)][string]$AppVersion,
        [Parameter(Mandatory = $true)][string]$BuildDateUtc,
        [Parameter(Mandatory = $true)][bool]$PythonEmbedded
    )

    $manifestPath = Join-Path $TargetStagingDir 'apollo_bundle_manifest.json'
    if (Test-Path -LiteralPath $manifestPath) {
        Remove-Item -LiteralPath $manifestPath -Force
    }

    $allFiles = @(Get-ChildItem -LiteralPath $TargetStagingDir -Recurse -File -Force | Sort-Object {
        Get-RelativePosixPath -BaseDir $TargetStagingDir -FullPath $_.FullName
    })

    $fileEntries = New-Object 'System.Collections.Generic.List[object]'
    [long]$totalBytes = 0

    foreach ($file in $allFiles) {
        $relPath = Get-RelativePosixPath -BaseDir $TargetStagingDir -FullPath $file.FullName
        $hashHex = (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        $totalBytes += [long]$file.Length
        $fileEntries.Add([ordered]@{
            path   = $relPath
            bytes  = [long]$file.Length
            sha256 = $hashHex
        })
    }

    $manifest = [ordered]@{
        schema_version  = 1
        contract        = 'apollo_bundle_manifest_v1'
        product         = 'Apollo'
        publisher       = 'LikuLabs'
        bundle          = 'apollo-core'
        version         = $AppVersion
        build_date      = $BuildDateUtc
        platform        = 'windows-x64'
        python_embedded = $PythonEmbedded
        total_files     = $fileEntries.Count
        total_bytes     = $totalBytes
        files           = @($fileEntries.ToArray())
    }

    $json = $manifest | ConvertTo-Json -Depth 6
    Write-Utf8NoBom -Path $manifestPath -Content ($json + "`n")
    return $manifest
}

function Get-ApolloExistingDirs {
    param([string[]]$Candidates)

    $found = New-Object System.Collections.Generic.List[string]
    foreach ($c in $Candidates) {
        if (-not [string]::IsNullOrWhiteSpace($c) -and (Test-Path -LiteralPath $c -PathType Container)) {
            $found.Add($c)
        }
    }
    return @($found.ToArray())
}

function Get-ApolloVersionSortKey {
    param([string]$Path)

    # Sort key from the first dotted version found in the path (e.g. 10.0.22621.0), else 0.0.
    $m = [regex]::Match($Path, '\d+(\.\d+){1,3}')
    if ($m.Success) {
        try { return [version]$m.Value } catch { return [version]'0.0' }
    }
    return [version]'0.0'
}

function Resolve-SignToolExecutable {
    param([string]$ExplicitPath = '')

    if (-not [string]::IsNullOrWhiteSpace($ExplicitPath)) {
        if (-not (Test-Path -LiteralPath $ExplicitPath)) {
            throw "Specified -SignToolPath does not exist: $ExplicitPath"
        }
        return (Resolve-Path -LiteralPath $ExplicitPath).Path
    }

    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($null -ne $cmd) {
        return $cmd.Source
    }

    # Newest Windows Kits 10 x64 signtool.exe (sorted by SDK version, not by string).
    $kitsRoots = Get-ApolloExistingDirs -Candidates @(
        (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'),
        (Join-Path $env:ProgramFiles 'Windows Kits\10\bin')
    )
    foreach ($kitsRoot in $kitsRoots) {
        $candidates = @(Get-ChildItem -LiteralPath $kitsRoot -Recurse -Filter 'signtool.exe' -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match '\\x64\\signtool\.exe$' } |
            Sort-Object { Get-ApolloVersionSortKey -Path $_.FullName } -Descending)
        if ($candidates.Count -gt 0) {
            return $candidates[0].FullName
        }
    }

    # Microsoft.Azure.ArtifactSigningClientTools install locations.
    $clientRoots = Get-ApolloExistingDirs -Candidates @(
        (Join-Path $env:LOCALAPPDATA 'Microsoft\MicrosoftArtifactSigningClientTools'),
        (Join-Path $env:LOCALAPPDATA 'Microsoft\ArtifactSigningClient'),
        (Join-Path $env:ProgramFiles 'Microsoft\ArtifactSigningClient')
    )
    foreach ($root in $clientRoots) {
        $hit = @(Get-ChildItem -LiteralPath $root -Recurse -Filter 'signtool.exe' -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match 'x64' } |
            Sort-Object { Get-ApolloVersionSortKey -Path $_.FullName } -Descending)
        if ($hit.Count -gt 0) {
            return $hit[0].FullName
        }
    }

    return $null
}

function Resolve-AzureSigningDlib {
    param([string]$ExplicitDlib = '')

    if (-not [string]::IsNullOrWhiteSpace($ExplicitDlib)) {
        if (-not (Test-Path -LiteralPath $ExplicitDlib)) {
            throw "Specified -AzureDlibPath does not exist: $ExplicitDlib"
        }
        return (Resolve-Path -LiteralPath $ExplicitDlib).Path
    }

    $envDlib = $env:AZURE_SIGNING_DLIB_PATH
    if (-not [string]::IsNullOrWhiteSpace($envDlib) -and (Test-Path -LiteralPath $envDlib)) {
        return (Resolve-Path -LiteralPath $envDlib).Path
    }

    $searchRoots = New-Object System.Collections.Generic.List[string]
    foreach ($r in @(
            (Join-Path $env:LOCALAPPDATA 'Microsoft\ArtifactSigningClient'),
            (Join-Path $env:LOCALAPPDATA 'Microsoft\MicrosoftArtifactSigningClientTools'),
            (Join-Path $env:LOCALAPPDATA 'Microsoft\MicrosoftTrustedSigningClientTools'),
            (Join-Path $env:ProgramFiles 'Microsoft\ArtifactSigningClient')
        )) {
        $searchRoots.Add($r)
    }

    # NuGet: %USERPROFILE%\.nuget\packages\microsoft.*signing.client\<ver>\bin\x64
    $nugetPackages = Join-Path $env:USERPROFILE '.nuget\packages'
    if (Test-Path -LiteralPath $nugetPackages -PathType Container) {
        foreach ($pkg in @(Get-ChildItem -LiteralPath $nugetPackages -Directory -Filter 'microsoft.*signing.client' -ErrorAction SilentlyContinue)) {
            foreach ($ver in @(Get-ChildItem -LiteralPath $pkg.FullName -Directory -ErrorAction SilentlyContinue)) {
                $searchRoots.Add((Join-Path $ver.FullName 'bin\x64'))
            }
        }
    }

    foreach ($root in (Get-ApolloExistingDirs -Candidates @($searchRoots.ToArray()))) {
        $hit = @(Get-ChildItem -LiteralPath $root -Recurse -Filter 'Azure.CodeSigning.Dlib.dll' -ErrorAction SilentlyContinue |
            Where-Object { $_.FullName -match 'x64' -or $_.DirectoryName -match 'ArtifactSigningClient' } |
            Sort-Object { Get-ApolloVersionSortKey -Path $_.FullName } -Descending)
        if ($hit.Count -gt 0) {
            return $hit[0].FullName
        }
    }

    return $null
}

function Resolve-AzureSigningMetadata {
    param(
        [string]$ExplicitMetadata = '',
        [string]$RepoRootPath = ''
    )

    # Priority: -AzureSigningMetadata, env APOLLO_AZURE_SIGNING_METADATA, packaging\azure_signing_metadata.json
    if (-not [string]::IsNullOrWhiteSpace($ExplicitMetadata)) {
        if (-not (Test-Path -LiteralPath $ExplicitMetadata -PathType Leaf)) {
            throw "Specified -AzureSigningMetadata file not found: $ExplicitMetadata"
        }
        return (Resolve-Path -LiteralPath $ExplicitMetadata).Path
    }

    $envMeta = $env:APOLLO_AZURE_SIGNING_METADATA
    if (-not [string]::IsNullOrWhiteSpace($envMeta)) {
        if (-not (Test-Path -LiteralPath $envMeta -PathType Leaf)) {
            throw "APOLLO_AZURE_SIGNING_METADATA points to a missing file: $envMeta"
        }
        return (Resolve-Path -LiteralPath $envMeta).Path
    }

    if (-not [string]::IsNullOrWhiteSpace($RepoRootPath)) {
        $local = Join-Path $RepoRootPath 'packaging\azure_signing_metadata.json'
        if (Test-Path -LiteralPath $local -PathType Leaf) {
            return (Resolve-Path -LiteralPath $local).Path
        }
    }

    return $null
}

function Assert-AzureSigningMetadataShape {
    param([Parameter(Mandatory = $true)][string]$MetadataPath)

    # Validates required keys only; never echoes file contents (may be edited to hold sensitive values).
    try {
        $meta = Get-Content -LiteralPath $MetadataPath -Raw -Encoding UTF8 | ConvertFrom-Json
    }
    catch {
        throw "Azure signing metadata is not valid JSON: $MetadataPath"
    }
    $missing = @()
    foreach ($key in @('Endpoint', 'CodeSigningAccountName', 'CertificateProfileName')) {
        if ($null -eq $meta -or $null -eq $meta.PSObject.Properties[$key] -or [string]::IsNullOrWhiteSpace([string]$meta.$key)) {
            $missing += $key
        }
    }
    if ($missing.Count -gt 0) {
        throw "Azure signing metadata '$MetadataPath' is missing required key(s): $($missing -join ', ')"
    }
}

function Assert-ApolloAuthenticodeValid {
    param([Parameter(Mandatory = $true)][string]$FilePath)

    $sig = Get-AuthenticodeSignature -FilePath $FilePath
    if ($sig.Status -ne 'Valid') {
        throw "Authenticode verification failed for '$FilePath': status=$($sig.Status)."
    }
    $leaf = Split-Path -Leaf $FilePath
    Write-Host "[Apollo Signing] Verified $leaf : Authenticode status Valid (signer: $($sig.SignerCertificate.Subject))."
}

function Invoke-ApolloCodeSign {
    param(
        [Parameter(Mandatory = $true)][string]$FilePath,
        [string]$ExplicitSignTool = '',
        [string]$MetadataPath = '',
        [string]$ExplicitDlib = '',
        [string]$RepoRootPath = ''
    )

    $leaf = Split-Path -Leaf $FilePath

    # Explicit parameters fail loudly when wrong; auto-discovery degrades to an unsigned build.
    $metadata = Resolve-AzureSigningMetadata -ExplicitMetadata $MetadataPath -RepoRootPath $RepoRootPath
    $signTool = Resolve-SignToolExecutable -ExplicitPath $ExplicitSignTool

    if ([string]::IsNullOrWhiteSpace($signTool)) {
        Write-Host "[Apollo Signing] Skipping signing of ${leaf}: signtool.exe not found (install Windows SDK or Microsoft.Azure.ArtifactSigningClientTools, or pass -SignToolPath); build stays UNSIGNED."
        return $false
    }

    if ([string]::IsNullOrWhiteSpace($metadata)) {
        if ([string]::IsNullOrWhiteSpace($ExplicitSignTool)) {
            Write-Host "[Apollo Signing] Skipping signing of ${leaf}: no Azure signing metadata (-AzureSigningMetadata, APOLLO_AZURE_SIGNING_METADATA, or packaging\azure_signing_metadata.json); build stays UNSIGNED."
            return $false
        }

        # Legacy path: explicit -SignToolPath without Azure metadata signs with a certificate from the store.
        Write-Host "[Apollo Signing] Signing $leaf with signtool.exe (certificate store)..."
        & $signTool sign /v /a /fd SHA256 /tr 'http://timestamp.digicert.com' /td SHA256 $FilePath
        if ($LASTEXITCODE -ne 0) {
            throw "signtool.exe failed for '$FilePath' (exit code $LASTEXITCODE)."
        }
        Assert-ApolloAuthenticodeValid -FilePath $FilePath
        return $true
    }

    $dlib = Resolve-AzureSigningDlib -ExplicitDlib $ExplicitDlib
    if ([string]::IsNullOrWhiteSpace($dlib)) {
        Write-Host "[Apollo Signing] Skipping signing of ${leaf}: Azure.CodeSigning.Dlib.dll not found (install Microsoft.Azure.ArtifactSigningClientTools, or pass -AzureDlibPath / set AZURE_SIGNING_DLIB_PATH); build stays UNSIGNED."
        return $false
    }

    Assert-AzureSigningMetadataShape -MetadataPath $metadata

    Write-Host "[Apollo Signing] Signing $leaf with Azure Artifact Signing (metadata: $(Split-Path -Leaf $metadata))..."
    & $signTool sign /v /fd SHA256 /tr 'http://timestamp.acs.microsoft.com' /td SHA256 /dlib $dlib /dmdf $metadata $FilePath
    if ($LASTEXITCODE -ne 0) {
        throw "Azure Artifact Signing failed for '$FilePath' (exit code $LASTEXITCODE)."
    }

    Assert-ApolloAuthenticodeValid -FilePath $FilePath
    return $true
}

function Resolve-IsccExecutable {
    param([string]$ExplicitIscc = '')

    if (-not [string]::IsNullOrWhiteSpace($ExplicitIscc)) {
        if (-not (Test-Path -LiteralPath $ExplicitIscc)) {
            throw "Specified -IsccPath does not exist: $ExplicitIscc"
        }
        return (Resolve-Path -LiteralPath $ExplicitIscc).Path
    }

    $cmd = Get-Command iscc.exe -ErrorAction SilentlyContinue
    if ($null -ne $cmd) {
        return $cmd.Source
    }

    $standardPaths = @(
        "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe",
        "${env:ProgramFiles}\Inno Setup 6\ISCC.exe",
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    )

    foreach ($candidate in $standardPaths) {
        if ($candidate -and (Test-Path -LiteralPath $candidate)) {
            return $candidate
        }
    }

    return $null
}

# =============================================================================
# Step 1: Validate required inputs
# =============================================================================
Write-Host "============================================================================="
Write-Host " Apollo Core Windows Installer Builder (v$Version)"
Write-Host "============================================================================="

if (-not (Test-Path -LiteralPath $ApolloExePath -PathType Leaf)) {
    throw "Release Apollo.exe not found at '$ApolloExePath'. Build it first with: node scripts/cmake.js --build juce/build --config Release"
}

if (-not (Test-Path -LiteralPath $iconPath -PathType Leaf)) {
    $iconGenScript = Join-Path $resolvedRepoRoot 'scripts\generate-apollo-icon.ps1'
    if (Test-Path -LiteralPath $iconGenScript) {
        Write-Host '[Apollo Installer] Generating Option-B Apollo.ico...'
        & $iconGenScript
    }
    if (-not (Test-Path -LiteralPath $iconPath -PathType Leaf)) {
        throw "Required Option-B icon not found: $iconPath"
    }
}

$soundfontSrc = Join-Path $resolvedRepoRoot 'assets\soundfonts\FluidR3_GM.sf2'
if (-not (Test-Path -LiteralPath $soundfontSrc -PathType Leaf)) {
    throw "Required SoundFont not found: $soundfontSrc"
}

$fluidsynthSrc = Join-Path $resolvedRepoRoot 'tools\fluidsynth'
if (-not (Test-Path -LiteralPath $fluidsynthSrc -PathType Container)) {
    throw "Required FluidSynth runtime folder not found: $fluidsynthSrc"
}

# =============================================================================
# Step 2: Build spotless staging tree (dist\staging\apollo-core\)
# =============================================================================
Write-Host "[Apollo Installer] Preparing staging directory: $StagingDir"
if (Test-Path -LiteralPath $StagingDir) {
    Remove-Item -LiteralPath $StagingDir -Recurse -Force
}
New-Item -ItemType Directory -Path $StagingDir -Force | Out-Null

Write-Host '[Apollo Installer] Copying Apollo.exe and Apollo.ico...'
Copy-Item -LiteralPath $ApolloExePath -Destination (Join-Path $StagingDir 'Apollo.exe') -Force
Copy-Item -LiteralPath $iconPath -Destination (Join-Path $StagingDir 'Apollo.ico') -Force

Write-Host '[Apollo Installer] Copying multimodal_gen (excluding __pycache__, *.pyc, tests/)...'
Copy-FilteredTree `
    -SourceDir (Join-Path $resolvedRepoRoot 'multimodal_gen') `
    -DestinationDir (Join-Path $StagingDir 'multimodal_gen')

$mainPySrc = Join-Path $resolvedRepoRoot 'main.py'
if (-not (Test-Path -LiteralPath $mainPySrc -PathType Leaf)) {
    throw "Required generation entrypoint not found: $mainPySrc"
}
Write-Host '[Apollo Installer] Copying main.py...'
Copy-Item -LiteralPath $mainPySrc -Destination (Join-Path $StagingDir 'main.py') -Force

$colabKitSrc = Join-Path $resolvedRepoRoot 'packages\apollo_colab_kit\src\apollo_colab_kit'
if (Test-Path -LiteralPath $colabKitSrc -PathType Container) {
    Write-Host '[Apollo Installer] Copying apollo_colab_kit (pure-Python runtime package)...'
    Copy-FilteredTree `
        -SourceDir $colabKitSrc `
        -DestinationDir (Join-Path $StagingDir 'apollo_colab_kit')
}

Write-Host '[Apollo Installer] Copying configs/ and skills/...'
Copy-FilteredTree `
    -SourceDir (Join-Path $resolvedRepoRoot 'configs') `
    -DestinationDir (Join-Path $StagingDir 'configs')

Copy-FilteredTree `
    -SourceDir (Join-Path $resolvedRepoRoot 'skills') `
    -DestinationDir (Join-Path $StagingDir 'skills')

Write-Host '[Apollo Installer] Copying tools/fluidsynth/...'
Copy-FilteredTree `
    -SourceDir $fluidsynthSrc `
    -DestinationDir (Join-Path $StagingDir 'tools\fluidsynth')

$stagedFluidSynthExe = @(Get-ChildItem -LiteralPath (Join-Path $StagingDir 'tools\fluidsynth') -Recurse -Filter 'fluidsynth.exe' -File -ErrorAction SilentlyContinue)
if ($stagedFluidSynthExe.Count -eq 0) {
    throw "No fluidsynth.exe binary found inside staged tools\fluidsynth directory."
}

Write-Host '[Apollo Installer] Copying assets/soundfonts/FluidR3_GM.sf2...'
$stagedSoundfontDir = Join-Path $StagingDir 'assets\soundfonts'
New-Item -ItemType Directory -Path $stagedSoundfontDir -Force | Out-Null
Copy-Item -LiteralPath $soundfontSrc -Destination (Join-Path $stagedSoundfontDir 'FluidR3_GM.sf2') -Force

# Optional tiny self-owned assets (voicing corpus + hybrid guitar attack transients)
$voicingCorpus = Join-Path $resolvedRepoRoot 'assets\voicing_corpus.json'
if (Test-Path -LiteralPath $voicingCorpus -PathType Leaf) {
    Copy-Item -LiteralPath $voicingCorpus -Destination (Join-Path $StagingDir 'assets\voicing_corpus.json') -Force
}
$attackSamples = Join-Path $resolvedRepoRoot 'assets\attack_samples'
if (Test-Path -LiteralPath $attackSamples -PathType Container) {
    Copy-FilteredTree -SourceDir $attackSamples -DestinationDir (Join-Path $StagingDir 'assets\attack_samples')
}

Write-Host '[Apollo Installer] Writing LICENSE.txt and THIRD_PARTY_NOTICES.txt...'
Write-ApolloLegalFiles -TargetStagingDir $StagingDir -AppVersion $Version

# =============================================================================
# Step 3: Portable Python 3.13 embeddable runtime
# =============================================================================
$pythonEmbedded = $false
if ($SkipPythonDownload) {
    Write-Host '[Apollo Installer] -SkipPythonDownload set: skipping embedded Python 3.13 download/install.'
    $pythonStageDir = Join-Path $StagingDir 'python'
    New-Item -ItemType Directory -Path $pythonStageDir -Force | Out-Null
    Write-Utf8NoBom `
        -Path (Join-Path $pythonStageDir 'README_SKIPPED.txt') `
        -Content "Embedded Python 3.13 download was skipped via -SkipPythonDownload (dry-run/offline staging validation).`n"
}
else {
    Install-EmbeddedPythonRuntime `
        -TargetStagingDir $StagingDir `
        -PyVersion $PythonVersion `
        -DownloadCacheDir $CacheDir `
        -LocalEmbedZipPath $PythonEmbedZipPath
    $pythonEmbedded = $true
}

# =============================================================================
# Step 4: Optional Authenticode signing of staged Apollo.exe
# =============================================================================
$signedApp = Invoke-ApolloCodeSign `
    -FilePath (Join-Path $StagingDir 'Apollo.exe') `
    -ExplicitSignTool $SignToolPath `
    -MetadataPath $AzureSigningMetadata `
    -ExplicitDlib $AzureDlibPath `
    -RepoRootPath $resolvedRepoRoot

# =============================================================================
# Step 5: Hygiene audit + apollo_bundle_manifest.json
# =============================================================================
Assert-SpotlessStagingTree -TargetStagingDir $StagingDir
$bundleManifest = New-ApolloBundleManifest `
    -TargetStagingDir $StagingDir `
    -AppVersion $Version `
    -BuildDateUtc $buildTimestampUtc `
    -PythonEmbedded $pythonEmbedded

$stagedMb = [Math]::Round($bundleManifest.total_bytes / 1MB, 2)
Write-Host "[Apollo Installer] Staged $($bundleManifest.total_files) files ($stagedMb MB) -> $StagingDir"

if ($StageOnly) {
    Write-Host '[Apollo Installer] -StageOnly specified: skipping Inno Setup compilation.'
    return
}

# =============================================================================
# Step 6: Compile Inno Setup 6 installer -> dist\release\ApolloSetup-v<ver>.exe
# =============================================================================
if (-not (Test-Path -LiteralPath $issScriptPath -PathType Leaf)) {
    throw "Inno Setup script not found: $issScriptPath"
}

$isccExe = Resolve-IsccExecutable -ExplicitIscc $IsccPath
if ([string]::IsNullOrWhiteSpace($isccExe)) {
    Write-Error (
        "Inno Setup 6 (ISCC.exe) was not found on PATH or in standard install directories.`n" +
        "Install Inno Setup 6 via winget:`n" +
        "  winget install JRSoftware.InnoSetup`n" +
        "Then re-run scripts/build_windows_installer.ps1 (or pass -StageOnly to stage without compiling)."
    )
    exit 1
}

New-Item -ItemType Directory -Path $ReleaseDir -Force | Out-Null

Write-Host "[Apollo Installer] Running Inno Setup Compiler: $isccExe"
& $isccExe `
    "/DAppVersion=$Version" `
    "/DStagingDir=$StagingDir" `
    "/DOutputDir=$ReleaseDir" `
    $issScriptPath

if ($LASTEXITCODE -ne 0) {
    throw "Inno Setup compilation failed with exit code $LASTEXITCODE."
}

$installerFileName = "ApolloSetup-v$Version.exe"
$installerPath = Join-Path $ReleaseDir $installerFileName
if (-not (Test-Path -LiteralPath $installerPath -PathType Leaf)) {
    throw "Expected installer output not found: $installerPath"
}

$signedInstaller = Invoke-ApolloCodeSign `
    -FilePath $installerPath `
    -ExplicitSignTool $SignToolPath `
    -MetadataPath $AzureSigningMetadata `
    -ExplicitDlib $AzureDlibPath `
    -RepoRootPath $resolvedRepoRoot

# =============================================================================
# Step 7: Write SHA-256 sidecar and release_manifest.json
# =============================================================================
$installerItem = Get-Item -LiteralPath $installerPath
$installerSha256 = (Get-FileHash -LiteralPath $installerPath -Algorithm SHA256).Hash.ToLowerInvariant()
$sha256Path = "$installerPath.sha256"
Write-Utf8NoBom -Path $sha256Path -Content "$installerSha256  $installerFileName`n"

$releaseManifest = [ordered]@{
    schema_version = 1
    contract       = 'apollo_release_manifest_v1'
    product        = 'Apollo'
    publisher      = 'LikuLabs'
    site_url       = 'https://likulabs-apollo.pages.dev'
    version        = $Version
    build_date     = $buildTimestampUtc
    platform       = 'windows-x64'
    installer      = [ordered]@{
        filename        = $installerFileName
        bytes           = [long]$installerItem.Length
        sha256          = $installerSha256
        sha256_file     = "$installerFileName.sha256"
        signed          = [bool]($signedInstaller -or $signedApp)
        python_embedded = $pythonEmbedded
    }
    staging        = [ordered]@{
        total_files = $bundleManifest.total_files
        total_bytes = $bundleManifest.total_bytes
    }
}

$releaseManifestPath = Join-Path $ReleaseDir 'release_manifest.json'
Write-Utf8NoBom -Path $releaseManifestPath -Content (($releaseManifest | ConvertTo-Json -Depth 6) + "`n")

$installerMb = [Math]::Round($installerItem.Length / 1MB, 2)
Write-Host "[Apollo Installer] Built:    $installerPath ($installerMb MB)"
Write-Host "[Apollo Installer] SHA-256:  $installerSha256"
Write-Host "[Apollo Installer] Manifest: $releaseManifestPath"
