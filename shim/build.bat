@echo off
rem build.bat - build igdext64.dll with the Visual Studio 2022 Build Tools (CMake + Ninja that ship with them).
rem Result: build\igdext64.dll. For a mingw build see toolchain-mingw64.cmake.
rem IGDEXT_DEBUG=1 in the environment builds the debug package's igdext64.dll into build-debug\ instead: it also reads
rem the developer switches of docs/dev/debugging.md (IGDEXT_XELL_PROBE, XELL_TELEMETRY, FAMILY, OPTIONS1, OPTIONS2,
rem OPTIONS2_FG, GTGEN, GTNAME, EUS, SKIP_SELFTEST) and dumps the kernels with IGDEXT_TRACE (C:\igdext_dump); the
rem regular build leaves them out.
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set CM=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake
set SRC=%~dp0
set SRC=%SRC:~0,-1%
set OUT=build
set DBG=OFF
if "%IGDEXT_DEBUG%"=="1" set OUT=build-debug
if "%IGDEXT_DEBUG%"=="1" set DBG=ON
"%CM%\CMake\bin\cmake.exe" -S "%SRC%" -B "%SRC%\%OUT%" -G Ninja -DCMAKE_MAKE_PROGRAM="%CM%\Ninja\ninja.exe" -DCMAKE_BUILD_TYPE=Release -DIGDEXT_DEBUG=%DBG% || exit /b 1
"%CM%\CMake\bin\cmake.exe" --build "%SRC%\%OUT%"
