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
extern int snprintf(char *, size_t, const char *, ...);
extern int getpid(void);
extern char *getprogname(void);
extern int sysctlbyname(const char *, void *, size_t *, void *, size_t);
extern void *dlsym(void *, const char *);
extern unsigned int mach_task_self_;
extern int mach_vm_protect(unsigned int, unsigned long long, unsigned long long, int, int);
extern int strcmp(const char *, const char *);
extern unsigned int _dyld_image_count(void);
extern const char *_dyld_get_image_name(unsigned int);
extern const void *_dyld_get_image_header(unsigned int);
extern long _dyld_get_image_vmaddr_slide(unsigned int);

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

static int has_sub(const char *s, const char *sub)
{
	for (; *s; s++) {
		const char *a = s, *b = sub;
		while (*b && *a == *b) {
			a++;
			b++;
		}
		if (!*b)
			return 1;
	}
	return 0;
}

static void puth(unsigned long long v)
{
	char hex[20];
	int i = 0, j;
	hex[i++] = '0';
	hex[i++] = 'x';
	for (j = 15; j >= 0; j--) {
		int d = (int)((v >> (j * 4)) & 0xF);
		hex[i++] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
	}
	write(2, hex, (size_t)i);
}

/* Read the CoreServices stub at +0x152e64 (adrp x16,page ; ldr x16,[x16,#0xf30] ;
 * br x16) that lsd is blocked in (return address +0x102f90 lies in the block that
 * calls it), decode the GOT address from the instructions and log the resolved
 * pointer, so we can tell which imported function the dispatch wait is in. */
static void got_probe(void)
{
	unsigned int n = _dyld_image_count(), i;
	for (i = 0; i < n; i++) {
		const char *nm = _dyld_get_image_name(i);
		const char *base;
		uint32_t *st;
		if (!nm || !has_sub(nm, "CoreServices.framework/CoreServices"))
			continue;
		base = (const char *)_dyld_get_image_header(i);
		st = (uint32_t *)(uintptr_t)(base + 0x152e64);
		{
			uint32_t w0 = st[0], w1 = st[1];
			unsigned long immlo = (w0 >> 29) & 3;
			unsigned long immhi = (w0 >> 5) & 0x7ffff;
			long simm = (long)((immhi << 2) | immlo);
			unsigned long long pc = (unsigned long long)(uintptr_t)st;
			unsigned long long page, got, val;
			if (simm & (1L << 20))
				simm |= ~((1L << 21) - 1);
			page = (pc & ~0xFFFULL) + ((unsigned long long)simm << 12);
			got = page + (unsigned long long)(((w1 >> 10) & 0xFFF) * 8);
			val = *(volatile unsigned long long *)(uintptr_t)got;
			put(2, "NEZHA GOT: stub=");
			puth((unsigned long long)(uintptr_t)st);
			put(2, " got=");
			puth(got);
			put(2, " val=");
			puth(val);
			put(2, " slide=");
			puth((unsigned long long)_dyld_get_image_vmaddr_slide(i));
			put(2, "\n");
			{
				unsigned long long a = val;
				int hop;
				for (hop = 0; hop < 4; hop++) {
					uint32_t x0 = *(volatile uint32_t *)(uintptr_t)a;
					uint32_t x1 = *(volatile uint32_t *)(uintptr_t)(a + 4);
					if ((x0 & 0x9F000000u) != 0x90000000u)
						break;
					{
						unsigned long immlo = (x0 >> 29) & 3;
						unsigned long immhi = (x0 >> 5) & 0x7ffff;
						long simm = (long)((immhi << 2) | immlo);
						unsigned long long pg, g2, v2;
						if (simm & (1L << 20))
							simm |= ~((1L << 21) - 1);
						pg = (a & ~0xFFFULL) + ((unsigned long long)simm << 12);
						g2 = pg + (unsigned long long)(((x1 >> 10) & 0xFFF) * 8);
						v2 = *(volatile unsigned long long *)(uintptr_t)g2;
						put(2, "NEZHA GOT hop ");
						puth((unsigned long long)hop);
						put(2, ": at=");
						puth(a);
						put(2, " got=");
						puth(g2);
						put(2, " val=");
						puth(v2);
						put(2, "\n");
						a = v2;
					}
				}
			}
		}
	}
}

/* ---- lsd injection probe: replace the CoreServices GOT slot that lsd's block calls
 * (canonical 0x1dac9bf30, the dispatch_sync-family import found by got_probe) with a
 * wrapper that logs the queue and block arguments, then calls the original. ------------- */
