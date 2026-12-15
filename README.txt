NSE Vertical Top Widget (Win32 C++ / GDI)

Files included:
- ticker.cpp : Main Win32 C++ source code (Per-Monitor DPI aware, Taskbar visible, drag anywhere)
- icon.rc     : Windows resource script embedding app.ico
- app.ico     : Multi-size application icon (256x256 down to 16x16)
- icon.png    : Preview/source icon image
- config.ini  : Watchlist and widget settings (place in the same folder as ticker.exe)

Build instructions (Windows):
1. Compile the icon resource into icon.res:
   - With MinGW / LLVM MinGW (windres / llvm-rc):
     windres icon.rc -O coff -o icon.res
     (or: llvm-rc /fo icon.res icon.rc)

2. Compile ticker.cpp + icon.res into ticker.exe:
   - With LLVM MinGW (clang++):
     clang++ -O3 -mwindows -municode ticker.cpp icon.res -o ticker.exe -luser32 -lgdi32 -lwinhttp

   - With GNU MinGW (g++):
     g++ -O3 -mwindows -municode ticker.cpp icon.res -o ticker.exe -lgdi32 -lwinhttp

   - With MSVC Developer Command Prompt (rc + cl):
     rc icon.rc
     cl /O2 /EHsc ticker.cpp icon.res /link /SUBSYSTEM:WINDOWS

Controls:
- Left-click and drag anywhere on the widget to move it across monitors
- Right-click anywhere on the widget (or close from the Taskbar) to exit
