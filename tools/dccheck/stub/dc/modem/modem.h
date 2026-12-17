int modem_init(void);
void modem_shutdown(void); void modem_disconnect(void); int modem_is_connected(void);
int modem_read_data(unsigned char *data, int size); int modem_write_data(unsigned char *data, int size);
typedef unsigned short modem_speed_t;
#define MODEM_MODE_REMOTE 0
#define MODEM_SPEED_V8_AUTO 0x0f0
#define MODEM_SPEED_V32BIS_14400 0x0a3
int modem_set_mode(int mode, modem_speed_t speed); int modem_wait_dialtone(int ms_timeout); int modem_dial(const char *digits);
int modem_is_connecting(void); unsigned long modem_get_connection_rate(void);
