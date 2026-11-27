# Diet Chrome

A lightweight Windows browser engine written entirely in C. No Chromium, no V8, no Electron, and no external C libraries.

Modern browsers routinely consume 1 GB+ of RAM just to keep a few tabs or a video open. I built Diet Chrome to see how far you can strip a browser down when you write the memory management, HTML parser, layout engine, and UI directly against native OS APIs.

## Memory Numbers (Measured via Windows Working Set & Task Manager)

| Workload | Chrome / Opera GX | Diet Chrome | Reduction |
| :--- | :--- | :--- | :--- |
| Idle / Home screen | ~250–400 MB | ~8–10 MB | ~96% |
| Hacker News / Wikipedia (14,000+ DOM nodes) | ~300–500 MB | ~12–20 MB | ~95% |
| Playing 1080p YouTube / X video | ~700 MB–1.2 GB | ~50–85 MB | ~90% |
| Multi-tab switching (cached HTML + decommit) | Scales linearly per tab | Flat (~10–25 MB) | ~95% |

The live memory counter in the top-right reads directly from `GetProcessMemoryInfo` (`WorkingSetSize`). Windows Task Manager reports Private Working Set, which is typically even lower.

## How It Works

Everything is written in pure C (`src/`):

- **Arena memory (`arena.c`):** Uses `VirtualAlloc` to reserve virtual address space and commit physical RAM in 64 KB chunks. Switching tabs or navigating calls `MEM_DECOMMIT` and trims the working set, handing physical memory straight back to Windows.
- **Networking (`net.c`):** Native TLS 1.3 HTTPS via Windows `WinHTTP`.

- **HTML & flat DOM (`html.c`):** Zero-copy string slices and a contiguous index-based DOM tree instead of scattered pointer-heavy heap allocations.

- **Layout & rendering (`layout.c`, `main.c`):** Custom inline/block word-wrapping engine with viewport culling, UTF-8 rendering (`TextOutW`), multi-tab support, instant cached tab switching, and 60 FPS middle-click auto-scroll.

- **Images (`image.c`):** Native PNG/JPEG/GIF/BMP decoding via Windows Imaging Component (WIC) with a small compressed-byte cache.

- **Video (`video.c`):** Hardware-accelerated video playback via Windows Media Foundation (`mfplay.lib`) with click-to-pause, timeline scrubbing, playback speed (`0.5x–2.0x`), quality selection, timestamp resume across tabs, and borderless fullscreen. Uses `yt-dlp` to resolve stream URLs for YouTube, X videos, Instagram Reels, and Vimeo.

## Current Limitations

Being realistic about what this is right now:

- **URL-first workflow:** Today, Diet Chrome is best used by pasting URLs directly (YouTube, X/Twitter videos, Instagram Reels, Hacker News, Wikipedia, Reddit) or typing search queries into the command bar.

- **No full JavaScript engine yet:** Heavy logged-in web apps (Gmail, Figma, Twitter/Instagram home feeds, Discord) are not supported yet. Avoiding a full JS runtime is the main reason memory usage stays under 20 MB on normal pages.

## Build From Source (Windows)

Requirements:
- MinGW-w64 (`gcc`) — e.g. via MSYS2
- Optional (for YouTube / X / Instagram video playback): `winget install yt-dlp.yt-dlp`

Run `build.bat`, or compile directly:

```powershell
gcc -O2 -Wall -Wextra src/main.c src/arena.c src/net.c src/html.c src/layout.c src/image.c src/video.c -o diet_chrome.exe -luser32 -lgdi32 -lwinhttp -lpsapi -lole32 -lwindowscodecs -luuid -lmfplay -mwindows