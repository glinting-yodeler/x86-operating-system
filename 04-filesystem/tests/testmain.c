#include <driver/serial.h>

#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include <testmain.h>
#include <fs/tests.h>

/* Minimal unsigned int → string converter */
void utoa(unsigned val, char *buf) {
    char tmp[16];
    int i = 0, j = 0;

    if (val == 0) {
        buf[0] = '0';
        buf[1] = '\0';
        return;
    }

    while (val > 0 && i < (int)sizeof(tmp)) {
        tmp[i++] = '0' + (val % 10);
        val /= 10;
    }

    while (i > 0) {
        buf[j++] = tmp[--i];
    }
    buf[j] = '\0';
}

/* All commands received from the orchestrator are read in this buffer */

#define CMD_BUF_SIZE	128
static  char 	cmd_buf [CMD_BUF_SIZE];

/* List of all the test name to test function mappings. All commands are sent 
	as a single word, and the corresponding test is ran in the kernel. Support
	for params can be added later by using simple strtok calls. */

static struct test_case test_cases[] = {

	// -- HFS tests
	{ "test_01_format_mount", 					test_01_format_mount },
	{ "test_02_single_directory", 				test_02_single_directory },
	{ "test_03_nested_directories", 			test_03_nested_directories },
	{ "test_04_single_file_create", 			test_04_single_file_create },
	{ "test_05_small_file_write_read", 			test_05_small_file_write_read },
	{ "test_06_multiple_files_same_dir", 		test_06_multiple_files_same_dir },
	{ "test_07_write_multiple_files", 			test_07_write_multiple_files },
	{ "test_08_files_in_multiple_dirs", 		test_08_files_in_multiple_dirs },
	{ "test_09_complex_tree_structure", 		test_09_complex_tree_structure },
	{ "test_10_medium_file_direct_pointers", 	test_10_medium_file_direct_pointers },
	{ "test_11_large_file_indirect_pointer", 	test_11_large_file_indirect_pointer },
	{ "test_12_very_large_file", 				test_12_very_large_file },
	{ "test_13_multiple_large_files", 			test_13_multiple_large_files },
	{ "test_14_file_overwrite", 				test_14_file_overwrite },
	{ "test_15_write_at_offset", 				test_15_write_at_offset },
	{ "test_16_partial_operations", 			test_16_partial_operations },
	{ "test_17_deep_path_lookup", 				test_17_deep_path_lookup },
	{ "test_18_very_deep_nesting", 				test_18_very_deep_nesting },
	{ "test_19_inode_allocation_stress", 		test_19_inode_allocation_stress },
	{ "test_20_block_allocation_stress", 		test_20_block_allocation_stress },
	{ "test_21_mixed_operations_stress", 		test_21_mixed_operations_stress },
	

	{ NULL, NULL } // marks the end of the array

};

/* Responsible for test orchestration inside the kernel. */

void start_tests () {

	/* testing cycle is simple, read command, dispatch to function, repeat */
	while (1) {

		size_t cmd_size = read_command ();
		if (cmd_size == 0) {
			continue; // empty command, ignore
		}

		bool found = false;

		for (size_t i = 0; test_cases[i].name != NULL; i++) {

			if (strcmp (cmd_buf, test_cases[i].name) == 0) {

				found = true;
				test_cases[i].func (); // call the test function
				break;

			}

		}

		if (!found) {
			send_msg ("Unknown command");
		}

	}

}

/* Reads a command from the serial port into cmd_buf and returns
   the number of characters read. The command is terminated by a any of these:
   '\0', '\n', '\r'. */

size_t read_command () {

	size_t start = 0;
	memset (cmd_buf, 0, CMD_BUF_SIZE);

	while (1) {
		char c = serial_getc ();

		if (c == '\0' || c == '\n' || c == '\r') {

			cmd_buf [start] = '\0';
			break;
		
		} else {

			if (start < CMD_BUF_SIZE - 1) {
				cmd_buf [start++] = c;
			}
		
		}	
	}

	return start;
}

/* Send a message string back to the server. A "*" is used to mark the end
	of the message. */

void send_msg (const char *msg) {
	serial_puts (msg);
	serial_putc ('*'); // end of message marker
}