static void (*g_lsd_orig)(void *, void *);
static void (*g_lsd_orig2)(void *, void *);
static void (*g_lsd_orig3)(void *, void *);
static int g_lsd_count;
static const char *(*g_q_label)(void *);

static void lsd_async_cb(void *ctx);
static unsigned long long lock_self_tid(void);

static void (*g_gpush_orig)(void *, void *, unsigned int);
static int g_gpush_n;
static unsigned long long g_libdispatch_base;
static void gpush_wrap(void *dq, void *dou, unsigned int qos)
{
	char b[160];
	int n;
	if (g_gpush_n < 50) {
		g_gpush_n++;
		n = snprintf(b, sizeof(b), "NEZHA GPUSH: dq=%llx dou=%llx qos=%u\n",
			     (unsigned long long)(uintptr_t)dq,
			     (unsigned long long)(uintptr_t)dou, qos);
		if (n > 0 && n < (int)sizeof(b))
			write(2, b, (size_t)n);
	}
	g_gpush_orig(dq, dou, qos);
}

static void (*g_gwake_orig)(void *, unsigned int, unsigned int);
static int g_gwake_n;
static void gwake_wrap(void *dq, unsigned int qos, unsigned int flags)
{
	char b[160];
	int n;
	if (g_gwake_n < 50) {
		g_gwake_n++;
		n = snprintf(b, sizeof(b), "NEZHA GWAKE: dq=%llx qos=%u flags=%x\n",
			     (unsigned long long)(uintptr_t)dq, qos, flags);
		if (n > 0 && n < (int)sizeof(b))
			write(2, b, (size_t)n);
	}
	g_gwake_orig(dq, qos, flags);
}

/* Fire one dispatch_async_f at a real runtime moment (not inside the dyld constructor)
 * to check whether GCD async work ever executes. */
