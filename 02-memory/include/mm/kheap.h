#ifndef _KHEAP_H
#define _KHEAP_H

//*****************************************************************************
//*
//*  @file		[kheap.h]
//*  @author    
//*  @brief		Kernel Heap Management Header
//*  @version	
//*
//****************************************************************************/
//-----------------------------------------------------------------------------
// 		REQUIRED HEADERS
//-----------------------------------------------------------------------------

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

//-----------------------------------------------------------------------------
// 		INTERFACE DEFINES/TYPES
//-----------------------------------------------------------------------------

#define KHEAP_MIN_ORDER          12              //! minimum block order (4KB)
#define KHEAP_MAGIC_ALLOC        0xC0DEF00D
#define KHEAP_MAGIC_FREE         0xFEE1DEAD
#define KHEAP_MAX_ORDERS         32

//-----------------------------------------------------------------------------
// 		INTERFACE DATA STRUCTURES
//-----------------------------------------------------------------------------

typedef struct _free_block_hdr free_block_hdr;

// the data structure represents a generic heap arena
struct __heap_descriptor {
	
	void* 			  state;		  // ptr to internal state
	uintptr_t         start;          // start address of the heap
	uintptr_t         end;            // end address of the heap
	uint32_t          max_size;       // maximum size of the heap
	uint8_t           is_supervisor;  // if the heap is supervisor only
	uint8_t           is_readonly;    // if the heap is read-only

};

typedef struct __heap_descriptor heap_t;

typedef struct {
    size_t total_bytes;
    size_t used_bytes;
} kheap_stats_t;

//-----------------------------------------------------------------------------
// 		INTERFACE FUNCTION PROTOTYPES
//-----------------------------------------------------------------------------

heap_t*     get_kernel_heap(void);
void        kheap_init(heap_t* heap, void* start, size_t size, size_t max_size_hint,
                       bool is_supervisor, bool is_readonly);
void*       kmalloc(heap_t* heap, size_t size);
void        kfree(heap_t* heap, void* ptr);
void*       krealloc(heap_t* heap, void* ptr, size_t new_size);
void        kheap_get_stats(heap_t* heap, kheap_stats_t* out_stats);
void*       malloc(size_t size);
void        free(void* ptr);
void*       realloc(void* ptr, size_t size);

//*****************************************************************************
//**
//** 	END _[filename]
//**
//*****************************************************************************

#endif // !_KHEAP_H
