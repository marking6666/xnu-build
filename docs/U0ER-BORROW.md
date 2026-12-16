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

## 7. 2026-12-15 上午：新卡点 = LaunchServices 死锁，udid-version 是关键

### 7.1 卡点从 MC 换到 LaunchServices（等价于进度）

sb20 之后 SpringBoard 卡进：

```
mach_msg ← libdispatch ← CoreServices(LaunchServices) ← FrontBoardServices(+0x45104/+0x44d98)
  ← SpringBoard(+0x25e628/0x3013c/0xe18c8) ← FrontBoard(+0x3f13c/0x3d288) ← SpringBoard(+0xde198/0xde110/0xd97ec)
```

在 `CoreServices + 0xc84fc` 里 `bl CoreServices + 0x117b7c`：里面有 `str 'com.apple.launchservices'`
/ `str 'dmfsupport'`（`CoreServices + 0x3203e74` 附近还有
`str 'com.apple.launchservices'`、`/System/Library/PrivateFrameworks/UserManagement.framework/UserManagement`）。
看 47s/107s 两次采样栈完全一样 —— 是死等不是慢。

### 7.2 用 `pandora_stacks` 多采样：lsd 也卡住了

boot 参数换 `pandora_stacks=SpringBoard,lsd`（64 字节以内的名字会被截断，例如
`MobileGestaltHelper` 打印成 `MobileGestaltHel`，所以查日志要按截断名）。

- `lsd[106]` 只有 2 个线程，主线程 350s 同一个栈：
  `IconServices`（引用 `str 'Cache clear started.'`）→ `libMobileGestalt` → `dispatch` → `mach_msg`。
- `MobileGestaltHelper[94]` 有 6 个线程，主线程在 CoreFoundation runloop（空闲），
  不是它卡住。
- 对照：400s 长窗口（`loader-boot-long400.img`）里 SpringBoard 一直 13 线程，
  47/108/168/228/288/348s 栈全不变；不是超时问题，是死锁。

### 7.3 查到同型案例：udid-version=1 让 MGCopyAnswer(WifiAddress) 一直等

qiumochen/UniXNU-zizhan（iPadOS 18，Pong）的
`docs/progress/2026-11-02-settings-launch.md`：
`-[ISDefaults init] (IconServices) → MGCopyAnswer("UniqueDeviceID") → libMobileGestalt UDID 计算
→ MGCopyAnswer(WifiAddress) → dispatch_semaphore_wait`。
根因：libMobileGestalt 按 `IODeviceTree:/product` 的 **udid-version** 选算法，1 = SHA1(SerialNumber +
ECID + WifiAddress + BluetoothAddress)，Wi-Fi 关着时 WifiAddress 答案永远不来；2 = ChipID-ECID，
取 `/chosen` 的 `chip-id`、`unique-chip-id`，不碰 Wi-Fi。
他们的修法：`make-pong-adt-ipados18.py` 里 `('udid-version', struct.pack('<I', 2 if args.unique_chip_id else 1))`
（**小端**）。

我们：`run98/phone.adt` 的 `/device-tree/product/udid-version` 是 1（原 `01000000`）。
`adt_set_udid2.py` 改成 `struct.pack('<I', 2)`（**必须 `<I`**，第一次写成 `>I` 显示成 `0x2000000`）。
`/chosen` 已经有 `chip-id=0x8015`、`unique-chip-id=0x50414e444f524101`，所以直接改 2 即可。
`run98/phone.adt` 备份在 `phone.adt.udid1.bak`，`phone-bt.adt` 由 `adt_bt_props.py` 从 `phone.adt`
重新生成（原 1 字节也不丢）。

### 7.4 udid-version=2 之后

`log-udid2.txt`：lsd 从 IconServices 卡点**走出来了**，新栈（47s 和 108s 一样）变成：

```
libdispatch(0x33f10/0x46cfc/0x468fc) ← CoreServices +0x102f90 (+0x102414/+0x102664/+0xff9c8/
  0xb457c/0xb3674/0xb3098/0xb9f94/0x119328/0x1189a8) ← 未知 "?" +0x14344
```

`CoreServices +0x102f90` 附近字符串：`str 'Failed to serialize LS preferences (secure? %{BOOL}i)
to %@: %@'`（LS 偏好序列化/保存）。也就是 lsd 从 Wi-Fi 等 UDID 那里出来以后，又卡在了 LS 偏好保存。
SpringBoard 栈还是同一个 `CoreServices +0xc84fc` 等 lsd 回话。

- `log-udid2cf.txt`：cfprefsd(3 线程) 主线程在 libdispatch/libsystem_kernel，线程 445/1307 在
  pthread cond wait——cfprefsd 是空闲的，不是它。
- 400s 长窗口重跑（`log-long400b.txt`，ADT 已经是 udid2）：SpringBoard 12 线程，
  47s/108s/168s/288s/348s 不前进；lsd 2 线程不前进 —— 仍然死锁。
- `yes` 分支试验（`log-yes1.txt`，bootarg `nezha_setup_yes=1`，shim 把 `SetupAssistant+0x10448`
  的分支从 `b +0x40`（no 路径 `+0x10488`）改成 `b +0x10`（yes 路径 `+0x10458`））：
  SpringBoard 栈不变（还是 `CoreServices +0xc84fc`），没看到 Setup.app 被拉起。

### 7.5 现在的状态

- 当前 pinned pack：`pack-sb21.img`（gpupack21 = 重签 SpringBoard + 重签 NezhaShim（带
  `nezha_setup_yes` 开关，默认 no 分支不变））。
- ADT：`/opt/work/run98/phone.adt` 已是 udid-version=2（备份 `phone.adt.udid1.bak`）。
- boot 镜像：`loader-boot-udid2.img`（SpringBoard,lsd 采样）、`loader-boot-long400b.img`（400s）。
- 新工具：`adt_set_udid2.py`、`dsc_strings.py`、`gh_tree_find.py`、`gen_build_variant.py`。

## 8. 2026-12-15 中午：force-yes 试验与 bootarg 解析 bug

- SpringBoard shim 加了 `nezha_setup_force=1`：把 `BYSetupAssistantNeedsToRun` 入口改成
  `mov w0,#1 ; ret`（0x52800020），让 SpringBoard 走 Setup 模式，看能不能拉起 Setup.app。
- 第一次 (`log-forceyes.txt`) 没生效：shim 里自己写的 `bootarg_int()` 只找 **第一个** 以名字首字母开头、
  前面是空格的词，命中 `nezha_setup_shim` 后发现后面不是 `=` 直接返回默认值，
  `nezha_setup_force`（以及之前的 `nezha_setup_yes`）永远读不到。
  已改成逐个 token 比对完整名字 + `=`。
- 修好后 (`log-forceyes2.txt`)：日志出现 `|SpringBoard| BYSetupAssistantNeedsToRun forced YES`，
  SpringBoard 9 线程，主线程栈**又回到** `ManagedConfiguration +0x77eac → SetupAssistant +0x1044c/+0xf3f0
  → SpringBoard +0x2dba10` —— 说明走 yes 后，Setup 路径里还有另一处直接进 MC 查询的入口，
  而那个入口没打补丁（force 时把 0x10448 的补丁跳过了）。
- 再改 (`log-forceyes3.txt`)：force 时**也**把 `SetupAssistant +0x10448` 打到 yes 路径 → 日志
  `forced YES` + `MC call site +0x10448 patched`。结果 SpringBoard 12 线程，
  栈回到与 no 分支一样的 CoreServices LS 等待 (`+0xc84fc...`)，没有拉起 Setup.app、没有 Setup 进程日志。
  也就是说 setup 判定 yes/no 两条路最后都走进同一个 LS 等待 —— **那才是当前真正的卡点**。
- 另外：`sweetnull`（0048 devnull tee）和 `sweetiolog`（0049 IOKit trace）是两套不同的 bootarg；
  `log-sbnull.txt` 里把 sweetnull 扩到 `backboardd,SpringBoard,lsd,cfprefsd`，lsd 和 cfprefsd
  没有往 /dev/null 写任何东西（0 行），拿不到它们的 stderr。
- `CoreServices +0x102f90`（lsd 卡住处）：`dsc_dis` 看到 0x102f8c `bl 0x152e64`（stub：adrp/ldr/br，
  GOT 在 0x1e0153000+0xf30，静态解不出来）；附近代码在读写 LS preferences
  （`Failed to read LS preferences (secure? %{BOOL}i) from %@: %@` /
  `Failed to serialize LS preferences ...`）。`libdispatch` 帧 0x46cfc 附近有
  `dispatch_sync called on queue already owned by current thread` 的字符串 —— 是 dispatch_sync 类等待。

## 9. 2026-12-15 傍晚：GOT 探针解出 lsd 卡在 dispatch_sync 一类调用

- 新增 `nezha_got_probe=1`：shim 构造里用 `_dyld_image_count/name/header` 找到 CoreServices 镜像，
  读 `CoreServices + 0x152e64` 的桩（adrp/ldr/br），解出 GOT 地址读出真实指针，再顺着 1~4 跳继续解。
  （静态解不了：GOT 页地址不在 `dsc_img` 扫描到的镜像 VM 区间里 → 共享区域，无法读。）
