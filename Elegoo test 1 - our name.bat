@echo off
rem Test build: says "Unified Slicer" to Elegoo everywhere. Keeps its settings in its own "data-1" folder.
set "US_ELEGOO_LOGIN_NAME="
rem Its own web profile too: the default one is shared with the installed app.
set "WEBVIEW2_USER_DATA_FOLDER=%~dp0data-1\webview"
start "" "%~dp0unified-slicer.exe" --datadir "%~dp0data-1"
