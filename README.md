# HITMAN_TrueGear 1.0.20

HITMAN World of Assassination（游戏版本 3.290.1.0）的 TrueGear 体感 Mod。

## 构建

在 Windows 安装 Visual Studio 2022 的“使用 C++ 的桌面开发”工作负载、Windows SDK、CMake 3.24 或更高版本和 Ninja。本版已用 MSVC v143 工具集 14.43 编译验证。

打开 VS 2022 的 x64 Native Tools Command Prompt。若安装了多个工具集，可用下列命令选中 14.43。

```bat
call "%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat" -vcvars_ver=14.43
```

从 [ZHMModSDK 4.2.1 发布页](https://github.com/OrfeasZ/ZHMModSDK/releases/tag/v4.2.1) 下载并解压 `DevPkg-ZHMModSDK.zip`。在本项目根目录执行以下命令，将示例路径替换为含有 `include/ModSDKVersion.h` 的开发包目录。

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release "-DZHMMODSDK_DIR=C:/SDK/ZHMModSDK"
cmake --build build
cmake --install build --prefix staging
```

## 运行

1. 从同一发布页下载 `ZHMModSDK-Release.zip`，按加载器说明安装到游戏。
2. 将生成的 `staging/Retail` 合并到游戏的 `Retail`。其中包括 `mods/HITMAN_TrueGear.dll`、`TrueGearCppSDK.dll` 及 `HITMAN_TrueGear/Effects` 下的体感资源。
3. 在现有 `Retail/mods.ini` 中添加一行 `[HITMAN_TrueGear]`。如果启用了旧插件 `[HitmanEventLogger]`，将该节名替换为 `[HITMAN_TrueGear]`。
4. 打开 TrueGear 客户端、连接设备，再启动游戏。Mod 事件记录在 `Retail/HITMAN_TrueGear.log`，体感资源加载和连接状态见 ZHMModSDK 日志。
