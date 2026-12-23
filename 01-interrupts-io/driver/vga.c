#include <driver/vga.h>
#include <utils.h>

static inline int boundary_check(uint8_t x, uint8_t y) 
{
    if (x<VGA_WIDTH&&y<VGA_HEIGHT) 
    {
        return 1;
    } 
    else 
    {
        return 0;
    }
}

uint8_t vga_entry_color(enum vga_color fg, enum vga_color bg)
{
    uint8_t upper_half=bg << 4;      
    uint8_t lower_half=fg & 0x0F;    
    return (upper_half|lower_half);  

}

vga_entry_t vga_entry(unsigned char uc, uint8_t color)
{
    return (vga_entry_t)uc | ((vga_entry_t)color << 8);
}

void vga_move_cursor_to(uint8_t x, uint8_t y)
{
    if (!boundary_check(x, y))
    {
        return;
    } 
    uint16_t pos =(uint16_t)(y*VGA_WIDTH+x);
    outb(VGA_HARDWARE_CURSOR_CMD_SETHIGH,VGA_CRTC_INDEX_PORT);
    outb((uint8_t)(pos >> 8),VGA_CRTC_DATA_PORT);
    outb(VGA_HARDWARE_CURSOR_CMD_SETLOW,VGA_CRTC_INDEX_PORT);
    outb((uint8_t)(pos & 0xFF),VGA_CRTC_DATA_PORT);
}

void vga_putentry_at(vga_entry_t entry, uint8_t x, uint8_t y)
{
    if (!boundary_check(x, y)) 
    {
        return;
    } 
    uint16_t i =(uint16_t)(y*VGA_WIDTH+x);
    volatile vga_entry_t *buffer=(volatile vga_entry_t*)VGA_ADDRESS; 
    buffer[i]=entry;
}

vga_entry_t* vga_get_screen_buffer(void)
{
    return (vga_entry_t*)VGA_ADDRESS;
}
