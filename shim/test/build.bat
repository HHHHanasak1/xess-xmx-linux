@echo off
rem build.bat - build and run the shim's stand-alone tests with the Visual Studio 2022 Build Tools. Result: build\*.exe
rem   fglat_test.exe   src\dll\FgLatency.h: the images and the frame latency of vkd3d-proton's swap chain under XeSS
rem                    frame generation (the numbers, the two switches and what is automatic, who decides, the
rem                    environment variables at an initialization call, read back as vkd3d-proton reads them)
rem   pace_test.exe    src\dll\AutoPace.h and ..\common\lowlat_check.h: the low latency's wait and the check of it
rem                    against a simulated game (the same waits as the code of main 37f1de3 where nothing starts a
rem                    frame early; the night of 2026-12-08; margins; the check's cut by the cost)
rem The tests need no GPU and no game; a failed check ends this script with exit code 1.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /O2 /EHsc /MT /W3 /std:c++17 fglat_test.cpp /Fobuild\ /Febuild\fglat_test.exe || exit /b 1
build\fglat_test.exe || exit /b 1
cl /nologo /O2 /EHsc /MT /W3 /std:c++17 pace_test.cpp /Fobuild\ /Febuild\pace_test.exe || exit /b 1
build\pace_test.exe > build\pace_test.txt || (type build\pace_test.txt & exit /b 1)
findstr /b /c:"pace_test:" build\pace_test.txt
