param([string]$Keys="s",[int]$Ms=2500)
$p=New-Object System.IO.Ports.SerialPort "COM5",115200
$p.DtrEnable=$true; $p.ReadTimeout=200
try { $p.Open() } catch { "OPEN FAILED: " + $_.Exception.Message; exit 1 }
$sw=[Diagnostics.Stopwatch]::StartNew(); Start-Sleep -Milliseconds 700; $o=$p.ReadExisting()
foreach($k in $Keys.ToCharArray()){ $p.Write([string]$k); Start-Sleep -Milliseconds 400; $o+="`n--- key $k ---`n"+$p.ReadExisting() }
while($sw.ElapsedMilliseconds -lt $Ms){ Start-Sleep -Milliseconds 100; $o+=$p.ReadExisting() }
$p.Close(); $o
