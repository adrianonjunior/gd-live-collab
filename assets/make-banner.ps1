# Builds the README banner from the animated logo (assets/logo.gif):
#   assets/banner-poster.gif  animated, title and chip colors cycle with the logo
#   assets/banner.png  static first frame (GitHub social preview)
# Needs Microsoft Edge (renders the SVG), ffmpeg and ImageMagick on PATH.
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$work = Join-Path $env:TEMP "livecollab-banner"
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $work | Out-Null

magick "$here\logo.gif" -coalesce -strip "$work\logo-%d.png"
$frames = (Get-ChildItem "$work\logo-*.png").Count
# fill color of each logo frame, in order (the logo cycles through the rainbow)
$hue = @('#FA3B54','#FA8713','#FDBA02','#F7F514','#97F728','#2DF5BE','#2BD5F9','#2F88F8','#754FF7','#E945F7','#F942BD','#FB2D45')
$ink = '#1a1020'

# pastel diagonal rainbow stripes (static)
$stripes = ""
for ($i = -8; $i -lt 30; $i++) {
    $x = $i * 90
    $stripes += "<path d='M$x 0L$($x + 90) 0L$($x + 90 - 640) 640L$($x - 640) 640Z' fill='$($hue[(($i % 12) + 12) % 12])'/>"
}

function Title([string]$text, [int]$frame) {
    $spans = ""
    for ($i = 0; $i -lt $text.Length; $i++) { $spans += "<tspan fill='$($hue[($i + $frame) % 12])'>$($text[$i])</tspan>" }
    $font = "font-family='Arial Black, sans-serif' font-size='120' text-anchor='middle' stroke='$ink' stroke-width='16' stroke-linejoin='round'"
    "<text x='647' y='429' $font fill='$ink'>$text</text><text x='640' y='420' $font paint-order='stroke'>$spans</text>"
}

function Chip($x, $w, $text, $fill) {
    "<rect x='$x' y='516' width='$w' height='46' rx='23' fill='$fill' stroke='$ink' stroke-width='5'/>" +
    "<text x='$($x + $w / 2)' y='547' text-anchor='middle' font-family='Segoe UI, sans-serif' font-weight='800' font-size='20' fill='$ink'>$text</text>"
}

$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
for ($f = 0; $f -lt $frames; $f++) {
    $svg = @"
<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 1280 640' width='1280' height='640'>
  <rect width='1280' height='640' fill='#ffffff'/>
  <g opacity='.28'>$stripes</g>
  <rect width='1280' height='640' fill='#ffffff' opacity='.35'/>
  <rect x='24' y='24' width='1232' height='592' rx='40' fill='none' stroke='$ink' stroke-width='8'/>
  <image x='490' y='28' width='300' height='266' href='logo-$f.png'/>
  $(Title 'LIVE COLLAB' $f)
  <text x='640' y='482' text-anchor='middle' font-family='Segoe UI, sans-serif' font-weight='800' font-size='34' fill='$ink'>Build Geometry Dash levels together, in real time</text>
  $(Chip 368 170 'Up to 5 players' $hue[($f + 6) % 12]) $(Chip 552 142 'Self-hosted' $hue[($f + 3) % 12]) $(Chip 708 206 'Play while editing' $hue[($f + 10) % 12])
</svg>
"@
    Set-Content "$work\banner-$f.svg" $svg -Encoding utf8
    $url = "file:///" + ("$work\banner-$f.svg" -replace '\\', '/')
    & $edge --headless=new --disable-gpu --hide-scrollbars --window-size=1280,640 "--screenshot=$work\banner-$f.png" $url 2>$null | Out-Null
    while (-not (Test-Path "$work\banner-$f.png")) { Start-Sleep -Milliseconds 200 }
}
Start-Sleep 1
Copy-Item "$work\banner-0.png" "$here\banner.png" -Force
# 12 frames at 120 ms, like the logo; one shared palette keeps colors stable
ffmpeg -y -loglevel error -framerate 25/3 -i "$work\banner-%d.png" -vf "scale=960:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=160:stats_mode=full[p];[b][p]paletteuse=dither=none" -loop 0 "$here\banner-poster.gif"
Get-Item "$here\banner-poster.gif", "$here\banner.png" | ForEach-Object { "$($_.Name) $([int]($_.Length / 1KB)) KB" }