- `log-got1.txt`（一跳）与 `log-got2.txt`（带到 4 跳的循环）结果（canonical，减去 slide 后）：
  ```
  CoreServices stub 0x152e64 -> GOT 0x1dac9bf30 -> val libdispatch + 0x71a00
  libdispatch + 0x71a00 (又是桩) -> GOT 0x1e1d36e68 -> val libdispatch + 0x78ddc
  ```
  `libdispatch + 0x78ddc` 是一个保存 x0-x7/d0-d7、调 `+0x61e10`（按一个平台字节在两个实现里二选一）、
  恢复寄存器、`br x16` 的通用入口 thunk（dispatch 家族的包装/转发）。
  第二跳的值（libdispatch + 0x78ddc）不是 adrp 桩，循环到此停下。
- 回到 lsd 栈：`CoreServices +0x102f8c bl 0x152e64`，调用参数 x1=&block（栈上建的 block）——
  形态就是 `dispatch_sync(queue, block)`；block 的 invoke 在 `CoreServices +0x103068`
  （它又调 `CoreServices +0x1535e4`，另又一个桩）。
- lsd 第二线程 tid 1075 采样一直是 `pc 0 lr 0 hint 15`（拿不到栈）；cfprefsd 空闲。
- 仍然没有解开：dispatch_sync 在等哪个队列、为什么永远等不到。

### 工具

- `dsc_read.py`：给 canonical 地址 → 查镜像+offset，能读文件 bytes（对 GOT 页报 NOT IN SCANNED IMAGES）。
- shim 现在带 `nezha_got_probe`（多跳）与之前所有 setup 补丁开关。
- 当前 pinned pack：`pack-sb26.img`（gpupack26）；boot 镜像 `loader-boot-got.img`。

## 10. 2026-12-15 傍晚：把 shim 注入 lsd，抓到卡死的那个 dispatch_sync

### 10.1 lsd 注入

- 从 `H:\teleagent\iosroot.img` 取 `/usr/libexec/lsd`（57424 字节，ad-hoc 签名，entitlements 3401 字节，
  identifier `com.apple.lsd`）。
- `add_load_dylib.py` 加 `LC_LOAD_DYLIB @loader_path/NezhaShim`（lsd 在 /usr/libexec，所以 shim 放在
  `/usr/libexec/NezhaShim`）；`extract_entitlements.py` 取 entitlements（`lsd_ent.xml`），
  `rcodesign sign --binary-identifier com.apple.lsd --entitlements-xml-file ...` 重签。
- pkg 里增加 4 条：`lsdNew -> /usr/libexec/lsd`、`NezhaShimLS -> /usr/libexec/NezhaShim`
  （另 SpringBoard/Shim 两条不变）。
- 第一次没看到 lsd 日志：**tee 的 sweetnull 名单默认只有 backboardd,SpringBoard**，加了
  `sweetnull=backboardd,SpringBoard,lsd` 才看到 `|lsd| NEZHA SHIM: loaded in lsd`。
- shim 里 `nezha_lsd_probe=1`：在 lsd 里把 CoreServices 的 GOT 槽（canonical `0x1dac9bf30`，就是
  got_probe 解出的那个 dispatch 入口）换成 `lsd_sync_wrap`，原值存起来；
  wrapper 记录 (q, blk, inv) 再调原函数。
  两个坑：`vm_protect` 要 16K 页对齐（0x3FFF）；lsd 的 map 策略拒绝 RWX 合并请求
  （kr=2 KERN_PROTECTION_FAILURE），要分两步——先 `VM_PROT_COPY|RW` 写，写完后 `RW→RX`。

### 10.2 抓到的数据（log-lsdprobe5/6/7/8）

- 一共 108 次 dispatch_sync（wrapper 前 200 次都打）：
  - 107 次有 `NEZHA LSDSYNC: done`，**只有第 108 次（idx 0x6b=107）没有 done** → 就是卡住的那次。
  - 卡住那次的 queue 仅在这一次出现（之前的 107 次用的是别的 queue）。
  - 队列 label（`dispatch_queue_get_label`）：**`com.apple.launchservices.prefs-0x102d072d0`**
    （每实例一个的串行队列，名字带地址）；其它 queue 的 label 有 `com.apple.launchservices.defaults` 等。
  - block 的 invoke：`CoreServices + 0x103068`（canonical，和之前栈上的 block 对得上）。
- 栈（lsdprobe8）：lsd 主线程（hint 10 = kThreadWaitUserLock）在 dispatch sync 等待；
  第二个线程（tid 602，hint 15 = kThreadWaitParkedWorkQueue）是停着的 dispatch worker。
- `dispatch_get_main_queue` 在 lsd 里 `dlsym` 得到 NULL（所以没法直接比 main queue）。

### 10.3 状态

- 当前 pinned pack：`pack-sb33.img`（gpupack33）；boot 镜像 `loader-boot-lsdprobe2.img`
  （带 `nezha_lsd_probe=1`、`sweetnull=...,lsd`）。
- 下一步：在 wrapper 里把 queue 的 `dq_state`/`dq_width` 等字段 dump 出来（libdispatch 开源
  `queue_internal.h` 的布局：isa/ref/…/do_targetq/do_ctxt/do_finalizer/dq_state/…/dq_label），
  看它是不是 suspended / inactive / 被占住。

## 11. 2026-12-15 晚：队列状态解码（lsdprobe9/10）

- wrapper 现在 dump queue 前 16 个 64-bit 字（qwords=...）和 target 链（chain0/chain1 …）。
  libdispatch 源码（apple-oss-distributions/libdispatch）：`struct dispatch_lane_s` 即 queue 类，
  实测布局对得上：word0 isa/vtable、word3 do_targetq、word6 dq_items_tail（lane 的 __dq_opaque1）、
  word7 dq_state、word8 dq_serialnum(0x45)、word9 dq_label、word10 dq_atomic_flags（低 16 = dq_width）。
- 挂住的第 108 次 call（idx 0x6b）的队列（log-lsdprobe10，slide 0x... 无关，都是运行时地址）：
  ```
  q       = 0x101105020  label=com.apple.launchservices.prefs-0x101104ca0
  state   = 0x0000049d00000001   -> sc=0, inactive-bits=0 (activated), in-barrier=0,
                                     width bits=2, pending-barrier=0, dirty=1
  width   = 0x0ffe = 4094 = DISPATCH_QUEUE_WIDTH_MAX  -> 并发的 lane（不是串行！）
  used    = 2 - (4096 - 4094) = 0
  tail    = 0x0000000103900700（非空 -> 队列里确实有排队的项）
  target  = 0x1e9f6c5c0  label=com.apple.root.default-qos state=0x0060000000000000
            （= DISPATCH_QUEUE_WIDTH_FULL_BIT | DISPATCH_QUEUE_IN_BARRIER，全局队列的初始 magic）
  ```
- 结论：**sync 的 work item 已经排在队列里（dirty=1、tail 非空），这个队列是激活的、没被 suspend、
  也不在 barrier 里，它的 target 是 root.default-qos 初始态；就是没人把它 drain 起来**。
  lsd 只有 1 个活跃线程（卡在 dispatch_sync 的 ulock 上）和 1 个 parked 的 workqueue 线程（hint 15）。
- 当前 pinned pack：`pack-sb35.img`（gpupack35）。

## 12. 2026-12-15 晚：inline 绕过 LS prefs / lsd.observers 两个死等队列

- 在 lsd 的 wrapper 里加「inline-run」：如果队列 label 以 `com.apple.launchservices.prefs-` 开头，
  不调 `dispatch_sync`，直接在调用线程上 `((void(*)(void*))inv)(blk)` 跑 block 再返回。
  结果（log-lsdprobe11）：idx 107 inline-run、inline-done → 之后 108..156 又跑了 48 次 dispatch_sync，
  全完成；lsd 线程 2 → 4；卡点挪到 idx 156：
  `label=com.apple.lsd.observers`，invoke `CoreServices + 0x13cee4`，lsd 栈里出现 InstalledContentLibrary。
- 再把 `com.apple.lsd.observers` 也加进 inline 名单（log-lsdprobe12）：
  两次 inline（idx 108、157），160 次 dispatch_sync 全部完成；lsd 线程 4 → 5，
  主线程回到 CoreFoundation runloop（空闲），另两个 worker 停在 InstalledContentLibrary +0x295ec/+0x45ce4
  → CoreServices +0x81cd4/+0x82d18（也是 dispatch 等待），hint 10。
- SpringBoard 仍是原来的 CoreServices 等待栈（12 线程，`+0xc84fc` 那条），没被 lsd 的推进解开。
- 当前 pinned pack：`pack-sb37.img`（gpupack37）；boot 镜像 `loader-boot-lsdprobe2.img`。
- 下一步：InstalledContentLibrary 那两个线程的 dispatch_sync 走的是别的 GOT 桩（没被我们包住），
  要继续就得再包一个桩，或者看清它等的是哪个队列（同样 dump）。

