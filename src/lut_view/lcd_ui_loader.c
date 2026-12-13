#include "lcd_ui.h"
#include "../zvc_boot/pack_store.h"
#include "../zvc_boot/flight_diag.h"

/* Linux ARM EABI fstat64 kernel layout. */
typedef struct {
    uint8_t prefix[16];
    uint32_t mode;
    uint8_t to_size[28];
    uint64_t size;
    uint8_t to_times[24];
    uint32_t mtime, mtime_ns, ctime, ctime_ns;
    uint64_t inode;
} LcdUiStat;
_Static_assert(offsetof(LcdUiStat, size) == 48 && offsetof(LcdUiStat, mtime) == 80 &&
               sizeof(LcdUiStat) == 104, "ARM stat64 ABI");

typedef struct { uint32_t magic, abi, size, crc; } LcdUiHeader;
typedef struct {
    void *code;
    uint32_t size, crc, mtime, mtime_ns, ctime, ctime_ns;
    uint64_t inode;
} LoadedImage;

static LoadedImage loaded_ui;

static int read_exact(long fd, void *buffer, uint32_t size)
{
    uint8_t *out = buffer;
    while (size) {
        long count = PACK_CALL(3, fd, out, size);
        if (count == -4)
            continue;
        if (count <= 0)
            return 0;
        out += count;
        size -= count;
    }
    return 1;
}

static long map_writable(uint32_t size)
{
    register long r0 __asm__("r0") = 0;
    register long r1 __asm__("r1") = size;
    register long r2 __asm__("r2") = 3;
    register long r3 __asm__("r3") = 0x22;
    register long r4 __asm__("r4") = -1;
    register long r5 __asm__("r5") = 0;
    register long r7 __asm__("r7") = 192;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory");
    return r0;
}

static void remember_stamp(LoadedImage *loaded, const LcdUiStat *stamp)
{
    loaded->mtime = stamp->mtime;
    loaded->mtime_ns = stamp->mtime_ns;
    loaded->ctime = stamp->ctime;
    loaded->ctime_ns = stamp->ctime_ns;
    loaded->inode = stamp->inode;
}

static const char *load_image(long fd, LcdUiStat *before, LoadedImage *loaded,
                              uint32_t magic, uint32_t abi, uint32_t file_limit, int pin_previous)
{
    LcdUiHeader header;
    if (PACK_CALL(197, fd, before, 0) || (before->mode & 0170000) != 0100000 ||
        before->size < sizeof(header) + 4 || before->size > file_limit ||
        !read_exact(fd, &header, sizeof(header)))
        return "UI module invalid file";
    if (header.magic != magic || header.abi != abi ||
        header.size < 4 || header.size != before->size - sizeof(header))
        return "UI module invalid header";

    long mapping = map_writable(header.size);
    if ((uint32_t)mapping >= (uint32_t)-4095)
        return "UI module mmap failed";
    void *code = (void *)mapping;
    LcdUiStat after;
    const char *result = "UI module incomplete or changed";
    if (!read_exact(fd, code, header.size) || PACK_CALL(197, fd, &after, 0) ||
        after.size != before->size || after.mtime != before->mtime || after.mtime_ns != before->mtime_ns ||
        after.ctime != before->ctime || after.ctime_ns != before->ctime_ns)
        goto discard;
    if (zvc_crc32(code, header.size) != header.crc) {
        result = "UI module CRC mismatch";
        goto discard;
    }
    if (loaded->code && loaded->size == header.size && loaded->crc == header.crc &&
        zvc_bytes_equal(code, loaded->code, header.size)) {
        remember_stamp(loaded, before);
        result = "UI module unchanged";
        goto discard;
    }
    if (PACK_CALL(125, code, header.size, 5)) {
        result = "UI module RX failed";
        goto discard;
    }
    if (PACK_CALL(0x0f0002, code, (uint8_t *)code + header.size, 0)) {
        result = "UI module cacheflush failed";
        goto discard;
    }
    if (loaded->code && !pin_previous)
        PACK_CALL(91, loaded->code, loaded->size, 0);
    loaded->code = code;
    loaded->size = header.size;
    loaded->crc = header.crc;
    remember_stamp(loaded, before);
    return "UI module activated";

discard:
    PACK_CALL(91, code, header.size, 0);
    return result;
}

ZvcLcdUiEntry zvc_lcd_ui_reload(void)
{
    long fd = PACK_CALL(5, ZVC_SETTINGS "/zvc_lcd_ui.bin", O_NOFOLLOW | O_NONBLOCK, 0);
    const char *result = loaded_ui.code ? "UI module missing; kept prior image" : "UI module missing; using builtin";
    if (fd >= 0) {
        LcdUiStat stamp;
        result = load_image(fd, &stamp, &loaded_ui, LCD_UI_MAGIC, LCD_UI_ABI,
                            LCD_UI_LIMIT + sizeof(LcdUiHeader), 0);
        PACK_CALL(6, fd, 0, 0);
    }
    const uint32_t fields[] = {loaded_ui.size, loaded_ui.crc, loaded_ui.mtime, loaded_ui.mtime_ns};
    zvc_lcd_view_values(result, fields, 4);
    return (ZvcLcdUiEntry)loaded_ui.code;
}

