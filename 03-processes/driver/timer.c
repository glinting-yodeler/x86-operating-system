#include <stdint.h>
#include <stdio.h>

#include <driver/timer.h>
#include <interrupts.h>
#include <utils.h>
#include <proc/process.h>

#include <stdbool.h>

#define PIT_BASE_FREQUENCY 1193182U

void _timer_interrupt_handler(interrupt_context_t* ctx);

static volatile uint32_t g_system_ticks = 0;
static uint32_t g_timer_frequency = 0;
static bool g_timer_initialized = false;

#define DEFAULT_TIMER_FREQUENCY 100U

static inline uint32_t ms_to_ticks(uint32_t ms) {
	if (g_timer_frequency == 0) {
		return 0;
	}

	uint32_t seconds = ms / 1000;
	uint32_t rem_ms = ms % 1000;

	uint64_t ticks = (uint64_t)seconds * (uint64_t)g_timer_frequency;

	uint32_t rem_product = rem_ms * g_timer_frequency;
	ticks += rem_product / 1000;
	if (rem_product % 1000) {
		++ticks;
	}

	if (ticks > 0xFFFFFFFFULL) {
		return 0xFFFFFFFFU;
	}
	return (uint32_t)ticks;
}

void init_system_timer(uint32_t frequency) {
	if (frequency == 0) {
		frequency = DEFAULT_TIMER_FREQUENCY;
	}

	g_timer_frequency = frequency;
	g_system_ticks = 0;

	uint32_t divisor = PIT_BASE_FREQUENCY / frequency;
	if (divisor == 0) {
		divisor = 1;
	}

	outb(PIT_COMMAND_PORT, PIT_SELECT_CHANNEL0 |
	                       PIT_ACCESS_MODE_LO_HI |
	                       PIT_MODE_SQUARE_WAVE |
	                       PIT_BINARY_MODE);

	outb(PIT_CHANNEL0_DATA_PORT, (uint8_t)(divisor & 0xFF));
	outb(PIT_CHANNEL0_DATA_PORT, (uint8_t)((divisor >> 8) & 0xFF));

	register_interrupt_handler(IRQ0_TIMER, _timer_interrupt_handler);
	g_timer_initialized = true;
}

void _timer_interrupt_handler(interrupt_context_t* ctx) {
	++g_system_ticks;
	scheduler_tick(ctx);
}

uint32_t get_system_tick_count(void) {
	if (!g_timer_initialized) {
		init_system_timer(DEFAULT_TIMER_FREQUENCY);
	}
	return g_system_ticks;
}

void sleep(uint32_t ms) {
    if (!g_timer_initialized) {
        init_system_timer(DEFAULT_TIMER_FREQUENCY);
    }

    uint32_t target = get_system_tick_count() + ms_to_ticks(ms);
    if (target == g_system_ticks) {
        ++target;
    }

    while ((int32_t)(target - get_system_tick_count()) > 0) {
        asm volatile("sti; hlt");   // Allow PIT interrupts + yield CPU
    }
}