## 13. 2026-12-15 夜：第二个 dispatch 桩 + lsd.database 队列

- 顺着 lsd 新卡的 CoreServices +0x81cd4 反汇编找到调用的桩：`CoreServices + 0x152d2c`
  → GOT **0x1dac9bc48**（不是之前那个 0x1dac9bf30）。把两个槽都换成 wrapper
  （`lsd_sync_wrap` / `lsd_sync_wrap2`，分别保存原函数；日志加 `tag=` 区分）。
  桩的值（原函数）分别是 0x…a00 / 0x…358（都是 libdispatch 里的 dispatch 入口）。
- 结果（log-lsdprobe13）：170 次 call；inline 仍只命中旧的 prefs/observers；
  新的挂点：`tag=1` 的 dispatch 到 **`com.apple.lsd.database`**（idx 161/169 没 done）。
  同队列也有 tag=0 的调用完成过（idx 163 done）。
- 试着把 `lsd.database` 也加进 inline 名单（log-lsdprobe14）：lsd 立刻进崩溃循环
  （424 次 CRASH，sig 5 SIGTRAP，pc libdispatch + 0x3adf0）—— block 里会检查自己是否在
  正确的队列上（dispatch_assert_queue 一类），inline 跑不合法。
- 回滚 inline（pack sb40，log-lsdprobe15）并且把 `lsd.database` 也 dump 了队列字段：
  ```
  state = 0x0000221000000000 -> sc=0, inactive=0, in-barrier=0, pending-barrier=0,
                                 dirty=0, width bits=17
  dq_width = 0x0ffe = 4094 (并发 lane) -> used width = 17 - (4096-4094) = 15
  tail = 0 (队列里没有排队的项)
  target = root.default-qos
  ```
  跟 prefs 队列（dirty=1, used=0）不一样：这个队列**没有排队项，但 used width = 15**。
- 当前 pinned pack：`pack-sb40.img`（gpupack40）；boot 镜像 `loader-boot-lsdprobe2.img`。
- 状态：SpringBoard 仍是 `+0xc84fc` 那个栈（13 线程，没变）；lsd 4 线程（主线程在 CF runloop 空闲）。

## 14. 2026-12-15 深夜：发现 GCD 异步完全不执行（dispatch_async 挂了）

- 在 shim 里做了个最小测试：dlsym `dispatch_get_global_queue` / `dispatch_async_f`，
  `dispatch_async_f(global_q, 0x1234, cb)`，cb 里打一行 `NEZHA LSDSYNC: asyncf ran`。
- `log-lsdprobe16` / `log-async1`（只 lsd 跑）与 `log-async2`（SpringBoard 也跑）：
  两边都打印了 `NEZHA ASYNC: probe in … queued`（ggq/af/gq 都非 0），
  但 150 秒里 **没有任何 `asyncf ran`** —— `dispatch_async_f` 排进 global queue 的 block 从来没执行。
- 之前 `log-lsdprobe16` 只出现 lsd 的 probe：因为 cmdline 超 608 字节把最后一个
  `nezha_async_probe=1` 截成 `nezha_async_prob`；把 `sweetiolog=…` 从 cmdline 去掉后
  （`build_async2.sh`）SpringBoard 的 probe 才跑起来。注意：`build_shim.sh` 只 echo 长度，
  没断言 ≤608，加参数时要看输出。
- 解释：dispatch_sync 在串行队列上能走 inline 快路（所以之前 107 次没挂），
  但并发队列的 sync 要 worker 线程来跑 block；worker 是 parked workqueue（hint 15），
  但**永远不会被唤醒**；`dirty=1, used=0` 的队列也就永远没人 drain。
  这大概率也是 SpringBoard 在 `CoreServices +0xc84fc` 等 LS 回复的真正原因。
- 下一步：查 workqueue 的唤醒路径（XNU `bsd/pthread/pthread_workqueue.c`、libpthread 的
  `workq_kernreturn` / `pthread_workqueue_additem_np`），看是内核没把 parked 线程唤醒，
  还是 libdispatch 的 manager 没在干活。

## 15. 2026-12-16 凌晨：workqueue 报告 supported，剩下的只能在核里看

- 验证 dlsym 的指针：libdispatch + 0x714fc（dispatch_get_global_queue）、+0x71310（dispatch_async_f），
  都是真的 dispatch 入口，不是 dlsym 拿错。
- libdispatch 源码（`src/event/event_kevent.c`）：Darwin 这版用 **kevent workqueue**——
  `kevent_id()` + `EVFILT_WORKLOOP` 是 worker 的唤醒/提交通道（`_dispatch_event_loop_poke`）。
  XNU 里 `SYS_kevent_id`（bsd/kern/kern_event.c:4970）和 `EVFILT_WORKLOOP` filtops 的
  代码都在，内置 pthread provider（0019-sweet-builtin-pthread.patch 把
  bsd/pthread/sweet_pthread_*.c 编进内核）也编译了 `pthread_workqueue.c`。
- 加了 `_pthread_workqueue_supported()` 的探针（log-wqs）：
  SpringBoard 和 lsd 都返回 **0x400001df**（非 0、能力位），说明 libpthread 认为 workqueue 支持。
- 所以在用户态已经查到头：得在核里打点（workq_kernreturn / kevent_id+EVFILT_WORKLOOP /
  workq_unpark 路径的 printk），重建内核才能知道 syscall 到没到、线程为什么没醒。
- 当前 pinned pack：`pack-sb43.img`；boot 镜像 `loader-boot-async2.img`。

## 16. 2026-12-16 凌晨：0347 workqueue 内核心打点 + CI

- 新增 `xnu/patches/0347-pandora-workq-trace.patch`（从 /opt/work/gitcheck 的
  bsd/kern/kern_event.c、bsd/pthread/pthread_workqueue.c 生成，前后分别是
  kevent_id、kqueue_threadreq_initiate、workq_kernreturn、workq_kern_threadreq_initiate、
  workq_thread_wakeup 五处 kprintf，各限前 64 次，前缀 `SWEET WQ:`）。
- CI 注意：
  - `marking6666/data-a-live` 的 Actions 已被禁用（422 Actions has been disabled）。
    实际干活的是 **`marking6666/xnu-build`**（push xnu/patches/** 自动触发 xnu workflow，
    另外它对任意 push 也会触发 turnip workflow）。
  - 第一次 push 的 run 49601486770 等了 15 分钟没拿到 runner 被 cancel（当时 turnip
    run 49591498619 in_progress 占着唯一 runner）。cancel turnip 后，workflow_dispatch
    453147444 发出 run 49604830860。
  - 经验：等 xnu 构建时别再往 xnu-build push 别的文件，否则会再拉起 turnip 抢 runner。
- 拿到 kernel 后用 `artifact_fetch.py marking6666/xnu-build RUNID kernel.development.pandora OUT`
  取内核，替换 H:\teleagent\kernel-touch\kernel.development.pandora，再 build_async2.sh 出镜像。

## 17. 2026-12-16 凌晨 02:00-02:30：0347 打点结果 —— workqueue 链路是通的

- 第一版 0347（全局前 64 次）：log-workq1 全被 pid 1 / 12 / 15 吃掉，lsd（106）和
    SpringBoard（26）一条没有。
- 改成按 `p_comm` 过滤（只要 lsd / SpringBoard，各 256 次上限）——第一版忘了在
    kevent_id 块里声明 sp，CI 报 `use of undeclared identifier 'sp'`，修掉重新构建
    （run 49612965236 success，kernel.development.pandora 16831208 字节）。
- 结果（log-workq2）：
  ```
  comm        event                count  first    last
  lsd         kevent_id            146    13.105   17.274
  lsd         threadreq_initiate    78    13.149   18.890
  lsd         threadreq_new         78    13.149   18.890
  lsd         workq_kernreturn      67    13.103   18.890
  lsd         thread_wakeup         44    13.149   18.890
  SpringBoard kevent_id            110    12.966   18.879
  SpringBoard threadreq_initiate   178    12.884   18.938
  SpringBoard threadreq_new        178    12.884   18.938
  SpringBoard workq_kernreturn     189    12.884   18.939
  SpringBoard thread_wakeup        212    12.884   19.133
  ```
  （每个打点每进程各自 256 上限，上表都还没到 256，所以是实际条数；事件在 19 秒前后停下。）
- 关键：lsd 在 14.097 秒最后一次 LSDSYNC（lsd.database 挂住）之后，
   到 18.89 秒之间还有 354 条 SWEET WQ 事件（67 threadreq_initiate、122 kevent_id、
   39 thread_wakeup、59 workq_kernreturn）——**用户态仍在不停向内核要线程、内核也在
   唤醒线程**。所以「workqueue 唤醒路径坏了」这个假设不成立。
- workq_kernreturn 的 opt 值都正常：0x400 SETUP_DISPATCH、0x80 事件管理器优先级、
  0x20 REQTHREADS、0x40/0x100 THREAD_KEVENT/WORKLOOP_RETURN、0x200 SHOULD_NARROW。
- dq_state 低位补链：低 32 位是 drain lock owner（bits 31-0），bit0=enqueued、bit1=uncontended sync；
  prefs 队列 state 0x49d00000001 → low32=1 就是「enqueued」，owner 空；
  database 队列 low32=0。所以三个挂住的队列都不是「被某个线程占着 drain lock」。
- 结论方向：内核链路正常，卡点在 libdispatch 用户态（队列状态语义/16.7 版本差异或某个
   内部锁）。下一步得在 lsd 进程里对 libdispatch 的 queue state / drain 路径打用户态点。
- 现场：kernel 已是 0347 trace 版；boot 镜像 `loader-boot-workq2.img`（build_async2 的 cmdline）；
  pinned pack 仍是 `pack-sb43.img`。

## 18. 2026-12-16 上午：SpringBoard 探针试错（第三槽是 libobjc，不是 dispatch）

- 想法：SpringBoard 的卡栈（CoreServices +0xc84fc → libdispatch +0x64780 / +0x34ddc）
  可能也走 CoreServices 的 dispatch GOT 桩；把 wrap 加到 SpringBoard 就能看到它等哪个队列。
- 从 CoreServices +0xe21cc 里看到一个调用 `CoreServices +0x1535e4` → GOT **0x1dad10270**，
  当第三个槽也包上了（sb44），并让 lsd_probe 在 SpringBoard 里也跑。
- 结果（log-sbprobe1）：SpringBoard 在第一条被包装的 call 上崩溃循环（140 次 SIGSEGV）：
  pc 0x1004d8a80（非共享缓存区），bt 里有 BaseBoard / SpringBoardFoundation / libdispatch；
  FAR=0x79654b726f467374（ASCII 数据当指针用）。原因：这个 GOT 槽的原值
  `0x1b51647f8` → canonical 0x1800c07f8 → **/usr/lib/libobjc.A.dylib + 0x87f8**，是 ObjC 运行时
  的函数，不是 dispatch；拿它的参数当 (queue, block) 调 dispatch_queue_get_label 就炸了。
