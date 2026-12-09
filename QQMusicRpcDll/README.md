# QQMusicRpcDll (`msimg32.dll`)

轻量级 32 位（x86）代理 DLL，放入 QQ 音乐安装目录即可随 QQ 音乐自动启动/退出，无需单独运行外部常驻程序。

## 特性
- 通过代理 `msimg32.dll` 随 `QQMusic.dll` 自动加载，关闭 QQ 音乐自动清理 Discord 状态并退出
- 零外部依赖，直接通过 Windows 命名管道 (`\\.\pipe\discord-ipc-0..9`) 与 Discord 通信
- 设置 `status_display_type = 2`（成员列表直接显示歌曲名）
- 歌名（`details_url`）、封面（`large_url`）和 `🎧 Listen` 按钮均支持点击跳转到 QQ 音乐歌曲页
- 支持 Discord 重启后自动重连

## 安装与卸载
1. 完全退出 QQ 音乐（右键系统托盘图标退出）
2. 将编译好的 `msimg32.dll` 复制到 QQ 音乐安装目录（与 `QQMusic.exe`、`QQMusic.dll` 同级）
3. 重新启动 QQ 音乐即可生效

如需卸载，退出 QQ 音乐后删除该目录下的 `msimg32.dll` 即可。

## 编译方式

### 方式一：MSYS2 MinGW32（推荐本地快速编译）
```bash
pacman -S --needed mingw-w64-i686-gcc
```
```powershell
$env:PATH = "C:\msys64\mingw32\bin;" + $env:PATH
g++.exe -shared -std=c++17 -O2 -Wall -Wextra -DUNICODE -D_UNICODE -DNOMINMAX -static -static-libgcc -static-libstdc++ QQMusicRpcDll/src/dllmain.cpp QQMusicRpcDll/src/discord_ipc.cpp QQMusicRpcDll/src/qqmusic_rpc.cpp QQMusicRpcDll/src/msimg32.def -o QQMusicRpcDll/msimg32.dll
```

### 方式二：CMake + MSVC (Win32 / x86)
```powershell
cmake -S QQMusicRpcDll -B build-dll -A Win32
cmake --build build-dll --config Release
```

### 方式三：GitHub Actions
本仓库已配置 `.github/workflows/build-qqmusic-dll.yml`，推送后会自动在 `windows-latest` 上编译并将 `msimg32.dll` 上传为 Artifact (`qqmusic-rpc-msimg32-x86`)。
