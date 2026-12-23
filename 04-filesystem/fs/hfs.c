#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include <fs/hfs.h>
#include <driver/block.h>
#include <mm/kheap.h>

#define LOG_MOD_NAME 	"HFS"
#define LOG_MOD_ENABLE  0
#include <log.h>

/* internal helper declarations */
static inline uint32_t 	_min_u32 (uint32_t a, uint32_t b);
static inline uint32_t 	_ceil_div(uint32_t a, uint32_t b);
static uint32_t         _hfs_count_free_blocks (hfs_handle_t* handle);
static uint32_t         _hfs_count_free_inodes (hfs_handle_t* handle);
static void 			_bitmap_set   (uint8_t* bmp, uint32_t idx);
static void 			_bitmap_clear (uint8_t* bmp, uint32_t idx);
static bool 			_bitmap_test  (uint8_t* bmp, uint32_t idx);
static int32_t 			_bitmap_find_and_set (uint8_t* bmp, uint32_t start, uint32_t limit);
static int32_t 			_hfs_sync_superblock (hfs_handle_t* handle);
static int32_t 			_hfs_flush_bitmaps   (hfs_handle_t* handle);
static int32_t 			_hfs_zero_block      (hfs_handle_t* handle, uint32_t block);
static int32_t 			_hfs_zero_block_dev  (block_device_t* dev, uint32_t block);
static int32_t 			_hfs_read_inode  (hfs_handle_t* handle, uint32_t inode_no, struct inode* out);
static int32_t 			_hfs_write_inode (hfs_handle_t* handle, uint32_t inode_no, struct inode* in);
static int32_t 			_hfs_raw_write_inode (block_device_t* dev, struct superblock* sb,
												uint32_t inode_no, struct inode* in);
static int32_t 			_hfs_alloc_block (hfs_handle_t* handle);
static int32_t 			_hfs_free_block  (hfs_handle_t* handle, uint32_t block_no);
static int32_t 			_hfs_alloc_inode (hfs_handle_t* handle);
static int32_t 			_hfs_free_inode  (hfs_handle_t* handle, uint32_t inode_no);
static int32_t 			_hfs_get_data_block (hfs_handle_t* handle, struct inode* node,
												uint32_t inode_no, uint32_t logical_block,
												bool allocate);
static int32_t 			_hfs_read_dir_entry  (hfs_handle_t* handle, struct inode* dir_inode,
												uint32_t dir_inum, uint32_t idx,
												struct directory_entry* out);
static int32_t 			_hfs_write_dir_entry (hfs_handle_t* handle, struct inode* dir_inode,
												uint32_t dir_inum, uint32_t idx,
												struct directory_entry* entry, bool allocate);
static int32_t 			_hfs_find_in_dir     (hfs_handle_t* handle, struct inode* dir_inode,
												uint32_t dir_inum, const char* name,
												struct directory_entry* out_entry,
												uint32_t* out_idx);
static int32_t 			_hfs_add_dir_entry   (hfs_handle_t* handle, struct inode* dir_inode,
												uint32_t dir_inum, uint32_t child_inum,
												const char* name);
static int32_t 			_hfs_remove_dir_entry(hfs_handle_t* handle, struct inode* dir_inode,
												uint32_t dir_inum, uint32_t idx);
static int32_t 			_hfs_split_path  (const char* path, char* parent, size_t parent_sz,
											char* name, size_t name_sz);
static int32_t 			_hfs_lookup      (hfs_handle_t* handle, const char* path,
											uint32_t* out_inum, struct inode* out_inode);
static const char* 		_hfs_basename    (const char* path);
static hfs_handle_t* 	_hfs_handle_from_vnode (vnode* node);
static int32_t 			_hfs_free_inode_blocks (hfs_handle_t* handle, struct inode* node);
static vnode*           _hfs_make_vnode(hfs_handle_t* handle, vfs* vfs_ptr, uint32_t inum, struct inode* ino, const char* name_hint);
/* -------------------------------------------------------------------------- */
/*                         Filesystem registration                           */
/* -------------------------------------------------------------------------- */

fs_type_t hfs_fs_type = {
	.fs_name = "hfs",
	.vfs_ops = {
		.mount   = hfs_mount,
		.unmount = hfs_unmount
	}
};

static vnode_ops_t hfs_vnode_ops = {
	.open    = hfs_open,
	.close   = hfs_close,
	.read    = hfs_read,
	.write   = hfs_write,
	.readdir = hfs_readdir,
	.create  = hfs_create,
	.mkdir   = hfs_mkdir,
	.remove  = hfs_remove
};


static inline uint32_t _min_u32 (uint32_t a, uint32_t b) {
	if (a < b) {
		return a;
	} else {
		return b;
	}
}

static inline uint32_t _ceil_div (uint32_t a, uint32_t b) {
	if (b == 0) {
		return 0;
	} else {
		return (a + b - 1) / b;
	}
}

/* count free data blocks by scanning bitmap */
static uint32_t _hfs_count_free_blocks (hfs_handle_t* handle) {
	if (!handle || !handle->block_bitmap) return 0;
	/* refresh from disk to avoid stale data across runs */
	if (blkread(handle->device, handle->sb.s_block_bitmap, handle->block_bitmap) < 0) {
		return 0;
	}
	uint32_t free=0;
	for (uint32_t i=handle->sb.s_data_blocks_start; i<handle->sb.s_blocks_count; i++){
		if (!_bitmap_test(handle->block_bitmap,i)){
			free++;
		}
	}
	return free;
}

