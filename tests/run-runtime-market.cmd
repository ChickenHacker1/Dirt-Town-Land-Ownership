@echo off
setlocal
pushd "%~dp0.."
if "%~1"=="" (set "SDK=E:\SteamLibrary\steamapps\common\Dirt Town\mods\mod_loader\sdk") else (set "SDK=%~f1")
if "%~2"=="" (set "GAME=E:\SteamLibrary\steamapps\common\Dirt Town\dirttown.exe") else (set "GAME=%~f2")
set "IMGUI=..\paid-vehicles\vendor\imgui"
set CFG=/I"%IMGUI%" /DIMGUI_USER_CONFIG="\"imconfig_game.h\""
cl /nologo /std:c++17 /EHsc /W4 /O2 /MT /utf-8 /I"%SDK%" %CFG% /Fo"build\paper_wrap_fixture.obj" /LD tests\paper_wrap_fixture.cpp build\imgui\*.obj /link /OUT:build\paper-wrap-fixture.dll /IMPLIB:build\paper-wrap-fixture.lib || exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /O2 /MT /utf-8 /I"%SDK%" /I"..\paid-vehicles\vendor" %CFG% /Fo"build\runtime_market_test.obj" tests\runtime_market.cpp build\market.obj build\runtime.obj build\runtime_save.obj build\violations.obj build\market_map.obj build\parcels.obj build\parcel_geometry.obj build\imgui\*.obj /link ole32.lib /OUT:build\runtime-market-test.exe || exit /b 1
build\runtime-market-test.exe "%GAME%" || exit /b 1
popd
