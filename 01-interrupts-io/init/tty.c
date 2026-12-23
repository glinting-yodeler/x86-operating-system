#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#include <init/tty.h>
#include <driver/vga.h>
#include <driver/keyboard.h>
#include <utils.h>

static uint8_t terminal_cursor_x=0;
static uint8_t terminal_cursor_y=0;
static uint8_t terminal_color=TTY_DEFAULT_COLOR;

#define TERMINAL_INPUT_BUFFER_SIZE 256
static char terminal_input_buffer[TERMINAL_INPUT_BUFFER_SIZE];
static uint32_t terminal_input_pos=0;

static void terminal_scroll(void) 
{
    vga_entry_t* screen=vga_get_screen_buffer();
    
    for (uint8_t y=0; y < VGA_HEIGHT - 1; y++) 
    {
        for (uint8_t x=0;x<VGA_WIDTH;x++) 
        {
            screen[y*VGA_WIDTH+x]=screen[(y+1)*VGA_WIDTH+x];
        }
    }
    
    for (uint8_t x=0;x<VGA_WIDTH;x++) 
    {
        screen[(VGA_HEIGHT-1)*VGA_WIDTH+x]=vga_entry(' ', terminal_color);
    }
}
static void terminal_update_cursor(void) 
{
    vga_move_cursor_to(terminal_cursor_x, terminal_cursor_y);
}

static void terminal_advance_cursor(void) 
{
    terminal_cursor_x++;
    
    if (terminal_cursor_x>=VGA_WIDTH) 
    {
        terminal_cursor_x=0;
        terminal_cursor_y=terminal_cursor_y+1;
        
        if (terminal_cursor_y >= VGA_HEIGHT) 
        {
            terminal_scroll();
            terminal_cursor_y = VGA_HEIGHT - 1;
        }
    }
    
    terminal_update_cursor();
}

void tty_init(void) 
{
    terminal_stdin_init();
    terminal_stdout_init();
}

void terminal_stdout_init(void) 
{
    terminal_cursor_x=0;
    terminal_cursor_y=0;
    terminal_color=TTY_DEFAULT_COLOR;
    terminal_clear_scr();
}

void terminal_stdin_init(void) 
{
    terminal_input_pos = 0;
    memset(terminal_input_buffer,0,TERMINAL_INPUT_BUFFER_SIZE);
}

void terminal_clear_scr(void) 
{
    vga_entry_t* screen=vga_get_screen_buffer();
    
    for (uint32_t i = 0; i < VGA_SIZE; i++) 
    {
        screen[i] = vga_entry(' ', terminal_color);
    }
    
    terminal_cursor_x = 0;
    terminal_cursor_y = 0;
    terminal_update_cursor();
}

void terminal_move_cursor(uint8_t x, uint8_t y) 
{
    if (x < VGA_WIDTH && y < VGA_HEIGHT) 
    {
        terminal_cursor_x = x;
        terminal_cursor_y = y;
        terminal_update_cursor();
    }
}

void terminal_setcolor(uint8_t color) 
{
    terminal_color = color;
}

void terminal_settext_color(uint8_t color) 
{
    uint8_t bg_color = (terminal_color >> 4)&0x0F;
    terminal_color = vga_entry_color((enum vga_color)color, (enum vga_color)bg_color);
}

void terminal_setbg_color(uint8_t color) 
{
    uint8_t fg_color = terminal_color & 0x0F;
    terminal_color = vga_entry_color((enum vga_color)fg_color, (enum vga_color)color);
}

void terminal_reset_color(void) 
{
    terminal_color = TTY_DEFAULT_COLOR;
}

uint8_t terminal_get_colour(void) 
{
    return terminal_color;
}

void terminal_putc(char c) 
{
    if (c == '\n') 
    {  
        terminal_cursor_x = 0;
        terminal_cursor_y++;
        if (terminal_cursor_y >= VGA_HEIGHT) 
        {
            terminal_scroll();
            terminal_cursor_y = VGA_HEIGHT - 1;
        }
    }
    else if (c == '\r') 
    {  
        terminal_cursor_x = 0;
    }
    else if (c == '\b') 
    {
        if (terminal_cursor_x > 0) 
        {
            terminal_cursor_x--;
            vga_putentry_at(vga_entry(' ', terminal_color), terminal_cursor_x, terminal_cursor_y);
        }
    }
    else if (c == '\t') 
    {  
        for (int i = 0; i < 4; i++) 
        {
            terminal_putc(' ');
        }
        return;  
    }
    else 
    {    
        vga_putentry_at(vga_entry(c, terminal_color), terminal_cursor_x, terminal_cursor_y);
        terminal_advance_cursor();
    }
    
    terminal_update_cursor();
}


void terminal_write(const char* data, uint32_t size) 
{
    for (uint32_t i = 0; i < size; i++) 
    {
        terminal_putc(data[i]);
    }
}

void terminal_writestring(const char* data) 
{
    terminal_write(data, strlen(data));
}

char terminal_getc(void) 
{
    KBD_ENTRY entry;
    
    do 
    {
        entry = kbd_getlastkey_buf();
    } 
    while (entry.keycode == KEY_UNKNOWN || entry.ascii == 0);
    
    return entry.ascii;
}

void terminal_read(char* buffer, uint32_t size) 
{
    uint32_t pos = 0;
    char c;
    memset(buffer, 0, size);

    while (pos < size - 1) 
    {
        c = terminal_getc();
        
        if (c == '\r' || c == '\n') 
        {  // Handle enter key (carriage return or newline)
            terminal_putc('\n');
            buffer[pos] = '\0';
            return;
        }
        else if (c == '\b') 
        {  // Handle backspace
            if (pos > 0) {
                pos--;
                buffer[pos] = '\0';
                terminal_putc('\b');
                terminal_putc(' ');
                terminal_putc('\b');
            }
        }
        else 
        {  // Handle other printable characters
            if (c >= 32 && c <= 126) 
            {  
                buffer[pos] = c;
                pos++;
                terminal_putc(c);  
            }
        }
    }

    buffer[size - 1] = '\0';  // Null-terminate the buffer
}