/* count free inode slots by scanning inode bitmap */
static uint32_t _hfs_count_free_inodes (hfs_handle_t* handle) {
	if (!handle || !handle->inode_bitmap) return 0;
	/* refresh from disk to avoid stale data across runs */
	if (blkread(handle->device, handle->sb.s_inode_bitmap, handle->inode_bitmap) < 0) {
		return 0;
	}
	uint32_t free=0;
	for (uint32_t i=0;i<handle->sb.s_inodes_count;i++){
		if (!_bitmap_test(handle->inode_bitmap,i)){
			free++;
		}
	}
	return free;
}

static void _bitmap_set (uint8_t* bmp, uint32_t idx) {
	uint32_t* arr = (uint32_t*) bmp;
	arr[idx / 32] |= (1u << (idx % 32));
}

static void _bitmap_clear (uint8_t* bmp, uint32_t idx) {
	uint32_t* arr = (uint32_t*) bmp;
	arr[idx / 32] &= ~(1u << (idx % 32));
}

static bool _bitmap_test (uint8_t* bmp, uint32_t idx) {
	uint32_t* arr = (uint32_t*) bmp;
	return (arr[idx / 32] & (1u << (idx % 32))) != 0;
}

static int32_t _bitmap_find_and_set (uint8_t* bmp, uint32_t start, uint32_t limit) {
	for (uint32_t i = start; i < limit; i++) {
		if (!_bitmap_test (bmp, i)) {
			_bitmap_set (bmp, i);
			return (int32_t) i;
		}
	}
	return -1;
}

static int32_t _hfs_sync_superblock (hfs_handle_t* handle) {
	// write the in-memory superblock back to disk block 0
	uint8_t buf[BLOCK_SIZE];
	memset (buf, 0, BLOCK_SIZE);
	memcpy (buf, &handle->sb, sizeof(struct superblock));
	return blkwrite (handle->device, 0, buf);
}

static int32_t _hfs_flush_bitmaps (hfs_handle_t* handle) {
	if (!handle || !handle->device) return -1;
	// push block bitmap to disk
	if (blkwrite (handle->device, handle->sb.s_block_bitmap, handle->block_bitmap) < 0)
		return -1;
	// push inode bitmap to disk
	if (blkwrite (handle->device, handle->sb.s_inode_bitmap, handle->inode_bitmap) < 0)
		return -1;
	return 0;
}

static int32_t _hfs_zero_block_dev (block_device_t* dev, uint32_t block) {
	// zero out a block on disk
	uint8_t buf[BLOCK_SIZE];
	memset (buf, 0, BLOCK_SIZE);
	return blkwrite (dev, block, buf);
}

static int32_t _hfs_zero_block (hfs_handle_t* handle, uint32_t block) {
	return _hfs_zero_block_dev (handle->device, block);
}

static int32_t _hfs_read_inode (hfs_handle_t* handle, uint32_t inode_no, struct inode* out) {
	if (!handle || !out || inode_no >= handle->sb.s_inodes_count)
		return -1;

	// compute which block holds this inode
	uint32_t blk = handle->sb.s_inode_table_block_start + (inode_no / INODES_PER_BLOCK);
	uint32_t off = (inode_no % INODES_PER_BLOCK) * INODE_SIZE;

	uint8_t buf[BLOCK_SIZE];
	if (blkread (handle->device, blk, buf) < 0)
		return -1;

	memcpy (out, buf + off, sizeof(struct inode));
	return 0;
}

static int32_t _hfs_write_inode (hfs_handle_t* handle, uint32_t inode_no, struct inode* in) {
	if (!handle || !in || inode_no >= handle->sb.s_inodes_count)
		return -1;

	// compute block and offset for this inode
	uint32_t blk = handle->sb.s_inode_table_block_start + (inode_no / INODES_PER_BLOCK);
	uint32_t off = (inode_no % INODES_PER_BLOCK) * INODE_SIZE;

	uint8_t buf[BLOCK_SIZE];
	if (blkread (handle->device, blk, buf) < 0)
		return -1;

	memcpy (buf + off, in, sizeof(struct inode));
	return blkwrite (handle->device, blk, buf);
}

static int32_t _hfs_raw_write_inode (block_device_t* dev, struct superblock* sb,
									 uint32_t inode_no, struct inode* in)
{
	if (!dev || !sb || !in || inode_no >= sb->s_inodes_count)
		return -1;

	// used during format before handle exists
	uint32_t blk = sb->s_inode_table_block_start + (inode_no / INODES_PER_BLOCK);
	uint32_t off = (inode_no % INODES_PER_BLOCK) * INODE_SIZE;

	uint8_t buf[BLOCK_SIZE];
	if (blkread (dev, blk, buf) < 0)
		return -1;

	memcpy (buf + off, in, sizeof(struct inode));
	return blkwrite (dev, blk, buf);
}

static int32_t _hfs_alloc_block (hfs_handle_t* handle) {
	if (!handle || _hfs_count_free_blocks(handle) == 0)
		return -1;

	int32_t blk = _bitmap_find_and_set (handle->block_bitmap,
										handle->sb.s_data_blocks_start,
										handle->sb.s_blocks_count);
	if (blk < 0)
		return -1;

	_hfs_zero_block (handle, (uint32_t) blk);
	_hfs_flush_bitmaps (handle);
	// recompute free count after allocation
	handle->cached_free_blocks=_hfs_count_free_blocks(handle);
	return blk;
}

