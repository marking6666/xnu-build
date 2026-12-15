/* SPDX-License-Identifier: MIT
 * NezhaShim — loaded into every Metal client process by the NativeAdrenoMetal plugin (the
 * dlopen hook was borrowed from u0er/unixnu-xiaomi17u's NezhaStatusBar, see docs/u0er-BORROW.md).
 *
 * Built freestanding (no libc headers, no -isysroot): declare only what is used.
 *
 * Purpose: an early code hook in SpringBoard. With boot-arg `nezha_setup_shim=1` it tries to
 * make BYSetupAssistantNeedsToRun (SetupAssistant.framework) return 0 so SpringBoard does not
 * wait on the ManagedConfiguration XPC that never answers (see STATE.md §8-9).
 */
typedef unsigned long size_t;
typedef unsigned long uintptr_t;
typedef unsigned int uint32_t;

extern long write(int, const void *, size_t);
extern int getpid(void);
extern char *getprogname(void);
extern int sysctlbyname(const char *, void *, size_t *, void *, size_t);
extern void *dlsym(void *, const char *);
extern unsigned int mach_task_self_;
extern int mach_vm_protect(unsigned int, unsigned long long, unsigned long long, int, int);
extern int strcmp(const char *, const char *);

static int sz(const char *s)
{
	int n = 0;
	while (s && s[n])
		n++;
	return n;
}

static void put(int fd, const char *s)
{
	if (s)
		write(fd, s, (size_t)sz(s));
}

static void putnum(int fd, long v)
{
	char buf[24];
	int i = 0;
	if (v < 0) {
		write(fd, "-", 1);
		v = -v;
	}
	if (v == 0) {
		write(fd, "0", 1);
		return;
	}
	while (v > 0 && i < 22) {
		buf[i++] = (char)('0' + (v % 10));
		v /= 10;
	}
	while (i > 0)
		write(fd, &buf[--i], 1);
}

static void log2(const char *a, const char *b)
{
	put(2, "NEZHA SHIM: ");
	put(2, a);
	if (b) {
		put(2, " ");
		put(2, b);
	}
	put(2, "\n");
}

static int bootarg_int(const char *name, int fallback)
{
	char args[2048];
	size_t len = sizeof args - 1;
	int i, v = 0, seen = 0;
	if (sysctlbyname("kern.bootargs", args, &len, (void *)0, 0) != 0)
		return fallback;
	args[len < sizeof args ? len : sizeof args - 1] = 0;
	for (i = 0; args[i]; i++) {
		int j;
		const char *p;
		if (i != 0 && args[i - 1] != ' ')
			continue;
		for (j = 0; name[j] && args[i + j] == name[j]; j++)
			;
		if (name[j] != 0 || args[i + j] != '=')
			continue;
		p = args + i + j + 1;
		while (*p >= '0' && *p <= '9') {
			v = v * 10 + (*p - '0');
			p++;
			seen = 1;
		}
		if (seen)
			return v;
	}
	return fallback;
}

