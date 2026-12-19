param([Parameter(Mandatory=$true)][ValidateSet('lan','vpn','maintenance')][string]$mode)
$mode=$mode.ToLowerInvariant()
if(-not (Test-Path -LiteralPath 'tools/validation/check_build.py')){throw 'Run from project root'}
$env:IDF_COMPONENT_OFFLINE='1'
$env:IDF_CCACHE_ENABLE='0'
$env:CCACHE_DISABLE='1'
$env:PYTHONUTF8='1'
$d="sdkconfig.defaults;tools/validation/sdkconfig.p4-v3.defaults;tools/validation/sdkconfig.$(if($mode -eq 'lan'){'lan'}else{'vpn'}).defaults"
if($mode -notin 'lan','vpn'){$d+=';tools/validation/sdkconfig.maintenance.defaults'}
$b="build-validation-v1-$mode"
$s="$b.config"
if ((Test-Path -LiteralPath $b) -or (Test-Path -LiteralPath $s)) {throw 'Preserve existing builds. Use a clean workspace.'}
if ((Get-FileHash -Algorithm SHA256 components/web_ui/index.html).Hash -ne '98090a9fd95e52e344ef0077053b3dec768850733d29d141ba3eccf4e73de7fb') {throw 'Use the approved LF web asset.'}
python tools/validation/check_release_lock.py
if ($LASTEXITCODE){exit 1}
python "$env:IDF_PATH/tools/idf.py" --no-ccache -B $b -D "SDKCONFIG=$s" -D "SDKCONFIG_DEFAULTS=$d" -D IDF_TARGET=esp32p4 -D "PROJECT_VER=1.0-rc2-$mode" build *> "$b.log"
if ($LASTEXITCODE){exit 1}
$checkMode=if($mode -in 'lan','vpn'){$mode}else{'maintenance'}
python tools/validation/check_release_lock.py $b
if ($LASTEXITCODE){exit 1}
python tools/validation/check_build.py $checkMode $s $b *> "$b.check"
exit $LASTEXITCODE