static int32_t _hfs_free_block (hfs_handle_t* handle, uint32_t block_no) {
	if (!handle || block_no >= handle->sb.s_blocks_count)
		return -1;
	if (!_bitmap_test (handle->block_bitmap, block_no))
		return 0;

	_bitmap_clear (handle->block_bitmap, block_no);
	_hfs_flush_bitmaps (handle);
	// recompute free count after free
	handle->cached_free_blocks=_hfs_count_free_blocks(handle);
	return 0;
}

static int32_t _hfs_alloc_inode (hfs_handle_t* handle) {
	if (!handle || _hfs_count_free_inodes(handle) == 0)
		return -1;

	int32_t ino = _bitmap_find_and_set (handle->inode_bitmap, 0,
										handle->sb.s_inodes_count);
	if (ino < 0)
		return -1;

	_hfs_flush_bitmaps (handle);
	// recompute free inodes after allocation
	handle->cached_free_inodes=_hfs_count_free_inodes(handle);
	return ino;
}

static int32_t _hfs_free_inode (hfs_handle_t* handle, uint32_t inode_no) {
	if (!handle || inode_no >= handle->sb.s_inodes_count)
		return -1;
	if (!_bitmap_test (handle->inode_bitmap, inode_no))
		return 0;

	struct inode zero;
	memset (&zero, 0, sizeof(struct inode));
	_hfs_write_inode (handle, inode_no, &zero);

	_bitmap_clear (handle->inode_bitmap, inode_no);
	_hfs_flush_bitmaps (handle);
	// recompute free inodes after free
	handle->cached_free_inodes=_hfs_count_free_inodes(handle);
	return 0;
}

static int32_t _hfs_get_data_block (hfs_handle_t* handle, struct inode* node,
									uint32_t inode_no, uint32_t logical_block,
									bool allocate)
{
	if (logical_block >= (INODE_DIRECT_POINTERS + INODE_INDIRECT_POINTERS_PER_BLOCK))
		return -1;

	/* direct pointers */
	if (logical_block < INODE_DIRECT_POINTERS) {
		uint32_t blk = node->i_direct_pointers[logical_block];
		if (blk == 0 && allocate) {
			int32_t new_blk = _hfs_alloc_block (handle);
			if (new_blk < 0) return -1;
			node->i_direct_pointers[logical_block] = (uint32_t) new_blk;
			_hfs_write_inode (handle, inode_no, node);
			blk = (uint32_t) new_blk;
		}
		return blk;
	}

	/* indirect pointers */
	uint32_t idx = logical_block - INODE_DIRECT_POINTERS;
	if (node->i_single_indirect_pointer == 0) {
		if (!allocate) return 0;
		int32_t indirect_blk = _hfs_alloc_block (handle);
		if (indirect_blk < 0) return -1;
		node->i_single_indirect_pointer = (uint32_t) indirect_blk;
		// clear new indirect block so all pointers start as zero
		_hfs_zero_block (handle, node->i_single_indirect_pointer);
		_hfs_write_inode (handle, inode_no, node);
	}

	uint8_t buf[BLOCK_SIZE];
	if (blkread (handle->device, node->i_single_indirect_pointer, buf) < 0)
		return -1;
	uint32_t* arr = (uint32_t*) buf;

	uint32_t blk = arr[idx];
	if (blk == 0 && allocate) {
		int32_t new_blk = _hfs_alloc_block (handle);
		if (new_blk < 0) return -1;
		arr[idx] = (uint32_t) new_blk;
		blkwrite (handle->device, node->i_single_indirect_pointer, buf);
		blk = (uint32_t) new_blk;
	}

	return blk;
}

static int32_t _hfs_read_dir_entry (hfs_handle_t* handle, struct inode* dir_inode,
									uint32_t dir_inum, uint32_t idx,
									struct directory_entry* out)
{
	if (!handle || !dir_inode || !out) return -1;

	uint32_t total_entries = dir_inode->i_size / DIRECTORY_ENTRY_SIZE;
	if (idx >= total_entries) return -1;

	// figure out block and offset for this directory entry
	uint32_t offset = idx * DIRECTORY_ENTRY_SIZE;
	uint32_t blk_idx = offset / BLOCK_SIZE;
	uint32_t blk_off = offset % BLOCK_SIZE;

	int32_t blk = _hfs_get_data_block (handle, dir_inode, dir_inum, blk_idx, false);
	if (blk <= 0) return -1;

	uint8_t buf[BLOCK_SIZE];
	if (blkread (handle->device, (uint32_t) blk, buf) < 0)
		return -1;

	memcpy (out, buf + blk_off, sizeof(struct directory_entry));
	return 0;
}

static int32_t _hfs_write_dir_entry (hfs_handle_t* handle, struct inode* dir_inode,
									 uint32_t dir_inum, uint32_t idx,
									 struct directory_entry* entry, bool allocate)
{
	if (!handle || !dir_inode || !entry) return -1;

	// figure out where this entry should live
	uint32_t offset = idx * DIRECTORY_ENTRY_SIZE;
	uint32_t blk_idx = offset / BLOCK_SIZE;
	uint32_t blk_off = offset % BLOCK_SIZE;

	int32_t blk = _hfs_get_data_block (handle, dir_inode, dir_inum, blk_idx, allocate);
	if (blk <= 0) return -1;

	uint8_t buf[BLOCK_SIZE];
	if (blkread (handle->device, (uint32_t) blk, buf) < 0)
		return -1;

