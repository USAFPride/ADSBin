# Single receiver RC2 maintenance window

**No hardware action is authorized by this document.** In Windows PowerShell ISE use the ESP-IDF 6.0.3 environment and run only one selected block at a time with F8. Never run this file as a whole. Keep this ISE session open. Read-only means no persistent writes. Opening COM5, entering the ROM loader and reading flash interrupt reception and may reset the board. Keep transcripts disabled and all device evidence private.

## 1. Offline preparation

Resolve PR review, CI and release review first. The functions below are definitions only. Verify the original RC2 candidate, working archive, tool version and equal sector extents. Never use a freshly built bootloader, partition table, OTA initializer, merged image or generic flash target. The expected original and candidate applications occupy the same number of 4 KiB sectors.

~~~powershell
$ErrorActionPreference = 'Stop'
$base = 'C:\esp\projects\ADSBin\kat-local'
$work = Join-Path $base 'preinstall'
$rc = Join-Path $base 'hardening2'
$archive = Join-Path $base 'reliability31-maintenance'
$build = Join-Path $rc 'build-validation-v1-maintenance'
$bin = Join-Path $build 'adsbin.bin'
$old = Join-Path $archive 'adsbin.bin'
$py = (Get-Command python.exe -CommandType Application | Select-Object -First 1).Source
$validator = Join-Path $work 'tools\validation\verify_rollback.py'
$expected = '2fe3ca43a64437dcd39f10fae6c88846da139ef42c0c8932b1c4b01dfc6209a3'
$expectedElf = 'b475017ee3976b18dbad3bfd102ed07530264946921606177a8c49c5075622ae'
$prior = '1e8eba7556d71382f91a71343fbebeead4ad1771a5746cdd9e7cd60814adf36c'
function Assert-ReceiverHash([string]$FileName,[string]$Digest) {
    if ((Get-FileHash -LiteralPath $FileName -Algorithm SHA256).Hash -ne $Digest) {
        throw "Hash mismatch for $FileName"
    }
}
function Confirm-ReceiverArchive {
    & $py $validator $archive
    if ($LASTEXITCODE -ne 0) { throw 'Rollback archive rejected' }
    Assert-ReceiverHash $old $prior
}
function Confirm-ReceiverCandidate {
    Assert-ReceiverHash $bin $expected
    Assert-ReceiverHash "$build\adsbin.elf" $expectedElf
    Assert-ReceiverHash "$rc\dependencies.lock" 'd085294bc295e4a437da2810a2f3678adbe07670578fc70f35804b8a47e9e473'
    if ([Math]::Ceiling((Get-Item $bin).Length / 4096) -ne [Math]::Ceiling((Get-Item $old).Length / 4096)) {
        throw 'Write extents differ'
    }
}
Confirm-ReceiverArchive
Confirm-ReceiverCandidate
& $py "$work\tools\validation\check_build.py" maintenance "$build.config" $build
if ($LASTEXITCODE -ne 0) { throw 'Configuration mismatch' }
& $py -c "import importlib.metadata as m,sys; sys.exit(m.version('esptool')!='5.6.0')"
if ($LASTEXITCODE -ne 0) { throw 'Review esptool version' }
$readOK = $false
$writeOK = $false
$ready = $false
~~~

Before the window, arrange stable power, local physical recovery access, a named operator, a downtime limit with reserved restoration time and two independent protected local backup destinations outside Git. Test offline access to the prior image, recovery tools and this procedure without relying on receiver Wi-Fi. If the application cannot start, local ROM download access must still be possible. Stop if this cannot be established.

## 2. Read-only inspection after separate hardware authorization

Confirm COM5 is the P4 console, close all other port clients and verify that permission covers reset, download mode and readback. Never open the C6 interface. In ISE enter a new private folder on each protected volume. Keep the original console output private. If needed, use one authorized normal restart with BOOT released to observe a complete startup. The reader filters output and sends no commands.

