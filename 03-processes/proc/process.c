#include <proc/process.h>
#include <proc/elf.h>
#include <proc/tss.h>

#include <mem.h>
#include <mm/kheap.h>
#include <mm/vmm.h>

#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include <utils.h>
#include <driver/timer.h>

#define LOG_MOD_NAME 	"PRC"
#define LOG_MOD_ENABLE  0
#include <log.h>

#ifndef PROCESS_PRI_MIN
#define PROCESS_PRI_MIN 0
#define PROCESS_PRI_MAX 10
#define PROCESS_PRI_DEFAULT 5
#endif

#define KERNEL_CODE_SELECTOR 0x08
#define KERNEL_DATA_SELECTOR 0x10

typedef struct {
	thread_t* head;
	thread_t* tail;
} thread_queue_t;

static uint32_t 			next_pid = 1;
static uint32_t 			next_tid = 1;
static bool     			scheduler_ready = false;
static bool                scheduler_initializing = false;

static process_t* 			process_list = NULL;
static process_t  			kernel_process;
static thread_t   			kernel_thread;
static process_t  			idle_process;
static thread_t*  			idle_thread = NULL;

static thread_t*  			current_thread_ptr = NULL;
static process_t* 			current_process_ptr = NULL;
static interrupt_context_t* active_context = NULL;

static thread_queue_t 		ready_queue = { 0 };
static uint32_t            ready_queue_length = 0;
static bool                scheduler_timer_started = false;

static inline uint32_t irq_save(void) {
	uint32_t flags;
	asm volatile("pushf; pop %0" : "=r"(flags));
	cli();
	return flags;
}

static inline void irq_restore(uint32_t flags) {
	asm volatile("push %0; popf" :: "r"(flags));
}

static void save_thread_context(thread_t* thread, interrupt_context_t* context) {
	if (!thread || !thread->trap_frame || !context) {
		return;
	}
	memcpy(thread->trap_frame, context, sizeof(interrupt_context_t));
}

static void load_thread_context(thread_t* thread, interrupt_context_t* context) {
	if (!thread || !thread->trap_frame || !context) {
		return;
	}
	memcpy(context, thread->trap_frame, sizeof(interrupt_context_t));
}

static void ready_enqueue(thread_t* thread) {
	if (!thread || thread->queued || thread->state == STATE_TERMINATED) {
		return;
	}

	thread->queued = true;
	thread->sched_next = NULL;

	if (!ready_queue.head) {
		ready_queue.head = ready_queue.tail = thread;
	} else {
		ready_queue.tail->sched_next = thread;
		ready_queue.tail = thread;
	}
	ready_queue_length++;
}

static thread_t* ready_dequeue(void) {
	while (ready_queue.head) {
		thread_t* node = ready_queue.head;
		ready_queue.head = node->sched_next;
		if (!ready_queue.head) {
			ready_queue.tail = NULL;
		}

		node->sched_next = NULL;
		node->queued = false;
		if (ready_queue_length > 0) {
			ready_queue_length--;
		}

		if (node->state == STATE_TERMINATED) {
			continue;
		}

		return node;
	}

	return NULL;
}

static void ready_remove(thread_t* thread) {
	if (!thread || !thread->queued) {
		return;
	}

	thread_t* prev = NULL;
	thread_t* cur = ready_queue.head;

	while (cur) {
		if (cur == thread) {
			if (prev) {
				prev->sched_next = cur->sched_next;
			} else {
				ready_queue.head = cur->sched_next;
			}

			if (ready_queue.tail == cur) {
				ready_queue.tail = prev;
			}

			cur->sched_next = NULL;
			cur->queued = false;
			if (ready_queue_length > 0) {
				ready_queue_length--;
			}
			return;
		}

		prev = cur;
		cur = cur->sched_next;
	}
}

static void attach_process(process_t* process) {
	if (!process) {
		return;
	}
	process->next = process_list;
	process_list = process;
}

