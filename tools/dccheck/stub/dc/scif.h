void scif_set_parameters(int baud, int fifo); int scif_init(void); int scif_set_irq_usage(int on); int scif_read(void); int scif_write(int c); int scif_flush(void);
#include <stdint.h>
#include <stddef.h>
int scif_shutdown(void); int scif_spi_init(void); int scif_spi_shutdown(void); void scif_spi_set_cs(int v);
void scif_spi_write_data(const uint8_t *buffer, size_t len); void scif_spi_read_data(uint8_t *buffer, size_t len);