~~~powershell
if ((Read-Host 'Separate read and reset authority confirmed. Type READ COM5') -cne 'READ COM5') { throw 'Stop' }
$readOK = $true
$vault = Read-Host 'New protected local folder outside the repository'
$backup = Read-Host 'New independent protected offline backup folder'
foreach ($folder in @($vault,$backup)) {
    if ($folder -notmatch '^[A-Za-z]:\\' -or (Test-Path -LiteralPath $folder)) { throw 'Use new local directories' }
    [void][System.IO.Directory]::CreateDirectory($folder)
}
function Show-ReceiverStatus([int]$Seconds) {
    if (!$readOK) { throw 'Read approval absent' }
    $uart = [System.IO.Ports.SerialPort]::new('COM5',115200,'None',8,'One')
    $uart.DtrEnable = $false
    $uart.RtsEnable = $false
    $uart.ReadTimeout = 1200
    try {
        $uart.Open()
        $end = [DateTime]::UtcNow.AddSeconds($Seconds)
        while ([DateTime]::UtcNow -lt $end) {
            try { $line = $uart.ReadLine() } catch [TimeoutException] { continue }
            if ($line -match 'panic|Guru Meditation|Brownout|watchdog triggered|invalid partition|OVERTEMP') {
                throw 'Health fault. Stop the trial.'
            }
            if ($line -match 'Loaded app from partition at offset|App version:|ELF file SHA256:|chip revision:| (rf_diag|usb_perf|pipeline_timing|demod1090|traffic_diag|beast_diag|beast_perf|diag_timing):') {
                Write-Host $line
            }
        }
    } finally {
        $uart.Dispose()
    }
}
Show-ReceiverStatus 90
~~~

Require the prior normal boot version ba05628-dirty, ELF prefix 8b500dbfe194, no fallback and compatible P4 revision at least 3.01. Confirm the **observed** running offset, never a default. The two 3 MiB slots begin at 0x20000 and 0x320000. Capture the baseline during the authorized window before entering download mode. See phase 5 for equivalent observations.

~~~powershell
$offset = (Read-Host 'Observed normal boot offset in hex').Trim()
if ($offset -notin '0x20000','0x320000') { throw 'Unknown running slot' }
function Invoke-ReceiverTool([string]$After,[string[]]$Operation) {
    if (!$readOK) { throw 'No authority' }
    if ($Operation[0] -notin 'read-flash','get-security-info','verify-flash','write-flash') { throw 'Unsupported operation' }
    if ($Operation[0] -eq 'write-flash' -and !$writeOK) { throw 'Write gate closed' }
    $options = @('-m','esptool','--chip','esp32p4','--port','COM5','--baud','460800','--before','default-reset','--after',$After)
    & $py @options @Operation
    if ($LASTEXITCODE -ne 0) { throw 'Device operation failed. Stop and assess recovery.' }
}
function Read-ReceiverRegion([string]$Start,[string]$Length,[string]$Name,[string]$After) {
    $dest = Join-Path $vault $Name
    if (Test-Path -LiteralPath $dest) { throw 'Preserve existing evidence' }
    Invoke-ReceiverTool $After @('read-flash',$Start,$Length,$dest)
    if ((Get-Item -LiteralPath $dest).Length -ne [int]$Length) { throw 'Short read' }
}
Invoke-ReceiverTool 'hard-reset' @('get-security-info')
~~~

Manually require the correct chip, unrestricted download mode, no flash encryption or secure boot and compatible security state. If absent, unclear or unexpected, stop. Do not override security checks. Ensure a stable serial connection and a verified way to enter download mode independently of application startup.

