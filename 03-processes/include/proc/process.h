#ifndef _PROC_PROCESS_H
#define _PROC_PROCESS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include <interrupts.h>
#include <mm/vmm.h>

#define PROCESS_NAME_MAX   32
#define THREAD_STACK_SIZE  4096
#define DEFAULT_TIME_SLICE 5

typedef struct thread thread_t;
typedef struct process process_t;

typedef enum {
	STATE_READY = 0,
	STATE_RUNNING,
	STATE_BLOCKED,
	STATE_TERMINATED
} thread_state_t;

struct process {
	uint32_t     pid;
	char         name[PROCESS_NAME_MAX];
	int32_t      priority;
	int32_t      status;
	pagedir_t*   pagedir;
	thread_t*    main_thread;
	thread_t*    threads;
	process_t*   next;
};

struct thread {
	uint32_t             tid;
	thread_state_t       state;
	process_t*           proc;
	interrupt_context_t* trap_frame;
	void               (*entry)(void*);
	void*                arg;
	uint8_t*             kernel_stack;
	size_t               kernel_stack_size;
	uintptr_t            kernel_stack_top;
	uint32_t             time_slice;
	bool                 queued;
	thread_t*            next;
	thread_t*            sched_next;
};

void        process_create(process_t* process, const char* name, int32_t priority);
void        process_destroy(process_t* process);
int32_t     process_spawn(const char* filename);
int32_t     process_fork(void);
process_t*  process_find_by_pid(uint32_t pid);
void        process_exit(process_t* process, int32_t status);
thread_t*   _get_main_thread(process_t* process);

thread_t*   thread_create(process_t* parent_process, void* entry, void* arg);
int32_t     thread_destroy(thread_t* thread);

void        scheduler_init(void);
void        scheduler_tick(interrupt_context_t* context);
void        scheduler_switch(thread_t* next_thread, interrupt_context_t* context);
void        scheduler_post(thread_t* thread);
process_t*  get_current_proc(void);
thread_t*   get_current_thread(void);

#endif /* _PROC_PROCESS_H */