- 已回滚：shim 恢复两槽（0x1dac9bf30 / 0x1dac9bc48）、只在 lsd 里跑；
  pack 重新生成 `pack-sb45.img` 并写回手机（sb44 作废）。
- 下一步方向：不猜槽，改为在运行中的 CoreServices 里**枚举所有 GOT 槽**，找出值指向
  libdispatch 文本段的那些（或枚举 CoreServices 里的 adrp/ldr/br 桩），只包这些。

## 19. 2026-12-16 中午：槽位名字对出来了；SpringBoard 的等是 dispatch_once 里的锁

- dlsym 名字表探针（async_probe 末尾，25 个 dispatch API）：
  ```
  dispatch_async 0x712e0   dispatch_async_f 0x71310  dispatch_sync 0x71a00
  dispatch_sync_f 0x71a0c  dispatch_barrier_sync 0x71358  dispatch_barrier_sync_f 0x71364
  dispatch_barrier_async 0x71328  dispatch_after 0x7122c  dispatch_apply 0x71244
  dispatch_once 0x717c0   dispatch_queue_create 0x717f0  dispatch_get_global_queue 0x714fc
  dispatch_async_and_wait 0x712ec  dispatch_queue_get_label 0x71820 ...
  ```
  → 槽0 0x71a00 = **dispatch_sync**；槽1 0x71358 = **dispatch_barrier_sync**；
  昨天误加的第三槽 0x717c0 = **dispatch_once**（不是队列函数，所以崩）。
- 把 SpringBoard 也包上两个槽（pack sb46/47）：SpringBoard 不崩，抓到 204 次
  dispatch_sync/dispatch_barrier_sync 全部 done（200→1000 上限，仍全 done）。
- SpringBoard 主线程（tid 267，hint 10）的栈：pc/lr 在 ulock 等待，向内到
  `CoreServices +0xb57b8` 处的调用 0x186d88c6c（不在 dsc image 里，像是某个锁/系统调用桩）；
  再往外：CoreServices +0xe2238 → +0xc84fc（dispatch_once 的 block）→ libdispatch +0x64780/+0x34ddc
  → CoreServices +0xc7998（调用 stub 0x152d8c → GOT 0x1dac9bdd8 = dispatch_once）
  → +0xc8318 → +0x3d428 → +0x1741c → FrontBoardServices +0x45104 → +0x44d98。
  也就是：**SpringBoard 卡在一个 dispatch_once 的 block 里，等一把锁**，不是我们包的
  dispatch_sync / barrier_sync（它们全返回了）。
- 另外：dispatch_async_f 那个“永不执行”的探针是放在 dyld constructor 里的（库还没完全初始化
  就被调用），这个结论要打个问号，需要在跑起来之后再说。
- 现场：pinned pack `pack-sb49.img`（两槽 + dlsym 名字表 + SpringBoard 探针开）；
  boot 镜像仍是 0347 trace 版 `loader-boot-workq2.img`。

## 20. 2026-12-16 中午 2：SpringBoard 卡点的深度（log-dlsym1，slide 0x32998000）

- SpringBoard 12 个线程：267（主线程，hint 10 ulock）和 1186（hint 10 ulock）两个卡在同一个地方；
  其余 hint 2（mach_msg 等）或 1226 hint 15（parked workqueue）。
- tid 1186 的栈（canonical）：CoreServices+0xb57b8 → +0x1cbc0 → +0xe2238 → +0x1241cc → +0xc37c
  → CoreServicesInternal +0x6834/+0x3614 → CoreFoundation +0xb7cb8/+0x367a8 → BiomeStreams +0x8bd8/+0x7894
  → SpringBoard +0x4aabfc。它和主线程都停在 `CoreServices+0xb57b8`。
- 主线程的 0xb57b8 是一句 `bl 0x186d88c6c` 的返回地址（0xb57b4 调用）。
  `0x186d88c6c` 不在任何 dsc image 的 __TEXT 范围内（前后最近是 CoreServices 和 CoreFoundation 之间的大空档），
  像 dyld 共享缓存的 stub 岛；dsc_img/dis 都解析不了它。
- 猜测：这个 stub 是某个锁（unfair lock / pthread lock）入口。两个线程等的是同一把；
  其余线程都在等 mach_msg（正常空闲），所以持锁者要么在另一个不显眼的线程里、要么锁状态本身坏了。
- 下一步：用 shim 直接读 0x186d88c6c+slide 处的指令字节（或读它跳转的 GOT 值）确认是什么函数；
  再查是谁持有/怎么卡住。

## 21. 2026-12-16 中午 3：那个 stub 就是 os_unfair_lock_lock

- log-stub1：在 SpringBoard 里读 0x186d88c6c+slide 的 8 个指令字：
  `b0256c10 9118d210 d61f0200 b0256c10 91196210 ...` → 是 `adrp x16; add x16,#imm; br x16` 的跳板，
  adrp 页码 0x4ad81、add #0x634 → 目标 0x1d1b09634 → libsystem_platform.dylib + 0x8634
  （那里又是 adrp/ldr GOT/br：GOT 0x1e1d36510）。
- log-stub2：读 GOT → slide 0x0dec4000 时 0x1df9c6320 → canonical 0x1d1b02320
  → libsystem_platform.dylib + 0x1320。反汇编：`mov w8,#0; mrs x9,tpidrro_el0; ldr w2,[x9,#0x18];
  casa w8,w2,[x0]; ... b +0x7094(slow path)` —— **os_unfair_lock_lock**。
- 所以 SpringBoard 的 tid 267（主线程）和 tid 1186 都是在 CoreServices+0xb57b8 处等同一把
  os_unfair_lock。接下来找持锁线程：锁字在第 1 个参数里（我们没记录 x0），需要用 shim 或
  别的办法拿到锁地址；也可能持锁者正卡在某个 XPC/mach_msg 上（和服务通信卡住）。
- 现场：pinned pack `pack-sb51.img`（加 STUB 字节读 + GOT 值读）。

## 22. 2026-12-16 中午 4：包住 os_unfair_lock_lock，记录争用锁

- 通过 libsystem_platform stub 的 GOT（0x1e1d36510 + slide）把 os_unfair_lock_lock 换成 wrapper。
- 第一次（包 sb52）SpringBoard 崩 SIGTRAP：pc libsystem_platform+0x71a0，trap 信息
  "BUG IN CLIENT OF LIBPLATFORM: Invalid options"。原因是我们的 wrapper 只转发了一个参数，
  而该函数实际有第二个 options 参数（x1）被 clobber 成了垃圾 → options 校验 trap。
  改成 `wrap(lock, options)` 原样转发（包 sb53）后不崩了。