static void runtime_async_test(void)
{
	typedef void *(*ggq_t)(long, unsigned long);
	typedef void (*async_f_t)(void *, void *, void (*)(void *));
	static int done;
	void *gq;
	ggq_t ggq;
	async_f_t af;
	if (done)
		return;
	done = 1;
	ggq = (ggq_t)dlsym((void *)-2, "dispatch_get_global_queue");
	af = (async_f_t)dlsym((void *)-2, "dispatch_async_f");
	if (!ggq || !af) {
		put(2, "NEZHA RTASYNC: no symbols\n");
		return;
	}
	gq = ggq(0, 0);
	put(2, "NEZHA RTASYNC: caller_tid=");
	puth(lock_self_tid());
	put(2, "\n");
	put(2, "NEZHA RTASYNC: gq=");
	puth((unsigned long long)(uintptr_t)gq);
	put(2, "\n");
	{
		unsigned long long vt = *(volatile unsigned long long *)(uintptr_t)gq;
		unsigned long long pg = vt & ~0x3FFFULL;
		unsigned long long en = (vt + 16 * 8 + 0x3FFFULL) & ~0x3FFFULL;
		int kr = mach_vm_protect(mach_task_self_, pg, en - pg, 0, 1 | 2 | 0x10);
		if (kr == 0) {
			void *o = *(void **)(uintptr_t)(vt + 11 * 8);
			g_gpush_orig = (void (*)(void *, void *, unsigned int))o;
			g_libdispatch_base = (unsigned long long)(uintptr_t)o - 0x70e6cULL;
			*(void **)(uintptr_t)(vt + 11 * 8) = (void *)&gpush_wrap;
			{
				unsigned long long a = (unsigned long long)(uintptr_t)o;
				int hop;
				for (hop = 0; hop < 4; hop++) {
					uint32_t x0 = *(volatile uint32_t *)(uintptr_t)a;
					uint32_t x1 = *(volatile uint32_t *)(uintptr_t)(a + 4);
					unsigned long immlo, immhi;
					long simm;
					unsigned long long pg, g2, v2;
					if ((x0 & 0x9F000000u) != 0x90000000u)
						break;
					immlo = (x0 >> 29) & 3;
					immhi = (x0 >> 5) & 0x7ffff;
					simm = (long)((immhi << 2) | immlo);
					if (simm & (1L << 20))
						simm |= ~((1L << 21) - 1);
					pg = (a & ~0xFFFULL) + ((unsigned long long)simm << 12);
					g2 = pg + (unsigned long long)(((x1 >> 10) & 0xFFF) * 8);
					v2 = *(volatile unsigned long long *)(uintptr_t)g2;
					put(2, "NEZHA GPUSH: hop=");
					puth((unsigned long long)hop);
					put(2, " at=");
					puth(a);
					put(2, " got=");
					puth(g2);
					put(2, " val=");
					puth(v2);
					put(2, "\n");
					a = v2;
				}
			}
			{
				void *o10 = *(void **)(uintptr_t)(vt + 10 * 8);
				g_gwake_orig = (void (*)(void *, unsigned int, unsigned int))o10;
				*(void **)(uintptr_t)(vt + 10 * 8) = (void *)&gwake_wrap;
				put(2, "NEZHA GWAKE: patched slot10 orig=");
				puth((unsigned long long)(uintptr_t)o10);
				put(2, "\n");
			}
			mach_vm_protect(mach_task_self_, pg, en - pg, 0, 1 | 4);
			put(2, "NEZHA GPUSH: patched vt=");
			puth(vt);
			put(2, " orig=");
			puth((unsigned long long)(uintptr_t)o);
			put(2, "\n");
		} else {
			put(2, "NEZHA GPUSH: protect failed ");
			puth((unsigned long long)kr);
			put(2, "\n");
		}
	}
	af(gq, (void *)0x5678, lsd_async_cb);
	put(2, "NEZHA RTASYNC: queued\n");
	{
		volatile unsigned long long *gw = (volatile unsigned long long *)(uintptr_t)gq;
		int k;
		put(2, "NEZHA RTASYNC: gq words=");
		for (k = 0; k < 24; k++) {
			puth(gw[k]);
			put(2, ",");
		}
		put(2, "\n");
		{
			unsigned long long vt = gw[0];
			put(2, "NEZHA VTAB: at=");
			puth(vt);
			put(2, " w=");
			for (k = 0; k < 16; k++) {
				puth(((volatile unsigned long long *)(uintptr_t)vt)[k]);
				put(2, ",");
			}
			put(2, "\n");
		}
	}
	{
		volatile unsigned long long *gw2 = (volatile unsigned long long *)(uintptr_t)gq;
		unsigned long long oldp = gw2[14];
		gw2[14] = 0;
		put(2, "NEZHA PENDRESET: old=");
		puth(oldp);
		put(2, "\n");
		af(gq, (void *)0x7777, lsd_async_cb);
		put(2, "NEZHA PENDRESET: queued 7777\n");
	}
	{
		typedef void (*pokefn_t)(void *, int, int);
		pokefn_t poke2 = (pokefn_t)(uintptr_t)(g_libdispatch_base + 0x4494cULL);
		volatile unsigned long long *gw3 = (volatile unsigned long long *)(uintptr_t)gq;
		unsigned long long oldp = gw3[14];
		gw3[14] = 0;
		put(2, "NEZHA DIRECTPOKE: base=");
		puth(g_libdispatch_base);
		put(2, " oldp=");
		puth(oldp);
		put(2, " poke=");
		puth((unsigned long long)(uintptr_t)poke2);
		put(2, "\n");
		poke2(gq, 1, 0);
		put(2, "NEZHA DIRECTPOKE: called\n");
		{
			extern unsigned int sleep(unsigned int);
			volatile unsigned long long *gw4 = (volatile unsigned long long *)(uintptr_t)gq;
			unsigned long long p0 = gw4[14];
			sleep(2);
			put(2, "NEZHA PENDLATER: before=");
			puth(p0);
			put(2, " after=");
			puth(gw4[14]);
			put(2, " head=");
			puth(gw4[13]);
			put(2, " tail=");
			puth(gw4[6]);
			put(2, "\n");
		}
		{
			volatile unsigned char *rb = (volatile unsigned char *)gq - 9 * 0x80;
			int i2;
			put(2, "NEZHA RQPEND:");
			for (i2 = 0; i2 < 18; i2++) {
				volatile unsigned int *pp2 = (volatile unsigned int *)(rb + i2 * 0x80 + 0x70);
				put(2, " ");
				puth((unsigned long long)*pp2);
			}
			put(2, "\n");
		}
	}
	{
		typedef void (*poke_t)(void *, int, int);
		poke_t poke = (poke_t)dlsym((void *)-2, "_dispatch_root_queue_poke_and_wakeup");
		put(2, "NEZHA RTASYNC: poke=");
		puth((unsigned long long)(uintptr_t)poke);
		put(2, "\n");
		if (poke)
			poke(gq, 1, 0);
	}
	{
		typedef void *(*qc_t)(const char *, void *);
		qc_t qc = (qc_t)dlsym((void *)-2, "dispatch_queue_create");
		if (qc) {
			void *pq = qc("nezha.test.q", (void *)0);
			put(2, "NEZHA RTASYNC: pq=");
			puth((unsigned long long)(uintptr_t)pq);
			put(2, "\n");
			if (pq) {
				af(pq, (void *)0x9abc, lsd_async_cb);
				put(2, "NEZHA RTASYNC: queued pq\n");
				{
					volatile unsigned long long *pw =
						(volatile unsigned long long *)(uintptr_t)pq;
					put(2, "NEZHA RTASYNC: pq state=");
					puth(pw[7]);
					put(2, " tail=");
					puth(pw[6]);
					put(2, " flags=");
					puth(pw[10]);
					put(2, "\n");
				}
			}
		}
		{
			typedef void *(*qc_t)(const char *, void *);
			qc_t qc2 = (qc_t)dlsym((void *)-2, "dispatch_queue_create");
			void *casym = dlsym((void *)-2, "_dispatch_queue_attr_concurrent");
			if (qc2 && casym) {
				void *cq = qc2("nezha.test.cq", casym);
				put(2, "NEZHA RTASYNC: cq=");
				puth((unsigned long long)(uintptr_t)cq);
				put(2, "\n");
				if (cq) {
					af(cq, (void *)0xdef0, lsd_async_cb);
					put(2, "NEZHA RTASYNC: queued cq\n");
					{
						volatile unsigned long long *cw =
							(volatile unsigned long long *)(uintptr_t)cq;
						put(2, "NEZHA RTASYNC: cq state=");
						puth(cw[7]);
						put(2, " tail=");
						puth(cw[6]);
						put(2, " flags=");
						puth(cw[10]);
						put(2, "\n");
					}
				}
			}
		}
		{
			typedef void *(*qc_t)(const char *, void *);
			qc_t qc3 = (qc_t)dlsym((void *)-2, "dispatch_queue_create");
			void *casym2 = dlsym((void *)-2, "_dispatch_queue_attr_concurrent");
			if (qc3 && casym2) {
				void *cq2 = qc3("nezha.test.cq2", casym2);
				if (cq2) {
					volatile unsigned long long *cw = (volatile unsigned long long *)(uintptr_t)cq2;
					unsigned long long f0 = cw[10], st0 = cw[7];
					put(2, "NEZHA RTASYNC: cq2 orig flags=");
					puth(f0);
					put(2, " state=");
					puth(st0);
					put(2, "\n");
					cw[10] = (f0 & ~0xffffULL) | 1ULL;
					cw[7] = (st0 & ~0x003FFE0000000000ULL) | (4095ULL << 41);
					put(2, "NEZHA RTASYNC: queued cq2\n");
					af(cq2, (void *)0x1357, lsd_async_cb);
				}
			}
		}
	}
}

