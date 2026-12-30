#pragma once

/* Current UI language, as returned by LkmLanguageIF::GetMode() in libObj.so.
 * Both 2.02 and 2.03 use libobj + 0x15ED0C; only the two Chinese modes show
 * Chinese labels, every other language falls back to plain ASCII English. */
#define ZVC_LANG_ZH_CN 7
#define ZVC_LANG_ZH_TW 8
#define ZVC_PLUGIN_VERSION "v0.7.1"

/* Unified UI string IDs served from libzvc_preload.so (zvc_sd_lang_text). */
enum {
    ZVC_TXT_HIGHLIGHTS = 0,
    ZVC_TXT_FADE       = 1,
    ZVC_TXT_STRENGTH   = 2,
    ZVC_TXT_MENU_SD    = 3,
    ZVC_TXT_MENU_LUT   = 4,
    ZVC_TXT_NEEDS_24   = 5,
    ZVC_TXT_GRID_FULL  = 6,
    ZVC_TXT_SD_TITLE   = 7,
    ZVC_TXT_NO_BUNDLE  = 8,
    ZVC_TXT_CANCEL     = 9,
    ZVC_TXT_LUT_SHORTCUT = 10,
    ZVC_TXT_KEY_LUT_ON   = 11,
    ZVC_TXT_MENU_MANAGE,
    ZVC_TXT_IMPORT_ALL,
    ZVC_TXT_DELETE_PACK,
    ZVC_TXT_CONFIRM_DELETE,
    ZVC_TXT_STORAGE_FULL,
    ZVC_TXT_IMPORTED,
    ZVC_TXT_IMPORTED_FULL,
    ZVC_TXT_DELETED,
    ZVC_TXT_PACK_FAILED,
    ZVC_TXT_IMPORT_FAILED,
    ZVC_TXT_NO_INTERNAL_PACK,
    ZVC_TXT_LCD, ZVC_TXT_LCD_EDIT, ZVC_TXT_LCD_PRESET, ZVC_TXT_LCD_SYNC, ZVC_TXT_LCD_RESET,
    ZVC_TXT_LCD_ON, ZVC_TXT_LCD_OFF, ZVC_TXT_LCD_CONFIRM, ZVC_TXT_LCD_FAILED,
    ZVC_TXT_LCD_FACTORY, ZVC_TXT_LCD_CLEAR, ZVC_TXT_LCD_WARM, ZVC_TXT_LCD_OUTDOOR,
    ZVC_TXT_LCD_MINUS2, ZVC_TXT_LCD_MINUS1, ZVC_TXT_LCD_ZERO, ZVC_TXT_LCD_PLUS1,
    ZVC_TXT_LCD_PLUS2, ZVC_TXT_LCD_SUNNY, ZVC_TXT_LCD_ALL,
    ZVC_TXT_LCD_TEMPERATURE, ZVC_TXT_LCD_TINT, ZVC_TXT_LCD_SATURATION, ZVC_TXT_LCD_CONTRAST,
    ZVC_TXT_LCD_GAMMA, ZVC_TXT_LCD_RED, ZVC_TXT_LCD_GREEN, ZVC_TXT_LCD_BLUE,
    ZVC_TXT_LCD_PRESET_STORED,
    ZVC_TXT_MENU_TOUCH,
    ZVC_TXT_DISPLAY_PAGE,
    ZVC_TXT_ZOOM_PAGE,
    ZVC_TXT_ZOOM_W,
    ZVC_TXT_ZOOM_T,
    ZVC_TXT_ZOOM_STOCK,
    ZVC_TXT_ZOOM_DISABLE,
    ZVC_TXT_ZOOM_STILL_MOVIE,
    ZVC_TXT_ZOOM_SPOT_AEL,
    ZVC_TXT_DEXP_PAGE,
    ZVC_TXT_DEXP_START,
    ZVC_TXT_DEXP_CANCEL,
    ZVC_TXT_DEXP_MODE,
    ZVC_TXT_DEXP_CONT,
    ZVC_TXT_DEXP_M_ADD,
    ZVC_TXT_DEXP_M_MEAN,
    ZVC_TXT_DEXP_M_LIGHTEN,
    ZVC_TXT_DEXP_M_DARKEN,
    ZVC_TXT_DEXP_M_SCREEN,
    ZVC_TXT_DEXP_M_MULTIPLY,
    ZVC_TXT_DEXP_M_WEIGHT,
    ZVC_TXT_DEXP_FAILED,
    ZVC_TXT_DEXP_NEED_STILL,
    ZVC_TXT_DEXP_NEED_JPEG,
    ZVC_TXT_DEXP_NEED_SINGLE,
    ZVC_TXT_DEXP_NEED_NO_INTV,
    ZVC_TXT_DEXP_NEED_NO_SMILE,
    ZVC_TXT_TOOLS_PAGE,
    ZVC_TXT_FB_PAGE,
    ZVC_TXT_FB_START,
    ZVC_TXT_FB_CANCEL,
    ZVC_TXT_FB_STEP,
    ZVC_TXT_FB_SHOTS,
    ZVC_TXT_FB_ORDER,
    ZVC_TXT_FB_ORDER_PLUS,
    ZVC_TXT_FB_ORDER_PM,
    ZVC_TXT_FB_INTERVAL,
    ZVC_TXT_FB_INTV_MIN,
    ZVC_TXT_FB_AEL,
    ZVC_TXT_FB_MODE,
    ZVC_TXT_FB_MODE_AB_STEP,
    ZVC_TXT_FB_MODE_AB_FIXED,
    ZVC_TXT_FB_MODE_MANUAL,
    ZVC_TXT_FB_SET_RANGE,
    ZVC_TXT_FB_UNSET,
    ZVC_TXT_FB_NEED_RANGE,
    ZVC_TXT_FB_ADV,
    ZVC_TXT_FB_RETURN,
    ZVC_TXT_FB_FAILED,
    ZVC_TXT_FB_NEED_AF_LENS,
    ZVC_TXT_LUT_EXIF,
    ZVC_TXT_DUAL_HUD,
    ZVC_TXT_VERSION,
    ZVC_TXT_COUNT
};