- 打日志只记“锁字非 0”（有主/有等待者）的调用（包 sb54）：
  - lsd：13.664 起 lock=0x20bfba1f8 val=0x103（反复）。
  - SpringBoard：18.963 起大量争用，如 lock=0x283308270 val=0x1d03、
    lock=0x20bfba4b8 val=0x1703、栈上的 lock=0x16faefa80（160 次）等。
  - 锁字低位看起来是 0x?03（locked|has-waiters），owner 字段在 val>>2：
    0x1d03→0x740(1856)、0x1703→0x5c0(1472)、0x103→0x40(64)；
    和 sampler 看到的 tid（267/1186…）对不上，还要确认这个字段的编码/或线程 tid 来源。
- 下一步：确认 os_unfair_lock 字里的 owner 编码（或其是否为线程 tid），把 owner 对到具体线程；
  看那个线程在干什么（很可能卡在 XPC/mach_msg）。
- 现场：pinned pack `pack-sb54.img`。

## 23. 2026-12-16 晚上：token↔tid 对上了；一条 XPC 死等

- 日志多线程写会交错，改成单次 write 的 snprintf 行（sb57）；并且只记录
  “首次出现的线程 token” 与 “val != 0 的调用”（sb58），得到 token↔tid 对照：
  - SpringBoard：0x103→tid 267（主线程）、0xd03→407、0x2103→479、0x2303→480、
    0x3f03→481、0x2907→482、0x6103→1179、0x5b0f→1184、0x4d0f→1185、0x2f0b→1188、0xbc03→1189
  - lsd：0x103→555、0xd03→575
- 597 条记录里只有 **1 条 val != tok**（跨线程等待）：
  ```
  SpringBoard lock=0x1f45c24b8  val=0xd03  tok=0x5b0f  tid=1184
  ```
  即 **tid 1184 在等 tid 407 持有的锁**。
- tid 407（hint 2 = mach_msg）的栈（canonical）：
  libsystem_kernel → libdispatch +0x6a308/… → libxpc +0xe0ec → Foundation +0x9a224/+0x33cb0/+0x326e0
  → CoreServices +0x257c4/+0xb58e4 → +0x77bc/+0x3c2bc → FrontBoard +0x528bc → …
  → 说明 **407 拿着那把锁，正等一个 XPC 回包（mach_msg）**。
- 主线程 267 仍是 hint 10（ulock）。13 个线程里其余都在 hint 2（正常 mach_msg）。
- 推断：SpringBoard 这条链最终在等某个服务回 XPC（很可能是 lsd），而 lsd 自己卡在
  lsd.database 队列 / dispatch 死等上——整条死链要回到 lsd。
- 小插曲：机器上多了一个 emulator-5554，`adb get-serialno` 会报多设备，脚本要设
  `ANDROID_SERIAL=525af38c` 才选得对；`rewrite_pack.ps1`/`wait_and_pull.ps1` 同理。
- 现场：pinned pack `pack-sb58.img`。

## 24. 2026-12-16 傍晚：inline 绕过打通 lsd.database（假线程帧），lsd 冲到 1.5 万次调用

- 先验证：把 `dispatch_async_f` 的探针挪到运行期（lsd 第 5 次 dispatch_sync 时、
  SpringBoard 第 5 次也一样），`NEZHA RTASYNC: queued` 之后仍 **0 次 `asyncf ran`**
  → GCD 异步在运行期确实不执行（不只是 constructor 的问题）。
- lsd.database 的 block 会做 `dispatch_assert_queue`；直接 inline 会 SIGTRAP
  （libdispatch+0x3adf0 "Block was expected to execute on queue"）。
  读 libdispatch 源码 `dispatch_assert_queue` 后按它检查的两处伪造：
  - 线程 TSD `tpidrro_el0` 的 `+0xa0` 写成本队列指针、`+0xa8 = 0`（线程帧里当前队列）；
  - 队列 `dq_state`（queue 偏移 0x38，即第 7 个 64 位字）临时置 `IN_BARRIER` 位
    `0x0040000000000000`，因为 `dispatch_assert_queue_barrier` 对并发队列还会查这个位。
  这样做之后 inline 不再 trap。
- 然后把这条“假线程帧 inline”推广到所有 label 含 `com.apple.lsd` / `com.apple.launchservices`
  且 `dq_width != 1`（并发）的队列：
  - **lsd 的 dispatch 调用从 ~170 次冲到 15512 次**（日志单行化 + 上限 20000），没有崩溃，
    直到 24.125 秒最后一条（call 15511 launchservices.defaults）才停；
  - 帧缓冲 swap 从 18 次到 22 次，SpringBoard 仍未脱困（主线程 267 还是 hint 10）。
- lsd 剩下的两个卡住线程：
  - tid 622（hint 6）：在 CoreServices+0x83078 处调 stub 0x152e04 → GOT **0x1dac9be78**，
    读值 0x1df2cd8bc = libdispatch+0x718bc = **dispatch_semaphore_wait**；
  - tid 1010（hint 10）：另一条 dispatch 等待（libdispatch+0x684a0 ← CoreServices+0x136bfc）。
- 现场：pinned pack `pack-sb64.img`；boot 镜像 `loader-boot-workq2.img`。

## 25. 2026-12-16 晚上：async 只对私有队列 inline 生效；SpringBoard 换了个新等法

- 把 `dispatch_semaphore_wait`（CoreServices GOT 0x1dac9be78 → libdispatch+0x718bc）也包了
  （sb65）：记录 sem 指针与 timeout；timeout 为 forever 时改成 0（非阻塞）试一次并返回。
  日志里 forever 的等待非阻塞返回都是 0（sem 已可用），没见异常。
- sb66 在 runtime_async_test 里**多测了一个新建私有串行队列**：
  `dispatch_queue_create("nezha.test.q", NULL)` → `dispatch_async_f(pq, 0x9abc, cb)`。
  - 结果：`asyncf ran ctx=0x9abc` **出现了**（lsd 13.199、SpringBoard 19.171）；
    全局队列那个 ctx=0x5678 仍然是 0 次。
  - 说明：**私有串行队列的 dispatch_async 能跑（libdispatch 的 inline 快路直接在本线程执行）**，
    而要走 worker 的全局队列 push 永远不执行。
- 这一 boot 行为也变了（lsd 只有 87 次 dispatch 调用，日志总量从 3.7MB 降到 410KB），
  且 **SpringBoard 主线程不再在 ulock 上**（hint 2 mach_msg）：
  主线程现在停在一条 **XPC 等待**里：
  libsystem_kernel(mach_msg) → libdispatch → libxpc +0xe0ec → **CoreMedia +0xf3934**
  → MediaExperience +0x1e724 → SpringBoard +0x1250a4（SpringBoard 9 线程，无崩溃）。
  framebuffer swap 8 次（到 19.5 秒为止停）。lsd 在 134.117 秒又动了 3 次（MC migration check queue）。
- 也就是说：前面 dispatch_once 里那把锁已经过了；现在挡在 MediaExperience 的 XPC 上。
  整个系统的 XPC 服务端处理要靠 GCD 异步——这正好是「worker 不干活」那一块。
- 现场：pinned pack `pack-sb66.img`。

## 26. 2026-12-16 晚上 2：worker 是活的；**并发队列**才不 drain

- 给异步回调加线程 id（sb67）：lsd 的 caller_tid=0x240(576) → 回调 tid=0x250(592)；
  SpringBoard caller_tid=0x1f5(501) → 回调 tid=0x1fd(509)。**不同线程** → 私有串行队列的
  dispatch_async 是被 worker 线程执行的（不是 inline 快路）。
- 再加一个私有**并发**队列测试（sb68，`_dispatch_queue_attr_concurrent`）：
  - 串行队列 ctx=0x9abc → 跑（worker）
  - 并发队列 ctx=0xdef0 → **不跑**
  - 全局队列 ctx=0x5678 → 不跑
- 结论修正：dispatch / worker 本身没坏；**只有并发队列（width>1）的 drain 不工作**
  （串行队列正常，全局队列就是并发队列所以也不工作）。这正好解释之前那几个卡住的
  并发队列（prefs / observers / database），以及 XPC 服务端（libxpc 常用并发队列）不回包。
- 下一步：查并发队列 drain 的区别（libdispatch 里 dq_width>1 的 wakeup/drain 路径，
  例如 `_dispatch_lane_drain` 的 width 获取/释放，或者并发队列用到的 override path）。
- 现场：pinned pack `pack-sb68.img`。

## 27. 2026-12-16 晚上 3：并发队列 async 走的是 redirect 快路

- 在 dispatch_async 之后立刻 dump 队列状态（sb70）：
  - 串行队列（pq）：state=0x001ffea400000001，tail=0x1030006c0（非空，项还在），
    flags=0xa400400000400001 —— 走 `_dispatch_lane_push` → dirty → 等 drain，之后 worker 跑了。
  - 并发队列（cq）：async 前 state=0x41000000000（width=2），async 后 state=0x61000000000
    （+0x20000000000 = width+1），tail=0 —— 走的是 `_dispatch_lane_concurrent_push`
    的 `_dispatch_queue_try_acquire_async` → `_dispatch_continuation_redirect_push`
    （把 continuation 直接 dx_push 到 target = 全局队列），之后没人再动它。
