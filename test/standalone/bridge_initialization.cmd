@echo off
setlocal
pushd "%~dp0..\.."
set "testRoot=%CD%"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
if not exist bin\bridge-initialization-tests mkdir bin\bridge-initialization-tests
set "testFlags=/nologo /std:c++20 /EHsc /O2 /DNDEBUG /DNOMINMAX /DUNICODE /D_UNICODE /DMPT_PROJECT_NAMESPACE=OpenMPT /DMPT_BUILD_MSVC /Zc:preprocessor /I src /I common /I mptrack/plugins"
cl %testFlags% /LD test/standalone/BridgeInitializationFixture.cpp /Fo:bin/bridge-initialization-tests/fixture.obj /Fe:bin/bridge-initialization-tests/fixture.dll /link user32.lib /IMPLIB:bin/bridge-initialization-tests/fixture.lib
if errorlevel 1 exit /b 1
cl %testFlags% test/standalone/BridgeInitializationTests.cpp /Fo:bin/bridge-initialization-tests/tests.obj /Fe:bin/bridge-initialization-tests/tests.exe /link user32.lib
if errorlevel 1 exit /b 1
if "%~1"=="" exit /b 2
bin\bridge-initialization-tests\tests.exe "%~1" "%testRoot%\bin\bridge-initialization-tests\fixture.dll"
set testResult=%errorlevel%
popd
exit /b %testResult%