static void lsd_sync_common(void *q, void *blk, void (*orig)(void *, void *), int tag)
{
	int idx = g_lsd_count++;
	unsigned long long inv = 0;
	const char *lb = 0;
	if ((unsigned long long)(uintptr_t)blk > 0x10000ULL)
		inv = *(volatile unsigned long long *)((char *)blk + 16);
	if (!g_q_label)
		g_q_label = (const char *(*)(void *))dlsym((void *)-2, "dispatch_queue_get_label");
	if (g_q_label)
		lb = g_q_label(q);
	if (idx < 20000) {
		char b2[256];
		int n2 = snprintf(b2, sizeof(b2),
				  "NEZHA LSDSYNC: call %d tag=%d q=%llx blk=%llx inv=%llx label=%s\n",
				  idx, tag, (unsigned long long)(uintptr_t)q,
				  (unsigned long long)(uintptr_t)blk, inv, lb ? lb : "?");
		if (n2 > 0 && n2 < (int)sizeof(b2))
			write(2, b2, (size_t)n2);
	}
	if (idx == 5)
		runtime_async_test();
	if (idx < 20000 && lb && (has_sub(lb, "launchservices.prefs") || has_sub(lb, "lsd.observers") ||
				 has_sub(lb, "lsd.database"))) {
		{
			int k;
			put(2, " qwords=");
			for (k = 0; k < 16; k++) {
				puth(*(volatile unsigned long long *)((char *)q + k * 8));
				put(2, ",");
			}
		}
		{
			void *qq = q;
			int step;
			for (step = 0; step < 5 && qq; step++) {
				unsigned long long *w = (unsigned long long *)qq;
				const char *lb2 = g_q_label ? g_q_label(qq) : (const char *)0;
				put(2, " chain");
				puth((unsigned long long)step);
				put(2, "=");
				puth((unsigned long long)(uintptr_t)qq);
				put(2, " ");
				put(2, lb2 ? lb2 : "?");
				put(2, " state=");
				puth(w[7]);
				put(2, " flags=");
				puth(w[10]);
				if (step < 4)
					put(2, "\n");
				qq = (void *)(uintptr_t)w[3];
			}
		}
		put(2, "\n");
	}
	/* Bypass: the LS preferences dispatch queue never gets drained (state dirty, no
	 * worker). Run the sync'ed block inline on the calling thread instead. */
	if (lb && (has_sub(lb, "com.apple.launchservices.prefs-") ||
		   has_sub(lb, "com.apple.lsd.observers")) && inv > 0x1000) {
		put(2, "NEZHA LSDSYNC: inline-run idx=");
		puth((unsigned long long)idx);
		put(2, "\n");
		((void (*)(void *))(uintptr_t)inv)(blk);
		put(2, "NEZHA LSDSYNC: inline-done idx=");
		puth((unsigned long long)idx);
		put(2, "\n");
		return;
	}
	/* lsd.database: the block does dispatch_assert_queue; fake the thread-local
	 * current-queue fields ([tpidrro_el0+0xa0]=queue, +0xa8=0) around the inline call. */
	if (lb && (has_sub(lb, "com.apple.lsd") || has_sub(lb, "com.apple.launchservices")) &&
	    inv > 0x1000 &&
	    (*(volatile unsigned long long *)((char *)q + 80) & 0xffff) != 1) {
		unsigned long long base = 0;
		volatile unsigned long long *tp;
		unsigned long long save_a0, save_a8;
		__asm__ volatile("mrs %0, tpidrro_el0" : "=r"(base));
		put(2, "NEZHA LSDSYNC: inline-db idx=");
		puth((unsigned long long)idx);
		put(2, " base=");
		puth(base);
		put(2, "\n");
		if (base) {
			tp = (volatile unsigned long long *)(uintptr_t)base;
			save_a0 = tp[0x14];
			save_a8 = tp[0x15];
			tp[0x14] = (unsigned long long)(uintptr_t)q;
			tp[0x15] = 0;
			{
				/* dispatch_assert_queue_barrier() also wants the queue's
				 * dq_state IN_BARRIER bit set for concurrent queues. */
				volatile unsigned long long *st = (volatile unsigned long long *)q;
				unsigned long long save_st = st[7];
				st[7] = save_st | 0x0040000000000000ULL;
				((void (*)(void *))(uintptr_t)inv)(blk);
				st[7] = save_st;
			}
			tp[0x14] = save_a0;
			tp[0x15] = save_a8;
		}
		put(2, "NEZHA LSDSYNC: inline-db-done idx=");
		puth((unsigned long long)idx);
		put(2, "\n");
		return;
	}
	orig(q, blk);
	if (idx < 20000) {
		char b3[64];
		int n3 = snprintf(b3, sizeof(b3), "NEZHA LSDSYNC: done %d\n", idx);
		if (n3 > 0 && n3 < (int)sizeof(b3))
			write(2, b3, (size_t)n3);
	}
}

