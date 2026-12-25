@echo off
setlocal
cd /d "%~dp0"

set "PATH=C:\Program Files (x86)\Dev-Cpp\MinGW64\bin;C:\msys64\mingw64\bin;C:\mingw64\bin;%PATH%"
where g++ >nul 2>nul
if not errorlevel 1 goto mingw
where cl >nul 2>nul
if not errorlevel 1 goto msvc
echo g++ or cl not found. Install MinGW-w64, or run this from an MSVC Developer Command Prompt.
exit /b 1

:mingw
windres resource.rc -O coff -o resource.o || exit /b 1
g++ -std=c++14 -O2 -s -municode -mwindows -pthread main.cpp resource.o -o TopHardwareMonitor.exe -static -static-libgcc -static-libstdc++ -lgdiplus -lpdh -lpowrprof -lshell32 -luser32 -lgdi32 -ladvapi32 || exit /b 1
goto done

:msvc
rc /nologo /fo resource.res resource.rc || exit /b 1
cl /nologo /std:c++17 /O2 /EHsc /utf-8 /MT main.cpp resource.res /Fe:TopHardwareMonitor.exe /link /SUBSYSTEM:WINDOWS /MANIFEST:NO user32.lib gdi32.lib gdiplus.lib shell32.lib pdh.lib powrprof.lib advapi32.lib || exit /b 1

:done
del /q resource.o resource.res 2>nul
echo Built TopHardwareMonitor.exe
