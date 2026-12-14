# 从 u0er/unixnu-xiaomi17u 借来的经验（2026-12-15 收录）

同一台机器（小米 17 Ultra / SM8850 / nezha）的另一个仓库：
`u0er/unixnu-xiaomi17u`，多 agent 协作（Qoder / CodeArts / ZCode / WorkBuddy），
`COORDINATION.md` 是他们的同步点。分支 `xnu/128g-full-20261209` 比 `main` 领先 8 个提交
（629 个补丁、编号到 0736），带一整套 `shim/nezha/`。本地解包在 `/opt/work/u0er`。

他们已经到了 **desktop verified**（图标/壁纸）、SpringBoard stable，Setup 是**用户手走一遍**
完成的（mobileactivationd completed）。没有 SetupAssistant / ManagedConfiguration 的补丁——
他们没碰到我们 §8-9 那个同步 XPC 等待。

## 1. SpringBoard 代码注入的路子（最重要）

他们有一个 dylib **NezhaStatusBar**（`shim/nezha/*.c|*.m`，`build.sh` 用 Xcode iPhoneOS SDK，
`-target arm64-apple-ios16.0`，只链接 UIKit/Foundation/QuartzCore/CoreGraphics/CoreFoundation/Metal/
IOSurface/ImageIO/CoreText，**不链接私有 SpringBoard framework**，私有 API 全靠
`objc_getClass` / `sel_registerName` / `method_setImplementation` 在运行时拿）。

注入链：

1. dylib 装到 `/System/Library/Extensions/NativeAdrenoMetal.bundle/NezhaStatusBar`；
2. `tools/metal/adapt_ios16.py` 给 NativeMetal 的 `NativeAdrenoMetalPlugin.mm` 里 `clientDevice()`
   加一段：`dlopen("/System/Library/Extensions/NativeAdrenoMetal.bundle/NezhaStatusBar", RTLD_NOW|RTLD_LOCAL)`；
3. 只要某个进程向 Metal 要设备、且名字在 `NativeAdrenoMetal.clients` 里（我们的名单已经有
   `SpringBoard`），这段 dlopen 就在那个进程里执行 —— **SpringBoard 也能被注入**。

`build.sh` 的做法：每个 `.c/.m` 编成一个 dylib，`codesign --force --sign -`（ad-hoc），
用 `objc_getClass / sel_registerName / class_getInstanceMethod / method_setImplementation` 做 swizzle，
文件里自己 extern 声明 libc/objc 函数（`-isysroot` 不带也能编）。

## 2. 他们借这个 shim 做了什么

- `statusbar.c`：状态栏垂直锚点对到灵动岛胶囊下沿（配合内核 patch 0492/0595），
  宽度/高度/位置全部 boot-arg（`nezha_island_w/h/y`）；
- `island.c`：iOS 16 上打开 System Aperture（`nezha_system_island=1` 才动作，不 swizzle 几何）；
- `media_routes.c`：挡住 SpringBoard 的 AirPlay/Now-Playing 路由枚举调 NULL block
  —— 他们注释里写 **“proved cause of the logo crash loop”**；
- `wallpaper_render_hook.c` / `wallpaper_location.m` / `wallpaper_poster_boot.c`：壁纸渲染/location/poster manifest；
- `metal_stitching.m` / `metal_texture_layout.m`：Metal 缝合与纹理布局。
- 每个功能都**用 boot-arg 开关，默认关**，单变量试。

## 3. 他们的 CI / 运维习惯

- macOS runner 从 `macos-14` 换到了 **`macos-15-intel`**（macos-14 已退役）——我们的 turnip.yml
  之前 `runs-on: macos-14` 因此被 GitHub 秒取消（job 状态 completed cancelled、没有 runner）。
- CI 里编 shim dylib，上传到 rolling pre-release（`gh release upload --clobber`），和金属插件一样；
- 设备：一次只一个 agent 试，临时 `fastboot boot`，不写分区；`pandora_reboot_after` 有界 boot；
- 补丁累积在 `xnu/patches/`，每次 rebase 在最新 main 上；
- `AGENTS.md`：cmdline 608 字节上限、补丁必须是纯 LF、new-file hunk 要带 `new file mode 100644`。

## 4. 我们这边的落地（2026-12-15）

- 新增 `tools/metal/shim/nezha_shim.c`（freestanding，无 libc 头）：
  `__attribute__((constructor))` 打一行 `NEZHA SHIM: loaded in <prog>` 到 fd 2（内核 devnull tee
  会把它变成 `|SpringBoard| NEZHA SHIM: ...`）；boot-arg `nezha_setup_shim=1` 时，在 SpringBoard 里
  `dlsym(RTLD_DEFAULT, "BYSetupAssistantNeedsToRun")` → `mprotect` 后把函数头两指令改成
  `mov w0,#0 ; ret`（aarch64: 0x52800000, 0xd65f03c0）。
- `tools/metal/adapt_ios16.py` 末尾新增一条 edit：`clientDevice()` 开头 dlopen
  `…/NativeAdrenoMetal.bundle/NezhaShim`（一次，每进程），并 NSLog 是否 loaded。
- `.github/workflows/turnip.yml`：新增 “SpringBoard shim” 步骤（xcrun clang 编 dylib）+
  上传 pre-release；`runs-on` 改 `macos-15-intel`。
- 目的：先确认 **SpringBoard 是否在卡住之前**就加载 Metal 插件（日志里出现 `NEZHA SHIM: loaded in
  SpringBoard`）；如果早于 `BYSetupAssistantNeedsToRun` 的调用，就用 shim 里的补丁绕开 MC 的同步 XPC。

## 5. 还没验证 / 风险

- SpringBoard 加载 Metal 插件的时机是否早于 SetupAssistant 那个调用 —— 未知，靠这次日志判断；
- 共享缓存里的 SetupAssistant 函数页是否可写（mprotect）—— 未知，shim 里会打日志；
- 我们的 NativeAdrenoMetal 是本仓库 CI（turnip.yml）编出来的，改动后要等一次完整 turnip+metal CI。