static void detach_process(process_t* process) {
	if (!process) {
		return;
	}

	process_t* prev = NULL;
	process_t* cur  = process_list;

	while (cur) {
		if (cur == process) {
			if (prev) {
				prev->next = cur->next;
			} else {
				process_list = cur->next;
			}
			process->next = NULL;
			return;
		}
		prev = cur;
		cur = cur->next;
	}
}

static void attach_thread(process_t* process, thread_t* thread) {
	if (!process || !thread) {
		return;
	}

	thread->next = process->threads;
	process->threads = thread;

	if (!process->main_thread) {
		process->main_thread = thread;
	}
}

static void detach_thread(process_t* process, thread_t* thread) {
	if (!process || !thread) {
		return;
	}

	thread_t* prev = NULL;
	thread_t* cur  = process->threads;

	while (cur) {
		if (cur == thread) {
			if (prev) {
				prev->next = cur->next;
			} else {
				process->threads = cur->next;
			}
			thread->next = NULL;
			if (process->main_thread == thread) {
				process->main_thread = process->threads;
			}
			return;
		}
		prev = cur;
		cur = cur->next;
	}
}

static void thread_idle_entry(void* arg) {
	(void)arg;
	while (1) {
		asm volatile("hlt");
	}
}

static void thread_trampoline(void) {
	thread_t* self = get_current_thread();
	if (self && self->entry) {
		self->entry(self->arg);
	}

	if (self) {
		self->state = STATE_TERMINATED;
	}

	while (1) {
		asm volatile("hlt");
	}
}

static void init_kernel_thread(void) {
	memset(&kernel_process, 0, sizeof(kernel_process));
	memset(&kernel_thread, 0, sizeof(kernel_thread));

	LOG_DEBUG("scheduler: initializing kernel thread\n");

	kernel_process.pid = 0;
	strncpy(kernel_process.name, "kernel", PROCESS_NAME_MAX - 1);
	kernel_process.priority = PROCESS_PRI_MAX;
	kernel_process.pagedir = vmm_get_current_pagedir();
	kernel_process.main_thread = &kernel_thread;
	kernel_process.threads = &kernel_thread;

	kernel_thread.tid = 0;
	kernel_thread.proc = &kernel_process;
	kernel_thread.state = STATE_RUNNING;
	kernel_thread.time_slice = DEFAULT_TIME_SLICE;
	kernel_thread.kernel_stack = NULL;
	kernel_thread.kernel_stack_size = 0;
	uint32_t esp_snapshot = 0;
	GET_ESP(esp_snapshot);
	kernel_thread.kernel_stack_top = esp_snapshot;
	static interrupt_context_t kernel_thread_context;
	kernel_thread.trap_frame = &kernel_thread_context;
	memset(kernel_thread.trap_frame, 0, sizeof(interrupt_context_t));

	process_list = &kernel_process;
	current_process_ptr = &kernel_process;
	current_thread_ptr = &kernel_thread;
}

static void init_idle_thread(void) {
	memset(&idle_process, 0, sizeof(idle_process));
	idle_process.pid = next_pid++;
	strncpy(idle_process.name, "idle", PROCESS_NAME_MAX - 1);
	idle_process.priority = PROCESS_PRI_MIN;
	idle_process.pagedir = vmm_get_current_pagedir();

	LOG_DEBUG("scheduler: creating idle process pid=%u\n", idle_process.pid);

	idle_thread = thread_create(&idle_process, thread_idle_entry, NULL);
	if (idle_thread) {
		idle_thread->state = STATE_READY;
		LOG_DEBUG("scheduler: idle thread tid=%u ready\n", idle_thread->tid);
	}

	attach_process(&idle_process);
}

