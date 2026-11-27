@echo off
taskkill /F /IM diet_chrome.exe >nul 2>&1
gcc -O2 -Wall -Wextra src/main.c src/arena.c src/net.c src/html.c src/layout.c src/image.c src/video.c -o diet_chrome.exe -luser32 -lgdi32 -lwinhttp -lpsapi -lole32 -lwindowscodecs -luuid -lmfplay -mwindows
if %errorlevel% equ 0 (
    echo Build succeeded: diet_chrome.exe
) else (
    echo Build failed.
)