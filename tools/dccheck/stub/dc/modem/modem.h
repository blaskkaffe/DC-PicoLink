int modem_init(void);
void modem_shutdown(void); void modem_disconnect(void); int modem_is_connected(void);
int modem_read_data(unsigned char *data, int size); int modem_write_data(unsigned char *data, int size);
