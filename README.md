# VirtualAndroidNext

**在 iOS App 自己的进程里，用 Google 官方的 Android 模拟器系统镜像跑起一个完整的 Android：Linux 内核被移植成 User-Mode Linux 的 arm64 子架构、作为原生代码链接进进程，只有 Android 的用户态由一棵 A64 引擎模拟。**

[English](README.en.md) · 简体中文

<p align="center">
  <img src="docs/images/zh/guest.png" width="320" alt="Android 17 桌面运行在 iPhone 上的 VirtualAndroid App 里">
</p>

> 研究项目，不是成品。没有 JIT，没有调试器依赖，也没有上架：App 自己构建、自己签名、自己侧载；系统镜像不在仓库里，首次使用时从 Google 的 Android SDK 仓库下载；真机运行需要付费 Apple Developer 账号，因为 guest 要两个内核 entitlement。

## 它是什么

VirtualAndroidNext 让 Google SDK 里的 arm64-v8a 模拟器系统镜像（默认 Android 17 / API 37.0，`system-images;android-37.0;default;arm64-v8a`）跑在一个 iOS 应用里。整个仓库只有一个第一方构建图：CMake 3.27+ 与已签入的 preset；iOS / macOS 应用由 XcodeGen 生成。

- **内核是原生代码，不是模拟出来的。** Linux 6.18.y LTS 被移植成 User-Mode Linux 的 arm64 子架构，改动只以「生成出来」的补丁系列存在（`kernel/patches/`），与 App 一起签名、链接进同一个进程。系统调用和缺页直接回到同一线程上的内核，不经过 QEMU、不 ptrace、没有第二个进程。
- **只模拟 EL0。** Android 的用户态由 `engine/` 的 A64 引擎执行：手写汇编 gadget 组成的线程化解释器，配软件 MMU、每 vCPU 的 TLB、块缓存与链接。没有 JIT——iOS 不允许可写且可执行的匿名内存。
- **图形沿用 goldfish 管道 + gfxstream 宿主渲染器。** Apple 平台上是 ANGLE on Metal；每帧由渲染器合成后经 IOSurface 交给 App。可选的 Vulkan（MoltenVK，Metal 私有 API）让镜像自带的 ANGLE 给 guest 提供 OpenGL ES 3.1。
- **镜像由 App 自己管理。** 镜像库列出 Google SDK 里所有 arm64-v8a 镜像，下载前展示并接受许可，支持续传、SHA-1 校验、安装与 prepare；仓库不附带、不再分发任何镜像。

## 现状

早期开发阶段（`docs/roadmap.md`）。在 iPhone 17 Pro Max（iOS 27.2）上，App 内能启动 API 37.0 r6 到 launcher，能打开系统应用；宿主桥、文件浏览、ADB over the network、存储增长与冷快照都可用。

| 项目（iPhone 17 Pro Max，iOS 27.2，API 37.0 r6） | 4 vCPU | 1 vCPU |
| --- | --- | --- |
| 首次 boot 到 launcher | 38.2 / 36.7 s | 78.7 / 81.3 s |
| 同一个实例第二次 boot | 18.2 / 18.2 s | 32.1 / 32.7 s |

| 项目（M2 Max） | 数值 |
| --- | --- |
| 全新实例首次 boot | 34.4–38.6 s（4 vCPU）、77.5 s（1 vCPU） |
| 已启动过的实例 | 19–21 s |
| 引擎成本 | 每个 guest 指令 1.28–1.30 ns（4 vCPU） |
| 宿主解码 1080p30 H.264 | 丢帧 0 / 301（guest 自己解码丢 228 / 231） |

数字来自 [`docs/optimization-history.md`](docs/optimization-history.md) 与 [`docs/roadmap.md`](docs/roadmap.md)，测量条件见原文。

**能启动的镜像**：tier 1 是 API 33–37（SELinux enforcing 启动）；API 28–32 在镜像库里列出但标注不支持并给出原因；16 KiB 页镜像同样标注不支持；预览镜像默认隐藏。默认的 `default` tag 镜像不含 Google 服务。

## 截图

| 设备页 | 镜像库 |
| --- | --- |
| <img src="docs/images/zh/device.png" width="260" alt="VirtualAndroid 的设备页"> | <img src="docs/images/zh/library.png" width="260" alt="镜像库"> |
| Android 全屏 + 控制面板 | 文件 |
| <img src="docs/images/zh/guest.png" width="260" alt="Android 17 桌面"> | <img src="docs/images/zh/files.png" width="260" alt="文件浏览器"> |

## 它怎么工作