- 试过把并发队列的 `dq_width` 改成 1 并把 state 宽度位改成 4095<<41（sb69）再 async：
  也不跑（vtable 还是 concurrent 的 push/drain 路径）。
- 所以卡点在：**并发路径把项 redirect 到 target（全局/根队列）之后，根队列的 drain 没发生**；
  串行队列走 lane_push → wakeup → drain 这条路是通的。
- 现场：pinned pack `pack-sb70.img`。

## 28. 2026-12-16 晚上 4：全局队列的项确实排在 root queue 的 dq_items 里，没人 drain

- 把 `dispatch_get_global_queue(0,0)` 返回的队列按 16 个 64 位字 dump（sb71，lsd）：
  ```
  w0  0x1f8e3f3b8            (vtable)
  w1  0x7fffffff7fffffff
  w6  0x0000000101800740     (dq_items tail，非空 → 我们的 continuation 在这里)
  w7  0x0060000000000000     (dq_state = WIDTH_FULL_BIT|IN_BARRIER，root queue 的 magic 初始值)
  w8  0xd                    (serialnum)
  w9  0x1a4cbca93            (label)
  w10 0x0400400000000fff     (flags / width 0xfff)
  w13 0x0000000101300680
  w14 1
  ```
  即 async 项已经进了 root queue 的 items 链表，但 root queue 的 dq_state 仍是初始 magic（没有
  任何 drain 痕迹）。
- 想手动 poke：dlsym `_dispatch_root_queue_poke_and_wakeup` 返回 0（不是导出符号），
  这条路走不通。
- 现场：pinned pack `pack-sb72.img`。

## 30. 2026-12-16 晚上 6：内部符号 dlsym 拿不到（全 0）

- 加了一组内部符号探测（sb73），在 lsd/SpringBoard 里 dlsym：
  ```
  _dispatch_event_loop_merge 0
  _dispatch_workloop_worker_thread 0
  _dispatch_wlh_worker_thread 0
  _dispatch_root_queue_drain 0
  _dispatch_kevent_workloop_poke 0
  _dispatch_queue_wakeup 0
  _dispatch_lane_drain 0
  _dispatch_root_queue_poke_and_wakeup 0
  _dispatch_root_queue_poke 0
  _dispatch_wlh_worker_thread_init 0
  _dispatch_adopt_wlh 0
  _dispatch_queue_push_queue 0
  _dispatch_kevent_worker_thread 0
  _dispatch_worker_thread2 0
  ```
  → 14 个内部函数全部拿不到地址。想按名字调用/包装 poke、drain、merge 这条路走不通。
- 下一步可换：按偏移/vtable 找——global root queue 的 vtable（word0）里应该有 push/wakeup 指针，
  可 dump 它、或从已导出的 dispatch_sync（libdispatch+0x71a00）附近反查内部函数地址再挂钩。
- 现场：pinned pack `pack-sb73.img`。

## 31. 2026-12-16 晚上 7：global queue 的 vtable 函数指针

- dump global queue 的 word0 指向的 vtable（sb74，lsd，slide 0x3da48000）前 16 个 64 位字：
  里面有几个指向 libdispatch 的函数指针，换算成 libdispatch 偏移（canonical - slide → dsc）：
  ```
  +0x70e48  (stub: adrp x16; ldr x16,[x16,#0x798]; br x16)
  +0x70e78  (stub)
  +0x70e6c  (stub)
  +0x63254  (代码)
  +0x63228  (代码，旁边字符串 "BUG IN LIBDISPATCH: do_invoke called")
  +0x63290  (代码)
  ```
  其余项是数据指针：0x1e1d37aa0、0x1e1d371d8（libsystem_platform 方向的 stub 表/数据）。
- 也就是说 root queue 的 vtable 里有可直接改的 push/wakeup/invoke 函数指针，下一步可以：
  反汇编 +0x63228/+0x63254/+0x63290 确认哪个是 dx_push / dx_wakeup，
  然后把它改成指向 shim 的 wrapper（vm_protect COW 改 vtable 数据页）来抓 root queue 的 push 调用。
- 现场：pinned pack `pack-sb74.img`。

## 32. 2026-12-16 晚上 8：vtable dq_push 钩子挂上了，确认全局队列 push 真的被调用

- 在 runtime_async_test 里，把全局队列 vtable 的第 11 个字（dq_push 槽，之前 dump 是 libdispatch+0x70e6c）
  用 vm_protect(COPY) 改成指向 shim 的 `gpush_wrap`（签名 `(dq, dou, qos)`），调用后再还原。
- 结果（log-gpush，sb75）：
  - 钩子生效：`NEZHA GPUSH: dq=1f08d85c0 dou=103500700 qos=4` 等 **58 次**，无崩溃；
  - 说明全局队列的 `dq_push` 确实被调用（我们的 dispatch_async_f 走到了这一步），
    也就是说 slot 11 = dq_push 认对了。
  - 顺便确认另一个槽（第 10 个字，libdispatch+0x70e78）应该是 dq_wakeup，下一步同样挂。
- 现在的状态：push → （内部）poke → kernel threadreq/wakeup 都发生了，
  worker 醒来后还是没有 drain；下一步把 dq_wakeup 槽也挂上，看 wakeup 有没有被调用、参数如何。
- 现场：pinned pack `pack-sb75.img`。

## 33. 2026-12-16 晚上 9：dq_push 有调用，dq_wakeup 一次都没被调

- sb76 同时挂了 vtable slot 11（dq_push）和 slot 10（dq_wakeup，libdispatch+0x70e78）。
- 结果（log-gwake）：
  - `NEZHA GPUSH: dq=2184105c0 dou=103600700 qos=4` 等 **57 次**（push 正常调用）
  - `NEZHA GWAKE:` **0 次**（只有 "patched slot10" 的启动日志）；
  - 无崩溃。
- 说明.root queue 的 wakeup 不走 dq_wakeup（应该是 push 内部直接 poke），
  所以 slot 10 的钩子没被调是正常的。
- 下一步：`_dispatch_root_queue_push` → `_dispatch_root_queue_push_inline` →
  `_dispatch_root_queue_poke_and_wakeup` 都是内部函数（dlsym 拿不到），
  需要靠 vtable/push 函数体的偏移去反查 poke 的地址再挂钩，或者从 kernel 侧继续。
- 现场：pinned pack `pack-sb76.img`。

## 34. 2026-12-16 晚上 10：顺着 dq_push 找到 root queue push 的真实函数和 dgq_pending

- 在 shim 里把 slot 11（dq_push）指向的 stub 做 adrp/ldr GOT 解码，得到真实函数地址（sb77）：
  - stub: `libdispatch+0x70e6c`（runtime 0x1aeabce6c）
  - GOT 值: canonical `libdispatch+0x449dc` = **`_dispatch_root_queue_push`**（runtime 0x1aea909dc）
- 反汇编 `libdispatch+0x449dc`：
  - 0x44b10 处 `b libdispatch+0x4494c`（参数 dq,1,0）→ **`_dispatch_root_queue_poke_and_wakeup`**
  - 0x4494c 起：先按 `do_type` 判断 root queue 类型（0x5911 / 0x5311），
    然后对 **`[dq + 0x70]`（dgq_pending）做 CAS**：`new = old ?: n`；
    **old > 0 直接 return（不 poke）**；old==0 才跳 `libdispatch+0x446e0`（poke slow），
    里面会调 `libdispatch+0x720e4`（pthread workqueue addthreads 方向）和 `+0x70350`。
  - 也就是说 **`dq+0x70` 是 dgq_pending**（gq words dump 里 w14=0x70/8=14，值=1）。
- 实验（sb78）：把 gq 的 w14（dgq_pending）清 0，然后 `af(gq, 0x7777)` 再发一次：
  - old = 1（确认之前就是 1）
  - 但 `ASYNCRAN ctx=7777` **没跑**——因为 dq_items 链表非空（第一项 0x5678 还排着），
    `push_inline` 不会再次 poke（只在空→非空时 poke）。
  - 所以这个实验还没真正验证 "pending 清了再 poke 一次会不会 drain"。
- 下一步：直接调用 poke 函数（运行期地址 = libdispatch base + 0x4494c，
  base 可用 `_dyld_get_image_header("libdispatch")` 算），pending 清零后显式 poke 一次，
  看 worker 是否终于来 drain。
- 现场：pinned pack `pack-sb78.img`。

## 35. 2026-12-16 晚上 11：直接调 poke 也没用——worker 醒了又回内核，不 drain

- sb79：清掉 `dq+0x70`（dgq_pending）后，直接调用
  `libdispatch base + 0x4494c`（`_dispatch_root_queue_poke_and_wakeup`）。
  - base 用 `orig(dq_push stub libdispatch+0x70e6c) - 0x70e6c` 算出来。
  - 调用成功（`NEZHA DIRECTPOKE: called`），没有崩溃。
  - 但 `ASYNCRAN ctx=0x5678 / 0x7777` 仍然 **0 次**（只有私有串行队列 0x9abc 跑了）。
