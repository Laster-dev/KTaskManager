# KerneTile + KTUI Single-File Distribution

提供两种极简接入方式，无需 CMake 子工程，按需任选其一：

## 方式一：C++20 单文件模块（推荐，仅 1 个文件 `kernetile.ixx`，增量编译极快）

把 `kernetile.ixx` 拖进 Visual Studio 2022/2026（C++20）项目，业务代码只需一行 `import kernetile;`：

- **MSVC 命令行编译（D3D12 版）**：
  ```powershell
  cl /std:c++20 /O2 /utf-8 /EHsc /bigobj /interface /c kernetile.ixx
  cl /std:c++20 /O2 /utf-8 /EHsc example_module.cpp kernetile.obj /Fe:hello_mod.exe
  ```
- **MSVC 命令行编译（纯 GDI 极致低内存版，零 D3D12/DXGI）**：
  ```powershell
  cl /std:c++20 /O2 /utf-8 /EHsc /DKERNETILE_PURE_GDI=1 /bigobj /interface /c kernetile.ixx
  cl /std:c++20 /O2 /utf-8 /EHsc example_module.cpp kernetile.obj /Fe:hello_mod_gdi.exe
  ```

## 方式二：传统双文件版（`kernetile.hpp` + `kernetile.cpp`，100% 兼容任意 C++20 构建系统）

- **默认 D3D12 硬件加速版**（`kernetile.cpp` 内置 `#pragma comment(lib, ...)` 自动链接系统库）：
  ```powershell
  cl /std:c++20 /O2 /utf-8 /EHsc /bigobj example_hello.cpp kernetile.cpp /Fe:hello.exe
  ```
- **Windows 纯 GDI 极致低内存版**：
  ```powershell
  cl /std:c++20 /O2 /utf-8 /EHsc /bigobj /DKERNETILE_PURE_GDI=1 example_hello.cpp kernetile.cpp /Fe:hello_gdi.exe
  ```
- **macOS 版 (Apple Silicon arm64 / Intel x86_64，Cocoa + CoreText + Metal)**：
  ```bash
  clang++ -std=c++20 -O2 -fno-exceptions -fno-rtti -c example_hello.cpp -o example_hello.o
  clang++ -std=c++20 -O2 -fno-exceptions -fno-rtti -x objective-c++ -fobjc-arc -c kernetile.cpp -o kernetile.o
  clang++ example_hello.o kernetile.o -framework Cocoa -framework QuartzCore -framework CoreText -framework CoreGraphics -framework CoreFoundation -framework Metal -weak_framework UniformTypeIdentifiers -o hello_macos
  ```
- **Linux 版（X11 / XWayland + PangoCairo，需安装 `libpango1.0-dev libcairo2-dev libx11-dev libxi-dev`）**：
  ```bash
  clang++ -std=c++20 -O2 -DNDEBUG -fno-exceptions -fno-rtti -DKTUI_HAS_X11=1 -DKTUI_HAS_XI2=1     example_hello.cpp kernetile.cpp     $(pkg-config --cflags --libs pangocairo pango cairo)     -lX11 -lXi -lpthread -lm -ldl -o hello_linux
  ```
  如使用 C++20 模块 `kernetile.ixx`：
  ```bash
  clang++ -std=c++20 -O2 -DNDEBUG -DKTUI_HAS_X11=1 $(pkg-config --cflags pangocairo) -x c++-module --precompile kernetile.ixx -o kernetile.pcm
  clang++ -std=c++20 -O2 -DNDEBUG -c kernetile.pcm -o kernetile.o
  clang++ -std=c++20 -O2 -DNDEBUG -fmodule-file=kernetile=kernetile.pcm example_module.cpp kernetile.o $(pkg-config --libs pangocairo) -lX11 -lpthread -lm -ldl -o hello_mod_linux
  ```

## 可选编译宏
- `-DKERNETILE_PURE_GDI=1`：Windows 纯 GDI + CPU 瓦片光栅模式（不依赖 D3D12/DXGI）
- `-DKTUI_HAS_X11=1` / `-DKTUI_HAS_XI2=1`：Linux 启用 X11/XWayland 窗口后端与 XInput2 触控支持
- `-DKTUI_ENABLE_SYSTEM_TRAY=1`：启用可选原生系统托盘模块
- `-DKTUI_ENABLE_RICH_CLIPBOARD=1`：启用可选剪贴板图像/文件模块
- `-DKTUI_ENABLE_INSPECTOR=1`：**仅 Debug 模式生效**（Release/`NDEBUG` 下自动彻底剥离，零体积开销），启用内置 `F12` DevTools 控件树与脏瓦片热力淡出图
