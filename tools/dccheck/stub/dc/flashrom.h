#define FLASHROM_PT_BLOCK_1 2
int flashrom_info(int part, int *start_out, int *size_out); int flashrom_read(int offset, void *buffer_out, int bytes);
