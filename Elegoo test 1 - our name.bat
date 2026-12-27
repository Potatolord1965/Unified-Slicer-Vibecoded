@echo off
rem Test build: says "Unified Slicer" to Elegoo everywhere. Keeps its settings in its own "data-1" folder.
set "US_ELEGOO_LOGIN_NAME="
start "" "%~dp0unified-slicer.exe" --datadir "%~dp0data-1"
