@echo off
setlocal

REM ADSBin read-only receiver status monitor.
REM Usage: qc.bat
REM        qc.bat COM7

chcp 65001 >nul
set PYTHONIOENCODING=utf-8
set PYTHONUTF8=1

pushd "%~dp0bench"

where py >nul 2>nul
if %ERRORLEVEL%==0 (
    set "PY=py -3"
) else (
    set "PY=python"
)

%PY% -c "import serial" >nul 2>nul
if not %ERRORLEVEL%==0 (
    echo pyserial is required.
    echo Install using:
    echo %PY% -m pip install -r requirements.txt
    popd
    exit /b 1
)

if "%~1"=="" (
    %PY% adsbin_bench.py monitor
) else (
    %PY% adsbin_bench.py monitor --port "%~1"
)

set "RC=%ERRORLEVEL%"
popd
exit /b %RC%
