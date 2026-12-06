# Builds Release, tests it, builds the installer and publishes a GitHub release with latest.json for the updater.
# HEAD must be committed and pushed; this never pushes. -DryRun stops before publishing.
param(
    [string]$Notes = "",
    # Markdown notes for the GitHub release page; -Notes still goes into latest.json for the updater.
    [string]$NotesFile = "",
    [string]$BuildDir = "build",
    [switch]$DryRun,
    [switch]$SkipBuild,
    [switch]$SkipTests,
    # Also upload the staged build to Steam (scripts\steam\upload.ps1).
    [switch]$Steam,
    # The Lila-3D checkout, whose download.json the site's Download button reads and whose gpu-drivers.json Lila fetches.
    # Left for you to commit and push.
    [string]$SiteDir = "$PSScriptRoot\..\..\..\Lila-3D"
)
$ErrorActionPreference = "Stop"
$repo = Resolve-Path "$PSScriptRoot\..\.."
Set-Location $repo

function Find-Gh {
    $cmd = Get-Command gh -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $link = "$env:LOCALAPPDATA\Microsoft\WinGet\Links\gh.exe"
    if (Test-Path $link) { return $link }
    throw "GitHub CLI not found. Install it with: winget install GitHub.cli"
}

$version = (Select-String -Path "$repo\CMakeLists.txt" -Pattern 'project\(Lila VERSION ([0-9.]+)').Matches[0].Groups[1].Value
$tag = "v$version"
"Releasing Lila $version ($tag)"

$head = git rev-parse HEAD
# A dry run only builds, so it works on uncommitted or unpublished work.
if (-not $DryRun) {
    if (git status --porcelain) { throw "Commit or stash your changes first: a release is built from HEAD." }
    git fetch --quiet origin
    if (-not (git branch -r --contains $head)) { throw "HEAD $head isn't on origin yet. Push it, then run this again." }
    if (git ls-remote --tags origin $tag) { throw "$tag already exists. Bump the version in CMakeLists.txt first." }
    & "$repo\scripts\release\symbols.ps1" -Check
}

# Seconds of source checks that would otherwise fail only after the build and most of the test gate.
if (-not $SkipTests) {
    $clashArgs = if (Test-Path "$BuildDir\compile_commands.json") { @("--build", $BuildDir) } else { @() }
    python -I "$repo\scripts\unity_clashes.py" @clashArgs
    if ($LASTEXITCODE -ne 0) { throw "Unity build clashes (listed above): rename the file-local names, or add the source to cmake\LilaUnitySkip.cmake." }
}

if (-not $SkipBuild) {
    cmd /c "scripts\env.cmd && cmake --build $BuildDir --config Release"
    if ($LASTEXITCODE -ne 0) { throw "Release build failed. If Lila is running from $BuildDir\bin\Release, close it." }
}
if (-not $SkipTests) {
    # Other sessions share this machine, so groom wall-clock budgets are reported only here; the nightly enforces them.
    $env:GROOMLAB_ENFORCE_BUDGETS = "0"
    cmd /c "scripts\env.cmd >nul 2>&1 && python scripts\quiet.py test $BuildDir Release -LE known_failing"
    if ($LASTEXITCODE -ne 0) { throw "Tests failed, full log in $BuildDir\last_test.log" }
}

# The list goes into the installer and the site, not the checkout, which must stay as committed. A vendor's site being down
# keeps that vendor's releases as they were and never stops a release.
New-Item -ItemType Directory -Force "$repo\build-installer" | Out-Null
$drivers = "$repo\build-installer\gpu-drivers.json"
Remove-Item $drivers -ErrorAction SilentlyContinue
python "$repo\scripts\update_gpu_drivers.py" $drivers "$repo\resources\gpu-drivers.json" "$SiteDir\gpu-drivers.json"
$driversStale = $LASTEXITCODE -ne 0
if (-not (Test-Path $drivers)) { Copy-Item "$repo\resources\gpu-drivers.json" $drivers }

& "$repo\scripts\installer\build.ps1" -Config Release -BuildDir $BuildDir -Notes $Notes -DriverList $drivers
$exe = "$repo\build-installer\Lila-$version-Setup.exe"
$manifest = "$repo\build-installer\latest.json"

if ($DryRun) {
    "Dry run: built $exe and $manifest; nothing published."
    if ($driversStale) { Write-Warning "GPU driver list: a source failed (see above)." }
    return
}

& "$repo\scripts\release\symbols.ps1" -Config Release -BuildDir $BuildDir

$gh = Find-Gh
# The release page lists patches and update manifests too; this header tells people which file installs Lila.
$header = "**To install Lila, download ``Lila-$version-Setup.exe`` below** (or use Download on https://lila-3d.github.io). The Patch files and .json files are for Lila's updater."
$notesArgs = if ($NotesFile) { @("--notes", "$header`n`n" + (Get-Content -Raw $NotesFile)) } elseif ($Notes) { @("--notes", "$header`n`n$Notes") } else { @("--notes", $header, "--generate-notes") }
$assets = @($exe, $manifest, "$repo\build-installer\files-$version.json") + @(Get-ChildItem "$repo\build-installer\Lila-$version-Patch-*.exe" | ForEach-Object FullName)
& $gh release create $tag @assets --target $head --title "Lila $version" @notesArgs
if ($LASTEXITCODE -ne 0) { throw "gh release create failed. Run 'gh auth login' if you haven't." }

if ($Steam) {
    & "$repo\scripts\steam\upload.ps1" -Config Release -BuildDir $BuildDir -SkipBuild -SkipSymbols
}
"Released $tag"

if (Test-Path "$SiteDir\index.html") {
    $latest = Get-Content $manifest -Raw | ConvertFrom-Json
    $site = [ordered]@{
        version = $version
        page = $latest.page
        platforms = [ordered]@{
            windows = [ordered]@{
                label = "Windows"
                requires = "Windows 10 or 11, 64-bit"
                installer = $latest.installer
                size = (Get-Item $exe).Length
                sha256 = $latest.sha256
            }
        }
    }
    [IO.File]::WriteAllText("$SiteDir\download.json", ($site | ConvertTo-Json -Depth 4) + "`n")
    Copy-Item $drivers "$SiteDir\gpu-drivers.json" -Force
    "Wrote $SiteDir\download.json and gpu-drivers.json: commit and push Lila-3D so the site's Download button serves $version."
} else {
    "No Lila-3D checkout at ${SiteDir}: the site's Download button still serves the previous version."
}
if ($driversStale) { Write-Warning "GPU driver list: a source failed (see above), so that vendor's releases were not updated. scripts\update_gpu_drivers.py needs a fix if its page or feed changed." }
