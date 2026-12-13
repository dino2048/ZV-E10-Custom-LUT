#include "lcd_cal.h"
#include "pack_store.h"

#define LCD_PATH ZVC_SETTINGS "/lcd_cal.bin"
#define LCD_TEMP LCD_PATH ".new"

int zvc_lcd_load_file(ZvcLcdSettings *settings)
{
    uint8_t bytes[ZVC_LCD_FILE_BYTES];
    int n = zvc_read_all(PACK_CALL(5, LCD_PATH, O_NOFOLLOW | O_NONBLOCK, 0), bytes, sizeof(bytes));
    int rc = zvc_lcd_decode(settings, bytes, n > 0 ? (unsigned)n : 0);
    return n < 0 ? n : rc;
}

int zvc_lcd_save_file(const ZvcLcdSettings *settings)
{
    uint8_t bytes[ZVC_LCD_FILE_BYTES];
    if (zvc_lcd_encode(settings, bytes))
        return -22;
    int rc = zvc_replace_file(LCD_PATH, LCD_TEMP, bytes, sizeof(bytes));
    return rc ? rc : zvc_sync_directory(ZVC_SETTINGS);
}