```text
┌──────────────────────────────  iOS App (SwiftUI)  ──────────────────────────────┐
│  镜像库 / 设备页 / guest 全屏 / 设置                                             │
│  ├── VanVM.framework      运行时：内核宿主、host bridge、vCPU、adb、slirp         │
│  ├── VanKernel.framework  Linux 6.18.y，User-Mode Linux arm64，原生签名代码       │
│  ├── engine               A64 EL0 引擎：gadget 解释器 + 软件 MMU + 块缓存         │
│  ├── devices              ranchu 板：virtio、goldfish、RTC、modem+SIM、BT、UWB    │
│  ├── services             AndroidPipe：传感器、相机、GNSS、指纹、剪贴板、宿主解码 │
│  ├── gfx                  gfxstream 宿主渲染器：ANGLE on Metal（可选 MoltenVK）   │
│  └── guest 镜像           Google 的 arm64-v8a 系统镜像，用户自己下载             │
└──────────────────────────────────────────────────────────────────────────────────┘
```

一次启动的过程：App 在镜像库里装好镜像并 prepare 出 boot 输入；运行时把 freestanding 内核镜像与设备树映射进进程，vCPU 线程进入内核；内核启动 Android 用户态，ELF 由 A64 引擎执行；guest 的图形命令经 goldfish 管道交给 App 内的渲染器，最终以 IOSurface 显示。进入后台 2 秒后整个 guest 暂停（vCPU 停在安全点、设备循环挂起、guest 单调时钟冻结），回前台立即恢复；渲染器另有一道 GPU gate，防止 iOS 在后台拒绝 GPU 工作时丢掉 Metal 上下文。

## 与 VirtualAndroid-iOS 的差异