static void lsd_sync_wrap(void *q, void *blk)
{
	lsd_sync_common(q, blk, g_lsd_orig, 0);
}

static void lsd_sync_wrap2(void *q, void *blk)
{
	lsd_sync_common(q, blk, g_lsd_orig2, 1);
}

static void lsd_sync_wrap3(void *q, void *blk)
{
	lsd_sync_common(q, blk, g_lsd_orig3, 2);
}

static void lsd_async_cb(void *ctx)
{
	char b[128];
	int n = snprintf(b, sizeof(b), "NEZHA ASYNCRAN: ctx=%llx tid=%llx\n",
			 (unsigned long long)(uintptr_t)ctx, lock_self_tid());
	if (n > 0 && n < (int)sizeof(b))
		write(2, b, (size_t)n);
}

static void async_probe(void)
{
	typedef void *(*ggq_t)(long, unsigned long);
	typedef void (*async_f_t)(void *, void *, void (*)(void *));
	ggq_t ggq = (ggq_t)dlsym((void *)-2, "dispatch_get_global_queue");
	async_f_t af = (async_f_t)dlsym((void *)-2, "dispatch_async_f");
	put(2, "NEZHA ASYNC: probe in ");
	put(2, getprogname());
	put(2, " ggq=");
	puth((unsigned long long)(uintptr_t)ggq);
	put(2, " af=");
	puth((unsigned long long)(uintptr_t)af);
	put(2, "\n");
	{
		typedef int (*wqs_t)(void);
		wqs_t wqs = (wqs_t)dlsym((void *)-2, "_pthread_workqueue_supported");
		put(2, "NEZHA ASYNC: wqsym=");
		puth((unsigned long long)(uintptr_t)wqs);
		put(2, "\n");
		if (wqs) {
			int r = wqs();
			put(2, "NEZHA ASYNC: wq_supported=");
			puth((unsigned long long)(unsigned)r);
			put(2, "\n");
		}
	}
	if (ggq && af) {
		void *gq = ggq(0, 0);
		put(2, "NEZHA ASYNC: gq=");
		puth((unsigned long long)(uintptr_t)gq);
		put(2, "\n");
		af(gq, (void *)0x1234, lsd_async_cb);
		put(2, "NEZHA ASYNC: queued\n");
	}
	{
		static const char *names[] = {
			"dispatch_async", "dispatch_async_f", "dispatch_sync", "dispatch_sync_f",
			"dispatch_barrier_sync", "dispatch_barrier_sync_f", "dispatch_barrier_async",
			"dispatch_barrier_async_f", "dispatch_after", "dispatch_after_f",
			"dispatch_apply", "dispatch_once", "dispatch_queue_create",
			"dispatch_get_main_queue", "dispatch_get_global_queue",
			"dispatch_async_and_wait", "dispatch_async_and_wait_f",
			"dispatch_barrier_async_and_wait", "dispatch_barrier_async_and_wait_f",
			"dispatch_queue_get_label", "dispatch_group_async", "dispatch_group_notify",
			"dispatch_semaphore_wait", "dispatch_semaphore_signal", "dispatch_source_create",
		};
		int i;
		for (i = 0; i < (int)(sizeof(names) / sizeof(names[0])); i++) {
			void *sym = dlsym((void *)-2, names[i]);
			put(2, "NEZHA DLSYM: ");
			put(2, names[i]);
			put(2, "=");
			puth((unsigned long long)(uintptr_t)sym);
			put(2, "\n");
		}
		{
			static const char *inames[] = {
				"_dispatch_event_loop_merge", "_dispatch_workloop_worker_thread",
				"_dispatch_wlh_worker_thread", "_dispatch_root_queue_drain",
				"_dispatch_kevent_workloop_poke", "_dispatch_queue_wakeup",
				"_dispatch_lane_drain", "_dispatch_root_queue_poke_and_wakeup",
				"_dispatch_root_queue_poke", "_dispatch_wlh_worker_thread_init",
				"_dispatch_adopt_wlh", "_dispatch_queue_push_queue",
				"_dispatch_kevent_worker_thread", "_dispatch_worker_thread2",
			};
			int i;
			for (i = 0; i < (int)(sizeof(inames) / sizeof(inames[0])); i++) {
				void *sym = dlsym((void *)-2, inames[i]);
				put(2, "NEZHA IDLSYM: ");
				put(2, inames[i]);
				put(2, "=");
				puth((unsigned long long)(uintptr_t)sym);
				put(2, "\n");
			}
		}
		{
			static const char *pnames[] = {
				"_pthread_workqueue_setup", "_pthread_workqueue_addthreads",
				"_pthread_workqueue_add_cooperativethreads", "_pthread_wqthread",
				"_pthread_workqueue_thread", "pthread_workqueue_setup",
				"_pthread_start", "_pthread_workqueue_should_narrow",
				"_pthread_workqueue_override_start_direct",
			};
			int i;
			for (i = 0; i < (int)(sizeof(pnames) / sizeof(pnames[0])); i++) {
				void *sym = dlsym((void *)-2, pnames[i]);
				put(2, "NEZHA PDSYM: ");
				put(2, pnames[i]);
				put(2, "=");
				puth((unsigned long long)(uintptr_t)sym);
				put(2, "\n");
			}
		}
		{
			unsigned int nimg = _dyld_image_count();
			unsigned int j;
			for (j = 0; j < nimg; j++) {
				const char *nm = _dyld_get_image_name(j);
				if (nm && has_sub(nm, "libsystem_pthread")) {
					put(2, "NEZHA PIMG: ");
					put(2, nm);
					put(2, " base=");
					puth((unsigned long long)(uintptr_t)_dyld_get_image_header(j));
					put(2, " slide=");
					puth((unsigned long long)_dyld_get_image_vmaddr_slide(j));
					put(2, "\n");
				}
			}
		}
	}
}