/* All custom UI strings use the same language table. */
#define ZVC_UI_STRINGS(X) \
    X(HIGHLIGHTS, "高光", "高光", "Highlights") \
    X(FADE, "褪色", "褪色", "Fade") \
    X(STRENGTH, "强度", "強度", "Strength") \
    X(MENU_SD, "从SD卡导入LUT", "從SD卡匯入LUT", "Import LUT from SD") \
    X(MENU_LUT, "自定义 LUT", "自訂 LUT", "Custom LUT") \
    X(LUT_SHORTCUT, "自定义键启动LUT", "自訂鍵啟動LUT", "Custom Key LUT") \
    X(KEY_LUT_ON, "开 (绑定创意风格)", "開 (綁定創意風格)", "On (Creative Style key)") \
    X(NEEDS_24, "LUT 格式过旧，需 24 项系数", "LUT 格式過舊，需 24 項係數", "LUT needs 24 coefficients") \
    X(GRID_FULL, "网格缓冲已满，重启相机后可继续导入", "網格緩衝已滿，重新啟動相機後可繼續匯入", "Grid buffer full; restart camera") \
    X(NO_BUNDLE, "未找到可导入的 24 项滤镜包", "未找到可匯入的 24 項濾鏡包", "No 24-coef bundle found") \
    X(CANCEL, "取消", "取消", "Cancel") \
    X(MENU_MANAGE, "管理机内滤镜包", "管理機內濾鏡包", "Manage LUT Packs") \
    X(IMPORT_ALL, "全部导入 (%u个)", "全部匯入 (%u個)", "Import All (%u)") \
    X(DELETE_PACK, "删除机内滤镜包", "刪除機內濾鏡包", "Delete LUT Pack") \
    X(CONFIRM_DELETE, "确认删除", "確認刪除", "Confirm Delete") \
    X(STORAGE_FULL, "机内已满18个包，请先删除旧包", "機內已滿18個包，請先刪除舊包", "18 packs full; delete one first") \
    X(IMPORTED, "已导入 %u 个滤镜包", "已匯入 %u 個濾鏡包", "Imported %u pack(s)") \
    X(IMPORTED_FULL, "已导入 %u 个，机内已满18个", "已匯入 %u 個，機內已滿18個", "Imported %u; storage full (18)") \
    X(DELETED, "已删除滤镜包", "已刪除濾鏡包", "Pack deleted") \
    X(PACK_FAILED, "滤镜包操作失败", "濾鏡包操作失敗", "Pack operation failed") \
    X(IMPORT_FAILED, "已导入 %u 个，导入中断", "已匯入 %u 個，匯入中斷", "Imported %u; import stopped") \
    X(NO_INTERNAL_PACK, "机内没有滤镜包", "機內沒有濾鏡包", "No internal LUT packs") \
    X(LCD, "屏幕校色", "螢幕校色", "LCD Calibration") \
    X(LCD_EDIT, "自定义校色", "自訂校色", "Custom Calibration") \
    X(LCD_PRESET, "应用预设", "套用預設", "Apply Preset") \
    X(LCD_SYNC, "同步到全部亮度", "同步到所有亮度", "Sync All Brightness") \
    X(LCD_RESET, "重置校色", "重設校色", "Reset Calibration") \
    X(LCD_ON, "开", "開", "On") \
    X(LCD_OFF, "关", "關", "Off") \
    X(LCD_CONFIRM, "确认", "確認", "Confirm") \
    X(LCD_FAILED, "暂无法应用校色", "暫無法套用校色", "Calibration unavailable") \
    X(LCD_FACTORY, "原厂", "原廠", "Factory") \
    X(LCD_CLEAR, "去绿清透", "去綠清透", "Clear Neutral") \
    X(LCD_WARM, "暖润通透", "暖潤通透", "Warm Clear") \
    X(LCD_OUTDOOR, "户外高对比", "戶外高對比", "Outdoor Contrast") \
    X(LCD_MINUS2, "亮度 -2", "亮度 -2", "Brightness -2") \
    X(LCD_MINUS1, "亮度 -1", "亮度 -1", "Brightness -1") \
    X(LCD_ZERO, "亮度 0", "亮度 0", "Brightness 0") \
    X(LCD_PLUS1, "亮度 +1", "亮度 +1", "Brightness +1") \
    X(LCD_PLUS2, "亮度 +2", "亮度 +2", "Brightness +2") \
    X(LCD_SUNNY, "晴朗天气", "晴朗天氣", "Sunny Weather") \
    X(LCD_ALL, "全部亮度", "所有亮度", "All Brightness Levels") \
    X(LCD_TEMPERATURE, "色温", "色溫", "Temperature") \
    X(LCD_TINT, "色调", "色調", "Tint") \
    X(LCD_SATURATION, "饱和度", "飽和度", "Saturation") \
    X(LCD_CONTRAST, "对比度", "對比度", "Contrast") \
    X(LCD_GAMMA, "伽马", "伽瑪", "Gamma") \
    X(LCD_RED, "红增益", "紅增益", "Red Gain") \
    X(LCD_GREEN, "绿增益", "綠增益", "Green Gain") \
    X(LCD_BLUE, "蓝增益", "藍增益", "Blue Gain") \
    X(LCD_PRESET_STORED, "已应用到", "已套用至", "Applied: ") \
    X(MENU_TOUCH, "菜单触控", "選單觸控", "Menu Touch") \
    X(DISPLAY_PAGE, "屏幕校色与触控", "螢幕校色與觸控", "Display & Touch") \
    X(ZOOM_PAGE, "扩展工具", "擴展工具", "Extra Tools") \
    X(ZOOM_W, "变焦拨杆 W", "變焦撥桿 W", "Zoom Lever W") \
    X(ZOOM_T, "变焦拨杆 T", "變焦撥桿 T", "Zoom Lever T") \
    X(ZOOM_STOCK, "原厂变焦", "原廠變焦", "Stock Zoom") \
    X(ZOOM_DISABLE, "禁用(仅拍摄)", "禁用(僅拍攝)", "Disable (Shoot)") \
    X(ZOOM_STILL_MOVIE, "照片/视频/S&Q", "相片/影片/S&Q", "Still/Movie/S&Q") \
    X(ZOOM_SPOT_AEL, "点测光 AEL 切换", "點測光 AEL 切換", "Spot AEL Toggle") \
    X(DEXP_PAGE, "双重曝光", "雙重曝光", "Double Exposure") \
    X(DEXP_START, "开始双重曝光", "開始雙重曝光", "Start Double Exp.") \
    X(DEXP_CANCEL, "取消双重曝光", "取消雙重曝光", "Cancel Double Exp.") \
    X(DEXP_MODE, "混合模式", "混合模式", "Blending Mode") \
    X(DEXP_CONT, "连续拍摄", "連續拍攝", "Continuous") \
    X(DEXP_M_ADD, "加法", "加法", "Add") \
    X(DEXP_M_MEAN, "平均", "平均", "Mean") \
    X(DEXP_M_LIGHTEN, "变亮", "變亮", "Lighten") \
    X(DEXP_M_DARKEN, "变暗", "變暗", "Darken") \
    X(DEXP_M_SCREEN, "滤色", "濾色", "Screen") \
    X(DEXP_M_MULTIPLY, "正片叠底", "正片疊底", "Multiply") \
    X(DEXP_M_WEIGHT, "加权平均", "加權平均", "Weighted Mean") \
    X(DEXP_FAILED, "暂无法启动双重曝光", "暫無法啟動雙重曝光", "Double Exp. unavailable") \
    X(DEXP_NEED_STILL, "当前模式不可用\n请切换至照片拍摄模式", "目前模式無法使用\n請切換至相片拍攝模式", "Not available in this mode.\nSwitch to Photo mode.") \
    X(DEXP_NEED_JPEG, "文件格式不兼容\n请将文件格式设为仅 JPEG", "檔案格式不相容\n請將檔案格式設為僅 JPEG", "Incompatible File Format.\nSet File Format to JPEG only.") \
    X(DEXP_NEED_SINGLE, "拍摄模式不兼容\n请将拍摄模式设为单张拍摄", "拍攝模式不相容\n請將拍攝模式設為單張拍攝", "Incompatible Drive Mode.\nSet Drive Mode to Single.") \
    X(DEXP_NEED_NO_INTV, "间隔拍摄进行中\n请先停止间隔拍摄", "間隔拍攝進行中\n請先停止間隔拍攝", "Interval Shoot active.\nStop Interval Shoot first.") \
    X(DEXP_NEED_NO_SMILE, "微笑快门已开启\n请先关闭微笑快门", "微笑快門已開啟\n請先關閉微笑快門", "Smile Shutter is On.\nTurn off Smile Shutter first.") \
    X(TOOLS_PAGE, "拍摄工具", "拍攝工具", "Shooting Tools") \
    X(FB_PAGE, "对焦包围", "對焦包圍", "Focus Bracket") \
    X(FB_START, "开始对焦包围", "開始對焦包圍", "Start Focus Bracket") \
    X(FB_CANCEL, "取消对焦包围", "取消對焦包圍", "Cancel Focus Bracket") \
    X(FB_STEP, "步进宽度", "步進寬度", "Step Width") \
    X(FB_SHOTS, "拍摄张数", "拍攝張數", "Number of Shots") \
    X(FB_ORDER, "包围顺序", "包圍順序", "Bracket Order") \
    X(FB_ORDER_PLUS, "0 → +", "0 → +", "0 -> +") \
    X(FB_ORDER_PM, "0 → - → +", "0 → - → +", "0 -> - -> +") \
    X(FB_INTERVAL, "拍摄间隔", "拍攝間隔", "Shot Interval") \
    X(FB_INTV_MIN, "最短", "最短", "Shortest") \
    X(FB_AEL, "曝光锁定", "曝光鎖定", "Exposure Lock") \
    X(FB_MODE, "包围模式", "包圍模式", "Bracket Mode") \
    X(FB_MODE_AB_STEP, "A→B 区间 (按步长)", "A→B 區間 (按步長)", "A->B Range (Step)") \
    X(FB_MODE_AB_FIXED, "A→B 区间 (按张数)", "A→B 區間 (按張數)", "A->B Range (Shots)") \
    X(FB_MODE_MANUAL, "标准包围 (拍至 ∞)", "標準包圍 (拍至 ∞)", "Standard (to Inf)") \
    X(FB_SET_RANGE, "设定对焦区间", "設定對焦區間", "Set Focus Range") \
    X(FB_UNSET, "未设定", "未設定", "Not Set") \
    X(FB_NEED_RANGE, "未设定对焦区间\n请先执行「设定对焦区间」", "未設定對焦區間\n請先執行「設定對焦區間」", "Focus range not set.\nRun Set Focus Range first.") \
    X(FB_ADV, "高级设置", "進階設定", "Advanced") \
    X(FB_RETURN, "拍完复位焦点", "拍完復位焦點", "Reset Focus After") \
    X(FB_FAILED, "暂无法启动对焦包围", "暫無法啟動對焦包圍", "Focus Bracket unavailable") \
    X(FB_NEED_AF_LENS, "当前镜头不支持\n请安装自动对焦电子镜头", "目前鏡頭不支援\n請安裝自動對焦電子鏡頭", "Lens unsupported.\nAttach an electronic AF lens.") \
    X(LUT_EXIF, "LUT 写入照片 EXIF", "LUT 寫入相片 EXIF", "Record LUT in EXIF") \
    X(DUAL_HUD, "水平仪叠加直方图", "水平儀疊加直方圖", "Level + Histogram") \
    X(VERSION, "插件版本", "插件版本", "Plugin Version")

static inline const char *zvc_lang_pick(int mode, const char *zh_cn,
                                        const char *zh_tw, const char *en)
{
    return mode == ZVC_LANG_ZH_CN ? zh_cn :
           mode == ZVC_LANG_ZH_TW ? zh_tw : en;
}
