@echo off
rem Double-click: pull, smoke tests, build, launch the client.
rem Uses the MSYS2 install at C:\msys64; edit the path below if yours differs.
cd /d "%~dp0"
set CHERE_INVOKING=1
set MSYSTEM=UCRT64
C:\msys64\usr\bin\bash.exe -l -c "sh dev.sh run"
pause
