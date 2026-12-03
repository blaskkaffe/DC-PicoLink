int sd_init(void); int sd_shutdown(void); uint64_t sd_get_size(void); int sd_read_blocks(uint32_t block, size_t count, uint8_t *buf);
int sd_blockdev_for_partition(int partition, kos_blockdev_t *rv, uint8_t *partition_type);