	memcpy (buf + blk_off, entry, sizeof(struct directory_entry));
	if (blkwrite (handle->device, (uint32_t) blk, buf) < 0)
		return -1;

	return 0;
}

static int32_t _hfs_find_in_dir (hfs_handle_t* handle, struct inode* dir_inode,
								 uint32_t dir_inum, const char* name, struct directory_entry* out_entry,
								 uint32_t* out_idx)
{
	if (!handle || !dir_inode || !name || !dir_inode->i_is_directory)
		return -1;

	uint32_t total = dir_inode->i_size / DIRECTORY_ENTRY_SIZE;
	for (uint32_t i = 0; i < total; i++) {
		struct directory_entry ent;
		if (_hfs_read_dir_entry (handle, dir_inode, dir_inum, i, &ent) < 0)
			return -1;
		if (ent.inode_number != 0 && strcmp (ent.name, name) == 0) {
			if (out_entry) memcpy (out_entry, &ent, sizeof(ent));
			if (out_idx) *out_idx = i;
			return 0;
		}
	}
	return -1;
}

static int32_t _hfs_add_dir_entry (hfs_handle_t* handle, struct inode* dir_inode,
								   uint32_t dir_inum, uint32_t child_inum,
								   const char* name)
{
	if (!handle || !dir_inode || !name || !dir_inode->i_is_directory)
		return -1;

	// build a fresh directory entry to append
	struct directory_entry ent;
	memset (&ent, 0, sizeof(ent));
	ent.inode_number = child_inum;
	strncpy (ent.name, name, DIRECTORY_NAME_SIZE - 1);

	uint32_t idx = dir_inode->i_size / DIRECTORY_ENTRY_SIZE;
	if (_hfs_write_dir_entry (handle, dir_inode, dir_inum, idx, &ent, true) < 0)
		return -1;

	// grow directory size to include the new entry
	dir_inode->i_size += DIRECTORY_ENTRY_SIZE;
	if (_hfs_write_inode (handle, dir_inum, dir_inode) < 0)
		return -1;

	return 0;
}

static int32_t _hfs_remove_dir_entry (hfs_handle_t* handle, struct inode* dir_inode,
									  uint32_t dir_inum, uint32_t idx)
{
	if (!handle || !dir_inode || !dir_inode->i_is_directory)
		return -1;

	uint32_t total = dir_inode->i_size / DIRECTORY_ENTRY_SIZE;
	if (idx >= total) return -1;

	/* move last entry into removed spot to keep directory packed */
	if (idx != total - 1) {
		struct directory_entry last;
		if (_hfs_read_dir_entry (handle, dir_inode, dir_inum, total - 1, &last) < 0)
			return -1;
		// copy last into the gap
		if (_hfs_write_dir_entry (handle, dir_inode, dir_inum, idx, &last, false) < 0)
			return -1;
	}

	/* clear last entry */
	struct directory_entry zero;
	memset (&zero, 0, sizeof(zero));
	if (_hfs_write_dir_entry (handle, dir_inode, dir_inum, total - 1, &zero, false) < 0)
		return -1;

	// shrink directory size by one entry
	dir_inode->i_size -= DIRECTORY_ENTRY_SIZE;
	return _hfs_write_inode (handle, dir_inum, dir_inode);
}

static int32_t _hfs_split_path (const char* path, char* parent, size_t parent_sz,
								char* name, size_t name_sz)
{
	if (!path || !parent || !name || parent_sz == 0 || name_sz == 0)
		return -1;

	char temp[256];
	strncpy (temp, path, sizeof(temp));
	temp[sizeof(temp) - 1] = '\0';

	size_t len = strlen (temp);
	while (len > 1 && temp[len - 1] == '/') {
		temp[len - 1] = '\0';
		len--;
	}

	if (len == 0)
		return -1;

	char* last_slash = NULL;
	for (size_t i = 0; i < len; i++) {
		if (temp[i] == '/')
			last_slash = &temp[i];
	}

	if (!last_slash || *(last_slash + 1) == '\0')
		return -1;

	char* base = last_slash + 1;
	if (last_slash == temp) {
		strncpy (parent, "/", parent_sz - 1);
		parent[parent_sz - 1] = '\0';
	} else {
		size_t plen = (size_t)(last_slash - temp);
		if (plen >= parent_sz) plen = parent_sz - 1;
		memcpy (parent, temp, plen);
		parent[plen] = '\0';
	}

	strncpy (name, base, name_sz - 1);
	name[name_sz - 1] = '\0';
	return 0;
}

static int32_t _hfs_lookup (hfs_handle_t* handle, const char* path,
							uint32_t* out_inum, struct inode* out_inode)
{
	if (!handle || !path) return -1;

	if (strcmp (path, "/") == 0 || path[0] == '\0') {
		// root resolves to inode 0 directly
		if (out_inum) *out_inum = 0;
		if (out_inode) _hfs_read_inode (handle, 0, out_inode);
		return 0;
	}

	char temp[256];
	strncpy (temp, path, sizeof(temp));
	temp[sizeof(temp) - 1] = '\0';
	char* p = temp;
	while (*p == '/') p++;

	uint32_t cur_inum = 0;
	struct inode cur_inode;
	if (_hfs_read_inode (handle, cur_inum, &cur_inode) < 0)
		return -1;

	char* save = NULL;
	char* token = strtok_r (p, "/", &save);
	while (token) {
		if (!cur_inode.i_is_directory)
			return -1;

		// search this directory level for the token
		struct directory_entry ent;
		if (_hfs_find_in_dir (handle, &cur_inode, cur_inum, token, &ent, NULL) < 0)
			return -1;

		cur_inum = ent.inode_number;
		if (_hfs_read_inode (handle, cur_inum, &cur_inode) < 0)
			return -1;

		token = strtok_r (NULL, "/", &save);
	}

	if (out_inum) *out_inum = cur_inum;
	if (out_inode) memcpy (out_inode, &cur_inode, sizeof(cur_inode));
	return 0;
}

