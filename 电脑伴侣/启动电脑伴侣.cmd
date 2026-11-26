@echo off
setlocal
chcp 65001 >nul
cd /d "%~dp0"
set "ENV=%~dp0.companion-env"
set "PYTHON_VERSION=3.12"
set "PACKAGE_DIR=%~dp0packages"
set "REQUIREMENTS=%~dp0companion\requirements.txt"
set "PIP_LOG=%TEMP%\cityu-macau-passport-pip.log"

rem bleak's Windows Bluetooth backend does not currently install on free-threaded
rem CPython (the 3.13t interpreter selected by `py -3` on this machine).
py -3.12 --version >nul 2>&1
if errorlevel 1 (
    py -3.13 -c "import sys; raise SystemExit(0 if getattr(sys, '_is_gil_enabled', lambda: True)() else 1)" >nul 2>&1
    if errorlevel 1 (
        echo Python 3.12 or regular Python 3.13 is required.
        goto failed
    )
    set "PYTHON_VERSION=3.13"
)

if exist "%ENV%\Scripts\python.exe" (
    "%ENV%\Scripts\python.exe" -c "import sys; raise SystemExit(0 if getattr(sys, '_is_gil_enabled', lambda: True)() else 1)" >nul 2>&1
    if errorlevel 1 rmdir /s /q "%ENV%"
)
if not exist "%ENV%\Scripts\python.exe" (
    py -%PYTHON_VERSION% -m venv "%ENV%"
    if errorlevel 1 goto failed
)
"%ENV%\Scripts\python.exe" -c "import bleak, psutil" >nul 2>&1
if errorlevel 1 (
    echo Installing companion dependencies...
    "%ENV%\Scripts\python.exe" -m pip install --disable-pip-version-check --no-input --no-index --find-links "%PACKAGE_DIR%" -r "%REQUIREMENTS%" >"%PIP_LOG%" 2>&1
    if errorlevel 1 (
        echo Offline dependency bundle unavailable; trying PyPI...
        "%ENV%\Scripts\python.exe" -m pip install --disable-pip-version-check --no-input --timeout 15 --retries 1 --index-url "https://pypi.org/simple" -r "%REQUIREMENTS%" >"%PIP_LOG%" 2>&1
    )
    if errorlevel 1 (
        echo Could not install companion dependencies.
        echo Details:
        type "%PIP_LOG%"
        echo.
        echo Check the network connection or place the bundled packages in:
        echo %PACKAGE_DIR%
        goto failed
    )
)
"%ENV%\Scripts\python.exe" -c "import bleak, psutil" >nul 2>&1
if errorlevel 1 (
    echo Companion dependency check failed after installation.
    goto failed
)
set "PYTHONPATH=%~dp0companion"
"%ENV%\Scripts\python.exe" -m token_dashboard %*
if errorlevel 1 goto failed
exit /b 0
:failed
echo Could not start Campus Badge Companion.
pause
exit /b 1
