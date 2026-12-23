#include <proc/elf.h>

#include <mm/vmm.h>
#include <mm/pde.h>
#include <mm/pte.h>
#include <mm/kheap.h>

#include <driver/fdc.h>
#include <fs/vfs.h>

#include <string.h>

#define LOG_MOD_NAME 	"ELF"
#define LOG_MOD_ENABLE  0
#include <log.h>

#define KERNEL_CODE_SELECTOR 0x08

#ifndef ENOENT
#define ENOENT 2
#endif
#ifndef EINVAL
#define EINVAL 22
#endif
#ifndef EIO
#define EIO 5
#endif
#ifndef ENOMEM
#define ENOMEM 12
#endif

static bool g_vfs_ready = false;
static bool g_fdc_ready = false;

static bool elf_prepare_vfs(void) {
	if (g_vfs_ready) {
		return true;
	}

	if (!g_fdc_ready) {
		fdc_init();
		g_fdc_ready = true;
	}

	vfs_init();
	if (vfs_mount("fd0", "/fd0", "fat12") != 0) {
		return false;
	}

	g_vfs_ready = true;
	return true;
}

void elf_init_filesystem(void) {
	elf_prepare_vfs();
}

static inline uintptr_t align_down(uintptr_t value, uintptr_t alignment) {
	return value & ~(alignment - 1);
}

static inline uintptr_t align_up(uintptr_t value, uintptr_t alignment) {
	return (value + alignment - 1) & ~(alignment - 1);
}

static inline bool elf_seek(file_t* file, uint32_t offset) {
	if (!file) {
		return false;
	}
	file->f_offset = offset;
	return true;
}

static inline void elf_close_file(file_t* file) {
	if (!file) {
		return;
	}

	if (file->vnode_ptr && file->vnode_ptr->ops && file->vnode_ptr->ops->close) {
		file->vnode_ptr->ops->close(file->vnode_ptr);
	}

	free(file);
}

bool elf_check_hdr(elf_header_t* hdr) {
	if (!hdr) {
		return false;
	}

	if (hdr->e_ident[0] != 0x7F ||
		hdr->e_ident[1] != 'E' ||
		hdr->e_ident[2] != 'L' ||
		hdr->e_ident[3] != 'F') {
		return false;
	}

	if (hdr->e_type != ELF_TYPE_EXEC) {
		return false;
	}

	if (hdr->e_machine != ELF_MACHINE_X86) {
		return false;
	}

	if (hdr->e_version != ELF_VERSION_CURRENT) {
		return false;
	}

	return true;
}

static uint32_t elf_seg_flags(uint32_t flags) {
	uint32_t result = PDE_PRESENT | PTE_PRESENT | PDE_USER | PTE_USER;
	if (flags & ELF_PF_W) {
		result |= PDE_WRITABLE | PTE_WRITABLE;
	}
	return result;
}

int32_t elf_load_seg(file_t* file, pagedir_t* dir, elf_phdr_t* phdr) {
	if (!file || !dir || !phdr) {
		return -1;
	}

	if (phdr->p_memsz == 0) {
		return 0;
	}

	if (phdr->p_memsz < phdr->p_filesz) {
		return -1;
	}

	uintptr_t segment_start = phdr->p_vaddr;
	uintptr_t segment_end = segment_start + phdr->p_memsz;
	uintptr_t alignment = phdr->p_align ? phdr->p_align : VMM_PAGE_SIZE;
	if (alignment < VMM_PAGE_SIZE) {
		alignment = VMM_PAGE_SIZE;
	}

	uintptr_t map_start = align_down(segment_start, alignment);
	uintptr_t map_end = align_up(segment_end, alignment);
	size_t map_size = map_end - map_start;

	if (!vmm_alloc_region(dir, (void*)map_start, map_size, elf_seg_flags(phdr->p_flags))) {
		return -1;
	}

	if (!elf_seek(file, phdr->p_offset)) {
		return -1;
	}

	uint8_t* dest = (uint8_t*)(uintptr_t)segment_start;
	size_t to_copy = phdr->p_filesz;
	size_t copied = 0;

	while (copied < to_copy) {
		int32_t read = vfs_read(file, dest + copied, (uint32_t)(to_copy - copied));
		if (read <= 0) {
			return -1;
		}
		copied += (size_t)read;
	}

	if (phdr->p_memsz > phdr->p_filesz) {
		memset(dest + phdr->p_filesz, 0, phdr->p_memsz - phdr->p_filesz);
	}

	return 0;
}

int32_t elf_load(const char* path, pagedir_t* dir, void** entry) {
	if (!path || !dir || !entry) {
		return -EINVAL;
	}

	if (!elf_prepare_vfs()) {
		return -EIO;
	}

	size_t path_len = strlen(path);
	char* mutable_path = malloc(path_len + 1);
	if (!mutable_path) {
		return -ENOMEM;
	}
	memcpy(mutable_path, path, path_len + 1);

	file_t* file = vfs_open(mutable_path, 0);
	free(mutable_path);

	if (!file) {
		return -ENOENT;
	}

	elf_header_t header;
	int32_t bytes = vfs_read(file, &header, sizeof(header));
	if (bytes != (int32_t)sizeof(header)) {
		elf_close_file(file);
		return -EIO;
	}

	if (!elf_check_hdr(&header)) {
		elf_close_file(file);
		return -EINVAL;
	}

	if (!header.e_phnum || header.e_phentsize < sizeof(elf_phdr_t)) {
		elf_close_file(file);
		return -EINVAL;
	}

	size_t table_size = header.e_phentsize * header.e_phnum;
	uint8_t* ph_table = malloc(table_size);
	if (!ph_table) {
		elf_close_file(file);
		return -ENOMEM;
	}

	if (!elf_seek(file, header.e_phoff)) {
		free(ph_table);
		elf_close_file(file);
		return -EINVAL;
	}

	bytes = vfs_read(file, ph_table, (uint32_t)table_size);
	if (bytes != (int32_t)table_size) {
		free(ph_table);
		elf_close_file(file);
		return -EIO;
	}

	for (uint16_t i = 0; i < header.e_phnum; ++i) {
		elf_phdr_t phdr;
		memcpy(&phdr, ph_table + (i * header.e_phentsize), sizeof(elf_phdr_t));
		if (phdr.p_type != ELF_PT_LOAD) {
			continue;
		}

		if (elf_load_seg(file, dir, &phdr) != 0) {
			free(ph_table);
			elf_close_file(file);
			return -EIO;
		}
	}

	free(ph_table);
	*entry = (void*)(uintptr_t)header.e_entry;

	elf_close_file(file);
	return 0;
}