/* ---- os_unfair_lock_lock wrapper through the libsystem_platform stub GOT slot
 * (0x1e1d36510 + slide). Logs the lock word (owner tid + flags) before acquiring. */
static void (*g_unfair_orig)(void *, unsigned long);
static int g_unfair_count;

static unsigned int lock_self_token(void)
{
	unsigned long long base = 0;
	__asm__ volatile("mrs %0, tpidrro_el0" : "=r"(base));
	if (!base)
		return 0;
	return *(volatile unsigned int *)(uintptr_t)(base + 0x18);
}

static unsigned long long lock_self_tid(void)
{
	static int (*fn)(void *, unsigned long long *);
	unsigned long long tid = 0;
	if (!fn)
		fn = (int (*)(void *, unsigned long long *))dlsym((void *)-2, "pthread_threadid_np");
	if (fn)
		fn((void *)0, &tid);
	return tid;
}

static void unfair_lock_wrap(void *lock, unsigned long options)
{
	unsigned int val = *(volatile unsigned int *)lock;
	static unsigned int toks[128];
	static int ntoks;
	unsigned int tok = lock_self_token();
	int want = (val != 0);
	int i;
	if (!want) {
		for (i = 0; i < ntoks; i++)
			if (toks[i] == tok)
				break;
		if (i == ntoks && ntoks < 128) {
			toks[ntoks++] = tok;
			want = 1;
		}
	}
	if (want && g_unfair_count < 512) {
		char buf[224];
		int n;
		g_unfair_count++;
		n = snprintf(buf, sizeof(buf),
			     "NEZHA UNFAIR: lock=%llx val=%x opt=%lx tok=%x tid=%llx\n",
			     (unsigned long long)(uintptr_t)lock, val, options,
			     tok, lock_self_tid());
		if (n > 0 && n < (int)sizeof(buf))
			write(2, buf, (size_t)n);
	}
	g_unfair_orig(lock, options);
}