static const char* _hfs_basename (const char* path) {
	if (!path) return "";
	const char* last = path;
	for (const char* p = path; *p; p++) {
		if (*p == '/' && *(p + 1) != '\0')
			last = p + 1;
	}
	return last;
}

static hfs_handle_t* _hfs_handle_from_vnode (vnode* node) {
	if (!node || !node->vfs_ptr) return NULL;
	return (hfs_handle_t*) node->vfs_ptr->fs_data;
}

/* create a vnode from inode data and optional name */
static vnode* _hfs_make_vnode(hfs_handle_t* handle, vfs* vfs_ptr, uint32_t inum, struct inode* ino, const char* name_hint) {
	vnode* vn=malloc(sizeof(vnode));
	if (!vn) return NULL;
	memset(vn,0,sizeof(vnode));
	hfs_inode_ref_t* ref=malloc(sizeof(hfs_inode_ref_t));
	if (!ref){
		free(vn);
		return NULL;
	}
	memcpy(&ref->inode,ino,sizeof(struct inode));
	ref->inode_no=inum;
	if (name_hint){
		strncpy(vn->name,name_hint,sizeof(vn->name)-1);
	} else {
		strncpy(vn->name,"",sizeof(vn->name)-1);
	}
	vn->vfs_ptr=vfs_ptr;
	vn->vfs_mountedhere=NULL;
	vn->ops=&hfs_vnode_ops;
	vn->flags=0;
	if (ino->i_is_directory){
		vn->type=V_DIRECTORY;
	} else {
		vn->type=V_FILE;
	}
	vn->data=ref;
	return vn;
}

static int32_t _hfs_free_inode_blocks (hfs_handle_t* handle, struct inode* node) {
	if (!handle || !node) return -1;

	/* free direct blocks */
	for (int i = 0; i < INODE_DIRECT_POINTERS; i++) {
		if (node->i_direct_pointers[i]) {
			if (_hfs_free_block (handle, node->i_direct_pointers[i]) < 0)
				return -1;
			node->i_direct_pointers[i] = 0;
		}
	}

	/* free indirect entries */
	if (node->i_single_indirect_pointer) {
		uint8_t buf[BLOCK_SIZE];
		if (blkread (handle->device, node->i_single_indirect_pointer, buf) == 0) {
			uint32_t* arr = (uint32_t*) buf;
			for (uint32_t i = 0; i < INODE_INDIRECT_POINTERS_PER_BLOCK; i++) {
				if (arr[i]) {
					if (_hfs_free_block (handle, arr[i]) < 0)
						return -1;
				}
			}
		}
		if (_hfs_free_block (handle, node->i_single_indirect_pointer) < 0)
			return -1;
		node->i_single_indirect_pointer = 0;
	}

	return 0;
}


int32_t hfs_format (const char* device) {

	block_device_t* dev = blkdev_get_by_name (device);
	if (!dev) {
		// device not found means we cannot format it
		LOG_ERROR ("hfs_format: device %s not found\n", device);
		return -1;
	}

	uint32_t total_blocks = (uint32_t) blkdev_get_num_blocks (dev);
	if (total_blocks == 0) {
		// cannot format a device that reports zero blocks
		LOG_ERROR ("hfs_format: device has zero blocks\n");
		return -1;
	}

	uint32_t total_inodes = 512;
	if (total_inodes > FLAGS_PER_BLOCK * 32)
		total_inodes = FLAGS_PER_BLOCK * 32;

	uint32_t inode_table_blocks = _ceil_div (total_inodes, INODES_PER_BLOCK);
	struct superblock sb;
	memset (&sb, 0, sizeof(sb));

	sb.s_magic=HFS_MAGIC;
	sb.s_blocks_count=total_blocks;
	sb.s_inodes_count=total_inodes;
	sb.s_block_bitmap=2;
	sb.s_inode_bitmap=3;
	sb.s_inode_table_block_start=4;
	sb.s_data_blocks_start=sb.s_inode_table_block_start + inode_table_blocks;

	if (sb.s_data_blocks_start >= total_blocks) {
		LOG_ERROR ("hfs_format: insufficient space on device\n");
		return -1;
	}

	uint8_t block_bitmap[BLOCK_SIZE];
	uint8_t inode_bitmap[BLOCK_SIZE];
	memset (block_bitmap, 0, sizeof(block_bitmap));
	memset (inode_bitmap, 0, sizeof(inode_bitmap));

	/* mark reserved blocks (super + bitmaps + inode table) */
	for (uint32_t i = 0; i < sb.s_data_blocks_start; i++) {
		_bitmap_set (block_bitmap, i);
	}

	/* allocate root directory block */
	uint32_t root_block = sb.s_data_blocks_start;
	_bitmap_set (block_bitmap, root_block);

	/* inode bitmap: mark inode 0 as used (root) */
	_bitmap_set (inode_bitmap, 0);

	/* write bitmaps */
	blkwrite (dev, sb.s_block_bitmap, block_bitmap);
	blkwrite (dev, sb.s_inode_bitmap, inode_bitmap);

	/* zero inode table */
	uint8_t zero[BLOCK_SIZE];
	memset (zero, 0, BLOCK_SIZE);
	for (uint32_t i = 0; i < inode_table_blocks; i++) {
		blkwrite (dev, sb.s_inode_table_block_start + i, zero);
	}

	/* write root inode */
	struct inode root_inode;
	memset (&root_inode, 0, sizeof(root_inode));
	root_inode.i_is_directory = 1;
	root_inode.i_size = 0;
	root_inode.i_direct_pointers[0] = (uint32_t) root_block;
	_hfs_raw_write_inode (dev, &sb, 0, &root_inode);

	/* zero the root directory block */
	_hfs_zero_block_dev (dev, root_block);

	/* write superblock */
	uint8_t sb_buf[BLOCK_SIZE];
	memset (sb_buf, 0, sizeof(sb_buf));
	memcpy (sb_buf, &sb, sizeof(sb));
	// write the final superblock to disk (block 1 per manual)
	blkwrite (dev, 1, sb_buf);

	return 0;
}

