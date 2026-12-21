# obtener_rom.ps1 - Baja la ROM de ZX-V de su repositorio oficial y la deja en la tarjeta.
#
# ZX-V es un proyecto de Cronomantic: https://github.com/cronomantic/ZX-V
# ZXV-Pi no incluye su ROM: este script la baja de las versiones publicadas y
# deja en la tarjeta, sin cambiar nada, rom.bin y romdisk.bin. Las releases
# nuevas traen zxv-rom.zip (los dos ficheros y manifest.json, que se comprueba);
# si no lo traen (v1.1.0 y anteriores), se sacan de zxv_cpu.uf2 (zxv-uf2.zip).
# Hace lo mismo que obtener_rom.py, sin necesitar Python.
#
# Uso:  powershell -ExecutionPolicy Bypass -File obtener_rom.ps1 E:\
#       powershell -ExecutionPolicy Bypass -File obtener_rom.ps1 E:\ -Tag v1.1.0
param(
    [Parameter(Mandatory = $true)][string]$Destino,
    [string]$Tag = "",
    [string]$Zip = ""
)
$ErrorActionPreference = "Stop"
$Repo = "cronomantic/ZX-V"
$RomAddr = 0x10040000     # donde los carga ZXV-Pi (lo que pide manifest.json)
$DiskAddr = 0x10400000
$PifInterface = 7         # la interfaz con la plataforma que implementa ZXV-Pi
$RomStart = 0x10042000    # donde estan dentro del UF2 de la Pico CPU
$DiskStart = 0x10182000

function Fail($m) { Write-Host "ERROR: $m" -ForegroundColor Red; exit 1 }

if (-not (Test-Path -LiteralPath $Destino -PathType Container)) { Fail "no existe la carpeta $Destino" }
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
$hdr = @{ "User-Agent" = "zxv-pi-obtener-rom" }

if ($Zip) {
    $zbytes = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Zip))
    $ver = "(zip local)"
} else {
    $url = "https://api.github.com/repos/$Repo/releases/" + $(if ($Tag) { "tags/$Tag" } else { "latest" })
    $rel = Invoke-RestMethod -Uri $url -Headers $hdr
    $asset = $rel.assets | Where-Object { $_.name -eq "zxv-rom.zip" } | Select-Object -First 1
    if (-not $asset) { $asset = $rel.assets | Where-Object { $_.name -eq "zxv-uf2.zip" } | Select-Object -First 1 }
    if (-not $asset) { Fail "la release $($rel.tag_name) no tiene zxv-rom.zip ni zxv-uf2.zip" }
    $ver = $rel.tag_name
    Write-Host "ZX-V ${ver}: bajando $($asset.name) ($([int]($asset.size / 1024)) KB)..."
    $zbytes = (Invoke-WebRequest -Uri $asset.browser_download_url -Headers $hdr -UseBasicParsing).Content
}

Add-Type -AssemblyName System.IO.Compression
$za = New-Object IO.Compression.ZipArchive((New-Object IO.MemoryStream(, $zbytes)))

function Read-Entry($name) {
    $e = $za.Entries | Where-Object { $_.Name -eq $name } | Select-Object -First 1
    if (-not $e) { return $null }
    $m = New-Object IO.MemoryStream
    $e.Open().CopyTo($m)
    return , $m.ToArray()
}

function Write-Rom([byte[]]$rom, [byte[]]$disk) {
    [IO.File]::WriteAllBytes((Join-Path $Destino "rom.bin"), $rom)
    [IO.File]::WriteAllBytes((Join-Path $Destino "romdisk.bin"), $disk)
    Write-Host "  rom.bin: $($rom.Length) bytes"
    Write-Host "  romdisk.bin: $($disk.Length) bytes"
    Write-Host "Listo: ROM de ZX-V $ver en $Destino"
    Write-Host "ZX-V es un proyecto de Cronomantic: https://github.com/$Repo"
    exit 0
}

