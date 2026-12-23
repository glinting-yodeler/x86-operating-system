#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include <init/shell.h>
#include <init/tty.h>
#include <init/syscall.h>
#include <driver/vga.h>

static void cmd_help(int argc, char** argv);
static void cmd_echo(int argc, char** argv);
static void cmd_clear(int argc, char** argv);
static void cmd_color(int argc, char** argv);
static void cmd_bgcolor(int argc, char** argv);
static void cmd_repeat(int argc, char** argv);
static void cmd_exit(int argc, char** argv);

static const shell_command_t commands[] = 
{
    {"help",cmd_help,"Display available commands and their descriptions"},
    {"echo",cmd_echo,"Display the provided text arguments"},
    {"clear",cmd_clear,"Clear the entire screen and reset cursor to top-left"},
    {"color",cmd_color,"Change text color (red, green, blue, white, etc.)"},
    {"bgcolor",cmd_bgcolor,"Change background color using color names"},
    {"repeat",cmd_repeat,"Display the specified text n times"},
    {"exit",cmd_exit,"Exit the shell gracefully"},
    {NULL, NULL, NULL}  
};

static enum vga_color name_to_color(const char* name) 
{
    if (strcmp(name, "black") == 0) return VGA_COLOR_BLACK;
    if (strcmp(name, "blue") == 0) return VGA_COLOR_BLUE;
    if (strcmp(name, "green") == 0) return VGA_COLOR_GREEN;
    if (strcmp(name, "cyan") == 0) return VGA_COLOR_CYAN;
    if (strcmp(name, "red") == 0) return VGA_COLOR_RED;
    if (strcmp(name, "magenta") == 0) return VGA_COLOR_MAGENTA;
    if (strcmp(name, "brown") == 0) return VGA_COLOR_BROWN;
    if (strcmp(name, "light_grey") == 0) return VGA_COLOR_LIGHT_GREY;
    if (strcmp(name, "dark_grey") == 0) return VGA_COLOR_DARK_GREY;
    if (strcmp(name, "light_blue") == 0) return VGA_COLOR_LIGHT_BLUE;
    if (strcmp(name, "light_green") == 0) return VGA_COLOR_LIGHT_GREEN;
    if (strcmp(name, "light_cyan") == 0) return VGA_COLOR_LIGHT_CYAN;
    if (strcmp(name, "light_red") == 0) return VGA_COLOR_LIGHT_RED;
    if (strcmp(name, "light_magenta") == 0) return VGA_COLOR_LIGHT_MAGENTA;
    if (strcmp(name, "light_brown") == 0) return VGA_COLOR_LIGHT_BROWN;
    if (strcmp(name, "white") == 0) return VGA_COLOR_WHITE;
    return VGA_COLOR_WHITE; 
}

static int parse_args(char* cmd_line, char** argv) 
{
    int argc=0;
    char* token=strtok(cmd_line, " \t\n\r");
    
    while (token!=NULL && argc<SHELL_MAX_ARGS) 
    {
        argv[argc]=token;
        argc=argc+1;
        token =strtok(NULL, " \t\n\r");
    }
    
    argv[argc]=NULL; 
    return argc;
}

void shell(void) 
{
    char cmd_line[SHELL_MAX_CMD_LEN];
    terminal_clear_scr();
    write("Welcome to the Kernel Shell!\n", 29);
    write("Type 'help' for available commands.\n\n", 37);
    
    while (true) 
    {
        write(SHELL_PROMPT, strlen(SHELL_PROMPT));
        terminal_read(cmd_line, sizeof(cmd_line));
        if (strlen(cmd_line) == 0) 
        {
            continue;
        }
        
        run_cmd(cmd_line);
    }
}

