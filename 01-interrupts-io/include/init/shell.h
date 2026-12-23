
#ifndef _SHELL_H
#define _SHELL_H
/*******************************************************************************
 *
 *  @file		shell.h
 *  @author
 *  @brief		Interactive shell interface header file
 *  @version	0.1
 *
*******************************************************************************/

//-----------------------------------------------------------------------------
// 		REQUIRED HEADERS
//-----------------------------------------------------------------------------

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

//-----------------------------------------------------------------------------
// 		INTERFACE DEFINES/TYPES
//-----------------------------------------------------------------------------

// Maximum command line length
#define SHELL_MAX_CMD_LEN 256
#define SHELL_MAX_ARGS 16
#define SHELL_MAX_ARG_LEN 64

// Shell prompt
#define SHELL_PROMPT "kernel> "

//-----------------------------------------------------------------------------
// 		INTERFACE FUNCTION PROTOTYPES
//-----------------------------------------------------------------------------

//! Main shell function - implements interactive command-line interface
void shell(void);

//! Execute a single command by parsing and dispatching
void run_cmd(char* cmd_line);

//! Command handler function type
typedef void (*cmd_handler_t)(int argc, char** argv);

//! Command structure for dispatch table
typedef struct {
    const char* name;
    cmd_handler_t handler;
    const char* description;
} shell_command_t;

#endif // _SHELL_H
