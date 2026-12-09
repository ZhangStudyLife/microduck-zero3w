$ErrorActionPreference = 'Stop'
$runner = Join-Path $PSScriptRoot 'verify.py'
$python = Get-Command python -CommandType Application -TotalCount 1 -ErrorAction SilentlyContinue
if (-not $python) {
    Write-Host '[FAIL] Python 3.11+ is required on PATH.'
    exit 1
}
& $python.Source -X utf8 $runner @args
exit $LASTEXITCODE