static void patch_setup_check(void)
{
	/* aarch64: mov w0, #0 ; ret */
	static const uint32_t ret0[2] = { 0x52800000u, 0xd65f03c0u };
	void *fn = dlsym((void *)-2, "BYSetupAssistantNeedsToRun");
	uintptr_t page, end;
	int kr;
	int force = bootarg_int("nezha_setup_force", 0);
	if (!fn) {
		log2("BYSetupAssistantNeedsToRun not found", (const char *)0);
		return;
	}
	put(2, "NEZHA SHIM: fn=");
	{
		char hex[18];
		unsigned long long v = (unsigned long long)(uintptr_t)fn;
		int i = 0;
		hex[i++] = '0';
		hex[i++] = 'x';
		for (int sh = 60; sh >= 0; sh -= 4) {
			int d = (int)((v >> sh) & 0xF);
			hex[i++] = (char)(d < 10 ? '0' + d : 'a' + (d - 10));
		}
		write(2, hex, (size_t)i);
		put(2, "\n");
	}
	/* arm64 iOS uses 16 KiB pages; the function lives in the read-only dyld shared cache,
	 * so the mapping needs VM_PROT_COPY (0x10) to get a private writable copy. */
	page = (uintptr_t)fn & ~(uintptr_t)0x3FFF;
	end = ((uintptr_t)fn + 16 + 0x3FFF) & ~(uintptr_t)0x3FFF;
	kr = mach_vm_protect(mach_task_self_, (unsigned long long)page,
			     (unsigned long long)(end - page), 0, 1 | 2 | 4 | 0x10);
	if (kr != 0) {
		log2("vm_protect failed", (const char *)0);
		{
			char num[24];
			int i = 0;
			long v = kr;
			if (v < 0)
				v = -v;
			while (v > 0 && i < 22) {
				num[i++] = (char)('0' + (v % 10));
				v /= 10;
			}
			put(2, "NEZHA SHIM: kr=");
			while (i > 0)
				write(2, &num[--i], 1);
			put(2, "\n");
		}
		return;
	}
	/* nezha_setup_force=1: return YES instead (mov w0,#1 ; ret -> 0x52800020) so SpringBoard
	 * goes into Setup mode and launches Setup.app instead of continuing as "setup done". */
	if (force) {
		((uint32_t *)fn)[0] = 0x52800020u;
		((uint32_t *)fn)[1] = 0xd65f03c0u;
		log2("BYSetupAssistantNeedsToRun forced YES", (const char *)0);
	} else {
		((uint32_t *)fn)[0] = ret0[0];
		((uint32_t *)fn)[1] = ret0[1];
	}
	/* A second entry into the same MC query: the block at SetupAssistant+0x10448 calls the
	 * objc_msgSend stub that reaches ManagedConfiguration and never returns (the frame the
	 * kernel stack sampler sees at +0x1044c/+0xf3f0). Turn that call into a branch to the
	 * "MC says no" path at +0x10488 (b #+0x40 -> 0x14000010). Enabled by nezha_setup_shim=1. */
	{
		uintptr_t base = (uintptr_t)fn - 0x2270u;
		uintptr_t site = base + 0x10448u;
		uintptr_t sp = site & ~(uintptr_t)0x3FFF;
		uintptr_t se = ((uintptr_t)site + 4 + 0x3FFF) & ~(uintptr_t)0x3FFF;
		int kr2 = mach_vm_protect(mach_task_self_, (unsigned long long)sp,
					  (unsigned long long)(se - sp), 0, 1 | 2 | 4 | 0x10);
		if (kr2 == 0) {
			/* b +0x40 -> +0x10488 (the "no" path) by default;
			 * b +0x10 -> +0x10458 (the "yes, MC says so" path) with nezha_setup_yes=1 */
			*(uint32_t *)site = (force || bootarg_int("nezha_setup_yes", 0)) ? 0x14000004u : 0x14000010u;
			mach_vm_protect(mach_task_self_, (unsigned long long)sp,
					(unsigned long long)(se - sp), 0, 1 | 4);
			log2("MC call site +0x10448 patched", (const char *)0);
		} else {
			log2("MC site vm_protect failed", (const char *)0);
		}
	}
	/* the copy mapping came back RW without execute (W^X policy): put execute back */
	kr = mach_vm_protect(mach_task_self_, (unsigned long long)page,
			     (unsigned long long)(end - page), 0, 1 | 4);
	if (kr != 0)
		log2("re-protect RX failed", (const char *)0);
	log2("BYSetupAssistantNeedsToRun patched to return 0", (const char *)0);
}

__attribute__((constructor)) static void nezha_shim_init(void)
{
	int want = bootarg_int("nezha_setup_shim", 0);
	log2("loaded in", getprogname());
	if (want && strcmp(getprogname(), "SpringBoard") == 0)
		patch_setup_check();
}
