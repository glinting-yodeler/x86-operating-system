#include <stdint.h>
#include <string.h>
#include <init/idt.h>

#define IDT_ENTRIES 256

static idt_entry_t idt[IDT_ENTRIES];
static idt_ptr_t idtp;

static inline void lidt(const idt_ptr_t* p)
{
    __asm__ volatile ("lidt (%0)" :: "r"(p) : "memory");
}

void idt_set_gate(uint8_t vec, uint32_t handler, uint16_t selector, uint8_t type_attr)
{
    idt_entry_t* e=&idt[vec];
    e->offset_low =(uint16_t)(handler&0xFFFF);
    e->selector=selector;
    e->zero=0;
    e->type_attr=type_attr;
    e->offset_high=(uint16_t)((handler>>16)&0xFFFF);
}
void idt_init_blank(void)
{
    memset(idt,0,sizeof(idt));
    idtp.limit=(uint16_t)(sizeof(idt)-1);
    idtp.base =(uint32_t)&idt[0];

    lidt(&idtp);
}