#include "nvdebug.h"
#include <linux/seq_file.h> // For seq_* functions and types
#include <linux/uaccess.h> // For copy_to_user()

// Generic register printing function, used for PTOP_*_NUM registers (+more)
// @param f    File being read from. `data` field is register offset to read.
// @param buf  User buffer for result
// @param size Length of user buffer
// @param off  Requested offset. Updated by number of characters written.
// @return -errno on error, otherwise number of bytes written to *buf
// Note: Parent `data` field MUST be the GPU index
static ssize_t nvdebug_reg32_read(struct file *f, char __user *buf, size_t size, loff_t *off) {
	char out[16];
	int chars_written;
	struct nvdebug_state *g = &g_nvdebug_state[file2parentgpuidx(f)];
	if (size < 16 || *off != 0)
		return 0;
	// 32 bit register will always take less than 16 characters to print
	chars_written = scnprintf(out, 16, "%#0x\n", nvdebug_readl(g, (uintptr_t)PDE_DATA(file_inode(f))));
	if (copy_to_user(buf, out, chars_written))
		printk(KERN_WARNING "Unable to copy all data for %s\n", file_dentry(f)->d_name.name);
	*off += chars_written;
	return chars_written;
}
struct file_operations nvdebug_read_reg32_file_ops = {
	.read = nvdebug_reg32_read,
	.llseek = default_llseek,
};

typedef struct {
	int total_entries;
	int index;
	int type_of_next_entry;
} device_info_iter;

//// ==v== PTOP_DEVICE_INFO ==v== ////

static void* device_info_seq_start_backend(struct seq_file *s, loff_t *pos, int initial_entry_value, int total_entries) {
        static device_info_iter idx;
        // If start of sequence, reset `idx`
        if (*pos == 0) {
                idx.index = 0;
		idx.type_of_next_entry = initial_entry_value;
	}
	idx.total_entries = total_entries;
        // Number of possible info entries is fixed, and list is sparse
        if (idx.index >= idx.total_entries)
                return NULL;
        return &idx;
}

// Called to start or resume a sequence. Prior to 4.19, *pos is unreliable.
// Initializes iterator `idx` state and returns it. Ends sequence on NULL.
static void* device_info_file_seq_start_previous(struct seq_file *s, loff_t *pos) {
	return device_info_seq_start_backend(s, pos, -1, NV_PTOP_DEVICE_INFO__SIZE_1_PREVIOUS);
}

static void* device_info_file_seq_start_ampere(struct seq_file *s, loff_t *pos) {
	struct nvdebug_state *g = &g_nvdebug_state[seq2gpuidx(s)];
	return device_info_seq_start_backend(s, pos, 0, NV_PTOP_DEVICE_INFO__SIZE_1_AMPERE(g));
}

// Steps to next record. Returns new value of `idx`.
// Calls show() on non-NULL return
static void* device_info_file_seq_next(struct seq_file *s, void *idx,
				       loff_t *pos) {
	device_info_iter *idx_iter = (device_info_iter*)idx;
	(*pos)++; // Required by seq interface
	// Number of possible info entries is fixed, and list is sparse
	if (idx_iter->index++ >= idx_iter->total_entries)
		return NULL;
	return idx;
}

// Print info at index *idx. Returns non-zero on error.
static int device_info_file_seq_show_previous(struct seq_file *s, void *idx) {
	device_info_iter *idx_iter = (device_info_iter*)idx;
	ptop_device_info_previous_t curr_info;
	struct nvdebug_state *g = &g_nvdebug_state[seq2gpuidx(s)];
	curr_info.raw = nvdebug_readl(g, NV_PTOP_DEVICE_INFO_PREVIOUS(idx_iter->index));
	// Check for read errors
	if (curr_info.raw == -1)
		return -EIO;

	// Parse and print the data
	switch(curr_info.info_type) {
	case INFO_TYPE_DATA:
		// As of early 2022, only the ENUM2 format of this entry exists
		if (curr_info.is_not_enum2)
			break;
		seq_printf(s, "| BAR0 Base %#.8x\n"
			      "|           instance %d\n",
			curr_info.pri_base << 12, curr_info.inst_id);
		if (curr_info.fault_id_is_valid)
			seq_printf(s, "| Fault ID:        %3d\n", curr_info.fault_id);
		break;
	case INFO_TYPE_ENUM:
		if (curr_info.engine_is_valid)
			seq_printf(s, "| Host's Engine ID: %2d\n", curr_info.engine_enum);
		if (curr_info.runlist_is_valid)
			seq_printf(s, "| Runlist ID:       %2d\n", curr_info.runlist_enum);
		if (curr_info.intr_is_valid)
			seq_printf(s, "| Interrupt ID:     %2d\n", curr_info.intr_enum);
		if (curr_info.reset_is_valid)
			seq_printf(s, "| Reset ID:         %2d\n", curr_info.reset_enum);
		break;
	case INFO_TYPE_ENGINE_TYPE:
		seq_printf(s, "| Engine Type:      %2d (", curr_info.engine_type);
		if (curr_info.engine_type < ENGINE_TYPES_LEN)
			seq_printf(s, "%s)\n", ENGINE_TYPES_NAMES[curr_info.engine_type]);
		else
			seq_printf(s, "Unknown Engine, introduced post-Ampere)\n");
		break;
	case INFO_TYPE_NOT_VALID:
	default:
		// Device info records are sparse, so skip unset or unknown ones
		return 0;
	}

	// Draw a line between each device entry
	if (!curr_info.has_next_entry)
		seq_printf(s, "+---------------------+\n");
	return 0;
}