- 对齐 kernel trace（log-directpoke，lsd）：
  ```
  13.217 kevent_id n=50 flags=403          ← direct poke 的 kevent
  13.217 threadreq_initiate n=27 qos=4
  13.217 threadreq_new n=27 qos=4 flags=1
  13.217 thread_wakeup n=26 uth=0xfffffff5704bde10
  13.219 workq_kernreturn n=38 opt=256     ← 2ms 后线程又回内核
  ```
  → **poke、内核准入 thread request、唤醒线程都正常**；
  被唤醒的 worker 大约 2ms 后就回内核（opt=256），期间没有把 root queue 的项取走。
  （uth 一直是同一个 `0xfffffff5704bde10`。）
- 解释：worker 醒来后的用户态代码（workloop worker 的 drain）没有取到/没有处理
  root queue dq_items 里的项。问题在唤醒之后的那一小段用户态逻辑。
- 下一步：想办法抓“被唤醒线程在回内核前执行了什么”——比如在 kernel trace 里记录
  唤醒时给用户态返回的 workloop event 字段，或者跟这个 uth 对应的 tid 的 pc/栈。
- 现场：pinned pack `pack-sb79.img`。

## 36. 2026-12-16 晚上 12：内核 workloop 过滤器的可疑分支——kqwl_owner 非空时事件被吞

- 读 xnu 的 `bsd/kern/kern_event.c`，workloop 的 `workloop_filtops`：
  - `filt_wlattach`：`NOTE_WL_THREAD_REQUEST` attach 成功后 `kn->kn_flags |= EV_CLEAR`，
    返回 `FILTER_ACTIVE`（“Just attaching the thread request successfully will fire it”）。
  - `filt_wlprocess`（事件投递时的过滤处理）：
    ```c
    if (kqwl->kqwl_owner) {
        /* userspace sometimes due to events being delivered but not triggering
           a drain session can cause a process of the thread request knote.
           When that happens, the automatic deactivation due to process
           would swallow the event, so we have to activate the knote again. */
        knote_activate(kqwl, kn, FILTER_ACTIVE);
    } else {
        knote_fill_kevent(kn, kev, 0);
        kev->fflags = kn->kn_sfflags;
        rc |= FILTER_ACTIVE;
    }
    ```
  - 即：**workloop 有 owner 时，thread request 事件被“吞掉”**（不 fill kevent，只把 knote 重新激活），
    线程虽然被 wake，但拿不到要 drain 的事件。
- 这和我们的现象完全对得上：
  - poke → kevent_id → threadreq_initiate/threadreq_new → thread_wakeup 都有；
  - 被唤醒的 worker 2ms 后 workq_kernreturn(opt=256) 回内核，没有 drain 我们的 dq_items。
- 下一步：确认 `kqwl_owner` 是否非空（例如在 filt_wlprocess 那个分支加 trace / 或者从
  `kqwl_request` 状态入手），并找把它清掉/避免 stale owner 的办法。
- 现场：pinned pack `pack-sb79.img`。

## 29. 2026-12-16 晚上 5：poke → threadreq → wake 都发生了，但 block 还是不跑

- 读 libdispatch 源码得到的路径：
  - 并发队列 async → `_dispatch_lane_concurrent_push` → `_dispatch_queue_try_acquire_async` 成功
    → `_dispatch_continuation_redirect_push` → `dx_push(target)`（root/default 全局队列）；
  - 全局队列 push → `_dispatch_root_queue_push_inline` →（空→非空时）
    `_dispatch_root_queue_poke_and_wakeup` → `_dispatch_root_queue_poke_slow`；
  - wlh 模式下 poke 走 `_dispatch_event_loop_poke(wlh, dq_state, flags)`
    → `_dispatch_kevent_workloop_poke` → `_dispatch_kq_poll(kevent_id)`。
- 对照 0347 内核 trace（log-gqstate，lsd 在 13.313 `RTASYNC: queued`）：
  ```
  13.314 kevent_id n=54 ... flags=403
  13.314 threadreq_initiate n=30 qos=4
  13.314 threadreq_new n=30 qos=4 flags=1
  13.314 thread_wakeup n=29 uth=0xfffffff90b0aca18
  13.315 workq_kernreturn n=41 opt=256
  ```
  → **poke 的 kevent 到了、内核也受理了 thread request 并唤醒了一个 worker**。
- 但 block 还是没执行（`ASYNCRAN ctx=0x5678` 始终 0）。所以问题在**唤醒回到用户态之后**：
  被唤醒的 worker 回来没有去 drain 那个 root queue（`_dispatch_workloop_worker_thread` →
  `_dispatch_event_loop_merge` → `ddi_stashed_dou` 那条路）；
- 另外注意：root queue 的 dq_state 本来就是 magic 值（`WIDTH_FULL_BIT|IN_BARRIER`），
  “状态没变”不能当没 drain 的证据；它 pop 的是 dq_items 链表（我们看到 tail 非空）。
- 现场：pinned pack `pack-sb72.img`。

## 37. 2026-12-17 凌晨：owner 假设被否掉——filt_wlprocess 里 owner 恒为 0

- 新内核补丁  348-pandora-wl-owner-trace.patch（xnu-build CI run 49798192311 成功）：
  在 ilt_wlprocess 和 ilt_wlattach 里打印 kqwl->kqwl_owner、	r_kq_qos_index、
  kqwl_wakeup_qos（lsd/SpringBoard，前 256 条）。
- 结果（log-wlowner，512 条 SWEET WL）：
  - **SWEET WL: process 256 条全部 owner=0**（0 条非零）→ 吞事件的
    if (kqwl->kqwl_owner) 分支根本没走到，owner 假设否掉。
  - attach 256 条里有 17 条 owner 非零，都是 flags=0x88 的 attach（不是 thread request），
    集中在 19.18s 的 SpringBoard，属于正常 ownership。
  - process 的 qosis/wakeqos 在 3~6 之间变化（qos 正常）。
- 也就是说：thread request 事件被正常 knote_fill_kevent 投递给 worker，
  worker 醒来仍然没有 drain。后面得看 libdispatch 用户态 merge 那一段
  （它拿到的 event 字段 / ddi_stashed_dou 有没有被设上）。
- 现场：boot 镜像 loader-boot-wlowner.img（0348 kernel）；pinned pack pack-sb79.img。
## 38. 2026-12-17 凌晨 2：workloop 事件字段正常；全局队列走的是 addthreads 路径（不走这个 filt）

- 新内核补丁  349-pandora-wl-event-trace.patch（CI run 49802302366 成功；中途把卡住的 turnip run 49797409537 cancel 掉腾出 runner）。
- 在 ilt_wlprocess 里 knote_fill_kevent 之后打印 event 字段（前 256 条，lsd+SpringBoard）：
  `
  SWEET WL: event n=1 pid=26 comm=SpringBoard udata=0x280ba4000 fflags=111 flags=25 data=0
      extval=1ffea400000001 extmask=3700000001
  `
  - fflags=0x111（NOTE_WL_THREAD_REQUEST 等）、flags=0x25（EV_ADD|EV_ENABLE|EV_CLEAR）、
    extval=dq_state、extmask=0x3700000001 —— 字段看起来正常；
  - 200 条 SpringBoard + 56 条 lsd。
- 但对这次 boot 的 gq（ x1e76bc5c0）做 udata 匹配：**0 条** ——
  全局 root queue 的唤醒不走 workloop filt，而是 _dispatch_root_queue_poke_slow 里的
  pthread workqueue addthreads 路径（workq_cb = _dispatch_worker_thread2），
  所以这里看不到它的 event。
- 下一步：盯 _dispatch_worker_thread2 → _dispatch_root_queue_drain 这条（global root queue 的 worker callback）。
- 现场：boot 镜像 loader-boot-wlevent.img（0349 kernel）；pinned pack pack-sb79.img。
## 39. 2026-12-17 凌晨 3：root queue drain 的代码路径 + gq 结构布局确认
- 读 libdispatch _dispatch_worker_thread2(pp)：
  - 由 pp 算出 dq = _dispatch_get_root_queue(_dispatch_qos_from_pp(pp), rq_flags)
  - 然后 os_atomic_dec(&dq->dgq_pending)（assert>=0）
  - 调 _dispatch_root_queue_drain(dq, dq->dq_priority, invoke_flags)
- _dispatch_root_queue_drain 循环调 _dispatch_root_queue_drain_one(dq)：
  - os_atomic_xchg(&dq->dq_items_head, DISPATCH_ROOT_QUEUE_MEDIATOR)；
  - head==NULL → 看 tail 是否非空（竞争等待），否则返回 NULL（无工作）；
  - head==MEDIATOR → 输了竞争，等待后重试或返回 NULL；
  - 正常 head 是 item → 取 next，写回 head，调 _dispatch_root_queue_poke 后返回该 item。
