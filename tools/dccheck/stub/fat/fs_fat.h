#define FS_FAT_MOUNT_READWRITE 1
int fs_fat_init(void); int fs_fat_mount(const char *mp, kos_blockdev_t *dev, uint32_t flags); int fs_fat_unmount(const char *mp);
