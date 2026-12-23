#include <stddef.h>
#include <stdint.h>
#include <interrupts.h>
#include <init/idt.h>
#include <driver/pic.h>
#include <utils.h>



void idt_set_gate(uint8_t vec, uint32_t handler, uint16_t selector, uint8_t type_attr);
void idt_init_blank(void);

// exception 1->31
extern void isr0();
extern void isr1();  
extern void isr2();  
extern void isr3();
extern void isr4();  
extern void isr5();  
extern void isr6();  
extern void isr7();
extern void isr8();  
extern void isr9();  
extern void isr10(); 
extern void isr11();
extern void isr12(); 
extern void isr13(); 
extern void isr14(); 
extern void isr15();
extern void isr16(); 
extern void isr17(); 
extern void isr18(); 
extern void isr19();
extern void isr20(); 
extern void isr21(); 
extern void isr22(); 
extern void isr23();
extern void isr24(); 
extern void isr25(); 
extern void isr26(); 
extern void isr27();
extern void isr28(); 
extern void isr29(); 
extern void isr30(); 
extern void isr31();

//IRQs 32->47
extern void irq0();  
extern void irq1();  
extern void irq2();  
extern void irq3();
extern void irq4();  
extern void irq5();  
extern void irq6();  
extern void irq7();
extern void irq8();  
extern void irq9();  
extern void irq10(); 
extern void irq11();
extern void irq12(); 
extern void irq13(); 
extern void irq14(); 
extern void irq15();

/* Syscall 0x80 */
extern void isr128();

//interupt handler registry
static interrupt_service_t s_handlers[256];

static inline void set_gate(uint8_t vec, void* fn, uint8_t attr) 
{
    idt_set_gate(vec, (uint32_t)fn, 0x08, attr);
}

int register_interrupt_handler(uint8_t vec, interrupt_service_t h) 
{
    if (vec>=256)
    {
        return -1;
    }
    s_handlers[vec] = h;
    return 0;
}

int unregister_interrupt_handler(uint8_t vec) 
{
    if (vec>=256)
    {
        return -1;
    }
    s_handlers[vec]=NULL;
    return 0;
}

interrupt_service_t get_interrupt_handler(uint8_t vec) 
{
    if (vec>=256) 
    {
        return NULL;
    }
    return s_handlers[vec];
}

void interrupt_dispatch(interrupt_context_t* ctx) 
{
    interrupt_service_t h; 
    if (ctx->int_no <256) 
    {
        h=s_handlers[ctx->int_no];
    } else 
    {
        h=NULL;
    }
    if (h) 
    {
        h(ctx); 
    }
    if (ctx->int_no>=32 &&ctx->int_no<=47) 
    {
        pic_send_eoi((uint8_t)ctx->int_no);
    }
}


void setup_x86_interrupts(void) 
{
    cli();
    pic_init(0x20,0x28);
    idt_init_blank();
    set_gate(0,  isr0,  0x8E);  
    set_gate(1,  isr1,  0x8E);
    set_gate(2,  isr2,  0x8E);  
    set_gate(3,  isr3,  0x8E);
    set_gate(4,  isr4,  0x8E);  
    set_gate(5,  isr5,  0x8E);
    set_gate(6,  isr6,  0x8E);  
    set_gate(7,  isr7,  0x8E);
    set_gate(8,  isr8,  0x8E);  
    set_gate(9,  isr9,  0x8E);
    set_gate(10, isr10, 0x8E);  
    set_gate(11, isr11, 0x8E);
    set_gate(12, isr12, 0x8E);  
    set_gate(13, isr13, 0x8E);
    set_gate(14, isr14, 0x8E);  
    set_gate(15, isr15, 0x8E);
    set_gate(16, isr16, 0x8E);  
    set_gate(17, isr17, 0x8E);
    set_gate(18, isr18, 0x8E);  
    set_gate(19, isr19, 0x8E);
    set_gate(20, isr20, 0x8E);  
    set_gate(21, isr21, 0x8E);
    set_gate(22, isr22, 0x8E);  
    set_gate(23, isr23, 0x8E);
    set_gate(24, isr24, 0x8E);  
    set_gate(25, isr25, 0x8E);
    set_gate(26, isr26, 0x8E);  
    set_gate(27, isr27, 0x8E);
    set_gate(28, isr28, 0x8E);  
    set_gate(29, isr29, 0x8E);
    set_gate(30, isr30, 0x8E);  
    set_gate(31, isr31, 0x8E);

    set_gate(32, irq0,  0x8E);  
    set_gate(33, irq1,  0x8E);
    set_gate(34, irq2,  0x8E);  
    set_gate(35, irq3,  0x8E);
    set_gate(36, irq4,  0x8E);  
    set_gate(37, irq5,  0x8E);
    set_gate(38, irq6,  0x8E);  
    set_gate(39, irq7,  0x8E);
    set_gate(40, irq8,  0x8E);  
    set_gate(41, irq9,  0x8E);
    set_gate(42, irq10, 0x8E);  
    set_gate(43, irq11, 0x8E);
    set_gate(44, irq12, 0x8E);  
    set_gate(45, irq13, 0x8E);
    set_gate(46, irq14, 0x8E);  
    set_gate(47, irq15,  0x8E);

    set_gate(ISR128_SYSCALL, isr128, 0xEE);

    sti();
}