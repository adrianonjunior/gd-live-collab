# Builds the README banner from the animated logo (assets/logo.gif):
#   assets/banner.gif  animated, colors cycle with the logo
#   assets/banner.png  static first frame (GitHub social preview)
# Needs Microsoft Edge (renders the SVG), ffmpeg and ImageMagick on PATH.
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$work = Join-Path $env:TEMP "livecollab-banner"
Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $work | Out-Null

# logo frames (transparent PNGs)
magick "$here\logo.gif" -coalesce -strip "$work\logo-%d.png"
$frames = (Get-ChildItem "$work\logo-*.png").Count
# fill color of each logo frame, in order (the logo cycles through the rainbow)
$hue = @('#FA3B54','#FA8713','#FDBA02','#F7F514','#97F728','#2DF5BE','#2BD5F9','#2F88F8','#754FF7','#E945F7','#F942BD','#FB2D45')

# sunburst behind the logo
$cx = 300; $cy = 300; $rays = ""
for ($i = 0; $i -lt 18; $i++) {
    $a1 = [math]::PI * 2 * $i / 18; $a2 = $a1 + [math]::PI / 18
    $rays += "M$cx $cy L$([int]($cx + 1600 * [math]::Cos($a1))) $([int]($cy + 1600 * [math]::Sin($a1))) L$([int]($cx + 1600 * [math]::Cos($a2))) $([int]($cy + 1600 * [math]::Sin($a2)))Z"
}

function Title([string]$text, [int]$x, [int]$y, [int]$size, [int]$offset, [int]$frame) {
    $spans = ""
    for ($i = 0; $i -lt $text.Length; $i++) { $spans += "<tspan fill='$($hue[($i + $offset + $frame) % 12])'>$($text[$i])</tspan>" }
    $font = "font-family='Arial Black, sans-serif' font-size='$size' letter-spacing='2'"
    "<text x='$($x + 8)' y='$($y + 10)' $font fill='#1a1020' stroke='#1a1020' stroke-width='18' stroke-linejoin='round'>$text</text>" +
    "<text x='$x' y='$y' $font stroke='#1a1020' stroke-width='18' stroke-linejoin='round' paint-order='stroke'>$spans</text>"
}

function Sparkle([int]$x, [int]$y, [double]$s, [string]$color) {
    "<path transform='translate($x $y) scale($s)' d='M0 -30 Q5 -5 30 0 Q5 5 0 30 Q-5 5 -30 0 Q-5 -5 0 -30Z' fill='$color' stroke='#1a1020' stroke-width='$([math]::Round(5 / $s, 1))' stroke-linejoin='round'/>"
}

$edge = "${env:ProgramFiles(x86)}\Microsoft\Edge\Application\msedge.exe"
for ($f = 0; $f -lt $frames; $f++) {
    $c = { param($k) $hue[($f + $k) % 12] }
    $tiles = ""
    for ($t = 0; $t -lt 17; $t++) {
        $fill = if ($t % 2) { '#ffd166' } else { '#ffbf3f' }
        $tiles += "<rect x='$($t * 80 - 20)' y='560' width='80' height='80' fill='$fill' stroke='#1a1020' stroke-width='6'/>"
    }
    $svg = @"
<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink' viewBox='0 0 1280 640' width='1280' height='640'>
  <rect width='1280' height='640' fill='#fff1d0'/>
  <path d='$rays' fill='#ffe2a6'/>
  <ellipse cx='300' cy='300' rx='250' ry='240' fill='#fff8e8' opacity='.8'/>
  $tiles
  <path d='M1156 560L1182 512L1208 560ZM1208 560L1234 512L1260 560Z' fill='#ffffff' stroke='#1a1020' stroke-width='6' stroke-linejoin='round'/>
  $(Sparkle 110 80 1.1 (& $c 3)) $(Sparkle 540 520 0.8 (& $c 6)) $(Sparkle 1210 90 1.0 (& $c 9)) $(Sparkle 640 60 0.6 (& $c 1)) $(Sparkle 70 480 0.7 (& $c 8))
  <image x='86' y='96' width='420' height='373' href='logo-$f.png'/>
  $(Title 'LIVE' 590 205 132 0 $f)
  $(Title 'COLLAB' 590 345 132 4 $f)
  <g transform='rotate(-2 860 410)'>
    <rect x='592' y='378' width='560' height='64' rx='18' fill='#ffffff' stroke='#1a1020' stroke-width='6'/>
    <text x='872' y='421' text-anchor='middle' font-family='Segoe UI, sans-serif' font-weight='800' font-size='30' fill='#1a1020'>Build GD levels together, live!</text>
  </g>
  <g font-family='Segoe UI, sans-serif' font-weight='800' font-size='20' fill='#1a1020' text-anchor='middle'>
    <rect x='596' y='462' width='170' height='48' rx='24' fill='$(& $c 6)' stroke='#1a1020' stroke-width='5'/><text x='681' y='493'>Up to 5 players</text>
    <rect x='778' y='462' width='140' height='48' rx='24' fill='$(& $c 3)' stroke='#1a1020' stroke-width='5'/><text x='848' y='493'>Self-hosted</text>
    <rect x='930' y='462' width='210' height='48' rx='24' fill='$(& $c 10)' stroke='#1a1020' stroke-width='5'/><text x='1035' y='493'>Play while editing</text>
  </g>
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
ffmpeg -y -loglevel error -framerate 25/3 -i "$work\banner-%d.png" -vf "scale=960:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=128:stats_mode=full[p];[b][p]paletteuse=dither=none" -loop 0 "$here\banner.gif"
Get-Item "$here\banner.gif", "$here\banner.png" | ForEach-Object { "$($_.Name) $([int]($_.Length / 1KB)) KB" }