~~~powershell
if ((Read-Host 'Verified normal boot, security and recovery. Type INSPECT') -cne 'INSPECT') { throw 'Stop' }
Read-ReceiverRegion '0x2000' '23936' 'boot.bin' 'no-reset'
Read-ReceiverRegion '0x8000' '3072' 'table.bin' 'no-reset'
Read-ReceiverRegion '0xf000' '8192' 'ota.bin' 'no-reset'
Read-ReceiverRegion $offset '0x300000' 'slot1.bin' 'no-reset'
Read-ReceiverRegion $offset '0x300000' 'slot2.bin' 'hard-reset'
function Confirm-ReceiverEvidence {
    Confirm-ReceiverArchive
    if ($offset -notin '0x20000','0x320000') { throw 'Invalid slot' }
    & $py $validator $archive $vault $offset
    if ($LASTEXITCODE -ne 0) { throw 'Unverified running image, bootloader, layout or OTA' }
}
Confirm-ReceiverEvidence
$slotHash = (Get-FileHash -LiteralPath "$vault\slot1.bin").Hash
$otaHash = (Get-FileHash -LiteralPath "$vault\ota.bin").Hash
foreach ($name in 'slot1.bin','boot.bin','table.bin','ota.bin') {
    Copy-Item -LiteralPath "$vault\$name" -Destination $backup
    Assert-ReceiverHash "$backup\$name" (Get-FileHash -LiteralPath "$vault\$name").Hash
}
Copy-Item -LiteralPath $old -Destination "$backup\prior.bin"
Assert-ReceiverHash "$backup\prior.bin" $prior
$ready = $true
~~~

Record offset and digests independently. Confirm normal service returned. Blank or unsettled OTA metadata, CRC failure, changed loader or table, inconsistent copies, unknown tail data or newer firmware stop this plan. Do not repair metadata. The offline archive alone cannot establish the running slot.

## 3. Installation only after separate write and emergency restoration approval

Do not continue automatically after inspection. Confirm the same physical device, unchanged normal boot identity, time budget and approved recovery access. Stop if the ISE session or device identity changed. Reinspect before a new window. The functions in this block restrict the target to the confirmed running slot. Recheck the loader, table, OTA and old application immediately before replacement. Only the application is written. A failed in-place update can prevent normal boot.

~~~powershell
if (!$ready) { throw 'Missing inspection' }
if ((Read-Host 'Separate installation and immediate rollback authorization. Type INSTALL RC2') -cne 'INSTALL RC2') { throw 'Stop' }
function Confirm-ReceiverLayout([string]$Prefix) {
    Confirm-ReceiverEvidence
    Assert-ReceiverHash "$backup\slot1.bin" $slotHash
    Assert-ReceiverHash "$backup\prior.bin" $prior
    Read-ReceiverRegion '0x2000' '23936' "$Prefix-boot.bin" 'no-reset'
    Read-ReceiverRegion '0x8000' '3072' "$Prefix-table.bin" 'no-reset'
    Read-ReceiverRegion '0xf000' '8192' "$Prefix-ota.bin" 'no-reset'
    Assert-ReceiverHash "$vault\$Prefix-boot.bin" (Get-FileHash "$vault\boot.bin").Hash
    Assert-ReceiverHash "$vault\$Prefix-table.bin" (Get-FileHash "$vault\table.bin").Hash
    Assert-ReceiverHash "$vault\$Prefix-ota.bin" $otaHash
}
function Write-ReceiverApplication([string]$Image,[string]$Digest) {
    if (!$ready -or $offset -notin '0x20000','0x320000') { throw 'Missing preflight' }
    Assert-ReceiverHash $Image $Digest
    try {
        $writeOK = $true
        Invoke-ReceiverTool 'no-reset' @('write-flash',$offset,$Image)
    } finally {
        $writeOK = $false
    }
    Invoke-ReceiverTool 'hard-reset' @('verify-flash',$offset,$Image)
}
Confirm-ReceiverCandidate
Confirm-ReceiverLayout 'before'
Read-ReceiverRegion $offset '0x300000' 'before-slot.bin' 'no-reset'
Assert-ReceiverHash "$vault\before-slot.bin" $slotHash
Write-ReceiverApplication $bin $expected
Show-ReceiverStatus 90
~~~