# zxv-rom.zip: los ficheros tal cual, comprobados con manifest.json
$manBytes = Read-Entry "manifest.json"
if ($manBytes) {
    $man = [Text.Encoding]::UTF8.GetString($manBytes) | ConvertFrom-Json
    # {"format": 1, "version", "interface", "rom": {"file", "address": "0x...", "max_size", "size", "sha256"}, "romdisk": {...}}
    Write-Host "  manifiesto: ZX-V $($man.version), interfaz $($man.interface)"
    if ($null -ne $man.interface -and [int]$man.interface -gt $PifInterface) {
        Write-Host "  AVISO: esta ROM conoce la interfaz $($man.interface) y ZXV-Pi llega a la ${PifInterface}: funcionara, pero puede que algo nuevo no este en ZXV-Pi" -ForegroundColor Yellow
    }
    $got = @{}
    foreach ($pair in @(@("rom", "rom.bin", $RomAddr), @("romdisk", "romdisk.bin", $DiskAddr))) {
        $key = $pair[0]; $fname = $pair[1]; $addr = $pair[2]
        $info = $man.$key
        if (-not $info) { Fail "manifest.json no describe $key" }
        $member = if ($info.file) { $info.file } else { $fname }
        $body = Read-Entry $member
        if (-not $body) { Fail "zxv-rom.zip no trae $member" }
        $want = if ($info.address -is [string]) { [Convert]::ToInt64($info.address.Replace("0x", ""), 16) } else { [int64]$info.address }
        if ($want -ne $addr) { Fail ("$fname va en 0x{0:X} segun el manifiesto y ZXV-Pi lo carga en 0x{1:X}: esta version ha cambiado la flash; prueba con -Tag v1.1.0" -f $want, $addr) }
        if ($null -ne $info.size -and [int64]$info.size -ne $body.Length) { Fail "${fname}: el tamano no coincide con el manifiesto" }
        if ($null -ne $info.max_size -and $body.Length -gt [int64]$info.max_size) { Fail "${fname}: mas grande que su hueco en la flash" }
        if ($info.sha256) {
            $h = -join ([Security.Cryptography.SHA256]::Create().ComputeHash($body) | ForEach-Object { $_.ToString("x2") })
            if ($h -ne $info.sha256.ToLower()) { Fail "${fname}: el sha256 no coincide con el manifiesto (zip danado)" }
        }
        $got[$fname] = $body
    }
    if ([Text.Encoding]::ASCII.GetString($got["romdisk.bin"], 0, 8) -ne "ZXVROMD1") { Fail "romdisk.bin no empieza por ZXVROMD1" }
    Write-Rom $got["rom.bin"] $got["romdisk.bin"]
}

# Respaldo: zxv-uf2.zip, sacando los dos tramos de zxv_cpu.uf2
$entry = $za.Entries | Where-Object { $_.Name -eq "zxv_cpu.uf2" } | Select-Object -First 1
if (-not $entry) { Fail "zxv-uf2.zip no trae zxv_cpu.uf2" }
$ms = New-Object IO.MemoryStream
$entry.Open().CopyTo($ms)
$uf2 = $ms.ToArray()

# Bloques del UF2 -> tramos seguidos de la flash
$blocks = New-Object System.Collections.Generic.List[object]
for ($off = 0; $off + 512 -le $uf2.Length; $off += 512) {
    if ([BitConverter]::ToInt32($uf2, $off) -ne 0x0A324655 -or
        [BitConverter]::ToInt32($uf2, $off + 4) -ne 0x9E5D5157 -or
        [BitConverter]::ToInt32($uf2, $off + 508) -ne 0x0AB16F30) { continue }
    if ([BitConverter]::ToUInt32($uf2, $off + 8) -band 1) { continue }
    $blocks.Add([pscustomobject]@{ Addr = [int64][BitConverter]::ToUInt32($uf2, $off + 12); Off = $off + 32; Size = [int][BitConverter]::ToUInt32($uf2, $off + 16) })
}
$blocks = $blocks | Sort-Object Addr

function Get-From([int64]$start) {
    $out = New-Object IO.MemoryStream
    $next = -1
    foreach ($b in $blocks) {
        if ($next -lt 0) {
            if ($start -ge $b.Addr -and $start -lt $b.Addr + $b.Size) {
                $skip = [int]($start - $b.Addr)
                $out.Write($uf2, $b.Off + $skip, $b.Size - $skip)
                $next = $b.Addr + $b.Size
            }
        } elseif ($b.Addr -eq $next) {
            $out.Write($uf2, $b.Off, $b.Size)
            $next += $b.Size
        } else { break }
    }
    return , $out.ToArray()
}

$rom = Get-From $RomStart
$disk = Get-From $DiskStart
if ($rom.Length -lt 0x10000 -or $rom.Length -gt 0x80000) { Fail "no encuentro la ROM donde esperaba (esta version ha cambiado la flash); prueba con -Tag v1.1.0" }
if ($disk.Length -lt 16 -or [Text.Encoding]::ASCII.GetString($disk, 0, 8) -ne "ZXVROMD1") { Fail "no encuentro el disco ROM; prueba con -Tag v1.1.0" }
$dsize = [BitConverter]::ToUInt32($disk, 8)
if ($dsize -lt 16 -or $dsize -gt $disk.Length) { Fail "el tamano del disco ROM no cuadra" }
$disk = $disk[0..($dsize - 1)]

Write-Rom $rom ([byte[]]$disk)