vfs* hfs_mount (const char* device) {

	block_device_t* dev = blkdev_get_by_name (device);
	if (!dev) {
		// cannot mount a missing device
		LOG_ERROR ("hfs_mount: device %s not found\n", device);
		return NULL;
	}

	uint8_t sb_buf[BLOCK_SIZE];
	/* superblock is stored at block 1 per layout */
	if (blkread (dev, 1, sb_buf) < 0) {
		// superblock read failed, cannot mount
		LOG_ERROR ("hfs_mount: failed to read superblock\n");
		return NULL;
	}

	struct superblock* sb = (struct superblock*) sb_buf;
	if (sb->s_magic != HFS_MAGIC) {
		LOG_ERROR ("hfs_mount: invalid magic\n");
		return NULL;
	}
	uint32_t dev_blocks=(uint32_t) blkdev_get_num_blocks(dev);
	if (sb->s_blocks_count==0 || sb->s_inodes_count==0)
		return NULL;
	if (sb->s_block_bitmap>=dev_blocks || sb->s_inode_bitmap>=dev_blocks)
		return NULL;
	if (sb->s_inode_table_block_start>=dev_blocks || sb->s_data_blocks_start>=dev_blocks)
		return NULL;
	if (sb->s_data_blocks_start<sb->s_inode_table_block_start)
		return NULL;

	hfs_handle_t* handle = malloc (sizeof(hfs_handle_t));
	if (!handle) return NULL;
	memset (handle, 0, sizeof(hfs_handle_t));

	memcpy (&handle->sb, sb, sizeof(struct superblock));
	handle->device = dev;
	handle->block_bitmap = malloc (BLOCK_SIZE);
	handle->inode_bitmap = malloc (BLOCK_SIZE);
	handle->open_counts=malloc (sizeof(uint16_t)*handle->sb.s_inodes_count);
	if (!handle->block_bitmap || !handle->inode_bitmap) {
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle->open_counts);
		free (handle);
		return NULL;
	}
	if (handle->open_counts){
		memset(handle->open_counts,0,sizeof(uint16_t)*handle->sb.s_inodes_count);
	}

	if (blkread (dev, handle->sb.s_block_bitmap, handle->block_bitmap) < 0 ||
		blkread (dev, handle->sb.s_inode_bitmap, handle->inode_bitmap) < 0)
	{
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle->open_counts);
		free (handle);
		return NULL;
	}
	handle->cached_free_blocks=_hfs_count_free_blocks(handle);
	handle->cached_free_inodes=_hfs_count_free_inodes(handle);

	vfs* fsys = malloc (sizeof(vfs));
	if (!fsys) {
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle);
		return NULL;
	}
	memset (fsys, 0, sizeof(vfs));

	fsys->type    = &hfs_fs_type;
	fsys->fs_data = handle;
	fsys->vcovered = NULL;

	vnode* root = malloc (sizeof(vnode));
	if (!root) {
		free (fsys);
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle);
		return NULL;
	}
	memset (root, 0, sizeof(vnode));

	struct inode root_inode;
	if (_hfs_read_inode (handle, 0, &root_inode) < 0) {
		free (root);
		free (fsys);
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle);
		return NULL;
	}

	hfs_inode_ref_t* ref = malloc (sizeof(hfs_inode_ref_t));
	if (!ref) {
		free (root);
		free (fsys);
		free (handle->block_bitmap);
		free (handle->inode_bitmap);
		free (handle);
		return NULL;
	}
	ref->inode_no = 0;
	memcpy (&ref->inode, &root_inode, sizeof(root_inode));

	strncpy (root->name, "/", sizeof(root->name) - 1);
	root->vfs_mountedhere = NULL;
	root->vfs_ptr         = fsys;
	root->type            = V_DIRECTORY;
	root->ops             = &hfs_vnode_ops;
	root->flags           = 0;
	root->data            = ref;

	fsys->vroot = root;
	return fsys;
}

int32_t hfs_unmount (vfs* filesystem) {
	if (!filesystem || !filesystem->fs_data)
		return -1;

	hfs_handle_t* handle = (hfs_handle_t*) filesystem->fs_data;

	if (handle->block_bitmap) free (handle->block_bitmap);
	if (handle->inode_bitmap) free (handle->inode_bitmap);
	free (handle);

	if (filesystem->vroot) {
		if (filesystem->vroot->data) free (filesystem->vroot->data);
		free (filesystem->vroot);
	}
	free (filesystem);
	return 0;
}