Confirm normal boot at the original offset, 1.0-rc2-maintenance, ELF prefix b475017ee397, retained configuration, protected management, normal RF and forwarding. Confirm unchanged layout after boot using the next block, then check normal service again. Reading the layout resets the receiver. Exclude this from endurance timing.

~~~powershell
Confirm-ReceiverLayout 'installed'
Read-ReceiverRegion $offset '0x300000' 'installed-slot.bin' 'hard-reset'
& $py -c "import pathlib,sys; a,b=[pathlib.Path(x).read_bytes() for x in sys.argv[1:]]; sys.exit(b!=a.ljust(0x300000,b'\xff'))" $bin "$vault\installed-slot.bin"
if ($LASTEXITCODE -ne 0) { throw 'Installed slot mismatch' }
Show-ReceiverStatus 90
~~~

## 4. Rollback only on a stop condition or planned restoration

Skip this block during a healthy approved trial. Use the preauthorized recovery scope for an interrupted write, boot loop, verification failure, lost service, security regression, unexpected loss, timing corruption, thermal trouble or expired window. If the application will not boot, use the independently confirmed P4 ROM recovery method. If identity, layout or power is uncertain or local loader access fails, stop for a separate recovery decision. Do not try other offsets. No blanket erase, OTA edits or bootloader replacement.

~~~powershell
if (!$ready -or (Read-Host 'Authorized restoration to the same slot. Type RESTORE PRIOR') -cne 'RESTORE PRIOR') { throw 'Stop' }
Confirm-ReceiverLayout 'restore'
Write-ReceiverApplication "$backup\prior.bin" $prior
Show-ReceiverStatus 90
Confirm-ReceiverLayout 'restored'
Read-ReceiverRegion $offset '0x300000' 'restored-slot.bin' 'hard-reset'
Assert-ReceiverHash "$vault\restored-slot.bin" $slotHash
Show-ReceiverStatus 90
$ready = $false
$readOK = $false
~~~

The verified archived application covers the same sectors as the candidate. The restored entire slot, including erased tail, must match the saved copy. Require original offset, version and ELF prefix, unchanged OTA and normal management and reception. Application restoration cannot undo changes to credentials. Never change NVS, provisioning, C6, bootloader, partition table, the other application or eFuses.

## 5. Paired measurement and endurance

For the healthy trial go here directly from phase 3. Run the paired block once before inspection reads on the baseline and once after all candidate verification resets. Require separate authorization for the entire observation period. Keep RF settings, logging, load and polling comparable. Opening a monitor can reset the board. Keep one session open through each observation and exclude the first five minutes. Record private deltas over the remaining 30 minutes. Stop on a reset during measurement.

~~~powershell
if ((Read-Host 'Authorized paired observation. Type OBSERVE') -cne 'OBSERVE') { throw 'Stop' }
Show-ReceiverStatus 2100
~~~

Require 2 MS/s, zero steady USB, DSP, frame, local and Beast drops, stable queue and memory floors, no repeated out-of-order or duplicate emissions, unexpected watchdogs or thermal alarms. Confirm Wi-Fi, VPN, Beast, feedback freshness, authentication, public map and credential retention without changing settings. Separate external synchronization, low traffic and invalid timing after USB loss. A quiet sky cannot confirm phase. Disruptive USB trials require separate approval. No deliberate power-loss or NVS faults on the only receiver.

Only extend the window with explicit permission. Start with 12 to 24 hours and require a comparable 48-hour run before extending the earlier endurance claim. Reopening the monitor starts a new observation. Keep a named operator available to stop and restore. Use the live monitor only with permission to collect private diagnostic output.

~~~powershell
if ((Read-Host 'Approved duration in hours, 12, 24 or 48') -match '^(12|24|48)$') {
    $hours = [int]$Matches[1]
    Show-ReceiverStatus (300 + 3600 * $hours)
} else {
    throw 'No approved observation duration'
}
~~~

Record pass, fail or unverified against the exact binary SHA-256. Without explicit retention approval restore the previous image before the window expires.
