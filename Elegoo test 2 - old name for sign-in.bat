@echo off
rem As test 1, but the Elegoo sign-in page is told "ElegooSlicer", as the released app does.
set "US_ELEGOO_LOGIN_NAME=old"
rem Its own web profile too: the default one is shared with the installed app.
set "WEBVIEW2_USER_DATA_FOLDER=%~dp0data-2\webview"
start "" "%~dp0unified-slicer.exe" --datadir "%~dp0data-2"
