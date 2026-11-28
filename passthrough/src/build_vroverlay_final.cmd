@echo off
setlocal
set "ROOT=%~dp0"
call "%ROOT%vcvars.cmd"
if errorlevel 1 (echo VCVARS FAILED & exit /b 1)
cd /d "%ROOT%"
if not exist "%ROOT%..\bin" mkdir "%ROOT%..\bin"
cl /nologo /W3 /EHsc /O2 /MD steamvr_overlay.cpp ^
    /I "%ROOT%vendor\openvr" ^
    /link /LIBPATH:"%ROOT%vendor\openvr" openvr_api.lib user32.lib ^
    /OUT:"%ROOT%..\bin\steamvr_overlay.exe"
if errorlevel 1 (echo BUILD FAILED: steamvr_overlay & exit /b 1)
copy /y "%ROOT%vendor\openvr\bin\openvr_api.dll" "%ROOT%..\bin\openvr_api.dll" >nul
echo BUILD OK: steamvr_overlay.exe
