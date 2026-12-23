#include <proc/tss.h>

#include <string.h>
#include <stdbool.h>

#define KERNEL_DATA_SELECTOR 0x10
#define KERNEL_CODE_SELECTOR 0x08
#define USER_CODE_SELECTOR   (KERNEL_CODE_SELECTOR | 0x3)
#define USER_DATA_SELECTOR   (KERNEL_DATA_SELECTOR | 0x3)

static tss_t g_tss;
static bool g_tss_initialized = false;

static void tss_init_defaults(void) {
	memset(&g_tss, 0, sizeof(g_tss));
	g_tss.ss0 = KERNEL_DATA_SELECTOR;
	g_tss.esp0 = 0;

	g_tss.cs = USER_CODE_SELECTOR;
	g_tss.ss = g_tss.ds = g_tss.es = g_tss.fs = g_tss.gs = USER_DATA_SELECTOR;
	g_tss.iomap_base = sizeof(tss_t);

	g_tss_initialized = true;
}

void tss_flush(uint16_t selector) {
	asm volatile ("ltr %0" : : "r"(selector));
}

void tss_update_esp0(uint32_t esp0) {
	if (!g_tss_initialized) {
		tss_init_defaults();
	}
	g_tss.esp0 = esp0;
}

tss_t* tss_get_global(void) {
	if (!g_tss_initialized) {
		tss_init_defaults();
	}
	return &g_tss;
}