void scheduler_init(void) {
	if (scheduler_ready) {
		LOG_DEBUG("scheduler_init: already ready\n");
		return;
	}
	if (scheduler_initializing) {
		LOG_DEBUG("scheduler_init: already initializing\n");
		return;
	}

	scheduler_initializing = true;

	memset(&ready_queue, 0, sizeof(ready_queue));
	init_kernel_thread();

	if (!scheduler_timer_started) {
		LOG_DEBUG("scheduler_init: starting PIT timer\n");
		init_system_timer(100);
		scheduler_timer_started = true;
	}

	init_idle_thread();

	elf_init_filesystem();

	scheduler_ready = true;
	scheduler_initializing = false;
	LOG_DEBUG("scheduler_init: completed\n");
	sti();
}

process_t* get_current_proc(void) {
	return current_process_ptr;
}

thread_t* get_current_thread(void) {
	return current_thread_ptr;
}

static void ensure_scheduler(void) {
	if (!scheduler_ready && !scheduler_initializing) {
		scheduler_init();
	}
}

thread_t* thread_create(process_t* parent_process, void* entry, void* arg) {
	if (!parent_process) {
		LOG_ERROR("thread_create: parent is NULL\n");
		return NULL;
	}

	ensure_scheduler();

	thread_t* thread = malloc(sizeof(thread_t));
	if (!thread) {
		return NULL;
	}
	memset(thread, 0, sizeof(thread_t));

	thread->tid = next_tid++;
	thread->proc = parent_process;
	thread->state = STATE_READY;
	thread->entry = entry;
	thread->arg = arg;
	thread->time_slice = DEFAULT_TIME_SLICE;

	LOG_DEBUG("thread_create: pid=%u tid=%u entry=%p\n",
	          parent_process->pid, thread->tid, entry);

	thread->kernel_stack_size = THREAD_STACK_SIZE;
	thread->kernel_stack = malloc(thread->kernel_stack_size);
	if (!thread->kernel_stack) {
		free(thread);
		return NULL;
	}
	memset(thread->kernel_stack, 0, thread->kernel_stack_size);

	thread->kernel_stack_top = (uintptr_t)(thread->kernel_stack + thread->kernel_stack_size);

	uintptr_t trap_frame_addr = thread->kernel_stack_top - sizeof(interrupt_context_t);
	thread->trap_frame = (interrupt_context_t*)trap_frame_addr;
	memset(thread->trap_frame, 0, sizeof(interrupt_context_t));

	thread->trap_frame->ds = KERNEL_DATA_SELECTOR;
	thread->trap_frame->cs = KERNEL_CODE_SELECTOR;
	thread->trap_frame->ss = KERNEL_DATA_SELECTOR;

	thread->trap_frame->eip = entry ? (uint32_t)entry : (uint32_t)thread_trampoline;
	thread->trap_frame->eflags = 0x202;
	/* Keep the reserved trap frame area at the top of the stack untouched while the thread runs. */
	thread->trap_frame->esp = trap_frame_addr;
	thread->trap_frame->ebp = trap_frame_addr;
	thread->trap_frame->useresp = trap_frame_addr;

	thread->kernel_stack_top = trap_frame_addr;

	attach_thread(parent_process, thread);

	return thread;
}

int32_t thread_destroy(thread_t* thread) {
	if (!thread || thread == &kernel_thread || thread == idle_thread || thread == current_thread_ptr) {
		LOG_ERROR("thread_destroy: invalid target tid=%u\n", thread ? thread->tid : 0);
		return -1;
	}

	uint32_t flags = irq_save();

	if (thread->state == STATE_READY && thread->queued) {
		ready_remove(thread);
	}

	thread->state = STATE_TERMINATED;
	detach_thread(thread->proc, thread);

	if (thread->kernel_stack) {
		free(thread->kernel_stack);
		thread->kernel_stack = NULL;
	}

	free(thread);
	irq_restore(flags);

	return 0;
}

void scheduler_post(thread_t* thread) {
	if (!thread || thread->state == STATE_TERMINATED) {
		LOG_ERROR("scheduler_post: rejected thread tid=%u\n", thread ? thread->tid : 0);
		return;
	}

	uint32_t flags = irq_save();

	if (thread->state == STATE_BLOCKED || thread->state == STATE_READY) {
		thread->state = STATE_READY;
		thread->time_slice = DEFAULT_TIME_SLICE;
		ready_enqueue(thread);
		LOG_DEBUG("scheduler_post: queued tid=%u\n", thread->tid);
	}

	irq_restore(flags);
}

