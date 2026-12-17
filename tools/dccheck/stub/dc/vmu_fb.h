#pragma once
#include <stdint.h>
typedef struct { uint32_t data[48]; } vmufb_t;
typedef struct vmufb_font vmufb_font_t;
void vmufb_clear(vmufb_t *fb);
void vmufb_paint_area(vmufb_t *fb, unsigned x, unsigned y, unsigned w, unsigned h, const uint8_t *data);
void vmufb_print_string_into(vmufb_t *fb, const vmufb_font_t *font, unsigned x, unsigned y, unsigned w, unsigned h, unsigned ls, const char *s);
void vmufb_present(const vmufb_t *fb, maple_device_t *dev);
