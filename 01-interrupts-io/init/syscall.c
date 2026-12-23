#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#include <init/syscall.h>
#include <init/tty.h>
#include <interrupts.h>
#include <utils.h>

typedef uint32_t (*syscall_func_t)(uint32_t arg1, uint32_t arg2, uint32_t arg3, uint32_t arg4, uint32_t arg5);

uint32_t syscall_read(char* buffer, uint32_t size);
uint32_t syscall_write(const char* buffer, uint32_t size);

static syscall_func_t syscall_table[] = 
{
    (syscall_func_t)syscall_read,   
    (syscall_func_t)syscall_write,  
    NULL,                           
};

#define SYSCALL_TABLE_SIZE (sizeof(syscall_table) / sizeof(syscall_table[0]))

void syscall_handler(interrupt_context_t* ctx) 
{
    uint32_t syscall_num = ctx->eax;
    if (syscall_num>=SYSCALL_TABLE_SIZE||syscall_table[syscall_num] == NULL) 
    {
        ctx->eax=-1; 
        return;
    }
    
    uint32_t arg1 =ctx->ebx;  
    uint32_t arg2=ctx->ecx;   
    uint32_t arg3=ctx->edx;  
    uint32_t arg4=ctx->esi;  
    uint32_t arg5=ctx->edi;  
    
    uint32_t result=syscall_table[syscall_num](arg1, arg2, arg3, arg4, arg5);
    ctx->eax = result;
}

void syscall_init(void) 
{
    register_interrupt_handler(ISR128_SYSCALL, syscall_handler);
}

uint32_t syscall_read(char* buffer, uint32_t size) 
{
    if (buffer==NULL||size==0) 
    {
        return 0;
    }
    terminal_read(buffer,size);
    return strlen(buffer);
}

uint32_t syscall_write(const char* buffer, uint32_t size) 
{
    if (buffer==NULL||size==0) 
    {
        return 0;
    }    
    terminal_write(buffer,size);
    return size;
}


uint32_t read(char* buffer, uint32_t size) 
{
    uint32_t result;
    
    asm volatile (
        "movl %1, %%ebx\n"      // Load buffer address into EBX
        "movl %2, %%ecx\n"      // Load size into ECX
        "movl $0, %%eax\n"      // Load syscall number (SYSCALL_READ = 0) into EAX
        "int $0x80\n"           // Trigger syscall interrupt
        "movl %%eax, %0"        // Store result in result variable
        : "=r" (result)         // Output: result variable
        : "r" (buffer), "r" (size)  // Input: buffer and size
        : "eax", "ebx", "ecx"   // Clobbered registers
    );
    
    return result;
}

uint32_t write(const char* buffer, uint32_t size) 
{
    uint32_t result;
    
    asm volatile (
        "movl %1, %%ebx\n"      
        "movl %2, %%ecx\n"      
        "movl $1, %%eax\n"      
        "int $0x80\n"           
        "movl %%eax, %0"        
        : "=r" (result)         
        : "r" (buffer), "r" (size)  
        : "eax", "ebx", "ecx"  
    );
    
    return result;
}