// Print info at index *idx for Ampere GPUs. Returns non-zero on error.
static int device_info_file_seq_show_ampere(struct seq_file *s, void *idx) {
	device_info_iter *idx_iter = (device_info_iter*)idx;
        ptop_device_info_ampere_t curr_info;
        struct nvdebug_state *g = &g_nvdebug_state[seq2gpuidx(s)];
        curr_info.raw = nvdebug_readl(g, NV_PTOP_DEVICE_INFO_AMPERE(idx_iter->index));
        // Check for read errors
        if (curr_info.raw == -1)
                return -EIO;
	// The info_type field is not available in the Ampere device_info data, so it must be inferred
        int info_type = curr_info.raw ? idx_iter->type_of_next_entry : -1;
        // Parse and print the data
        switch(info_type) {
        case 0:
                seq_printf(s, "|           instance %d\n", curr_info.inst_id);
                seq_printf(s, "| Fault ID:        %3d\n", curr_info.fault_id);
		seq_printf(s, "| Engine Type:      %2d (", curr_info.engine_type);
                if (curr_info.engine_type < ENGINE_TYPES_LEN)
                        seq_printf(s, "%s)\n", ENGINE_TYPES_NAMES[curr_info.engine_type]);
                else
                        seq_printf(s, "Unknown Engine, introduced post-Ampere)\n");
                break;
        case 1:
                seq_printf(s, "| BAR0 Base %#.8x\n", curr_info.pri_base << 12);
                seq_printf(s, "| Reset ID:         %2d\n", curr_info.reset_enum);
                break;
        case 2:
                seq_printf(s, "| Host's Engine ID: %2d\n", curr_info.engine_enum);
                seq_printf(s, "| Runlist ID:       %2d\n", curr_info.runlist_enum);
                break;
        default:
                // Device info records are sparse, so skip unset or unknown ones
                return 0;
        }
        if(info_type != -1) idx_iter->type_of_next_entry++;
        // Draw a line between each device entry
        if (!curr_info.has_next_entry) {
		idx_iter->type_of_next_entry = 0;
                seq_printf(s, "+---------------------+\n");
	}
        return 0;
}


static void device_info_file_seq_stop(struct seq_file *s, void *idx) {
        // No cleanup needed
}

static const struct seq_operations device_info_file_seq_ops_previous = {
	.start = device_info_file_seq_start_previous,
	.next = device_info_file_seq_next,
	.stop = device_info_file_seq_stop,
	.show = device_info_file_seq_show_previous,
};

static const struct seq_operations device_info_file_seq_ops_ampere = {
        .start = device_info_file_seq_start_ampere,
        .next = device_info_file_seq_next,
        .stop = device_info_file_seq_stop,
        .show = device_info_file_seq_show_ampere,
};

static int device_info_file_open_previous(struct inode *inode, struct file *f) {
	return seq_open(f, &device_info_file_seq_ops_previous);
}

static int device_info_file_open_ampere(struct inode *inode, struct file *f) {
        return seq_open(f, &device_info_file_seq_ops_ampere);
}

struct file_operations device_info_file_ops_previous = {
	.open = device_info_file_open_previous,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = seq_release,
};

struct file_operations device_info_file_ops_ampere = {
        .open = device_info_file_open_ampere,
        .read = seq_read,
        .llseek = seq_lseek,
        .release = seq_release,
};