#ifdef ZVC_LCD_ICONS
#include "../lcd_icons/lcd_icons.h"

__attribute__((used)) ZviBridge zvc_icon_bridge;

static void icons_update_impl(const ZvcLcdUiHost *host, uint32_t view, const ZviLutPack *lut_pack)
{
    typedef void *(*IconsEntry)(const ZvcLcdUiHost *, void *, uint32_t, ZviBridge *, const ZviLutPack *);
    /* Keep prior icon code pages mapped so native hooks never dangle on hot-reload. */
    static LoadedImage icons;
    static void *state;
    if (zvc_icon_bridge.ready != ZVI_BRIDGE_READY)
        return;
    if (!(view & 1u)) {
        long fd = PACK_CALL(5, ZVC_SETTINGS "/zvc_lcd_icons.bin", O_NOFOLLOW | O_NONBLOCK, 0);
        if (fd >= 0) {
            LcdUiStat stamp;
            if (!PACK_CALL(197, fd, &stamp, 0) &&
                (!icons.code || stamp.size != icons.size + sizeof(LcdUiHeader) ||
                 stamp.mtime != icons.mtime || stamp.mtime_ns != icons.mtime_ns ||
                 stamp.ctime != icons.ctime || stamp.ctime_ns != icons.ctime_ns ||
                 stamp.inode != icons.inode)) {
                const char *result = load_image(fd, &stamp, &icons, ZVI_RUNTIME_MAGIC,
                                                ZVI_RUNTIME_ABI, ZVI_RUNTIME_FILE_LIMIT, 1);
                const uint32_t data[] = {icons.size, icons.crc};
                host->log(result, data, 2);
            }
            PACK_CALL(6, fd, 0, 0);
        }
    }
    if (icons.code)
        state = ((IconsEntry)((uintptr_t)icons.code | 1u))(host, state, view, &zvc_icon_bridge, lut_pack);
}

void zvc_lcd_icons_update(const ZvcLcdUiHost *host, uint32_t view)
{
    icons_update_impl(host, view, 0);
}

static int icons_first_frame_impl(const ZvcLcdUiHost *host, uint32_t view, const ZviLutPack *lut_pack)
{
    if (!host || !host->view_base || !host->log || view < 0x10000u || (view & 3u))
        return 0;
    uint32_t util = *(const volatile uint32_t *)(view + 0x15c);
    uint32_t belt = *(const volatile uint32_t *)(view + 0x160);
    ZVC_FLIGHT("ICON", view, util, belt, lut_pack ? lut_pack->fingerprint : 0u);
    if (zvc_icon_bridge.ready != ZVI_BRIDGE_READY ||
        util < 0x10000u || (util & 3u) || belt < 0x10000u || (belt & 3u)) {
        const uint32_t data[] = {zvc_icon_bridge.ready, util, belt};
        host->log("lcd icons skip", data, 3);
        return zvc_icon_bridge.ready != ZVI_BRIDGE_READY;
    }
    void (*bind)(uint32_t, uint32_t) = (void *)(host->view_base + 0x59C66Fu);
    /* Only the runtime may request a bind, after find_belt validated the native chain. */
    volatile uint8_t *pending = (volatile uint8_t *)(view + 0x19c);
    uint8_t stock_pending = *pending;
    *pending = 0;
    icons_update_impl(host, view, lut_pack);
    if (*pending && *(const volatile uint32_t *)(view + 0x160) == belt &&
        *(const volatile uint32_t *)(view + 0x15c) == util) {
        *pending = 0;
        /* The caption refresh does not bind the grid's cached icons. */
        ZVC_FLIGHT("BIND", view, util, belt, 0);
        bind(util, belt);
        ((void (*)(uint32_t, uint32_t))(host->view_base + 0x8CC475u))(view, 0);
        ZVC_FLIGHT("ICON_OK", view, util, belt, 0);
        return 1;
    }
    *pending = stock_pending;
    return 0;
}

int zvc_lcd_icons_first_frame(const ZvcLcdUiHost *host, uint32_t view)
{
    return icons_first_frame_impl(host, view, 0);
}

int zvc_lcd_icons_first_frame_lut(const ZvcLcdUiHost *host, uint32_t view,
                                  uint32_t fingerprint, uint32_t num_slots,
                                  const char (*look_ids)[32])
{
    ZviLutPack pack = {fingerprint, num_slots, look_ids};
    return icons_first_frame_impl(host, view, &pack);
}
#endif
