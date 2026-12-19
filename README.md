# CloverCore

现代、模块化、面向 QQNT 的跨平台 **C++ Native / JavaScript 插件开发框架**。

[![Documentation](https://img.shields.io/badge/Docs-clovernt.github.io-10b981?style=flat-square)](https://clovernt.github.io/docs/core)
[![License: LGPL v3](https://img.shields.io/badge/License-LGPL_3.0-blue.svg?style=flat-square)](./LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?style=flat-square&logo=cplusplus)](https://en.cppreference.com/w/cpp/23)
[![TypeScript](https://img.shields.io/badge/SDK-%40clovernt%2Fsdk-3178C6?style=flat-square&logo=typescript)](https://www.npmjs.com/package/@clovernt/sdk)

**[文档](https://clovernt.github.io/docs/core)** | **[C++ API 参考](https://clovernt.github.io/docs/core/api)** |
**[JavaScript SDK 参考](https://clovernt.github.io/docs/core/js-api)** |
**[Native 插件模板](https://github.com/CloverNT/NativePluginTemplate)** |
**[Javascript 插件模板](https://github.com/CloverNT/JsPluginTemplate)**

---

## 核心特性

- **三种内建插件形态 + 可扩展加载器**
    - **Native 插件（`type: "native"`）**：C++20+ 编写，直接接触底层内存、Hook 与宿主 Node.js / V8 运行时。
    - **JavaScript 插件（`type: "js"`）**：覆盖 Electron 主进程（`entry`）、预加载脚本（`preloadEntry`）与受信任页面主世界（
      `rendererEntry`），支持自动清理副作用与热重载。
    - **Mixed 混合插件（`type: "mixed"`）**：在同一目录与 `clover.json` 下组合多个 C++、JS 或外部加载器子单元，对外统一逻辑身份与命名空间，对内按
      `<plugin>#<unit>` 精确隔离资源并支持失败反向事务回滚。
- **全栈反射与高性能跨进程数据通道**
    - **零宏反射（`CloverNT::Reflect`）**：结合 [Alka](https://github.com/SingerBallad/Alka)，自动提取 C++ 聚合体字段、绑定共享类实例（活体
      `Proxy`）、跨语言 `Callable` 与 `Async<T>`（C++20 协程 <-> JS `Promise`），并在构建期直接从 C++ 元数据生成 TypeScript
      类型声明。
    - **高速数据通道（`CloverNT::Bridge` & `CloverWire`）**：提供服务暴露、双模式 RPC（支持后台 `WorkerPool`
      执行与渲染进程 <-> C++ **CloverWire 二进制零解包直通**）、零拷贝且热卸载自动剥离的 `ByteBuffer` / `TypedBuffer<T>`
      、数据流 `Stream<T>` 以及基于 `SharedArrayBuffer` 的命名共享内存。
- **跨语言事件总线（`CloverNT::Event`）**
    - C++ 与 JavaScript 共享同一个总线与 `<namespace>:<topic>` 权限边界；C++
      同语言订阅走零拷贝快路径，跨语言订阅按需无损转换，支持事件拦截取消、载荷就地修改与内建网络包及模块加载事件。
- **自由调用 Node.js / V8 API 与跨版本 Shim 兼容层**
    - 基于 [libcxx-build](https://github.com/CloverNT/libcxx-build) 预构建 `libc++`
      与 [qqnt-sdk](https://github.com/CloverNT/qqnt-sdk) 头文件开箱调用 Node / V8 接口
    - 内置 `CloverNT::Shim` 在加载期自动完成符号重绑定、等价别名映射、ABI 跳板（`Thunk`）与未解析符号保护。
- **现代化底层设施与原生融合 UI**
    - 类型安全的封装 [Mortis](https://github.com/SingerBallad/Mortis)（跨平台 Inline Hook / IAT Hook / 内存补丁）与 SIMD
      特征码扫描。
    - 在 QQ 设置窗口内建 **CloverNT 控制面板**（兼容超级调色盘），支持插件热启停/热重载、全局界面与字体配置、自定义插件设置页挂载以及宿主界面接管。

## 支持的平台

| 操作系统    | x64 (`x86_64`) | ARM64 (`aarch64`) | 产物动态库         |
|-------------|:--------------:|:-----------------:|--------------------|
| **Windows** |       ✅       |        ✅         | `CloverCore.dll`   |
| **Linux**   |       ✅       |        ✅         | `CloverCore.so`    |
| **macOS**   |       ✅       |        ✅         | `CloverCore.dylib` |

## 安装与部署

CloverCore 作为 `type: "raw"` 核心桥接层运行在 **CloverLoader** 之上，部署前请先准备好对应平台的 CloverLoader。

> [!NOTE]
> CloverLoader 本体不公开发布，请自行获取
> 其公开 C/C++ SDK 头文件位于 [CloverLoader-Release](https://github.com/CloverNT/CloverLoader-Release)。

1. 前往 [Releases](https://github.com/CloverNT/CloverCore/releases)
   或 [GitHub Actions](https://github.com/CloverNT/CloverCore/actions) 下载与系统架构匹配的发行包
   `CloverCore-<platform>-<arch>.zip`。
2. 解压后将其中的 `CloverCore` 文件夹完整放入 `plugins/` 目录下：

```text
plugins/
├── CloverCore/
│   ├── framework/
│   │   ├── assets/
│   │   ├── clovernt-main.js
│   │   ├── clovernt-preload.js
│   │   └── clovernt-renderer.js
│   ├── clover.json
│   └── CloverCore.dll          # Linux 下为 CloverCore.so，macOS 下为 CloverCore.dylib
└── <其他插件目录>/
```

3. 启动 `CloverLoader`（首次部署建议传 `--console` 查看日志）：

```bash
CloverLoader --console
```

加载成功后，打开 QQ 设置窗口即可在左侧导航栏底部看到 **CloverNT** 入口。

详细的命令行参数、`config.toml` 配置与排障指南请参阅
**[安装与部署文档](https://clovernt.github.io/docs/core/getting-started/installation)**。

---

## 插件开发速览

### 1. Native 插件（C++20+）

使用 **[NativePluginTemplate](https://github.com/CloverNT/NativePluginTemplate)** 快速创建项目。

可继承 `Plugin::PluginBase` 并通过 `CloverNT_REGISTER_PLUGIN` 导出入口，定义了 `bool unload()` 的插件自动支持运行时热卸载与热重载：

```cpp
#include <CloverNT/API/Events/BuiltInEvents.hpp>
#include <CloverNT/API/Events/EventBus.hpp>
#include <CloverNT/API/Plugin/PluginBase.hpp>
#include <CloverNT/API/Plugin/RegisterHelper.hpp>

using namespace CloverNT;

class MyNativePlugin : public Plugin::PluginBase {
public:
    bool load() {
        logger().info("loaded from {}", directory().string());

        auto sub = Event::EventBus::on<Event::Events::DllLoad>([this](const Event::DllLoadInfo& info) {
            logger().debug("module loaded: {} ({:#x})", info.baseName, info.baseAddress);
        });
        if (!sub) return false;
        mSub = std::move(*sub);
        return true;
    }

    bool unload() {
        mSub.unsubscribe();
        return true;
    }

private:
    Event::ScopedSubscription mSub;
};

CloverNT_REGISTER_PLUGIN(MyNativePlugin)
```

详细可参阅： **[快速开始](https://clovernt.github.io/docs/core/getting-started/quick-start)** |
**[工具链要求](https://clovernt.github.io/docs/core/getting-started/toolchain)** |
**[开发 Native 插件](https://clovernt.github.io/docs/core/plugins/native)**

### 2. JavaScript / TypeScript 插件

使用 **[JsPluginTemplate](https://github.com/CloverNT/JsPluginTemplate)** 起步，或从 npm 安装类型与运行时代理包
**[@clovernt/sdk](https://www.npmjs.com/package/@clovernt/sdk)**：

```bash
pnpm add -D @clovernt/sdk
```

预发布版本（带 `-<commit>` 或 `-rc` 后缀）发布在 `next` 标签下：`pnpm add -D @clovernt/sdk@next`。

通过 `ctx` 注册的 IPC 处理器、事件监听、Bridge 端点、流订阅与定时器均会在插件卸载时自动回收：

```ts
// src/main.ts
import {definePlugin} from '@clovernt/sdk';

export default definePlugin((ctx) => {
    ctx.logger.info(`${ctx.name} running on CloverCore ${ctx.version}`);

    ctx.ipcMain.handle('greeting:ping', (event) => {
        if (event.senderFrame?.origin !== 'app://.') {
            throw new Error('untrusted sender');
        }
        return 'pong';
    });
});
```

请参阅： **[开发 JavaScript 插件](https://clovernt.github.io/docs/core/plugins/javascript)** |
**[CloverContext](https://clovernt.github.io/docs/core/js-api/context)** |
**[设置面板 UI](https://clovernt.github.io/docs/core/js-api/settings)**

### 3. Mixed 混合插件

当插件同时包含 C++ 高性能逻辑与 Electron / 前端设置界面时，将顶层 `clover.json` 设为 `"type": "mixed"` 并声明 `plugins`
子单元列表：

```json
{
  "name": "ExampleMixed",
  "type": "mixed",
  "version": "1.0.0",
  "logo": "assets/icon.png",
  "plugins": [
    {
      "id": "core",
      "type": "native",
      "entry": "bin/ExampleCore.dll",
      "platform": "windows"
    },
    {
      "id": "core-linux",
      "type": "native",
      "entry": "bin/ExampleCore.so",
      "platform": "linux"
    },
    {
      "id": "core-macos",
      "type": "native",
      "entry": "bin/ExampleCore.dylib",
      "platform": "macos"
    },
    {
      "id": "ui",
      "type": "js",
      "entry": "dist/main.cjs",
      "rendererEntry": "dist/renderer.js"
    }
  ]
}
```

配合 `CloverNT::Bridge` 与 `CloverWire`，C++ 子单元在后台线程池注册的 RPC 可由渲染进程页面**零手写 IPC 中转、主进程 V8
零解包**直接调用：

```cpp
// C++ 子单元（core）
auto rpc = Bridge::Bridge::handle(
    "queryStats",
    [](int32_t limit) -> StatsSnapshot { return collectStats(limit); },
    Bridge::HandleOptions{
        .exposure  = Bridge::Exposure::Renderer,
        .execution = Bridge::ExecutionPolicy::WorkerPool,
    });
```

```ts
// 渲染进程（renderer.ts）
import {cloverntRenderer, Wire} from '@clovernt/sdk';

const StatsSchema = Wire.struct({count: Wire.i64, active: Wire.bool});
const api = cloverntRenderer.bridge.plugin('ExampleMixed');
const stats = await api.callTyped('queryStats', [Wire.i32], StatsSchema, 50);
```

请参阅： **[开发混合插件](https://clovernt.github.io/docs/core/plugins/mixed)**
**[跨语言与跨进程通信指南](https://clovernt.github.io/docs/core/guides/bridge)** |
**[clover.json 清单规范](https://clovernt.github.io/docs/core/plugins/manifest)**

---

## 从源码构建

### 环境要求

- **CMake** 4.0+ 与 **Ninja**
- **LLVM / Clang** 22+（Windows 使用 `clang-cl` 并搭配 MSVC SDK 环境；Linux 使用 `clang-22` / `clang++-22`；macOS 使用 Xcode Command Line Tools 自带 `clang` / `clang++`）
- **Node.js** 22+ 与 **npm**（用于构建 `framework/` 与运行前端/SDK 测试）

> [!IMPORTANT]
> 在 Windows 与 Linux 上，CMake 配置阶段会自动拉取并缓存匹配的预构建 `libc++`（`__Cr` ABI 命名空间）与 `qqnt-sdk`；在 macOS 上则直接使用系统 SDK 的 `libc++` 并自动拉取对应架构的 `qqnt-sdk`。  
> 请勿在 Windows/Linux 上手动替换为系统默认标准库，否则会导致链接错误。

### 构建步骤

```bash
# 1. 配置 CMake 并生成 TypeScript 绑定声明（framework/src/clovernt.gen.d.ts）
# Windows (确保你事先运行了vcvarsall.bat):
cmake -S . -B build -G Ninja -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang-cl -D CMAKE_CXX_COMPILER=clang-cl
# Linux:
cmake -S . -B build -G Ninja -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang-22 -D CMAKE_CXX_COMPILER=clang++-22
# macOS (Intel 为 x86_64，Apple Silicon 为 arm64):
cmake -S . -B build -G Ninja -D CMAKE_BUILD_TYPE=Release -D CMAKE_C_COMPILER=clang -D CMAKE_CXX_COMPILER=clang++

# 2. 编译 C++ 核心库、.d.ts 生成器与原生测试套件
cmake --build build -j 8

# 3. 构建前端框架与 @clovernt/sdk 产物
npm --prefix framework install
npm --prefix framework run typecheck
npm --prefix framework run build

# 4. 运行全部测试
ctest --test-dir build --output-on-failure
npm --prefix framework test
```

构建完成后：

- 原生插件目录生成于 `build/dist/CloverCore/`（含 `clover.json` 与 `CloverCore.dll` / `CloverCore.so` / `CloverCore.dylib`）。
- 将 `framework/dist/framework/` 复制为 `build/dist/CloverCore/framework/` 即构成完整的部署包；`framework/dist/sdk/` 是 `@clovernt/sdk` 的发布内容，不随发行包分发。

---

## 文档导航

完整指南与 API 手册在 **[https://clovernt.github.io/docs/core](https://clovernt.github.io/docs/core)**。

大概包含了如下内容：

**入门与使用**：

- [安装与部署](https://clovernt.github.io/docs/core/getting-started/installation)
- [工具链要求](https://clovernt.github.io/docs/core/getting-started/toolchain)
- [快速开始](https://clovernt.github.io/docs/core/getting-started/quick-start)
- [CloverNT 设置界面](https://clovernt.github.io/docs/core/getting-started/settings-ui)

**插件开发**：

- [插件模型总览](https://clovernt.github.io/docs/core/plugins)
- [清单文件`clover.json`](https://clovernt.github.io/docs/core/plugins/manifest)
- [Native 插件](https://clovernt.github.io/docs/core/plugins/native)
- [JavaScript 插件](https://clovernt.github.io/docs/core/plugins/javascript)
- [Mixed 混合插件](https://clovernt.github.io/docs/core/plugins/mixed)
- [插件生命周期](https://clovernt.github.io/docs/core/plugins/lifecycle)

**进阶指南**：

- [事件系统](https://clovernt.github.io/docs/core/guides/events)
- [跨语言与跨进程通信](https://clovernt.github.io/docs/core/guides/bridge)
- [函数 Hook](https://clovernt.github.io/docs/core/guides/hooking)
- [内存与特征码](https://clovernt.github.io/docs/core/guides/memory)
- [网络包收发与拦截](https://clovernt.github.io/docs/core/guides/packets)
- [日志系统](https://clovernt.github.io/docs/core/guides/logging)

**API 参考**：

- [C++ API 总览](https://clovernt.github.io/docs/core/api)（`Plugin` / `Events` / `Bridge` / `Reflect` /
  `Shim` / `Memory` / `Nt` / `Utils`
- [JavaScript SDK 总览](https://clovernt.github.io/docs/core/js-api)（
  `CloverContext` / `Events` / `Bridge & CloverWire` / `Packet` / `Settings UI` / `Runtime` / `Fonts` / `Theming`）

## 讨论与交流

- QQ 群：**`1097520805`**（除此群外暂无其他讨论群）

## 开源许可

本项目基于 **[GNU Lesser General Public License v3.0 (LGPL-3.0)](./LICENSE)** 开源。
