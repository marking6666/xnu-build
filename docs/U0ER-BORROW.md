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

## 6. 2026-12-15 凌晨实验结果（log-shim1 .. log-sb20）

### 6.1 Metal 插件 dlopen 这一路：能进 backboardd，进不了 SpringBoard

- `gpupack12`：NativeAdrenoMetal 头部有空隙（12712 字节），`add_load_dylib.py` 直接加一条
  `LC_LOAD_DYLIB @loader_path/NezhaShim`（不用等 CI）；`NezhaShim` 在
  `/System/Library/Extensions/NativeAdrenoMetal.bundle/NezhaShim`。
- 结果（log-shim1）：`[13.211] |backboardd| NEZHA SHIM: loaded in backboardd`。
  SpringBoard 那一轮**没加载** Metal 插件（它那时卡在 SetupAssistant 里，还没碰 Metal），
  所以 "靠 Metal 插件注入 SpringBoard" 在卡点前够不着。

### 6.2 直接给 SpringBoard 主程序加 LC_LOAD_DYLIB：签名被废 → SpringBoardUI 断言

- SpringBoard.app/SpringBoard 只有 112960 字节（真正的代码在 dyld cache 的 SpringBoard.framework）。
  头部空隙 14928 字节，`add_load_dylib.py` 加 `LC_LOAD_DYLIB @loader_path/NezhaShim`，
  shim 放到 `SpringBoard.app/NezhaShim`。
- 结果（log-shim2）：`CODE SIGNING: cs_invalid_page ... SpringBoard ... allowing (remove VALID)`，
  随后 SpringBoard 崩溃：`+[SpringBoardUI load] ... This process should not be linking or loading
  SpringBoardUI.framework`，5 秒一次崩循环（103 次）。
- 对照（log-probe）：只放一个**什么都不做**的 dylib 也一样崩 → 跟 shim 内容无关；
- 对照（log-badsig）：不加载任何 dylib、只在头部 padding 翻一个字节让签名失效 → 照样 `SpringBoardUI`
  断言崩循环（156 行）→ **根因是签名失效（cs VALID 被摘掉）**，不是加了 LC。
- 解决：`rcodesign`（apple-platform-rs，linux musl 版，`rcodesign sign` 默认 ad-hoc）。
  先 `extract_entitlements.py` 从原二进制 CodeSignature slot 5 取出 36KB entitlements，
  再 `rcodesign sign --binary-identifier com.apple.springboard --entitlements-xml-file sb_entitlements.xml`
  重签改过的 SpringBoard（还有 NezhaShim dylib）。重签后（log-sbsigned）：
  **无 cs_invalid、无 SpringBoardUI、无 CRASH**，且 `|SpringBoard| NEZHA SHIM: loaded in SpringBoard` 出现。

### 6.3 在 shim 里改共享缓存代码

- 第一次 `mprotect(fn_page, …, 1|2|4)` 失败（log-sbsigned：`mprotect failed`）。
  原因：arm64 iOS 页是 **16 KiB**（0x3FFF 对齐，不是 0xFFF），且函数在 dyld shared cache 的只读映射里。
- 改用 `mach_vm_protect(mach_task_self_, page, len, 0, 1|2|4|0x10)`（`VM_PROT_COPY`）：
  日志出现 `unnest of range … of DYLD shared region`，内核同时打
  `CODE SIGNING: ... can't have both write and exec at the same time` 并把 EXEC 摘掉（页变 RW）。
  所以写完之后**必须再 `mach_vm_protect(…, 1|4)` 恢复 RX**，否则执行该页会 SIGBUS
  （log-sb17：`sig 10 code 0x100000002` 崩循环，页 prot 3/7）。
  加了 re-protect 之后（log-sb18）：无崩溃。
- 坑：`dlsym(RTLD_DEFAULT, "BYSetupAssistantNeedsToRun")` 返回 `SetupAssistant + 0x2270`；
  用 `mov w0,#0; ret` 把入口改成 return 0 **不够**：47s 栈仍是
  `ManagedConfiguration +0x77eac/a88d4/a8a50 → SetupAssistant +0x1044c/+0xf3f0 → SpringBoard +0x2dba10`。
  也就是说还有一条直接走到同一个 MC 查询的路径（SetupAssistant +0x10448 的 objc_msgSend 桩）。
- 第二次补丁（log-sb20）：在 `SetupAssistant + 0x10448`（`"BYSetupAssistantNeedsToRun is YES because
  ManagedConfiguration says so"` 那段冷块里的 `bl objc_msgSend桩`）写成 `b +0x40`
  （机器码 `0x14000010`，跳到 +0x10488 的"否"路径）。
- **结果（log-sb20）**：SpringBoard 不再卡 MC —— 线程 9→12，主线程栈变成
  `CoreServices(LaunchServices) → FrontBoardServices → FrontBoard → SpringBoard`（新的等待），
  并在 19.1s 才加载 Metal 插件（`|SpringBoard| pandora-metal TU_DEBUG=nocb`）。
  该新栈 47s/107s 不变，仍然没到 Lock Screen。

### 6.4 当前有效 pack 与文件

- `gpupack20` / `pack-sb20.img`：gpupack11（combo6 prefs + CC rename + CommCenter 停用）+ 重签的
  SpringBoard（带 LC_LOAD_DYLIB @loader_path/NezhaShim）+ 重签的 NezhaShim（两个位置：
  SpringBoard.app/NezhaShim、不在 metal bundle）。
- 本地工具：`D:\ai+\ios\add_load_dylib.py`（往 Mach-O 头空隙插 LC_LOAD_DYLIB）、
  `extract_entitlements.py`、`macho_gap.py`、`macho_imports.py`、`/opt/work/apple-codesign-0.29.0/rcodesign`。
- 本地编译 shim（不需要 CI）：
  `clang -target arm64-apple-ios16.0 -O2 -fno-stack-protector -c tools/metal/shim/nezha_shim.c -o /opt/work/shim.o`
  `ld64.lld -arch arm64 -platform_version ios 16.0 16.0 -dylib -undefined dynamic_lookup -install_name @rpath/NezhaShim -o /opt/work/NezhaShim /opt/work/shim.o`
  再用 rcodesign ad-hoc 签名。
- 说明：turnip CI 那次（run 49373551291）在 `brew install flex` 里挂（libunistring 下载超时），
  Metal 插件步骤被跳过；但 `SpringBoard shim` 步骤用 `if: always()` 还是编出来了（release 没有 turnip-ci
  所以没传上去 —— `gh release upload ... || true` 吞掉了失败）。
