@'
# DIET CHROME

**PURELY HARD CODED IN RAW LOW LEVEL C**  
*Browsers are RAM hungry, so making sure they starve.*

Modern browsers treat your RAM like it is free. Open YouTube, X, and Instagram in Chrome or Opera GX and you immediately lose 1.5 to 3 GB of memory to background processes, ad scripts, pre-rendering, and UI bloat.

Diet Chrome is built to fix that. It is a native Windows browser written in pure C around Windows 11's built-in WebView2 engine. You keep the full modern web — YouTube 4K60, X, Instagram Reels, logins — while cutting memory usage by up to **80%**.

---

## Real Numbers

| Metric | Chrome / Opera GX | Diet Chrome v1.0 |
| :--- | :--- | :--- |
| **Core Shell** | Heavy C++ / multi-process bloat | Pure C Win32 (~300 KB `.exe`) |
| **Idle / Light Pages** | 400–800 MB | **15–85 MB** |
| **YouTube / X / Instagram** | 1,000–2,500+ MB | **Under 500 MB** |
| **Background Tabs** | Stay alive, burn RAM | **Auto-hibernated after 15s (`[ZZZ]`)** |
| **Ad & Tracker Blocking** | Extension required (more RAM) | **Built into C network layer** |
| **Telemetry & Cloud Sync** | Always on | **Zero** |

---

## How It Actually Works

Most "lightweight" browsers either break modern websites or just re-skin Chromium with the exact same memory defaults. Diet Chrome attacks RAM at four levels at once:

1. **Hard V8 & Engine Caps at Boot**  
   Launches WebView2 with strict low-memory flags: `--max-old-space-size=96`, `--optimize-for-size`, `--memory-reducer`, `--enable-low-end-device-mode`, `--renderer-process-limit=1`, 64 MB GPU memory cap, and 8 MB cache caps. Back-forward cache, prerendering, and telemetry are disabled.

2. **OS-Level Working Set Starver**  
   Every 4 seconds, on tab switch, and whenever you click **`STARVE`**, the C shell walks the entire process tree (`diet_chrome.exe` + every child `msedgewebview2.exe` process) and calls Win32 `EmptyWorkingSet` to force Windows to reclaim unused pages immediately.

3. **15-Second Tab Hibernation**  
   Any background tab idle for 15 seconds destroys its WebView2 controller and enters `[ZZZ]` state. Click the tab and it reloads cleanly.

4. **Native C Ad & Tracker Blocker**  
   Intercepts network requests in C before the renderer loads them. Fewer ad scripts means fewer DOM nodes, fewer timers, and less memory.

5. **1976 Mode**  
   One click switches the home interface to classic 1-bit black-and-white and shuts down the animation loop completely so the browser consumes even less memory.

---

## Privacy

Nothing leaves your machine.
- Your cookies and logins are stored locally in `%LOCALAPPDATA%\DietChrome\Profile`.
- Your history is stored locally in `%LOCALAPPDATA%\DietChrome\history.tsv`.
- No accounts, tokens, or user data exist in this repository. Every user starts with a clean, isolated profile.

---

## Download & Run (Windows 11 x64)

1. Download **`DietChrome-v1.0-win64.zip`** from [Releases](https://github.com/Maxirex2609/Diet-Chrome/releases).
2. Extract both `diet_chrome.exe` and `WebView2Loader.dll` into the same folder.
3. Run `diet_chrome.exe`.

> **Note:** Because the binary is unsigned, Windows SmartScreen may show a warning on first launch. Click **More info → Run anyway**, or compile it yourself in 2 seconds below.

---

## Build From Source

Requires MSYS2 UCRT64 (`gcc`):

```powershell
git clone [https://github.com/Maxirex2609/Diet-Chrome.git](https://github.com/Maxirex2609/Diet-Chrome.git)
cd Diet-Chrome
.\build.bat
.\diet_chrome.exe