static thread_t* select_next_thread(void) {
	thread_t* candidate = ready_dequeue();
	if (!candidate) {
		return idle_thread;
	}
	return candidate;
}


void process_create(process_t* process, const char* name, int32_t priority) {
	if (!process) {
		LOG_ERROR("process_create: NULL process pointer\n");
		return;
	}

	ensure_scheduler();

	memset(process, 0, sizeof(process_t));
	process->pid = next_pid++;
	process->priority = priority;
	process->status = 0;

	if (name) {
		strncpy(process->name, name, PROCESS_NAME_MAX - 1);
	} else {
		strncpy(process->name, "proc", PROCESS_NAME_MAX - 1);
	}

	process->pagedir = vmm_create_address_space();
	if (!process->pagedir) {
		LOG_ERROR("process_create: failed to allocate page directory\n");
		process->pagedir = vmm_get_current_pagedir();
	}

	thread_t* main_thread = thread_create(process, NULL, NULL);
	process->main_thread = main_thread;

	LOG_DEBUG("process_create: pid=%u name=%s main_tid=%u\n",
	          process->pid, process->name, main_thread ? main_thread->tid : 0);

	attach_process(process);
}

void process_destroy(process_t* process) {
	if (!process) {
		LOG_ERROR("process_destroy: NULL process pointer\n");
		return;
	}

	uint32_t flags = irq_save();

	thread_t* thread = process->threads;
	while (thread) {
		thread_t* next = thread->next;
		if (thread != &kernel_thread && thread != idle_thread) {
			thread_destroy(thread);
		}
		thread = next;
	}

	process->threads = NULL;
	process->main_thread = NULL;

	if (process->pagedir &&
	    process->pagedir != vmm_get_current_pagedir()) {
		free(process->pagedir);
		process->pagedir = NULL;
	}

	detach_process(process);
	irq_restore(flags);
	LOG_DEBUG("process_destroy: pid=%u complete\n", process->pid);
}

thread_t* _get_main_thread(process_t* process) {
	return process ? process->main_thread : NULL;
}

process_t* process_find_by_pid(uint32_t pid) {
	process_t* cur = process_list;
	while (cur) {
		if (cur->pid == pid) {
			return cur;
		}
		cur = cur->next;
	}
	return NULL;
}

void process_exit(process_t* process, int32_t status) {
	if (!process) {
		return;
	}

	process->status = status;

	thread_t* thread = process->threads;
	while (thread) {
		thread->state = STATE_TERMINATED;
		ready_remove(thread);
		thread = thread->next;
	}

	if (process == current_process_ptr) {
		current_thread_ptr->state = STATE_TERMINATED;
	}
}

int32_t process_spawn(const char* filename) {
	if (!filename) {
		LOG_ERROR("process_spawn: filename NULL\n");
		return -1;
	}

	process_t* process = malloc(sizeof(process_t));
	if (!process) {
		return -1;
	}

	process_create(process, filename, PROCESS_PRI_DEFAULT);

	void* entry = NULL;
	if (elf_load(filename, process->pagedir, &entry) != 0) {
		LOG_ERROR("process_spawn: elf_load failed for %s\n", filename);
		process_destroy(process);
		free(process);
		return -1;
	}

	thread_t* main_thread = process->main_thread;
	if (main_thread && entry) {
		main_thread->entry = (void(*)(void*))entry;
		main_thread->arg = NULL;
	}

	scheduler_post(main_thread);
	LOG_DEBUG("process_spawn: pid=%u entry=%p\n", process->pid, entry);

	return (int32_t)process->pid;
}