void run_cmd(char* cmd_line) 
{
    char* argv[SHELL_MAX_ARGS];
    int argc=parse_args(cmd_line, argv);
    
    if (argc==0) 
    {
        return;
    }
    
    for (int i=0; commands[i].name!=NULL;i++) 
    {
        if (strcmp(argv[0], commands[i].name)==0) 
        {
            commands[i].handler(argc, argv);
            return;
        }
    }
    
    char error_msg[256];
    strcpy(error_msg,"Unknown command: ");
    strcat(error_msg,argv[0]);
    strcat(error_msg,"\nType 'help' for available commands.\n");
    write(error_msg,strlen(error_msg));
}

static void cmd_help(int argc, char** argv) 
{
    (void)argc; (void)argv; 
    write("commands:\n", 20);
    write("==================\n", 20);
    
    for (int i=0;commands[i].name != NULL;i++) 
    {
        char help_line[256];
        strcpy(help_line,commands[i].name);
        strcat(help_line," - ");
        strcat(help_line,commands[i].description);
        strcat(help_line,"\n");
        write(help_line,strlen(help_line));
    }
}

static void cmd_echo(int argc, char** argv) 
{
    if (argc<2) 
    {
        write("Usage: echo [text]\n", 18);
        return;
    }
    
    for (int i=1;i<argc;i++) 
    {
        write(argv[i],strlen(argv[i]));
        if (i<argc-1) 
        {
            write(" ", 1);
        }
    }
    write("\n", 1);
}
static void cmd_clear(int argc, char** argv) 
{
    (void)argc;
    (void)argv; 
    terminal_clear_scr();
}
static void cmd_color(int argc, char** argv) 
{
    if (argc != 2) 
    {
        write("Usage: color [name]\n", 19);
        write("Available colors: black, blue, green, cyan, red, magenta, brown,\n", 65);
        write("light_grey, dark_grey, light_blue, light_green,\n", 65);
        write("light_cyan, light_red, light_magenta, light_brown, white\n", 67);
        return;
    }
    
    enum vga_color color = name_to_color(argv[1]);
    terminal_setcolor((uint8_t)color);
    char msg[256];
    strcpy(msg,"Text color changed to ");
    strcat(msg,argv[1]);
    strcat(msg,"\n");
    write(msg,strlen(msg));
}
static void cmd_bgcolor(int argc, char** argv) 
{
    if (argc!=2) 
    {
        write("Usage: bgcolor [name]\n",21);
        write("Available colors: black, blue, green, cyan, red, magenta, brown,\n", 65);
        write("light_grey, dark_grey, light_blue, light_green,\n", 65);
        write("light_cyan, light_red, light_magenta, light_brown, white\n", 67);
        return;
    }
    
    enum vga_color color=name_to_color(argv[1]);
    terminal_setbg_color((uint8_t)color);
    char msg[256];
    strcpy(msg,"Background color changed to ");
    strcat(msg,argv[1]);
    strcat(msg,"\n");
    write(msg,strlen(msg));
}

static void cmd_repeat(int argc, char** argv) 
{
    if (argc<3) 
    {
        write("Usage: repeat [n] [text]\n", 24);
        return;
    }

    int count=0;
    for (int i=0;argv[1][i]!='\0';i++) 
    {
        char c=argv[1][i];
        if (c<'0'||c>'9') 
        
        {
            write("Error: Invalid number\n", 22);
            return;
        }
        count=count*10+(c-'0');
        if (count>10000) 
        { 
            write("Error: Count too large\n", 23);
            return;
        }
    }
    if (count <= 0) 
    {
        write("Error: Count must be >= 1\n", 26);
        return;
    }
    for (int r=0;r < count; r++) 
    {
        if (r >0) write(" ", 1); 
        for (int j = 2; j < argc; j++) 
        {
            write(argv[j], strlen(argv[j]));
            if (j < argc - 1) write(" ", 1); 
        }
    }
    write("\n", 1);
}

static void cmd_exit(int argc, char** argv) 
{
    (void)argc;
    (void)argv; 
    write("Goodbye!\n", 9);
    asm volatile ("cli; hlt");
}
