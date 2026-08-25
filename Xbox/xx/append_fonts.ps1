param(
    [Parameter(Mandatory=$true)][string]$Xex,
    [Parameter(Mandatory=$true)][string]$FontDir
)

$ErrorActionPreference = 'Stop'

# ---------------------------------------------------------------------------
# Bundles the PGF fonts from flash0\font and appends them to the built xex.
# The game self-extracts them to game:\flash0\font\ on first boot.
#
# Appended blob layout (everything big-endian so the PPC game reads it directly):
#   [font data 0][font data 1]...[font data N][entries table][footer]
#   entries table (size = 24*count):
#     entry[count]:  char name[16]; u32 offset; u32 size  (offset relative to blob start)
#   footer (fixed 20 bytes, sits right before EOF):
#     u32 version   = 1
#     u32 count     = number of fonts
#     u32 totalSize = size of the whole appended area (data + table + footer)
#     u32 tableSize = size of the entries table
#     u32 magic     = 0x50474642 ("PGFB")  -- last 4 bytes of the file, used for idempotency
#
# Idempotent: if the xex already carries the footer magic it is left untouched.
# ---------------------------------------------------------------------------

if (-not (Test-Path -LiteralPath $FontDir)) {
    Write-Host "append_fonts: font directory not found: $FontDir"
    exit 1
}

$files = @(Get-ChildItem -LiteralPath $FontDir -Filter '*.pgf' | Sort-Object Name)
if ($files.Count -eq 0) {
    Write-Host "append_fonts: no .pgf files found in $FontDir"
    exit 1
}

function Test-Appended {
    param([string]$path)
    if (-not (Test-Path -LiteralPath $path)) { return $false }
    $fs = [System.IO.File]::Open($path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read)
    try {
        if ($fs.Length -lt 16) { return $false }
        $fs.Seek(-4, [System.IO.SeekOrigin]::End) | Out-Null
        $b = New-Object byte[] 4
        [void]$fs.Read($b, 0, 4)
        return ($b[0] -eq 0x50 -and $b[1] -eq 0x47 -and $b[2] -eq 0x46 -and $b[3] -eq 0x42)
    } finally {
        $fs.Dispose()
    }
}

if (Test-Appended $Xex) {
    Write-Host "append_fonts: $Xex already contains bundled fonts, skipping"
    exit 0
}

if (-not (Test-Path -LiteralPath $Xex)) {
    Write-Host "append_fonts: xex not found: $Xex"
    exit 1
}

$bytes = New-Object System.Collections.Generic.List[byte]
$offsets = @()
$running = [long]0

foreach ($f in $files) {
    $raw = [System.IO.File]::ReadAllBytes($f.FullName)
    foreach ($b in $raw) { $bytes.Add($b) }
    $offsets += ,@($running, [long]$raw.Length)
    $running += $raw.Length
}

$count      = [uint32]$files.Count
$tableSize  = [long]($count * 24)
$footerSize = [long]20
$totalSize  = [long]($running + $tableSize + $footerSize)

function Write-BE32([System.Collections.Generic.List[byte]]$list, [uint32]$val) {
    $list.Add([byte](($val -shr 24) -band 0xFF))
    $list.Add([byte](($val -shr 16) -band 0xFF))
    $list.Add([byte](($val -shr 8)  -band 0xFF))
    $list.Add([byte]($val -band 0xFF))
}

for ($i = 0; $i -lt $count; $i++) {
    $name = [System.IO.Path]::GetFileName($files[$i].Name)
    $nb = [System.Text.Encoding]::ASCII.GetBytes($name)
    for ($j = 0; $j -lt 16; $j++) {
        if ($j -lt $nb.Length) { $bytes.Add($nb[$j]) } else { $bytes.Add(0) }
    }
    Write-BE32 $bytes ([uint32]$offsets[$i][0])
    Write-BE32 $bytes ([uint32]$offsets[$i][1])
}

# footer (fixed 20 bytes) -- magic last so the file's final 4 bytes are "PGFB"
Write-BE32 $bytes 1
Write-BE32 $bytes $count
Write-BE32 $bytes ([uint32]$totalSize)
Write-BE32 $bytes ([uint32]$tableSize)
Write-BE32 $bytes 0x50474642

$blob = $bytes.ToArray()

$fs = [System.IO.File]::Open($Xex, [System.IO.FileMode]::Append, [System.IO.FileAccess]::Write)
try {
    $fs.Write($blob, 0, $blob.Length)
} finally {
    $fs.Dispose()
}

Write-Host "append_fonts: appended $($blob.Length) bytes ($count fonts, $($running) data bytes) to $Xex"
exit 0