- 把 gq dump 扩到 24 字（sb80，kernel 仍是 0349）：
  - … 16 字之后（w16）又出现同样的 vtable 头 —— 说明 _dispatch_root_queues 是数组，
    每个 root queue 对象正好 0x80 字节（16 字），下一个元素紧跟在后面。
  - 结合 push 路径的反汇编（str x19,[x20,#0x68]；CAS 在 [x0,#0x70]）:
    - w6 (0x30) = dq_items_tail = 0x101800680（非空）
    - w13 (0x68) = dq_items_head = 0x101800680（等于 tail，只有一个项）
    - w14 (0x70) = dgq_pending = 1
    - 没有 MEDIATOR 哨兵值（~0），head/tail 一致，drain_one 应该能取到 item。
- 下一步：既然 drain_one 数据看起来没问题，那要看 _dispatch_worker_thread2 到底有没有被调用
  （比如 pending 是否被 dec 回 0）……需要在 woken worker 醒来后某个时刻再读一次 gq 的 w14。
- 现场：pinned pack pack-sb80.img；boot 镜像 loader-boot-wlevent.img（0349 kernel）。
## 40. 2026-12-17 凌晨 4：pending 不降，18 个 root queue 里只有 gq 是 1 —— worker 回调根本没跑
- sb81：poke 之后 sleep 2 秒再读 gq：efore=1 after=1（dgq_pending 没变），
  head 与之前 dump 相同（没被 pop），tail 往后挪了（pendreset 那第二个项入队）。
- sb82：把 _dispatch_root_queues[18] 全部扫一遍 dgq_pending：
  `
  idx0..8 = 0, idx9 = 1 (gq), idx10..17 = 0
  `
  没有任何别的 root queue 被 dec（也没有 -1）。
- ⇒ _dispatch_worker_thread2 这一次调用**根本没发生**：
  内核 trace 显示 threadreq_initiate/threadreq_new/thread_wakeup 都走了，
  但被唤醒的线程没有执行 libdispatch 的 workq 回调（否则 dgq_pending 会 0→-1 或 1→0）。
- 所以断点在 libsystem_pthread 这一层：内核把工作队列线程唤醒后，那个线程的
  workqueue 循环没有调到 workq_cb(pp)（_dispatch_worker_thread2）。
- 下一步：看 libsystem_pthread 的 workqueue 线程醒了之后做什么（比如 workq_kernreturn
  返回值/pp 是否正确、有没有调 workq_cb）。
- 现场：pinned pack pack-sb82.img；boot 镜像 loader-boot-wlevent.img（0349 kernel）。
## 41. 2026-12-17 凌晨 5：想从 dyld shared cache 查 libsystem_pthread 的符号，工具上卡住了
- 目标：在 libsystem_pthread 里定位 workqueue 线程的入口（wake 之后调 workq_cb 的那段）。
- dyld_shared_cache_arm64.symbols 是空文件（0 行），没有现成符号索引。
- 写了个基于导出 trie 的扫描脚本（search_pthread_exports.py），全量扫 44 个 subcache 太慢（>5 分钟没出结果），放弃。
- 下次可试的更快路子：运行时在 shim 里用 _dyld_get_image_header/name 拿 libsystem_pthread 的 base，
  再 dlsym 试探 _pthread_workqueue_setup/_pthread_wqthread 等名字是否存在，按偏移反查。
- 现场：无变化（pinned pack sb82，boot loader-boot-wlevent.img / 0349 kernel）。
## 42. 2026-12-17 凌晨 6：编译好 pthread workqueue 符号探针，但设备从 USB 消失了
- sb83 加了运行时探针：
  - dlsym 试 _pthread_workqueue_setup / _pthread_workqueue_addthreads /
    _pthread_workqueue_add_cooperativethreads / _pthread_wqthread /
    _pthread_workqueue_thread / pthread_workqueue_setup / _pthread_start /
    _pthread_workqueue_should_narrow / _pthread_workqueue_override_start_direct
  - _dyld_image_count/_dyld_get_image_name 找 libsystem_pthread 并打印 base/slide
- 但 rewrite_pack 报 
o adb：db devices/astboot devices 都空，PnP 里也没有
  QCOM/Android/XNU 设备，没有 COM 口；等过几分钟也不回来。设备应该是关机/被拔了。
- 所以 sb83 没写进设备、没上机。等设备回来后再写 pack、boot、取 log。
- 现场：pack-sb83.img 已生成（未写入设备）；设备上次使用的 pack 是 sb82。
## 43. 2026-12-17 凌晨 7：设备仍不在；符号扫描修了 bug 但 libsystem_pthread 导出为 0
- adb/fastboot 仍然空（又一次 PnP 全表检查，没有手机类设备）。
- 上一轮的 export 扫描脚本有 bug（解析完一个 Mach-O 头后忘了 pos += 4，死循环），已修。
- 修好后重跑：找到 /usr/lib/system/libsystem_pthread.dylib，但它的导出 trie 解析出 **0 个符号**
  （split cache 里这个镜像可能只是子缓存 stub / 导出来自主缓存索引）——离线查符号这条路暂时不通。
- 设备回来后仍按原计划用 sb83 的运行时 dlsym 探针（NEZHA PDSYM: / NEZHA PIMG:）。
- 现场无变化：pack-sb83.img（未写入），设备里上次 sb82。
## 44. 2026-12-17 凌晨 8：拿到 libpthread 源码，对上 trace 里的 opt 数值

- 设备仍然不在（adb/fastboot 空）。
- 从 apple-oss-distributions/libpthread 的 src/pthread.c 读到 workqueue 线程入口 _pthread_wqthread：
  - lags & WQ_FLAG_THREAD_WORKLOOP → 调 __libdispatch_workloopfunction(kqidptr,&arg,&nevents)
    然后 __workq_kernreturn(WQOPS_THREAD_WORKLOOP_RETURN=0x100, ...)；
  - lags & WQ_FLAG_THREAD_KEVENT → kevent 回调，然后 WQOPS_THREAD_KEVENT_RETURN=0x40；
  - 否则 → __libdispatch_workerfunction(workq_function2_arg)（就是 workq_cb =
    _dispatch_worker_thread2）然后 __workq_kernreturn(WQOPS_THREAD_RETURN=0x4, NULL,0,0)。
  - pthread_workqueue_setup(cfg) 通过 WQOPS_SETUP_DISPATCH=0x400 注册三个回调并置
    __workq_newapi=true；_pthread_workqueue_addthreads 用 WQOPS_QUEUE_REQTHREADS=0x20。
- 对回之前的 trace（log-directpoke，13.217 我们 DIRECTPOKE 后）：
  - workq_kernreturn n=37 opt=32 arg2=1 arg3=67111167 = **WQOPS_QUEUE_REQTHREADS**（我们的 addthreads 调用）
  - 跟着 threadreq_initiate(n=27 qos=4)→threadreq_new→thread_wakeup
  - 13.219 workq_kernreturn n=38 opt=256 = **WQOPS_THREAD_WORKLOOP_RETURN** → 被唤醒的线程走的是
    **workloop 分支**（调 __libdispatch_workloopfunction），不是普通 workqueue 分支
    （那个停回内核应该 opt=4）。
  - 说明：addthreads 之后被唤醒的线程，表现出来像 workloop servicer，而没走
    _dispatch_worker_thread2 的 workqueue 回调 —— 跟 dgq_pending 不降的观测一致。
- 下一步（设备回来后）：用 sb83 的 dlsym 探针确认真实 libsystem_pthread 里这些符号/偏移，
  以及在 workloop 分支上加观察（谁在当 wlh servicer）。
## 45. 2026-12-17 凌晨 9：addthreads 内核路径（WQOPS_QUEUE_REQTHREADS → workq_reqthreads → schedule_creator）
- 设备仍不在。
- 读 xnu pthread_workqueue.c：
  - WQOPS_QUEUE_REQTHREADS → workq_reqthreads(p, arg2=count, arg3=priority, false)；
  - 先补足 unpaced（pop idle thread + workq_thread_wakeup），再 workq_threadreq_enqueue；
  - enqueue 成功后 workq_schedule_creator(p, wq, CAN_CREATE_THREADS)：
    - 有 wq_creator → 改优先级/唤醒它；
    - 有人 idle → pop 一个并 workq_thread_wakeup；
    - 都没有 → workq_add_new_idle_thread（新线程）或 workq_schedule_delayed_thread_creation（延迟创建）；
    - 另有 AST_KEVENT_REDRIVE_THREADREQ 的 redrive 路径。
  - workq_thread_return 给线程的 upcall_flags：非 workloop 的 kqr（KEVENT）会加 WQ_FLAG_THREAD_KEVENT
    → _pthread_wqthread 走 kevent 分支（__libdispatch_keventfunction，之后 opt=0x40）；
    workloop 的 kqr → WQ_FLAG_THREAD_WORKLOOP|KEVENT（之后 opt=0x100）。
    kqr==NULL 的普通 park 才走 WQ_FLAG_THREAD_RETURN(0x4) 的 workq_cb 分支。
- 下一步可以查的是：请求是否一路走到 add_new_idle_thread / 延迟创建 / redrive（这些路径可能在
  我们这个 sweet 内核环境里卡住）—— 需要设备回来加 trace 验证。
- 现场无变化：pack-sb83.img（未写入），设备里上次 sb82。