$p=New-Object System.IO.Ports.SerialPort "COM5",115200
$p.DtrEnable=$true
try { $p.Open() } catch { "OPEN FAILED: " + $_.Exception.Message; exit 1 }
Start-Sleep -Milliseconds 500; [void]$p.ReadExisting(); $sw=[Diagnostics.Stopwatch]::StartNew()
for($i=0;$i -lt 21;$i++){ while($sw.ElapsedMilliseconds -lt 1000*$i){ Start-Sleep -Milliseconds 1 }; $t=$sw.Elapsed.TotalMilliseconds; $p.Write("s"); Start-Sleep -Milliseconds 150; $x=$p.ReadExisting(); $u=($x -split "`n" | Where-Object { $_ -match '# usb' }); $c=($x -split "`n" | Where-Object { $_ -match '# n ' }); "T $t $u $c" }
$p.Close()
