@echo off
rem Builds gt7ffb.dll / gt7ffb.exe (and the test tools in build\) with Visual Studio 2022 Build Tools.
rem   build.bat            -> gt7ffb.dll / gt7ffb.exe next to this file
rem   build.bat <folder>   -> gt7ffb.dll / gt7ffb.exe into <folder>
setlocal
set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" set "VCVARS=C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul || exit /b 1
cd /d "%~dp0"
set "OUT=%~1"
if "%OUT%"=="" set "OUT=."
if not exist build mkdir build
if not exist "%OUT%" mkdir "%OUT%"
set CF=/nologo /O2 /EHsc /std:c++17 /W3 /utf-8 /MT /DUNICODE /D_UNICODE /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /Fobuild\
cl %CF% /LD src\gt7ffb_dll.cpp /Fe:"%OUT%\gt7ffb.dll" /link /IMPLIB:build\gt7ffb.lib ws2_32.lib winmm.lib psapi.lib user32.lib || exit /b 1
cl %CF% src\gt7ffb_exe.cpp /Fe:"%OUT%\gt7ffb.exe" /link user32.lib || exit /b 1
cl %CF% src\testhost.cpp /Fe:build\testhost.exe /link ws2_32.lib || exit /b 1
cl %CF% src\replay.cpp /Fe:build\replay.exe || exit /b 1
cl %CF% src\selftest.cpp /Fe:build\selftest.exe || exit /b 1
del /q build\*.obj build\*.exp build\gt7ffb.lib "%OUT%\gt7ffb.exp" "%OUT%\gt7ffb.lib" 2>nul
echo BUILD OK
