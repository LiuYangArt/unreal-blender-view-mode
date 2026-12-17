<#
.SYNOPSIS
    Link or copy UnrealBlenderViewMode into any Unreal Engine project's Plugins directory.
.PARAMETER ProjectDir
    Target Unreal Engine project root directory (containing *.uproject).
.PARAMETER Mode
    'Junction' (default, live link to this repo) or 'Copy' (standalone snapshot copy for VCS like Perforce/Lore).
#>
param(
    [Parameter(Mandatory = $true)]
    [string]$ProjectDir,

    [ValidateSet("Junction", "Copy")]
    [string]$Mode = "Junction"
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$PluginName = "UnrealBlenderViewMode"
$PluginsDir = Join-Path $ProjectDir "Plugins"
$TargetDir = Join-Path $PluginsDir $PluginName

if (-not (Test-Path $ProjectDir)) {
    throw "Project directory not found: $ProjectDir"
}

if (-not (Test-Path $PluginsDir)) {
    New-Item -ItemType Directory -Path $PluginsDir | Out-Null
}

if (Test-Path $TargetDir) {
    $Item = Get-Item $TargetDir -Force
    if ($Item.Attributes -band [IO.FileAttributes]::ReparsePoint) {
        Remove-Item $TargetDir -Force
    } elseif ($Mode -eq "Copy") {
        Remove-Item $TargetDir -Recurse -Force
    } else {
        throw "Target path already exists and is not a junction: $TargetDir"
    }
}

if ($Mode -eq "Junction") {
    New-Item -ItemType Junction -Path $TargetDir -Target $RepoRoot | Out-Null
    Write-Host "Linked $TargetDir -> $RepoRoot (Junction)" -ForegroundColor Green
} else {
    New-Item -ItemType Directory -Path $TargetDir | Out-Null
    Copy-Item (Join-Path $RepoRoot "UnrealBlenderViewMode.uplugin") $TargetDir -Force
    Copy-Item (Join-Path $RepoRoot "Source") $TargetDir -Recurse -Force
    Copy-Item (Join-Path $RepoRoot "README.md") $TargetDir -Force
    Write-Host "Copied $PluginName into $TargetDir" -ForegroundColor Green
}
