#ifndef _SYSCALL_H
#define _SYSCALL_H
//*****************************************************************************
//*
//*  @file		syscall.h
//*  @author    Abdul Rafay (abdul.rafay@lums.edu.pk)
//*  @brief		System call interface header file
//*  @version	
//*
//****************************************************************************/
//-----------------------------------------------------------------------------
// 		REQUIRED HEADERS
//-----------------------------------------------------------------------------

#include <stddef.h>

//-----------------------------------------------------------------------------
// 		INTERFACE DEFINES/TYPES
//-----------------------------------------------------------------------------

//! enum to define syscall numbers
typedef enum {

	SYSCALL_READ = 0,   //? syscall number for read
	SYSCALL_WRITE,      //? syscall number for write
	SYSCALL_FORK,       //? syscall number for fork
	
} syscall_nr;

//! Macros to declare syscall functions, with 0 to 5 params
#define _DECL_SYSCALL_P0(fn) int fn ();
#define _DECL_SYSCALL_P1(fn, p1) int fn (p1);
#define _DECL_SYSCALL_P2(fn, p1, p2) int fn (p1, p2);
#define _DECL_SYSCALL_P3(fn, p1, p2, p3) int fn (p1, p2, p3);
#define _DECL_SYSCALL_P4(fn, p1, p2, p3, p4) int fn (p1, p2, p3, p4);
#define _DECL_SYSCALL_P5(fn, p1, p2, p3, p4, p5) int fn (p1, p2, p3, p4, p5);

/* The function switches the current system privilege level to PL3
	(effectively our userland)The switch happens interestingly by executing
	the iret instruction in a controlled way. iret expects the stack to have
	the following: ss, esp, eflags, cs, eip. we provide these values on the
	stack, along with the RPL 3. (causes the switch)eip should be the next 
	line after the iret instruction, which is why we use a label `1`.
	CAUTION: interrupts are disabled at the start, must be renabled in the 
	userland manually (sti causes fault) */

#define SWITCH_TO_USER() \
	asm volatile ( \
		"cli; \
		movw $0x23, %ax; 	/* user mode DS with RPL3 */ 	\
		movw %ax, %ds; \
		movw %ax, %es; \
		movw %ax, %fs; \
		movw %ax, %gs; \
		\
		movl %esp, %eax; \
		pushl $0x23; 	    /* user mode SS with RPL3 */ \
		pushl %eax; \
		pushf; \
		pop %eax; 			/* enable interrupts manually */ 	\
		or $0x200, %eax;	/* by setting the IF in eflags */ 	\
		push %eax; \
		pushl $0x1b; 		/* user mode CS with RPL3 */ \
		push $1f; 			/* label 1: would be the IP to load */\
		\
		iret; \
		1: \
		")

//-----------------------------------------------------------------------------
// 		INTERFACE DATA STRUCTURES
//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------
// 		INTERFACE FUNCTION PROTOTYPES
//-----------------------------------------------------------------------------

//! declaration of syscall functions
_DECL_SYSCALL_P2(read, char*, size_t);
_DECL_SYSCALL_P2(write, const char*, size_t);

//! initialize system call interface and make it available
void syscall_init();

//*****************************************************************************
//**
//** 	END _[filename]
//**
//*****************************************************************************
#endif //! _SYSCALL_H
