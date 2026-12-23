#ifndef _HFS_H
#define _HFS_H
/*******************************************************************************
 *
 *   @file		hfs.h
 *   @author    
 *   @brief		Implements an inode based simple filesystem with support for files
 *              and directories.
 *   @version	0.1
 *
*******************************************************************************/
//-----------------------------------------------------------------------------
// 		REQUIRED HEADERS
//-----------------------------------------------------------------------------

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include <fs/vfs.h>
#include <driver/block.h>

//-----------------------------------------------------------------------------
// 		INTERFACE DEFINES/TYPES
//-----------------------------------------------------------------------------

#define BLOCK_SIZE 						  512
#define INODE_SIZE 						  (sizeof(struct inode))

#define INODES_PER_BLOCK 				  (BLOCK_SIZE / INODE_SIZE)
#define INODE_DIRECT_POINTERS 			  13
#define INODE_INDIRECT_POINTERS_PER_BLOCK (BLOCK_SIZE / sizeof(uint32_t))

#define DIRECTORY_ENTRY_SIZE 			  ((sizeof(struct directory_entry)))
#define DIRECTORY_NAME_SIZE 			  28
#define DIRECTORY_DEPTH_LIMIT 			  10
#define DIRECTORY_ENTRIES_PER_BLOCK 	  (BLOCK_SIZE / DIRECTORY_ENTRY_SIZE)

#define FLAGS_PER_BLOCK 				  (BLOCK_SIZE / sizeof(uint32_t))

#define HFS_MAGIC 						  0x48465331  // "HFS1" in hex

typedef uint32_t off_t;


//-----------------------------------------------------------------------------
// 		INTERFACE DATA STRUCTURES
//-----------------------------------------------------------------------------

/* directory entry present in a directory block */
struct directory_entry {

    uint32_t inode_number;
    char name[DIRECTORY_NAME_SIZE];

};

/* a directory block contains a bunch of directory entries */
struct directory_block {

    struct directory_entry entries[DIRECTORY_ENTRIES_PER_BLOCK];

};

struct inode {
	uint32_t 	i_size;										//! file size in bytes
	uint32_t 	i_is_directory;									//! directory flag
	uint32_t 	i_direct_pointers[INODE_DIRECT_POINTERS];		//! direct block pointers
	uint32_t 	i_single_indirect_pointer;						//! single indirect block pointer

};

struct superblock {

	uint32_t s_blocks_count;					//! total blocks in fs
	uint32_t s_inodes_count;					//! total inodes
	uint32_t s_block_bitmap;					//! block containing block bitmap
	uint32_t s_inode_bitmap;					//! block containing inode bitmap
	uint32_t s_inode_table_block_start;			//! first inode table block
	uint32_t s_data_blocks_start;				//! first data block
	uint32_t s_magic;							//! magic number

};

union block {

	struct superblock superblock;
	struct inode     inodes[INODES_PER_BLOCK];
	uint32_t         bitmap[FLAGS_PER_BLOCK];
	struct directory_block directory_block;
	uint8_t          data[BLOCK_SIZE];
	uint32_t         pointers[INODE_INDIRECT_POINTERS_PER_BLOCK];

};

/* in-memory handle for a mounted HFS instance */
typedef struct hfs_handle {

	struct superblock sb;
	block_device_t*   device;
	uint8_t*          block_bitmap;
	uint8_t*          inode_bitmap;
	uint16_t*         open_counts;
	uint32_t          cached_free_blocks;
	uint32_t          cached_free_inodes;

} hfs_handle_t;

/* cached inode info stored on vnodes */
typedef struct hfs_inode_ref {

	struct inode   inode;
	uint32_t       inode_no;

} hfs_inode_ref_t;

//-----------------------------------------------------------------------------
// 		INTERFACE FUNCTION PROTOTYPES
//-----------------------------------------------------------------------------

int32_t hfs_format (const char* device);
vfs*    hfs_mount  (const char* device);
int32_t hfs_unmount(vfs* filesystem);

vnode*  hfs_open   (vnode* node, const char* path, uint32_t flags);
int32_t hfs_close  (vnode* node);
int32_t hfs_read   (vnode* node, uint32_t offs, uint32_t size, void* buf);
int32_t hfs_write  (vnode* node, uint32_t offs, uint32_t size, void* buf);
int32_t hfs_readdir(vnode* node, vnode** dirents, uint32_t* count);
int32_t hfs_create (vnode* node, const char* path);
int32_t hfs_mkdir  (vnode* node, const char* path);
int32_t hfs_remove (vnode* node, const char* path);


//*****************************************************************************
//**
//** 	END [hfs.h]
//**
//*****************************************************************************
#endif // _HFS_H