int32_t process_fork(void) {
	if (!current_process_ptr || !current_thread_ptr) {
		LOG_ERROR("process_fork: no current process/thread\n");
		return -1;
	}

	process_t* child = malloc(sizeof(process_t));
	if (!child) {
		LOG_ERROR("process_fork: malloc failed\n");
		return -1;
	}

	process_create(child, current_process_ptr->name, current_process_ptr->priority);

	pagedir_t* cloned = vmm_clone_pagedir();
	if (!cloned) {
		LOG_ERROR("process_fork: clone pagedir failed\n");
		process_destroy(child);
		free(child);
		return -1;
	}

	child->pagedir = cloned;

	thread_t* child_thread = thread_create(child, NULL, current_thread_ptr->arg);
	if (!child_thread) {
		LOG_ERROR("process_fork: thread_create failed\n");
		process_destroy(child);
		free(child);
		return -1;
	}

	if (current_thread_ptr->trap_frame && child_thread->trap_frame) {
		memcpy(child_thread->trap_frame, current_thread_ptr->trap_frame, sizeof(interrupt_context_t));
		child_thread->trap_frame->eax = 0;
	}

	scheduler_post(child_thread);
	LOG_DEBUG("process_fork: parent=%u child=%u\n",
	          current_process_ptr->pid, child->pid);

	return (int32_t)child->pid;
}
void scheduler_switch(thread_t* next_thread, interrupt_context_t* context) {
	if (!next_thread || !context) {
		LOG_ERROR("scheduler_switch: invalid params\n");
		return;
	}

	load_thread_context(next_thread, context);

	current_thread_ptr = next_thread;
	current_process_ptr = next_thread->proc;
	next_thread->state = STATE_RUNNING;
	next_thread->time_slice = DEFAULT_TIME_SLICE;

	LOG_DEBUG("scheduler_switch: switching to pid=%u tid=%u\n",
	          next_thread->proc ? next_thread->proc->pid : 0, next_thread->tid);

	if (next_thread->kernel_stack_top) {
		tss_update_esp0((uint32_t)next_thread->kernel_stack_top);
	}
}

void scheduler_tick(interrupt_context_t* context) {
	if (!scheduler_ready || !context) {
		return;
	}

	LOG_DEBUG("scheduler_tick: current tid=%u ts=%u ready_head=%u\n",
	          current_thread_ptr ? current_thread_ptr->tid : 0,
	          current_thread_ptr ? current_thread_ptr->time_slice : 0,
	          ready_queue.head ? ready_queue.head->tid : 0);

	active_context = context;

	if (current_thread_ptr) {
		save_thread_context(current_thread_ptr, context);
	}

	if (!current_thread_ptr) {
		return;
	}

	if (current_thread_ptr->state == STATE_RUNNING &&
	    current_thread_ptr != idle_thread &&
	    current_thread_ptr->time_slice > 0) {
		current_thread_ptr->time_slice--;
	}

	bool has_ready = (ready_queue.head != NULL);
	bool needs_switch = false;

	if (current_thread_ptr == idle_thread) {
		if (has_ready) {
			current_thread_ptr->state = STATE_READY;
			needs_switch = true;
		} else {
			current_thread_ptr->time_slice = DEFAULT_TIME_SLICE;
		}
	} else {
		if (current_thread_ptr->state == STATE_TERMINATED ||
		    current_thread_ptr->state == STATE_BLOCKED) {
			needs_switch = true;
		} else if (current_thread_ptr->time_slice == 0 && has_ready) {
			current_thread_ptr->state = STATE_READY;
			ready_enqueue(current_thread_ptr);
			needs_switch = true;
		} else if (current_thread_ptr->time_slice == 0 && !has_ready) {
			current_thread_ptr->time_slice = DEFAULT_TIME_SLICE;
		}
	}

	thread_t* next = current_thread_ptr;

	if (needs_switch) {
		thread_t* candidate = select_next_thread();
		if (candidate) {
			next = candidate;
		} else {
			next = idle_thread;
		}
	}

	if (next && next != current_thread_ptr) {
		scheduler_switch(next, context);
	}
}