/* dispatch_semaphore_wait via the CoreServices GOT slot 0x1dac9be78. Logs the semaphore
 * pointer/timeout; for a forever wait it does a non-blocking try and reports the result. */
static long (*g_semwait_orig)(void *, unsigned long long);
static int g_semwait_n;
static long semwait_wrap(void *sem, unsigned long long timeout)
{
	long r;
	if (g_semwait_n < 200) {
		char b[160];
		int n;
		g_semwait_n++;
		n = snprintf(b, sizeof(b), "NEZHA SEMWAIT: sem=%llx timeout=%llx\n",
			     (unsigned long long)(uintptr_t)sem, timeout);
		if (n > 0 && n < (int)sizeof(b))
			write(2, b, (size_t)n);
	}
	if (timeout == ~0ULL) {
		char b[128];
		int n;
		r = g_semwait_orig(sem, 0);
		n = snprintf(b, sizeof(b), "NEZHA SEMWAIT: nonblock ret=%ld\n", r);
		if (n > 0 && n < (int)sizeof(b))
			write(2, b, (size_t)n);
		return r;
	}
	return g_semwait_orig(sem, timeout);
}

static void lsd_probe(void)
{
	unsigned int n = _dyld_image_count(), i;
	static const unsigned long long slots[2] = { 0x1dac9bf30ULL, 0x1dac9bc48ULL };
	int si;
	for (i = 0; i < n; i++) {
		const char *nm = _dyld_get_image_name(i);
		const char *base;
		long slide;
		if (!nm || !has_sub(nm, "CoreServices.framework/CoreServices"))
			continue;
		base = (const char *)_dyld_get_image_header(i);
		slide = _dyld_get_image_vmaddr_slide(i);
		for (si = 0; si < 2; si++) {
			unsigned long long got, page, end;
			void *orig;
			int kr;
			got = (unsigned long long)(slots[si] + (unsigned long long)slide);
			page = got & ~0x3FFFULL;
			end = (got + 8 + 0x3FFFULL) & ~0x3FFFULL;
			kr = mach_vm_protect(mach_task_self_, page, end - page, 0, 1 | 2 | 0x10);
			if (kr != 0) {
				put(2, "NEZHA LSDSYNC: vm_protect failed slot=");
				puth((unsigned long long)si);
				put(2, " kr=");
				puth((unsigned long long)kr);
				put(2, " got=");
				puth(got);
				put(2, " slide=");
				puth((unsigned long long)slide);
				put(2, "\n");
				continue;
			}
			orig = *(void **)(uintptr_t)got;
			if (si == 0) {
				g_lsd_orig = (void (*)(void *, void *))orig;
				*(void **)(uintptr_t)got = (void *)&lsd_sync_wrap;
			} else {
				g_lsd_orig2 = (void (*)(void *, void *))orig;
				*(void **)(uintptr_t)got = (void *)&lsd_sync_wrap2;
			}
			mach_vm_protect(mach_task_self_, page, end - page, 0, 1 | 4);
			put(2, "NEZHA LSDSYNC: GOT patched slot=");
			puth((unsigned long long)si);
			put(2, " got=");
			puth(got);
			put(2, " orig=");
			puth((unsigned long long)(uintptr_t)orig);
			put(2, " base=");
			puth((unsigned long long)(uintptr_t)base);
			put(2, "\n");
		}
		{
			typedef void *(*getq_t)(void);
			getq_t getq = (getq_t)dlsym((void *)-2, "dispatch_get_main_queue");
			put(2, "NEZHA LSDSYNC: getq=");
			puth((unsigned long long)(uintptr_t)getq);
			put(2, "\n");
			if (getq) {
				void *mq = getq();
				put(2, "NEZHA LSDSYNC: mainq=");
				puth((unsigned long long)(uintptr_t)mq);
				put(2, "\n");
			}
		}
		{
			unsigned long long a = 0x186d88c6cULL + (unsigned long long)slide;
			int k;
			put(2, "NEZHA STUB: at=");
			puth(a);
			put(2, " w=");
			for (k = 0; k < 8; k++) {
				puth((unsigned long long)*(volatile unsigned int *)(uintptr_t)(a + (unsigned long long)k * 4));
				put(2, ",");
			}
			put(2, "\n");
			{
				unsigned long long g2 = 0x1e1d36510ULL + (unsigned long long)slide;
				unsigned long long v2 = *(volatile unsigned long long *)(uintptr_t)g2;
				put(2, "NEZHA STUB: got2=");
				puth(g2);
				put(2, " val=");
				puth(v2);
				put(2, "\n");
			}
			{
				unsigned long long s3 = 0x1dac9be78ULL + (unsigned long long)slide;
				unsigned long long v3 = *(volatile unsigned long long *)(uintptr_t)s3;
				put(2, "NEZHA SLOT3: at=");
				puth(s3);
				put(2, " val=");
				puth(v3);
				put(2, "\n");
			}
		}
		{
			unsigned long long g4 = 0x1dac9be78ULL + (unsigned long long)slide;
			unsigned long long p4 = g4 & ~0x3FFFULL;
			unsigned long long e4 = (g4 + 8 + 0x3FFFULL) & ~0x3FFFULL;
			int kr4 = mach_vm_protect(mach_task_self_, p4, e4 - p4, 0, 1 | 2 | 0x10);
			if (kr4 == 0) {
				void *o4 = *(void **)(uintptr_t)g4;
				g_semwait_orig = (long (*)(void *, unsigned long long))o4;
				*(void **)(uintptr_t)g4 = (void *)&semwait_wrap;
				mach_vm_protect(mach_task_self_, p4, e4 - p4, 0, 1 | 4);
				put(2, "NEZHA SEMWAIT: patched got=");
				puth(g4);
				put(2, " orig=");
				puth((unsigned long long)(uintptr_t)o4);
				put(2, "\n");
			} else {
				put(2, "NEZHA SEMWAIT: vm_protect failed kr=");
				puth((unsigned long long)kr4);
				put(2, "\n");
			}
		}
		{
			unsigned long long g3 = 0x1e1d36510ULL + (unsigned long long)slide;
			unsigned long long pg3 = g3 & ~0x3FFFULL;
			unsigned long long en3 = (g3 + 8 + 0x3FFFULL) & ~0x3FFFULL;
			int kr3 = mach_vm_protect(mach_task_self_, pg3, en3 - pg3, 0, 1 | 2 | 0x10);
			if (kr3 == 0) {
				void *o3 = *(void **)(uintptr_t)g3;
				g_unfair_orig = (void (*)(void *, unsigned long))o3;
				*(void **)(uintptr_t)g3 = (void *)&unfair_lock_wrap;
				mach_vm_protect(mach_task_self_, pg3, en3 - pg3, 0, 1 | 4);
				put(2, "NEZHA UNFAIR: patched got=");
				puth(g3);
				put(2, " orig=");
				puth((unsigned long long)(uintptr_t)o3);
				put(2, "\n");
			} else {
				put(2, "NEZHA UNFAIR: vm_protect failed kr=");
				puth((unsigned long long)kr3);
				put(2, "\n");
			}
		}
		async_probe();
	}
}

__attribute__((constructor)) static void nezha_shim_init(void)
{
	int want = bootarg_int("nezha_setup_shim", 0);
	log2("loaded in", getprogname());
	if (bootarg_int("nezha_got_probe", 0))
		got_probe();
	if (bootarg_int("nezha_lsd_probe", 0) &&
	    (strcmp(getprogname(), "lsd") == 0 || strcmp(getprogname(), "SpringBoard") == 0))
		lsd_probe();
	if (bootarg_int("nezha_async_probe", 0) && strcmp(getprogname(), "SpringBoard") == 0)
		async_probe();
	if (want && strcmp(getprogname(), "SpringBoard") == 0)
		patch_setup_check();
}
