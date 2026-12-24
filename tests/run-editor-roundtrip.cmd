@echo off
setlocal
pushd "%~dp0.."
if "%~1"=="" (set "SDK=E:\SteamLibrary\steamapps\common\Dirt Town\mods\mod_loader\sdk") else (set "SDK=%~f1")
if "%~2"=="" (set "GAME=E:\SteamLibrary\steamapps\common\Dirt Town\dirttown.exe") else (set "GAME=%~f2")
if not exist "build\imgui\imgui.obj" (
    echo Run build.cmd first.
    exit /b 1
)
set "IMGUI=..\paid-vehicles\vendor\imgui"
set CFG=/I"%IMGUI%" /DIMGUI_USER_CONFIG="\"imconfig_game.h\""
cl /nologo /std:c++17 /EHsc /W4 /O2 /MT /utf-8 /I"%SDK%" %CFG% /Fo"build\editor_roundtrip.obj" tests\editor_roundtrip.cpp build\editor.obj build\parcel_geometry.obj build\parcels.obj build\imgui\*.obj /link /OUT:build\editor-roundtrip.exe || exit /b 1
build\editor-roundtrip.exe "%GAME%" || exit /b 1
popd
