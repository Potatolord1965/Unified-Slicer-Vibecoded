@echo off
rem As test 1, but the Elegoo sign-in page is told "ElegooSlicer", as the released app does.
set "US_ELEGOO_LOGIN_NAME=old"
start "" "%~dp0unified-slicer.exe" --datadir "%~dp0data-2"
