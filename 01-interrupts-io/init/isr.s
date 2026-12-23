/*******************************************************************************
 * 
 * @file 	isr.h
 * @author  
 * @brief
 * 
 * The stubs for the first 32 CPU exceptions and interrupts + irqs are declared
 *  here.
 * 
 * These are the standard CPU exceptions and interrupts that are defined by the
 *  x86 architecture. These ISRs will be linked externally via the assembly
 *  implementations.
 * 
 * Note that interrupts 0-31 are reserved for CPU exceptions and interrupts, 
 *  and are not used for user-defined interrupts.
 *  Beyond that, you can define your own interrupts in the range 32-255.
 * 
 * **Exception classification:**
 * - Faults: These exceptions can be handled by the operating system, allowing
 *  		 it to recover. Ret address of the instruction that caused the 
 * 			 fault is pushed onto the stack, instead of the next one.
 * - Traps:  A trap is an exception that is reported immediately following
 * 			 the execution of the trapping instruction. Ret address of the next
 * 			 instruction is pushed.
 * - Aborts: An abort is an exception that does not always report the precise
 * 			 location of the instruction that caused the abort. It is used for
 * 			 unrecoverable errors, such as hardware failures. No return address
 * 			 is pushed onto the stack.
 * 
*******************************************************************************/

KERNEL_CODE_SEGMENT = 0x08      /* Kernel code segment offset in the GDT */
KERNEL_DATA_SEGMENT = 0x10      /* Kernel data segment offset in the GDT */

.extern    interrupt_dispatch   /* Declare the external C handler for ISRs */

/* Interrupt handlers entry points will look something like this:
    .globl isr0
isr0:
    pushl $0 # push dummy error code
    pushl $0 # push interrupt number
    jmp isr_common_handler # jump instead of a call


     */
    .att_syntax prefix
    .section .text
    .code32


/* We then call the macros to put in place handlers for all exceptions. Note
    that the definitions for all 256 entries will be provided on the per
    need basis. */

.macro ISR_NOERR n
    .globl isr\n
isr\n:
    pushl $0           /* dummy error code */
    pushl $\n          /* interrupt number */
    jmp isr_common_handler
.endm    

// -- ADD THE ASSEMBLY ENTRY POINTS HERE FOR THE 32 EXCEPTIONS -- //
.macro ISR_ERR n
    .globl isr\n
isr\n:
    pushl $\n          /* interrupt number; CPU already pushed errcode */
    jmp isr_common_handler
.endm

.macro IRQ n
    .globl irq\n
irq\n:
    pushl $0
    .set vec, (32 + \n)
    pushl $vec
    jmp isr_common_handler
.endm


// CPU exceptions
ISR_NOERR 0     /* #DE Divide Error */
ISR_NOERR 1     /* #DB Debug */
ISR_NOERR 2     /* NMI */
ISR_NOERR 3     /* #BP Breakpoint */
ISR_NOERR 4     /* #OF Overflow */
ISR_NOERR 5     /* #BR BOUND Range Exceeded */
ISR_NOERR 6     /* #UD Invalid Opcode */
ISR_NOERR 7     /* #NM Device Not Available */
ISR_ERR   8     /* #DF Double Fault (errcode) */
ISR_NOERR 9     /* Coprocessor Segment Overrun (reserved) */
ISR_ERR   10    /* #TS Invalid TSS (errcode) */
ISR_ERR   11    /* #NP Segment Not Present (errcode) */
ISR_ERR   12    /* #SS Stack-Segment Fault (errcode) */
ISR_ERR   13    /* #GP General Protection (errcode) */
ISR_ERR   14    /* #PF Page Fault (errcode) */
ISR_NOERR 15    /* reserved */
ISR_NOERR 16    /* #MF x87 FPU Floating-Point Error */
ISR_ERR   17    /* #AC Alignment Check (errcode) */
ISR_NOERR 18    /* #MC Machine Check */
ISR_NOERR 19    /* #XM SIMD Floating-Point Exception */
ISR_NOERR 20    /* #VE Virtualization Exception */
ISR_NOERR 21    /* Control Protection Exception (CET) */


// reserved interrupts from 22 to 31

ISR_NOERR 22    /* reserved */
ISR_NOERR 23    /* reserved */
ISR_NOERR 24    /* reserved */
ISR_NOERR 25    /* reserved */
ISR_NOERR 26    /* reserved */
ISR_NOERR 27    /* reserved */
ISR_NOERR 28    /* reserved */
ISR_NOERR 29    /* reserved */
ISR_ERR   30    /* Security Exception (errcode) */
ISR_NOERR 31    /* reserved */


// The following are the IRQ definitions for the PIC generated interrupts.
// master pic IRQs are from 0 to 7, and slave pic IRQs are from 8 to 15.
IRQ 0     /* 32: PIT timer */
IRQ 1     /* 33: Keyboard */
IRQ 2     /* 34: Cascade */
IRQ 3     /* 35: COM2 */
IRQ 4     /* 36: COM1 */
IRQ 5     /* 37: LPT2 (or sound) */
IRQ 6     /* 38: Floppy */
IRQ 7     /* 39: LPT1 */
IRQ 8     /* 40: CMOS RTC */
IRQ 9     /* 41: CGA/ACPI */
IRQ 10    /* 42: reserved */
IRQ 11    /* 43: reserved */
IRQ 12    /* 44: PS/2 mouse */
IRQ 13    /* 45: FPU */
IRQ 14    /* 46: Primary ATA */
IRQ 15    /* 47: Secondary ATA */

// interrupt 0x80 is used for system calls, so we configure the entry for that.
    .globl isr128
isr128:
    pushl $0
    pushl $128
    jmp isr_common_handler

/**
 * @brief Common ISR handler that saves the state, calls the C handler, 
 *          and restores the state. This function is called by all ISRs to
 *          handle the interrupt. It saves the registers, sets up the segment
 *          registers, calls the C handler (interrupt_dispatch), and restores
 *          the state before returning.
 */

.globl isr_common_handler
.type isr_common_handler, @function
isr_common_handler:
    
    /* 1.save1 the GP registers */
    pushal
    /* in the order: eax, ecx, edx, ebx, old esp, ebp, esi, edi */
    pushl %ds
    pushl %es
    pushl %fs
    pushl %gs

    /* 2. save the data segment register */
    movw $KERNEL_DATA_SEGMENT, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs

    /* 3. Call the C handler for the interrupt dispatching */   
    movl %esp, %eax
    pushl %eax
    call interrupt_dispatch
    addl $4, %esp
    /* clean up the stack and restore the state */

    /* restore the gp registers */
    popl %gs
    popl %fs
    popl %es
    popl %ds
    popal

    /* stack cleanup, must be restored to the state before the ISR. Done because
        the iret instruction expects the previously automatically pushed fields:
        ss, eflags, cs, ip. These are pushed automatically by the CPU when an
        interrupt occurs. */
    addl $8, %esp
    
    /* Return from the interrupt, restoring the flags and segments */
    iret