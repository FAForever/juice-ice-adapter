param(
    [switch]$SkipE2E,
    [switch]$SkipDocs
)

$ErrorActionPreference = "Stop"

cmake --build --preset windows-x64-release
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

ctest --test-dir build/windows-x64-release -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipE2E) {
    $goCmd = Get-Command go -ErrorAction SilentlyContinue
    if ($null -eq $goCmd) {
        Write-Warning "Go not found in PATH; skipping tests/e2e (pass -SkipE2E to silence)."
    } else {
        $adapterExe = (Resolve-Path "build/windows-x64-release/Release/juice-ice-adapter.exe").Path
        Push-Location tests/e2e
        try {
            $env:JUICE_ADAPTER_EXE = $adapterExe
            & $goCmd.Source test -short -count=1 ./...
            if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        } finally {
            Pop-Location
        }
    }
}

if (-not $SkipDocs) {
    $pythonExe = $null
    foreach ($candidate in @("python", "python3", "py")) {
        $cmd = Get-Command $candidate -ErrorAction SilentlyContinue
        if ($null -ne $cmd -and $cmd.Source -notlike "*\WindowsApps\*") {
            $pythonExe = $cmd.Source
            break
        }
    }
    if ($null -eq $pythonExe) {
        Write-Error "Python 3 not found in PATH (skipping WindowsApps alias). Install Python or pass -SkipDocs."
        exit 1
    }
    if ([System.IO.Path]::GetFileNameWithoutExtension($pythonExe) -eq "py") {
        & $pythonExe -3 scripts/check-docs.py --compile-examples
    } else {
        & $pythonExe scripts/check-docs.py --compile-examples
    }
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
