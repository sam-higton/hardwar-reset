# Puts several PNGs side by side (each scaled to the given width) so a sequence of captures can be compared at a glance.
param([Parameter(Mandatory)][string[]]$In, [Parameter(Mandatory)][string]$Out, [int]$Width = 640, [int]$Columns = 3)
Add-Type -AssemblyName System.Drawing
$In = @($In | ForEach-Object { $_ -split ',' })
$imgs = $In | ForEach-Object { [System.Drawing.Bitmap]::FromFile((Resolve-Path $_)) }
$h = [int]($imgs[0].Height * $Width / $imgs[0].Width)
$rows = [int][math]::Ceiling($imgs.Count / $Columns)
$dst = New-Object System.Drawing.Bitmap ($Width * [math]::Min($Columns, $imgs.Count)), ($h * $rows)
$g = [System.Drawing.Graphics]::FromImage($dst)
$g.InterpolationMode = 'HighQualityBicubic'
for ($i = 0; $i -lt $imgs.Count; $i++) { $g.DrawImage($imgs[$i], ($i % $Columns) * $Width, [int][math]::Floor($i / $Columns) * $h, $Width, $h) }
$g.Dispose(); $imgs | ForEach-Object { $_.Dispose() }
$dst.Save($Out, [System.Drawing.Imaging.ImageFormat]::Png); $dst.Dispose()
Write-Output "$Out"