vnode* hfs_open (vnode* node, const char* path, uint32_t flags) {
	(void) flags;

	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle || !path) return NULL;

	/* handle root */
	if (strcmp (path, "/") == 0 || path[0] == '\0') {
		return node->vfs_ptr->vroot;
	}

uint32_t inum;
struct inode ino;
if (_hfs_lookup (handle, path, &inum, &ino) < 0)
	return NULL;

/* prevent double-open of same inode */
if (handle->open_counts && inum < handle->sb.s_inodes_count) {
	if (handle->open_counts[inum] > 0) {
		return NULL;
	}
	handle->open_counts[inum]++;
}

vnode* vn = _hfs_make_vnode(handle, node->vfs_ptr, inum, &ino, _hfs_basename(path));
if (!vn) return NULL;

return vn;
}

int32_t hfs_close (vnode* node) {
	if (!node) return -1;
	/* decrease open count if present */
	hfs_handle_t* handle=_hfs_handle_from_vnode(node);
	hfs_inode_ref_t* ref=node->data;
	if (handle && ref && handle->open_counts && ref->inode_no < handle->sb.s_inodes_count) {
		if (handle->open_counts[ref->inode_no] > 0) {
			handle->open_counts[ref->inode_no]--;
		}
	}
	if (node->data) free (node->data);
	free (node);
	return 0;
}

int32_t hfs_read (vnode* node, uint32_t offs, uint32_t size, void* buf) {
	if (!node || !node->data || !buf || size == 0)
		return -1;

	hfs_inode_ref_t* ref = (hfs_inode_ref_t*) node->data;
	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle) return -1;

	struct inode* ino = &ref->inode;
	if (ino->i_is_directory)
		return -1;

	if (offs >= ino->i_size)
		return 0;

	uint32_t to_read = _min_u32 (size, ino->i_size - offs);
	uint32_t read_bytes = 0;

	while (read_bytes < to_read) {
		uint32_t cur_off = offs + read_bytes;
		uint32_t blk_idx = cur_off / BLOCK_SIZE;
		uint32_t blk_off = cur_off % BLOCK_SIZE;

		int32_t blk = _hfs_get_data_block (handle, ino, ref->inode_no, blk_idx, false);
		if (blk <= 0) break;

		uint8_t blk_buf[BLOCK_SIZE];
		if (blkread (handle->device, (uint32_t) blk, blk_buf) < 0)
			break;

		uint32_t chunk = _min_u32 (to_read - read_bytes, BLOCK_SIZE - blk_off);
		memcpy ((uint8_t*) buf + read_bytes, blk_buf + blk_off, chunk);
		read_bytes += chunk;
	}

	return (int32_t) read_bytes;
}

int32_t hfs_write (vnode* node, uint32_t offs, uint32_t size, void* buf) {
	if (!node || !node->data || !buf || size == 0)
		return -1;

	hfs_inode_ref_t* ref = (hfs_inode_ref_t*) node->data;
	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle) return -1;

	struct inode* ino = &ref->inode;
	if (ino->i_is_directory)
		return -1;

	uint32_t max_blocks = INODE_DIRECT_POINTERS + INODE_INDIRECT_POINTERS_PER_BLOCK;
	if (offs + size > max_blocks * BLOCK_SIZE) {
		size = max_blocks * BLOCK_SIZE - offs;
	}

	uint32_t written = 0;
	while (written < size) {
		uint32_t cur_off = offs + written;
		uint32_t blk_idx = cur_off / BLOCK_SIZE;
		uint32_t blk_off = cur_off % BLOCK_SIZE;

		int32_t blk = _hfs_get_data_block (handle, ino, ref->inode_no, blk_idx, true);
		if (blk <= 0) break;

		uint8_t blk_buf[BLOCK_SIZE];
		if (blkread (handle->device, (uint32_t) blk, blk_buf) < 0)
			break;

		uint32_t chunk = _min_u32 (size - written, BLOCK_SIZE - blk_off);
		memcpy (blk_buf + blk_off, (uint8_t*) buf + written, chunk);
		if (blkwrite (handle->device, (uint32_t) blk, blk_buf) < 0)
			break;

		written += chunk;
	}

	if (offs + written > ino->i_size) {
		ino->i_size = offs + written;
		_hfs_write_inode (handle, ref->inode_no, ino);
	}

	return (int32_t) written;
}

int32_t hfs_readdir (vnode* node, vnode** dirents, uint32_t* count) {
	if (!node || !node->data || !dirents || !count) {
		return -1;
	}
	hfs_handle_t* handle=_hfs_handle_from_vnode(node);
	hfs_inode_ref_t* ref=(hfs_inode_ref_t*) node->data;
	if (!handle || !ref->inode.i_is_directory) {
		return -1;
	}

	uint32_t total = ref->inode.i_size / DIRECTORY_ENTRY_SIZE;
	/* allocate array for vnodes plus NULL terminator */
	*dirents=NULL;
	*count=total;
	return 0;
}

