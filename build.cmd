@echo off
setlocal
pushd "%~dp0"
if "%~1"=="" (set "SDK=E:\SteamLibrary\steamapps\common\Dirt Town\mods\mod_loader\sdk") else (set "SDK=%~f1")
if not exist "build\imgui" mkdir "build\imgui"
set "IMGUI=..\paid-vehicles\vendor\imgui"
set CFG=/I"%IMGUI%" /DIMGUI_USER_CONFIG="\"imconfig_game.h\""
cl /nologo /std:c++17 /EHsc /O2 /MT /utf-8 %CFG% /c /Fo"build\imgui\\" "%IMGUI%\imgui.cpp" "%IMGUI%\imgui_draw.cpp" "%IMGUI%\imgui_tables.cpp" "%IMGUI%\imgui_widgets.cpp" || exit /b 1
cl /nologo /std:c++17 /EHsc /W4 /O2 /MT /utf-8 /I"%SDK%" /I"..\paid-vehicles\vendor" %CFG% /Fo"build\\" /LD native_editor.cpp editor.cpp parcel_geometry.cpp parcels.cpp native_market.cpp native_economy.cpp native_work.cpp violations.cpp market_map.cpp market.cpp runtime.cpp runtime_save.cpp build\imgui\*.obj /link ole32.lib /OUT:package\land_ownership\land_ownership.dll /IMPLIB:build\land_ownership.lib || exit /b 1
copy /Y README.md package\land_ownership\README.md >nul || exit /b 1
copy /Y "%IMGUI%\LICENSE.txt" package\land_ownership\IMGUI-LICENSE.txt >nul || exit /b 1
powershell -NoProfile -Command "$ErrorActionPreference = 'Stop'; Get-Content -LiteralPath '..\paid-vehicles\vendor\toml.hpp' | Select-Object -Skip 25 -First 16 | ForEach-Object { $_ -replace '^// ?','' } | Set-Content -Encoding utf8 -LiteralPath 'package\land_ownership\TOML-LICENSE.txt'" || exit /b 1
tar.exe -a -cf Land-Ownership-0.1.41.zip -C package land_ownership || exit /b 1
popd
