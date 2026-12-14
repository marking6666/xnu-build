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
extern int mprotect(void *, size_t, int);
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
	for (i = 0; args[i] && !(args[i] == name[0] && (i == 0 || args[i - 1] == ' ')); i++)
		;
	if (!args[i])
		return fallback;
	{
		const char *p = args + i + sz(name);
		if (*p != '=')
			return fallback;
		p++;
		while (*p >= '0' && *p <= '9') {
			v = v * 10 + (*p - '0');
			p++;
			seen = 1;
		}
	}
	return seen ? v : fallback;
}

static void patch_setup_check(void)
{
	/* aarch64: mov w0, #0 ; ret */
	static const uint32_t ret0[2] = { 0x52800000u, 0xd65f03c0u };
	void *fn = dlsym((void *)-2, "BYSetupAssistantNeedsToRun");
	uintptr_t page, end;
	if (!fn) {
		log2("BYSetupAssistantNeedsToRun not found", (const char *)0);
		return;
	}
	page = (uintptr_t)fn & ~(uintptr_t)0xFFF;
	end = ((uintptr_t)fn + 16 + 0xFFF) & ~(uintptr_t)0xFFF;
	if (mprotect((void *)page, (size_t)(end - page), 1 | 2 | 4) != 0) {
		log2("mprotect failed", (const char *)0);
		return;
	}
	((uint32_t *)fn)[0] = ret0[0];
	((uint32_t *)fn)[1] = ret0[1];
	log2("BYSetupAssistantNeedsToRun patched to return 0", (const char *)0);
}

__attribute__((constructor)) static void nezha_shim_init(void)
{
	int want = bootarg_int("nezha_setup_shim", 0);
	log2("loaded in", getprogname());
	if (want && strcmp(getprogname(), "SpringBoard") == 0)
		patch_setup_check();
}