int32_t hfs_create (vnode* node, const char* path) {
	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle || !path) return -1;

	char parent[256];
	char name[DIRECTORY_NAME_SIZE];
	if (_hfs_split_path (path, parent, sizeof(parent), name, sizeof(name)) < 0)
		return -1;

	uint32_t parent_inum;
	struct inode parent_inode;
	if (_hfs_lookup (handle, parent, &parent_inum, &parent_inode) < 0)
		return -1;
	if (!parent_inode.i_is_directory)
		return -1;

	/* ensure name not present */
	if (_hfs_find_in_dir (handle, &parent_inode, parent_inum, name, NULL, NULL) == 0)
		return -1;

	int32_t new_inum = _hfs_alloc_inode (handle);
	if (new_inum < 0)
		return -1;

	struct inode new_inode;
	memset (&new_inode, 0, sizeof(new_inode));
	new_inode.i_is_directory = 0;
	new_inode.i_size = 0;

	if (_hfs_write_inode (handle, (uint32_t) new_inum, &new_inode) < 0)
	{
		_hfs_free_inode (handle, (uint32_t) new_inum);
		return -1;
	}

	if (_hfs_add_dir_entry (handle, &parent_inode, parent_inum,
							(uint32_t) new_inum, name) < 0)
	{
		_hfs_free_inode (handle, (uint32_t) new_inum);
		return -1;
	}

	if (node->data && ((hfs_inode_ref_t*) node->data)->inode_no == parent_inum) {
		memcpy (&((hfs_inode_ref_t*) node->data)->inode, &parent_inode, sizeof(parent_inode));
	}

	return 0;
}

int32_t hfs_mkdir (vnode* node, const char* path) {
	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle || !path) return -1;

	char parent[256];
	char name[DIRECTORY_NAME_SIZE];
	if (_hfs_split_path (path, parent, sizeof(parent), name, sizeof(name)) < 0)
		return -1;

	uint32_t parent_inum;
	struct inode parent_inode;
	if (_hfs_lookup (handle, parent, &parent_inum, &parent_inode) < 0)
		return -1;
	if (!parent_inode.i_is_directory)
		return -1;

	if (_hfs_find_in_dir (handle, &parent_inode, parent_inum, name, NULL, NULL) == 0)
		return -1;

	int32_t new_inum = _hfs_alloc_inode (handle);
	if (new_inum < 0)
		return -1;

	int32_t blk = _hfs_alloc_block (handle);
	if (blk < 0)
	{
		_hfs_free_inode (handle, (uint32_t) new_inum);
		return -1;
	}

struct inode dir_inode;
memset (&dir_inode, 0, sizeof(dir_inode));
dir_inode.i_is_directory = 1;
dir_inode.i_size = 0;
dir_inode.i_direct_pointers[0] = (uint32_t) blk;

	if (_hfs_write_inode (handle, (uint32_t) new_inum, &dir_inode) < 0)
	{
		_hfs_free_block (handle, (uint32_t) blk);
		_hfs_free_inode (handle, (uint32_t) new_inum);
		return -1;
	}

	if (_hfs_add_dir_entry (handle, &parent_inode, parent_inum,
							(uint32_t) new_inum, name) < 0)
	{
		_hfs_free_block (handle, (uint32_t) blk);
		_hfs_free_inode (handle, (uint32_t) new_inum);
		return -1;
	}

	if (node->data && ((hfs_inode_ref_t*) node->data)->inode_no == parent_inum) {
		memcpy (&((hfs_inode_ref_t*) node->data)->inode, &parent_inode, sizeof(parent_inode));
	}

	return 0;
}

static int32_t _hfs_remove_path (hfs_handle_t* handle, const char* path) {
	if (!handle || !path) return -1;
	if (strcmp (path, "/") == 0) return -1; /* do not remove root */

	uint32_t inum;
	struct inode inode;
	if (_hfs_lookup (handle, path, &inum, &inode) < 0)
		return -1;

	char parent[256];
	char name[DIRECTORY_NAME_SIZE];
	if (_hfs_split_path (path, parent, sizeof(parent), name, sizeof(name)) < 0)
		return -1;

	uint32_t parent_inum;
	struct inode parent_inode;
	if (_hfs_lookup (handle, parent, &parent_inum, &parent_inode) < 0)
		return -1;

	uint32_t idx;
	struct directory_entry ent;
	if (_hfs_find_in_dir (handle, &parent_inode, parent_inum, name, &ent, &idx) < 0)
		return -1;

	if (inode.i_is_directory) {
		/* remove contents first */
		uint32_t total = inode.i_size / DIRECTORY_ENTRY_SIZE;
		while (total > 0) {
			struct directory_entry child;
			if (_hfs_read_dir_entry (handle, &inode, inum, total - 1, &child) < 0)
				break;

			char child_path[256];
			strncpy (child_path, path, sizeof(child_path));
			child_path[sizeof(child_path) - 1] = '\0';
			if (strlen (child_path) + 1 + strlen (child.name) < sizeof(child_path)) {
				if (child_path[strlen(child_path) - 1] != '/')
					strcat (child_path, "/");
				strcat (child_path, child.name);
				_hfs_remove_path (handle, child_path);
			} else {
				break;
			}

			_hfs_read_inode (handle, inum, &inode);
			total = inode.i_size / DIRECTORY_ENTRY_SIZE;
		}
	}

	if (_hfs_free_inode_blocks (handle, &inode) < 0)
		return -1;
	if (_hfs_free_inode (handle, inum) < 0)
		return -1;
	if (_hfs_remove_dir_entry (handle, &parent_inode, parent_inum, idx) < 0)
		return -1;
	return 0;
}

int32_t hfs_remove (vnode* node, const char* path) {
	hfs_handle_t* handle = _hfs_handle_from_vnode (node);
	if (!handle || !path) return -1;
	return _hfs_remove_path (handle, path);
}