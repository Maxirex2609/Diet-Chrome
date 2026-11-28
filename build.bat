@echo off
taskkill /F /IM diet_chrome.exe >nul 2>&1
gcc -O2 -Wall -Wextra src/main.c src/webview.c src/history.c -o diet_chrome.exe -luser32 -lgdi32 -lpsapi -lole32 -luuid -mwindows
if %errorlevel% equ 0 (
    echo Build succeeded: diet_chrome.exe
) else (
    echo Build failed.
)