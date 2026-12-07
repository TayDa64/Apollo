<#
.SYNOPSIS
    Start Apollo's local Apache-2.0 ACE-Step Neural Stem Server on NVIDIA CUDA GPU.

.DESCRIPTION
    Launches notebooks/apollo_slice12_ace_step_colab.py using the isolated Python 3.12
    GPU sidecar venv (~/.apollo/venv-stem-gpu) and locally cached ACE-Step-v1-3.5B
    checkpoints (~/.apollo/models/ace-step-v1).

.EXAMPLE
    .\scripts\start_stem_server.ps1
    .\scripts\start_stem_server.ps1 -Port 8790 -IsolateStem off
#>
[CmdletBinding()]
param(
    [string]$HostAddr = "127.0.0.1",
    [int]$Port = 8790,
    [string]$Dtype = "bfloat16",
    [ValidateSet("auto", "demucs", "off")]
    [string]$IsolateStem = "auto",
    [switch]$NoCpuOffload,
    [string]$VenvPython = (Join-Path $env:USERPROFILE ".apollo\venv-stem-gpu\Scripts\python.exe"),
    [string]$CheckpointDir = (Join-Path $env:USERPROFILE ".apollo\models\ace-step-v1")
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent $PSScriptRoot
$ServerScript = Join-Path $RepoRoot "notebooks\apollo_slice12_ace_step_colab.py"

if (-not (Test-Path -LiteralPath $VenvPython)) {
    Write-Error "GPU sidecar Python not found at '$VenvPython'. Ensure ~/.apollo/venv-stem-gpu is installed."
    exit 1
}

if (-not (Test-Path -LiteralPath $ServerScript)) {
    Write-Error "ACE-Step server script not found at '$ServerScript'."
    exit 1
}

$ArgsList = @(
    $ServerScript,
    "--host", $HostAddr,
    "--port", "$Port",
    "--dtype", $Dtype,
    "--isolate-stem", $IsolateStem
)

if (Test-Path -LiteralPath $CheckpointDir) {
    $ArgsList += @("--checkpoint-dir", $CheckpointDir)
}

if (-not $NoCpuOffload) {
    $ArgsList += "--cpu-offload"
}

Write-Host "Starting Apollo ACE-Step Neural Stem Server on http://${HostAddr}:${Port} ..." -ForegroundColor Cyan
Write-Host "  Python:      $VenvPython" -ForegroundColor DarkGray
Write-Host "  Checkpoints: $CheckpointDir" -ForegroundColor DarkGray
Write-Host "  Dtype:       $Dtype | CPU Offload: $(-not $NoCpuOffload) | Isolate: $IsolateStem" -ForegroundColor DarkGray

& $VenvPython @ArgsList