本项目是作者早先 [VirtualAndroid-iOS](https://github.com/spianmo/VirtualAndroid-iOS) 的继任者，不是同一套代码的升级。

| | VirtualAndroid-iOS | VirtualAndroidNext |
| --- | --- | --- |
| 执行模型 | QEMU 10（UTM fork）整机模拟，作为 framework 跑在独立线程；ranchu 板 | 无 QEMU：Linux 内核作为 User-Mode Linux arm64 原生代码链接进 App 进程，只由 A64 引擎模拟 EL0 |
| 翻译与加速 | TCG/TCTI 解释器 + 离线 AOT 缓存（约 26 万热点块编译成 C 打进 App） | 手写汇编 gadget 解释器（块链接、pair gadget、寄存器转发） |
| JIT | 经 StikDebug 打开 QEMU 的真 JIT | 明确没有 JIT，也不依赖调试器 |
| 原生代码 | AOT 缓存 | 实验性的「签名原生代码包」：在设备上按 profile 生成、用开发者证书签名、dlopen 加载；默认关 |
| Android 版本 | 只有 Android 13 / API 33 | 镜像库列出 SDK 里所有 arm64-v8a 镜像，默认 API 37.0；可启动 API 33–37 |
| 内核 | 用镜像里未打补丁的模拟器内核 | 自维护：Linux 6.18.y LTS 固定版本 + 生成的补丁系列（Android 特性、goldfish 驱动、BPF facade、freestanding 镜像） |
| 图形 | guest GLES 3.0 → gfxstream → ANGLE/Metal | 同一血统，新增宿主合成、GPU gate；可选 Vulkan（MoltenVK）让 guest 得到 ES 3.1 |
| 内存 | guest 2 GB + 1 GB zram | 默认 guest 4 GiB、userdata 6 GiB；两个内核 entitlement 提高 jetsam 上限 |
| vCPU | 固定 4 | freestanding 内核 SMP，最多 8 个，按宿主核数默认 4 或 1 |
| 快照 | RAM 挂起快照 | 只有冷快照；运行态 RAM 快照明确不做 |
| 与 iOS 的桥 | `va_host.h` C 接口 | 版本化的 `struct van_vm_host`（v9）+ 推流：新增蓝牙 LE、虚拟 SIM 与通话、通知、Face ID→指纹、ADB over the network 审批 |
| 镜像获取 | sdkmanager + 手工拷 ImagePack | App 内镜像库：许可、续传、SHA-1、安装、prepare |
| 构建 | 两个仓库（QEMU 在单独仓库，meson） | 单仓库，CMake + Ninja + preset；内核用 Kbuild |
| 许可证 | 主仓 Apache-2.0，引擎 GPL-2.0 单独成 framework | 第一方 GPL-2.0-or-later；`kernel/` 与 goldfish 衍生 GPL-2.0-only；移植的桥接保留 Apache-2.0 |

## 系统要求

- macOS + Xcode 26.1 或更新、[XcodeGen](https://github.com/yonaskolb/XcodeGen)、CMake 3.27+、Ninja、python3。
- iPhone 或 iPad，iOS 17.4+（`os_sync_wait_on_address` 的下限），arm64。
- **真机跑 guest** 需要付费 Apple Developer team：App 必须带 `com.apple.developer.kernel.increased-memory-limit` 与 `com.apple.developer.kernel.extended-virtual-addressing` 两个 entitlement。没有它们时可用地址空间只有 6 GiB，只够一个没有磁盘、RAM 约 1.5 GiB 以下的内核。
- **内核**要在 aarch64 Linux 主机（或 Linux 虚拟机）上用 Kbuild 构建：gcc、GNU ld、flex、bison、bc。作者自己用 `tools/dev/dgx` 连构建服务器；配置放在忽略的 `tools/dev/dgx.local.env`，模板见 `.example`。任何 aarch64 Linux 主机都可以。
- **图形依赖**在本机编译：`gfx/scripts/build-angle.sh`、`build-gfxstream.sh`，可选 `build-moltenvk.sh`；分别产出 macOS、iphoneos、iphonesimulator 的 prefix。
- **镜像**由用户在 App 内下载：API 37.0 r6 解包后约 1.8 GB；默认 guest RAM 4 GiB、userdata 6 GiB。

| 想做的事 | 需要 |
| --- | --- |
| 只编译 App、看 UI | 免费 Apple ID（签名即可） |
| 在 Simulator 里跑 guest | 免费的 Apple ID + 自编 iphonesimulator 的图形 prefix |
| 在真机上跑 guest | 付费 Apple Developer team（两个内核 entitlement） |
| 重新构建内核 | 一台 aarch64 Linux 主机 |

## 构建

```sh
# 1. 图形依赖（一次；iPhone 与 Simulator 各编一套）
gfx/scripts/build-angle.sh      --work .build/gfx --sdk iphoneos
gfx/scripts/build-moltenvk.sh   --work .build/mvk --sdk iphoneos    # 可选：Vulkan
gfx/scripts/build-gfxstream.sh  --work .build/gfx --sdk iphoneos \
    --angle .build/gfx/prefix-iphoneos --moltenvk .build/mvk/prefix-iphoneos

# 2. 内核（在 aarch64 Linux 主机上）
kernel/scripts/prepare-source.sh --work <dir>
kernel/scripts/build.sh --work <dir> --out linux-um-arm64

# 3. App 的 guest framework 与设备包
app/scripts/build-core.sh --runtime --kernel <linux-um-arm64> \
    --gfx-prefix .build/gfx/prefix-iphoneos
app/scripts/install-device.sh --configuration Debug

# 4. Simulator 的 guest（截图与 UI 测试用）
gfx/scripts/build-angle.sh --work .build/gfx --sdk iphonesimulator
gfx/scripts/build-gfxstream.sh --work .build/gfx --sdk iphonesimulator \
    --angle .build/gfx/prefix-iphonesimulator --moltenvk .build/mvk/prefix-iphonesimulator
app/scripts/build-core.sh --runtime --kernel <linux-um-arm64> \
    --gfx-prefix .build/gfx/prefix-iphoneos \
    --gfx-prefix-simulator .build/gfx/prefix-iphonesimulator
app/scripts/test.sh --simulator-only
```

签名配置放在忽略的 `app/Config/Signing.local.xcconfig`（模板 `Signing.local.xcconfig.example`）。

**首次使用**：打开 App → 镜像库接受 Google 的许可 → 下载（约 1.8 GB，可续传）→ 安装 → 回到设备页 Start。App 在没有镜像时会停在镜像库。ADB over the network 打开后，电脑端 `adb connect <iPhone 的地址>:<端口>`，新密钥要在 App 内批准。

## 功能

- **镜像库**：下载/续传/SHA-1 校验/安装/删除，占用统计，镜像 prepare；API 37.0 默认。
- **设备页**：镜像、内存、分辨率、存储（在线扩容）、快照、Boot plan；相机、麦克风、扬声器、定位、运动、Wi-Fi、虚拟 SIM、振动、Face ID 自动、蓝牙、通知等开关；键盘选择；模拟来电。
- **guest 屏**：多点触控、捏合与旋转、iOS 键盘（含中文拼音）、硬件键盘、双向剪贴板、可折叠控制面板与实时统计、音量键、Back/Home/Recents、分辨率适配与 cutout 模拟。
- **宿主桥**：前后相机、麦克风、扬声器、Core Location、Core Motion（含气压计）、Wi-Fi（virtio mac80211_hwsim + slirp）、虚拟 SIM 与通话、振动与触感、Face ID→guest 指纹、Bluetooth LE、通知中心、电池、时区。
- **文件**：guest 文件浏览、导入/导出/分享、改名/删除/新建文件夹、Install APK…、从其它 App「打开方式」安装 APK。
- **生命周期**：进后台 2 秒暂停整个 guest（不占 CPU，guest 时钟冻结），回前台立即恢复；GPU gate 防后台丢上下文。
- **存储与快照**：userdata 离线增长、guest 自己 resize2fs；冷快照创建/恢复/改名/删除，原子交换。
- **原生代码（实验，默认关）**：采样热点 guest 页，在设备上生成原生单元、用导入的开发证书签名并加载；设置里可看状态、立即生成、遗忘。
- **互联**：ADB over the network（密钥审批、允许一次/始终、撤销、拒绝后封禁）、日志包导出、中英双语、浅色/深色、无障碍大字号。
- **macOS**：`van-run` 命令行与 App 的 macOS viewer，模型与 UI 测试都在 Mac 上跑。

## 已知限制

- 早期开发：不是所有系统应用、游戏或媒体都能正常工作；先从 tier 1 镜像试。
- 原生代码包是实验特性，默认关闭；在 iPhone 上样本内 boot 的引擎时间约 2.1 倍、Settings 约 1.86 倍，未达到 2.5 倍的目标（G1）。
- Vulkan 是实验开关（设置里的 Graphics）：渲染器用 MoltenVK 的 Metal 私有 API，guest 的 ANGLE 因此能提供 ES 3.1；不开时 guest 是 ES 3.0。
- 快照只有冷快照；带 RAM 的运行态快照不做（渲染器与 slirp 的状态没有保存格式）。
- 镜像由用户从 Google 下载，仓库不附带；默认 `default` tag 不含 Google 服务。
- 内核与图形 prefix 都要自己构建，仓库不发二进制。
- 没有 App 图标；桌面上的 App 显示名是 VirtualAndroid，仓库与产品名是 VirtualAndroidNext。

## 文档

| 文档 | 内容 | 语言 |
| --- | --- | --- |
| [`docs/architecture.md`](docs/architecture.md) | 决策、执行模型与跨组件契约 | 英文 |
| [`docs/testing.md`](docs/testing.md) | 三个测试 suite、CTest 工作流、oracle | 英文 |
| [`docs/roadmap.md`](docs/roadmap.md) | 里程碑与验收 | 英文 |
| [`docs/optimization-history.md`](docs/optimization-history.md) | 每条性能尝试的假设、处置、教训 | 英文 |
| [`docs/README.md`](docs/README.md) | 文档地图 | 英文 |
| [`app/README.md`](app/README.md) | iOS 应用与 macOS viewer | 英文 |
| [`runtime/README.md`](runtime/README.md) | 内核宿主、bridge、vCPU、C API | 英文 |
| [`engine/README.md`](engine/README.md) | A64 引擎 | 英文 |
| [`gfx/README.md`](gfx/README.md) | 宿主渲染器、ANGLE、Vulkan、GPU gate | 英文 |
| [`kernel/README.md`](kernel/README.md) | 内核源码、补丁、配置、构建 | 英文 |
| [`images/README.md`](images/README.md) | 镜像目录、profile、安装器 | 英文 |
| [`devices/README.md`](devices/README.md) | ranchu 板设备模型 | 英文 |
| [`services/README.md`](services/README.md) | AndroidPipe 服务 | 英文 |
| [`pack/README.md`](pack/README.md) | 原生代码包与签名 | 英文 |
| [`AGENTS.md`](AGENTS.md) | 贡献者与 agent 规则 | 英文 |
| [`LICENSES/README.md`](LICENSES/README.md) | 按位置的许可证 | 英文 |

## 致谢

- Linux 6.18.y LTS 与 Android Common Kernel：内核与驱动的基础。
- [gfxstream](https://android.googlesource.com/platform/hardware/google/gfxstream/)：goldfish 图形管道与宿主渲染器。
- [ANGLE](https://chromium.googlesource.com/angle/angle)（经 [UTM 的 WebKit](https://github.com/utmapp/WebKit) 发布的子集）：Metal 上的 OpenGL ES。
- [MoltenVK](https://github.com/KhronosGroup/MoltenVK)：Metal 上的 Vulkan。
- [libslirp](https://gitlab.freedesktop.org/slirp/libslirp)：guest 的用户态网络。
- Google 的 Android 模拟器系统镜像与 AOSP：guest 的世界。
- 作者早先的 [VirtualAndroid](https://github.com/spianmo/VirtualAndroid-iOS)：本项目的出发点和部分桥接代码。

## 许可证

第一方代码以 **GPL-2.0-or-later** 发布，除文件头 SPDX 标识另有说明：`kernel/` 与 goldfish 衍生文件是 GPL-2.0-only，移植自早先 VirtualAndroid 的桥接保留 Apache-2.0。逐位置说明见 [`LICENSES/README.md`](LICENSES/README.md)，第三方声明见 [`NOTICE`](NOTICE)。

Android 是 Google LLC 的商标。本项目与 Google 无关，也未获其背书。
