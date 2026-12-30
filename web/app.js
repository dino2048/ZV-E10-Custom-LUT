// ZV-E10 Custom LUT Local Web Previewer (Clean 3-Column Layout)
// Left: 14 official camera 4-stage .bin packs (grouped Core 01-11 + Add-on 12-14) + user .bin/.zvelook
// Center: ST photo upload & interactive split/single/cube-compare canvas
// Right: In-camera 6 sliders + illuminant + separate .cube reference comparison card
(function () {
  'use strict';

  const DATA = window.ZVE10_DATA;
  const ENG = window.ZVE10Engine;
  const SAMPLES = window.ZVE10Samples;

  const I18N = {
    zh: {
      wsPreview: '机内滤镜预览',
      wsCompare: '拟合对比 (.bin vs .cube)',
      uploadPhoto: '导入 ST 照片',
      viewSplit: '分屏对比',
      viewSingle: '单图预览',
      exportImg: '导出效果图',
      myPack: '自选拼包',
      packsTitle: '滤镜包 (14)',
      looksTitle: '包内滤镜',
      importBin: '+ .bin',
      searchLooks: '筛选当前包内滤镜...',
      localNote: '本地四管道模拟，照片不上传。',
      stHint: '支持直接拖入照片 · 按住空格看原图 · 导出使用原图全分辨率',
      sampleDropHint: '当前为示例图 · 直接把你的 ZV-E10 照片（JPG / ARW）拖到这里，或点此导入',
      dropHint: '松开鼠标导入照片、相机 .bin 滤镜，或对比用 .cube 文件',
      controlsTitle: '机内微调参数',
      cameraTag: '机内 .bin',
      reset: '重置',
      slStrength: '滤镜强度',
      slContrast: '对比度',
      slHighlights: '高光',
      slShadows: '阴影',
      slFade: '褪色',
      slSaturation: '饱和度',
      wbTitle: '动态色度光照模拟（24 项色度）',
      wbDaylight: '5500K 日光',
      wbTungsten: '3200K 钨丝灯',
      wbNeutral: '4300K 中性',
      wbFluorescent: '荧光灯',
      gammaTitle: '机内 Gamma 曲线 (still_sub1)',
      cubeRefTitle: '原始 .cube 目标对比',
      importCube: '+ 导入 .cube',
      cubeEmptyHint: '拖入或点击导入未压缩 .cube 目标 LUT，与左侧机内拟合滤镜实时对比色差',
      cubeSpaceTitle: '输入色彩空间',
      cubeOutTitle: '输出曲线',
      autoEv: '自动中灰 EV',
      slCubeEv: '输入曝光补偿 (EV)',
      de00Title: '机内 .bin vs 原始 .cube (ΔE00)',
      deMean: '均值',
      deMax: '最大',
      groupCore: '核心品牌包（01–11 · 默认预装）',
      groupExtra: '可选扩展包（12–14 · 光谱暗房 & GFX）',
      groupUser: '已导入的机内滤镜包',
      builderTitle: '自选滤镜拼包（最多 18 款）',
      builderDesc: '在左侧列表点击「+」加入喜欢的滤镜，导出标准 v2 滤镜包并拷入 SD 卡 ZVC/ 目录即可在相机热导入。',
      clearAll: '清空',
      exportBin: '导出相机 .bin 滤镜包',
      original: '原图 (ST 基准)',
      needCube: '请先在右侧导入一个 .cube 原始目标文件，再切换到「机内 vs .cube」对比模式。',
      arwLoaded: '已从 RAW 中提取索尼机内嵌预览图（拍摄时为 ST 模式最贴近真机）',
      builderEmpty: '尚未添加滤镜，在左侧列表中点击「+」添加。',
      packFull: '单个机内滤镜包最多包含 18 款滤镜。',
      loading: '正在加载...',
    },
    'zh-TW': {
      wsPreview: '機內濾鏡預覽',
      wsCompare: '擬合對比 (.bin vs .cube)',
      uploadPhoto: '匯入 ST 照片',
      viewSplit: '分屏對比',
      viewSingle: '單圖預覽',
      exportImg: '匯出效果圖',
      myPack: '自選拼包',
      packsTitle: '濾鏡包 (14)',
      looksTitle: '包內濾鏡',
      importBin: '+ .bin',
      searchLooks: '篩選目前包內濾鏡...',
      localNote: '本地四管道模擬，照片不上傳。',
      stHint: '支援直接拖入照片 · 按住空白鍵看原圖 · 匯出使用原圖全解析度',
      sampleDropHint: '目前為範例圖 · 直接把你的 ZV-E10 照片（JPG / ARW）拖到這裡，或點此匯入',
      dropHint: '放開滑鼠匯入照片、相機 .bin 濾鏡，或對比用 .cube 檔案',
      controlsTitle: '機內微調參數',
      cameraTag: '機內 .bin',
      reset: '重設',
      slStrength: '濾鏡強度',
      slContrast: '對比度',
      slHighlights: '亮部',
      slShadows: '陰影',
      slFade: '褪色',
      slSaturation: '飽和度',
      wbTitle: '動態色度光照模擬（24 項色度）',
      wbDaylight: '5500K 日光',
      wbTungsten: '3200K 鎢絲燈',
      wbNeutral: '4300K 中性',
      wbFluorescent: '日光燈',
      gammaTitle: '機內 Gamma 曲線 (still_sub1)',
      cubeRefTitle: '原始 .cube 目標對比',
      importCube: '+ 匯入 .cube',
      cubeEmptyHint: '拖入或點擊匯入未壓縮 .cube 目標 LUT，與左側機內擬合濾鏡即時對比色差',
      cubeSpaceTitle: '輸入色彩空間',
      cubeOutTitle: '輸出曲線',
      autoEv: '自動中灰 EV',
      slCubeEv: '輸入曝光補償 (EV)',
      de00Title: '機內 .bin vs 原始 .cube (ΔE00)',
      deMean: '均值',
      deMax: '最大',
      groupCore: '核心品牌包（01–11 · 預設預裝）',
      groupExtra: '可選擴充包（12–14 · 光譜暗房 & GFX）',
      groupUser: '已匯入的機內濾鏡包',
      builderTitle: '自選濾鏡拼包（最多 18 款）',
      builderDesc: '在左側清單點擊「+」加入喜歡的濾鏡，匯出標準 v2 濾鏡包並拷入 SD 卡 ZVC/ 目錄即可在相機熱匯入。',
      clearAll: '清空',
      exportBin: '匯出相機 .bin 濾鏡包',
      original: '原圖 (ST 基準)',
      needCube: '請先在右側匯入一個 .cube 原始目標檔案，再切換到「擬合對比」模式。',
      arwLoaded: '已從 RAW 中擷取索尼機內嵌預覽圖（拍攝時為 ST 模式最貼近實機）',
      builderEmpty: '尚未加入濾鏡，在左側清單中點擊「+」加入。',
      packFull: '單個機內濾鏡包最多包含 18 款濾鏡。',
      loading: '正在載入...',
    },
    en: {
      wsPreview: 'Camera Preview',
      wsCompare: 'Compare (.bin vs .cube)',
      uploadPhoto: 'Open ST Photo',
      viewSplit: 'Split',
      viewSingle: 'Single',
      exportImg: 'Export JPG',
      myPack: 'Pack Builder',
      packsTitle: 'Packs (14)',
      looksTitle: 'Looks',
      importBin: '+ .bin',
      searchLooks: 'Filter looks in pack...',
      localNote: '100% local 4-stage ISP preview.',
      stHint: 'Drag & drop photo here · Hold Space for original · Full-res JPG export',
      sampleDropHint: 'Sample scene · Drag & drop your ZV-E10 photo (JPG / ARW) here, or click to open',
      dropHint: 'Drop a photo, camera .bin/.zvelook, or reference .cube file here',
      controlsTitle: 'In-Camera Sliders',
      cameraTag: 'Camera .bin',
      reset: 'Reset',
      slStrength: 'Strength',
      slContrast: 'Contrast',
      slHighlights: 'Highlights',
      slShadows: 'Shadows',
      slFade: 'Fade',
      slSaturation: 'Saturation',
      wbTitle: 'Dynamic Chroma Illuminant (coef24)',
      wbDaylight: '5500K Daylight',
      wbTungsten: '3200K Tungsten',
      wbNeutral: '4300K Neutral',
      wbFluorescent: 'Fluorescent',
      gammaTitle: 'In-Camera Gamma (still_sub1)',
      cubeRefTitle: 'Reference .cube Target',
      importCube: '+ Load .cube',
      cubeEmptyHint: 'Drop or load an uncompressed .cube target LUT here to compare side-by-side against the camera .bin look',
      cubeSpaceTitle: 'Input Color Space',
      cubeOutTitle: 'Output Transfer',
      autoEv: 'Auto Mid-Gray EV',
      slCubeEv: 'Pre-LUT Exposure (EV)',
      de00Title: 'Camera .bin vs Target .cube (ΔE00)',
      deMean: 'Mean',
      deMax: 'Max',
      groupCore: 'Core Brand Packs (01–11 · Default)',
      groupExtra: 'Optional Add-On Packs (12–14)',
      groupUser: 'Imported Camera Packs',
      builderTitle: 'Custom Pack Builder (Max 18)',
      builderDesc: 'Click "+" on any look in the left sidebar, then export a camera-ready v2 .bin bundle for SD card ZVC/ hot-import.',
      clearAll: 'Clear',
      exportBin: 'Export Camera .bin Bundle',
      original: 'Original (ST Base)',
      needCube: 'Load a reference .cube file on the right first to compare Camera vs .cube.',
      arwLoaded: 'Extracted embedded in-camera JPEG preview from Sony RAW (most accurate in ST mode).',
      builderEmpty: 'No looks added yet. Click "+" beside any look to add it.',
      packFull: 'A single camera bundle holds at most 18 looks.',
      loading: 'Loading...',
    },
  };

  function detectInitialLang() {
    try {
      const saved = localStorage.getItem('zvc_web_lang');
      if (saved === 'zh' || saved === 'zh-TW' || saved === 'en') return saved;
    } catch (_) {}
    const langs = (navigator.languages && navigator.languages.length) ? navigator.languages : [navigator.language || 'en'];
    for (const raw of langs) {
      const l = String(raw || '').toLowerCase();
      if (l.startsWith('zh')) {
        if (l.includes('tw') || l.includes('hk') || l.includes('mo') || l.includes('hant')) return 'zh-TW';
        return 'zh';
      }
      if (l.startsWith('en')) return 'en';
    }
    return 'en';
  }

  const state = {
    lang: detectInitialLang(),
    ws: 'preview',   // 'preview' | 'compare'
    view: 'split',   // 'split' | 'single'
    wipe: 0.5,
    peekOriginal: false,
    packs: new Map(), // key -> { group, labelZh, labelEn, looks, loaded, meta }
    currentPackKey: '',
    lookA: null,      // Active camera 4-stage look (left)
    refCube: null,    // Optional reference .cube target (compare mode)
    slidersA: { strength10: 10, contrast: 0, highlights: 0, shadows: 0, fade: 0, saturation: 0 },
    slidersCube: { strength10: 10, cubeSpace: 'srgb', cubeOutTransfer: 'srgb', evShift: 0.0 },
    wb: { w1_q10: 1348, w2_q10: 0 },
    bakedA: null,
    bakedCube: null,
    origCanvas: null,
    srcCanvas: null,
    srcImageData: null,
    gradedA: null,
    gradedCube: null,
    photoLabel: '',
    photoExif: null,
    photoIsUser: false,
    photoIsRaw: false,
    builderLooks: [],
  };

  // --- Pure-JS EXIF + Sony MakerNote Parser (Model, Software, CreativeStyle 0xB020, PictureEffect 0xB02F, ZVC tag) ---
  function parseTiffExif(dv, tiffStart, maxLen) {
    if (tiffStart + 8 > maxLen) return null;
    const bom = dv.getUint16(tiffStart, false);
    const le = bom === 0x4949;
    if (!le && bom !== 0x4d4d) return null;
    if (dv.getUint16(tiffStart + 2, le) !== 42) return null;

    const readAscii = (off, count) => {
      if (off < 0 || off + count > maxLen) return '';
      let s = '';
      for (let i = 0; i < count; i++) {
        const ch = dv.getUint8(off + i);
        if (ch === 0) break;
        if (ch >= 32 && ch < 127) s += String.fromCharCode(ch);
      }
      return s.trim();
    };

    const readIfd = (ifdOff) => {
      const map = new Map();
      if (ifdOff < 0 || ifdOff + 2 > maxLen) return map;
      const n = dv.getUint16(ifdOff, le);
      if (n > 200 || ifdOff + 2 + n * 12 > maxLen) return map;
      for (let i = 0; i < n; i++) {
        const e = ifdOff + 2 + i * 12;
        const tag = dv.getUint16(e, le);
        const type = dv.getUint16(e + 2, le);
        const count = dv.getUint32(e + 4, le);
        const typeSizes = { 1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 7: 1, 9: 4, 10: 8 };
        const total = (typeSizes[type] || 1) * count;
        const valOff = total <= 4 ? (e + 8) : (tiffStart + dv.getUint32(e + 8, le));
        map.set(tag, { type, count, valOff });
      }
      return map;
    };

    const ifd0Off = tiffStart + dv.getUint32(tiffStart + 4, le);
    const ifd0 = readIfd(ifd0Off);
    const meta = { model: '', software: '', desc: '', userComment: '', creativeStyle: '', pictureEffect: 0 };

    if (ifd0.has(0x0110)) { const t0 = ifd0.get(0x0110); meta.model = readAscii(t0.valOff, t0.count); }
    if (ifd0.has(0x0131)) { const t0 = ifd0.get(0x0131); meta.software = readAscii(t0.valOff, t0.count); }
    if (ifd0.has(0x010e)) { const t0 = ifd0.get(0x010e); meta.desc = readAscii(t0.valOff, t0.count); }

    if (ifd0.has(0x8769)) {
      const exifPtr = tiffStart + dv.getUint32(ifd0.get(0x8769).valOff, le);
      const exifIfd = readIfd(exifPtr);
      // ExifIFD 0x9286 UserComment: ZV-E10 Custom LUT writes "ASCII\0\0\0LUT:<name> ..." in-place
      if (exifIfd.has(0x9286)) {
        const uc = exifIfd.get(0x9286);
        if (uc.count >= 8 && uc.valOff + uc.count <= maxLen) {
          const head = readAscii(uc.valOff, 8);
          const off = head === 'ASCII' ? (uc.valOff + 8) : uc.valOff;
          const cnt = head === 'ASCII' ? (uc.count - 8) : uc.count;
          meta.userComment = readAscii(off, cnt);
        }
      }
      if (exifIfd.has(0x927c)) {
        const mn = exifIfd.get(0x927c);
        // Sony MakerNote starts directly with IFD count (or after "SONY DSC \0\0\0" 12-byte header)
        let mnOff = mn.valOff;
        if (mnOff + 12 <= maxLen && readAscii(mnOff, 9) === 'SONY DSC') mnOff += 12;
        const mnIfd = readIfd(mnOff);
        if (mnIfd.has(0xb020)) {
          const cs = mnIfd.get(0xb020);
          meta.creativeStyle = readAscii(cs.valOff, cs.count);
        }
        if (mnIfd.has(0xb02f)) {
          const pe = mnIfd.get(0xb02f);
          if (pe.valOff + 2 <= maxLen) meta.pictureEffect = dv.getUint16(pe.valOff, le);
        }
      }
    }
    return meta;
  }

  function parseExifFromBuffer(ab) {
    const dv = new DataView(ab);
    const len = ab.byteLength;
    if (len < 16) return null;
    // Direct TIFF / ARW header
    const b0 = dv.getUint16(0, false);
    if (b0 === 0x4949 || b0 === 0x4d4d) return parseTiffExif(dv, 0, len);
    // JPEG APP1 Exif
    if (b0 !== 0xffd8) return null;
    let pos = 2;
    while (pos + 4 <= len) {
      const marker = dv.getUint16(pos, false);
      if ((marker & 0xff00) !== 0xff00) break;
      if (marker === 0xffda || marker === 0xffd9) break;
      const segLen = dv.getUint16(pos + 2, false);
      if (marker === 0xffe1 && pos + 10 <= len) {
        if (dv.getUint32(pos + 4, false) === 0x45786966 && dv.getUint16(pos + 8, false) === 0x0000) {
          return parseTiffExif(dv, pos + 10, Math.min(len, pos + 2 + segLen));
        }
      }
      pos += 2 + segLen;
    }
    return null;
  }

  function updateExifBadge(meta, isRaw) {
    const badge = $('exifBadge');
    const isCN = state.lang === 'zh';
    const isTW = state.lang === 'zh-TW';
    const pick = (cn, tw, en) => (isCN ? cn : (isTW ? tw : en));
    if (!state.photoIsUser) {
      badge.classList.add('hidden');
      return;
    }
    if (!meta || (!meta.model && !meta.software && !meta.creativeStyle)) {
      badge.classList.remove('hidden', 'ok', 'warn', 'info');
      badge.classList.add('info');
      badge.textContent = pick(
        'ℹ 无 EXIF（可能经压缩或非原机直出）',
        'ℹ 無 EXIF（可能經壓縮或非原機直出）',
        'ℹ No EXIF (compressed or non-SOOC)'
      );
      return;
    }
    const isZve10 = /ZV-E10/i.test(meta.model || '');
    const sw = meta.software || '';
    const isSooc = isZve10 && /^ZV-E10\s+v/i.test(sw);
    const isSonyDesktop = /Imaging\s*Edge|Image\s*Data\s*Converter|PlayMemories/i.test(sw);
    const cs = meta.creativeStyle || '';
    const isSt = !cs || /^Standard$/i.test(cs);
    const lutTag = (meta.userComment && /^(LUT|ZVC)[:\s]/i.test(meta.userComment))
      ? meta.userComment
      : ((meta.desc && /(LUT|ZVC)[:\s]/i.test(meta.desc)) ? meta.desc : '');
    const hasZvc = Boolean(lutTag);
    const warnings = [];
    const infos = [];

    if (!isZve10 && meta.model) {
      warnings.push(pick(`机型 ${meta.model}（非 ZV-E10）`, `機型 ${meta.model}（非 ZV-E10）`, `Camera ${meta.model} (not ZV-E10)`));
    }
    if (isSonyDesktop) {
      infos.push(pick(
        'Imaging Edge 导出（桌面端默认提亮暗部/DRO，建议直接拖 .ARW 原片或机内 ST 更准）',
        'Imaging Edge 匯出（桌面端預設提亮暗部/DRO，建議直接拖 .ARW 原檔或機內 ST 更準）',
        'Imaging Edge export (desktop DRO lifts shadows; drop .ARW or SOOC ST JPG for best match)'
      ));
    } else if (sw && !/^ZV-E10\s+v/i.test(sw) && !/^ILCE-/i.test(sw)) {
      warnings.push(pick(`第三方软件导出 (${sw})`, `第三方軟體匯出 (${sw})`, `Exported via ${sw}`));
    }
    if (cs && !isSt) {
      warnings.push(pick(`原创意风格: ${cs}（非 ST）`, `原創意風格: ${cs}（非 ST）`, `Creative Style: ${cs} (not ST)`));
    }
    if (meta.pictureEffect && meta.pictureEffect !== 0) {
      warnings.push(pick('开启了照片效果', '開啟了相片效果', 'Picture Effect active'));
    }
    if (hasZvc) {
      warnings.push(pick(
        `已套过机内滤镜 (${lutTag})，再叠加会双重调色`,
        `已套過機內濾鏡 (${lutTag})，再疊加會雙重調色`,
        `Already has Custom LUT (${lutTag}) — avoid double-grading`
      ));
    }

    const csLabel = cs ? pick(`创意风格: ${cs}`, `創意風格: ${cs}`, `Style: ${cs}`) : '';
    badge.classList.remove('hidden', 'ok', 'warn', 'info');
    if (isZve10 && isSooc && isSt && !hasZvc && !meta.pictureEffect) {
      badge.classList.add('ok');
      badge.textContent = pick(
        `✓ ZV-E10 · ${csLabel || '创意风格: Standard'} · 原片直出${isRaw ? ' (RAW预览)' : ''}`,
        `✓ ZV-E10 · ${csLabel || '創意風格: Standard'} · 原片直出${isRaw ? ' (RAW預覽)' : ''}`,
        `✓ ZV-E10 · ${csLabel || 'Style: Standard'} · SOOC${isRaw ? ' (RAW preview)' : ''}`
      );
      showNotice('', 0);
    } else if (warnings.length) {
      badge.classList.add('warn');
      const parts = [meta.model, (cs && isSt) ? csLabel : '', ...warnings].filter(Boolean);
      badge.textContent = `⚠ ${parts.join(' · ')}`;
      badge.title = pick(
        `提示：${warnings.join('；')} — 若经过第三方调色或非 ST 基准，模拟效果可能与真机直出略有差异。`,
        `提示：${warnings.join('；')} — 若經過第三方調色或非 ST 基準，模擬效果可能與實機直出略有差異。`,
        `Note: ${warnings.join('; ')} — preview may differ slightly from in-camera SOOC if edited or non-ST.`
      );
      showNotice('', 0);
    } else if (infos.length) {
      badge.classList.add('info');
      badge.textContent = `ℹ ${[meta.model, csLabel, ...infos].filter(Boolean).join(' · ')}`;
      showNotice('', 0);
    } else {
      badge.classList.add('info');
      badge.textContent = [meta.model, csLabel].filter(Boolean).join(' · ');
    }
  }

  const $ = id => document.getElementById(id);
  const t = key => (I18N[state.lang] && I18N[state.lang][key]) || key;

  function showNotice(msg, ms = 0) {
    const el = $('noticeBanner');
    if (!msg) { el.classList.add('hidden'); return; }
    el.textContent = msg;
    el.classList.remove('hidden');
    if (ms > 0) setTimeout(() => { if (el.textContent === msg) el.classList.add('hidden'); }, ms);
  }

  function packLabel(p) {
    if (state.lang === 'zh') return p.labelZh;
    if (state.lang === 'zh-TW') return p.labelZhTW || p.labelZh;
    return p.labelEn;
  }

  function applyI18n() {
    document.documentElement.lang = state.lang === 'zh' ? 'zh-CN' : (state.lang === 'zh-TW' ? 'zh-TW' : 'en');
    $('btnLang').textContent = state.lang === 'zh' ? '繁體' : (state.lang === 'zh-TW' ? 'EN' : '简中');
    document.querySelectorAll('[data-i18n]').forEach(el => {
      el.textContent = t(el.dataset.i18n);
    });
    document.querySelectorAll('[data-i18n-placeholder]').forEach(el => {
      el.placeholder = t(el.dataset.i18nPlaceholder);
    });
    populateSampleSelect();
    renderPackList();
    renderLookList();
    renderBuilderList();
    updateStageTags();
    updateExifBadge(state.photoExif, state.photoIsRaw);
  }

  function populateSampleSelect() {
    const sel = $('sampleSelect');
    const cur = sel.value || 'studio';
    sel.innerHTML = '';
    for (const s of SAMPLES.list) {
      const opt = document.createElement('option');
      opt.value = s.key;
      opt.textContent = state.lang === 'en' ? s.en : s.zh;
      sel.appendChild(opt);
    }
    sel.value = cur;
  }

  // --- Photo Loading ---
  function setSourceCanvas(canvas, label) {
    state.origCanvas = canvas;
    const maxEdge = 2560;
    let w = canvas.width, h = canvas.height;
    if (Math.max(w, h) > maxEdge) {
      const ratio = maxEdge / Math.max(w, h);
      w = Math.round(w * ratio);
      h = Math.round(h * ratio);
    }
    const c = document.createElement('canvas');
    c.width = w; c.height = h;
    c.getContext('2d').drawImage(canvas, 0, 0, w, h);
    state.srcCanvas = c;
    state.srcImageData = c.getContext('2d').getImageData(0, 0, w, h);
    state.gradedA = new ImageData(w, h);
    state.gradedCube = new ImageData(w, h);
    state.photoLabel = label;
    const prev = $('previewCanvas');
    prev.width = w; prev.height = h;
    const origTag = (canvas.width !== w) ? ` (原图 ${canvas.width}×${canvas.height})` : '';
    $('photoMeta').textContent = `${label} · 预览 ${w}×${h}${origTag}`;
    regradeAll();
  }

  function loadSample(key) {
    state.photoExif = null;
    state.photoIsUser = false;
    state.photoIsRaw = false;
    $('exifBadge').classList.add('hidden');
    $('sampleDropPill').classList.remove('hidden');
    const c = SAMPLES.renderSampleToCanvas(key, 1800, 1200);
    const meta = SAMPLES.list.find(x => x.key === key);
    setSourceCanvas(c, meta ? (state.lang === 'zh' ? meta.zh : meta.en) : key);
  }

  async function loadPhotoFile(file) {
    try {
      if (file.size > 128 * 1024 * 1024) throw new Error('File exceeds 128 MB limit');
      let blob = file;
      const lower = file.name.toLowerCase();
      const isRaw = lower.endsWith('.arw') || lower.endsWith('.dng');
      let exifMeta = null;
      if (isRaw) {
        const ab = await file.slice(0, 12 * 1024 * 1024).arrayBuffer();
        exifMeta = parseExifFromBuffer(ab);
        blob = ENG.extractEmbeddedJpegFromRaw(ab);
        if (!exifMeta || !exifMeta.creativeStyle) {
          const jAb = await blob.slice(0, 262144).arrayBuffer();
          const jMeta = parseExifFromBuffer(jAb);
          if (jMeta) exifMeta = jMeta;
        }
      } else if (lower.endsWith('.jpg') || lower.endsWith('.jpeg')) {
        const head = await file.slice(0, 262144).arrayBuffer();
        exifMeta = parseExifFromBuffer(head);
      }
      state.photoExif = exifMeta;
      state.photoIsUser = true;
      state.photoIsRaw = isRaw;
      const url = URL.createObjectURL(blob);
      const img = new Image();
      img.onload = () => {
        const c = document.createElement('canvas');
        c.width = img.naturalWidth; c.height = img.naturalHeight;
        c.getContext('2d').drawImage(img, 0, 0);
        URL.revokeObjectURL(url);
        $('sampleDropPill').classList.add('hidden');
        setSourceCanvas(c, file.name);
        updateExifBadge(exifMeta, isRaw);
      };
      img.onerror = () => {
        URL.revokeObjectURL(url);
        showNotice(`Failed to decode image: ${file.name}`, 5000);
      };
      img.src = url;
    } catch (err) {
      showNotice(err.message || String(err), 6000);
    }
  }

  // --- Official & User Camera Pack Loading ---
  async function ensurePackLoaded(key) {
    const p = state.packs.get(key);
    if (!p || p.loaded || !p.meta) return p ? p.looks : [];
    const url = `./looks/bundles/${p.meta.file}`;
    const resp = await fetch(url);
    if (!resp.ok) throw new Error(`HTTP ${resp.status} loading ${p.meta.file}`);
    const ab = await resp.arrayBuffer();
    const unpacked = ENG.unpackBundle(ab);
    p.looks = unpacked.looks;
    p.loaded = true;
    return p.looks;
  }

  async function importCameraBinFiles(files) {
    let firstLook = null;
    let firstPackKey = '';
    for (const file of files) {
      try {
        const lower = file.name.toLowerCase();
        if (lower.endsWith('.bin')) {
          const ab = await file.arrayBuffer();
          const res = ENG.unpackBundle(ab);
          const pkKey = `user:${file.name}`;
          state.packs.set(pkKey, {
            group: 'user',
            labelZh: `${file.name} (${res.count})`,
            labelEn: `${file.name} (${res.count})`,
            looks: res.looks,
            loaded: true,
          });
          firstPackKey = pkKey;
          if (!firstLook && res.looks.length) firstLook = res.looks[0];
        } else if (lower.endsWith('.zvelook') || lower.endsWith('.json')) {
          const txt = await file.text();
          const look = ENG.parseZveLookJson(txt);
          const pkKey = 'user:zvelook';
          if (!state.packs.has(pkKey)) {
            state.packs.set(pkKey, {
              group: 'user',
              labelZh: '已导入单款 .zvelook',
              labelEn: 'Imported .zvelook',
              looks: [],
              loaded: true,
            });
          }
          const pk = state.packs.get(pkKey);
          pk.looks.unshift(look);
          firstPackKey = pkKey;
          if (!firstLook) firstLook = look;
        }
      } catch (err) {
        showNotice(`${file.name}: ${err.message}`, 6000);
      }
    }
    if (firstPackKey) state.currentPackKey = firstPackKey;
    renderPackList();
    renderLookList();
    if (firstLook) selectCameraLook(firstLook);
  }

  async function loadReferenceCubeFile(file) {
    try {
      const txt = await file.text();
      const look = ENG.parseCubeText(txt, file.name);
      let initSpace = 'srgb';
      let initOutTransfer = 'srgb';
      let initEv = 0.0;
      if (/f[-_ ]?log\s*2\s*c/i.test(file.name)) {
        initSpace = 'flog2c-zve10'; initOutTransfer = 'gamma22';
      } else if (/f[-_ ]?log\s*2/i.test(file.name)) {
        initSpace = 'flog2-zve10'; initOutTransfer = 'gamma22';
      } else if (/f[-_ ]?log/i.test(file.name)) {
        initSpace = 'flog-zve10'; initOutTransfer = 'gamma22';
      } else if (/s[-_ ]?log\s*3/i.test(file.name)) {
        initSpace = 'slog3';
        initEv = ENG.autoAlignCubeEv(look, initSpace, initOutTransfer);
      } else if (/v[-_ ]?log/i.test(file.name)) {
        initSpace = 'vlog';
        initEv = ENG.autoAlignCubeEv(look, initSpace, initOutTransfer);
      }
      if (look.isFujiOfficial) initOutTransfer = 'gamma22';

      state.refCube = look;
      state.slidersCube = {
        strength10: 10,
        cubeSpace: initSpace,
        cubeOutTransfer: initOutTransfer,
        evShift: initEv,
      };
      syncCubeUI();
      setWorkspace('compare');
      regradeCube();
    } catch (err) {
      showNotice(`${file.name}: ${err.message}`, 6000);
    }
  }

  function clearReferenceCube() {
    state.refCube = null;
    state.bakedCube = null;
    syncCubeUI();
    compositeStage();
  }

  // --- Two-Level Sidebar: Col 1 (Pack List) + Col 2 (Looks in Selected Pack) ---
  async function selectPack(key) {
    state.currentPackKey = key;
    renderPackList();
    const p = state.packs.get(key);
    if (!p) return;
    if (!p.loaded && p.meta) {
      $('lookList').innerHTML = `<div class="pack-group-hdr">${t('loading')}</div>`;
      try {
        await ensurePackLoaded(key);
      } catch (err) {
        showNotice(err.message, 5000);
        return;
      }
    }
    renderLookList();
  }

  function renderPackList() {
    const list = $('packList');
    list.innerHTML = '';
    const groups = [
      { id: 'user', titleKey: 'groupUser' },
      { id: 'core', titleKey: 'groupCore' },
      { id: 'extra', titleKey: 'groupExtra' },
    ];
    for (const grp of groups) {
      const entries = [...state.packs.entries()].filter(([, p]) => p.group === grp.id);
      if (!entries.length) continue;
      const hdr = document.createElement('div');
      hdr.className = 'pack-group-hdr';
      hdr.textContent = t(grp.titleKey);
      list.appendChild(hdr);

      for (const [key, p] of entries) {
        const btn = document.createElement('button');
        btn.type = 'button';
        btn.className = 'pack-item' + (state.currentPackKey === key ? ' active' : '');
        const lbl = document.createElement('span');
        lbl.className = 'pack-item-label';
        lbl.textContent = packLabel(p);
        lbl.title = lbl.textContent;
        btn.appendChild(lbl);
        btn.onclick = () => selectPack(key);
        list.appendChild(btn);
      }
    }
  }

  function renderLookList() {
    const container = $('lookList');
    container.innerHTML = '';
    const p = state.packs.get(state.currentPackKey);
    $('currentPackTitle').textContent = p ? packLabel(p) : t('looksTitle');
    if (!p || !p.loaded) return;

    const q = ($('lookSearch').value || '').trim().toLowerCase();
    const builderIds = new Set(state.builderLooks.map(l => l.id));

    p.looks.forEach((look, idx) => {
      if (q && !look.name.toLowerCase().includes(q) && !look.id.toLowerCase().includes(q)) return;
      const row = document.createElement('div');
      row.className = 'look-item' + (state.lookA === look ? ' active-a' : '');

      const num = document.createElement('span');
      num.className = 'look-idx';
      num.textContent = String(idx + 1).padStart(2, '0');

      const name = document.createElement('span');
      name.className = 'look-name';
      name.textContent = look.name;
      name.title = `${look.name} (${look.id})`;

      const actions = document.createElement('div');
      actions.className = 'look-actions';
      const btnAdd = document.createElement('button');
      btnAdd.type = 'button';
      const isAdded = builderIds.has(look.id);
      btnAdd.className = 'icon-btn' + (isAdded ? ' added' : '');
      btnAdd.textContent = isAdded ? '✓' : '+';
      btnAdd.title = 'Add to Custom Pack';
      btnAdd.onclick = e => { e.stopPropagation(); toggleBuilderLook(look); };
      actions.appendChild(btnAdd);

      row.append(num, name, actions);
      row.onclick = () => selectCameraLook(look);
      container.appendChild(row);
    });
  }

  function selectCameraLook(look) {
    state.lookA = look;
    state.slidersA = Object.assign(
      { strength10: 10, contrast: 0, highlights: 0, shadows: 0, fade: 0, saturation: 0 },
      look.defaults || {}
    );
    syncSlidersUI();
    renderLookList();
    updateStageTags();
    regradeCamera();
  }

  function syncSlidersUI() {
    const sl = state.slidersA;
    const nm = state.lookA ? state.lookA.name : '—';
    $('activeLookName').textContent = nm;
    $('compareLookAName').textContent = nm;
    $('slStrength').value = sl.strength10; $('valStrength').textContent = sl.strength10;
    $('slContrast').value = sl.contrast; $('valContrast').textContent = sl.contrast;
    $('slHighlights').value = sl.highlights; $('valHighlights').textContent = sl.highlights;
    $('slShadows').value = sl.shadows; $('valShadows').textContent = sl.shadows;
    $('slFade').value = sl.fade; $('valFade').textContent = sl.fade;
    $('slSaturation').value = sl.saturation; $('valSaturation').textContent = sl.saturation;
  }

  function syncCubeUI() {
    const has = Boolean(state.refCube);
    $('cubeDropEmpty').classList.toggle('hidden', has);
    $('cubeOptsBox').classList.toggle('hidden', !has);
    $('btnClearCube').classList.toggle('hidden', !has);
    if (has) {
      $('refCubeName').textContent = state.refCube.name;
      $('cubeSpaceSelect').value = state.slidersCube.cubeSpace || 'srgb';
      $('cubeOutTransferSelect').value = state.slidersCube.cubeOutTransfer || 'srgb';
      const ev = Number(state.slidersCube.evShift || 0);
      $('slCubeEv').value = ev;
      $('valCubeEv').textContent = `${ev >= 0 ? '+' : ''}${ev.toFixed(1)} EV`;
    }
  }

  function setWorkspace(ws) {
    state.ws = ws;
    $('workspaceTabs').querySelectorAll('.ws-tab').forEach(b => {
      b.classList.toggle('active', b.dataset.ws === ws);
    });
    $('rightPreviewPane').classList.toggle('hidden', ws !== 'preview');
    $('rightComparePane').classList.toggle('hidden', ws !== 'compare');
    if (ws === 'compare') {
      state.view = 'split';
      $('viewSwitch').querySelectorAll('.seg-btn').forEach(b => {
        b.classList.toggle('active', b.dataset.view === 'split');
      });
    }
    compositeStage();
  }

  function setView(view) {
    state.view = view;
    $('viewSwitch').querySelectorAll('.seg-btn').forEach(b => {
      b.classList.toggle('active', b.dataset.view === view);
    });
    compositeStage();
  }

  // --- Rendering ---
  function regradeCamera() {
    if (!state.srcImageData || !state.lookA) return;
    const t0 = performance.now();
    state.bakedA = ENG.bakeRecipeCube33(state.lookA, { ...state.slidersA, ...state.wb });
    ENG.applyLut33ToImageData(state.srcImageData.data, state.gradedA.data, state.bakedA.data);
    $('renderMs').textContent = `${(performance.now() - t0).toFixed(1)} ms`;
    compositeStage();
    drawGammaCurve();
    updateDE00Card();
  }

  function regradeCube() {
    if (!state.srcImageData || !state.refCube) return;
    state.bakedCube = ENG.bakeRecipeCube33(state.refCube, { ...state.slidersCube, ...state.wb });
    ENG.applyLut33ToImageData(state.srcImageData.data, state.gradedCube.data, state.bakedCube.data);
    compositeStage();
    updateDE00Card();
  }

  function regradeAll() {
    regradeCamera();
    if (state.refCube) regradeCube();
    else compositeStage();
  }

  function compositeStage() {
    const canvas = $('previewCanvas');
    if (!state.srcImageData || !canvas.width) return;
    const ctx = canvas.getContext('2d');
    const w = canvas.width, h = canvas.height;

    if (state.peekOriginal) {
      ctx.putImageData(state.srcImageData, 0, 0);
      $('wipeLine').classList.add('hidden');
      updateStageTags();
      return;
    }

    if (state.view === 'single') {
      ctx.putImageData(state.lookA ? state.gradedA : state.srcImageData, 0, 0);
      $('wipeLine').classList.add('hidden');
    } else {
      const compareCube = state.ws === 'compare' && state.refCube;
      const leftData = compareCube
        ? (state.lookA ? state.gradedA : state.srcImageData)
        : state.srcImageData;
      const rightData = compareCube
        ? state.gradedCube
        : (state.lookA ? state.gradedA : state.srcImageData);
      const splitPx = Math.round(w * state.wipe);
      ctx.putImageData(rightData, 0, 0);
      if (splitPx > 0) ctx.putImageData(leftData, 0, 0, 0, 0, splitPx, h);
      positionWipeLine();
    }
    updateStageTags();
  }

  function positionWipeLine() {
    const line = $('wipeLine');
    if (state.view === 'single' || state.peekOriginal) {
      line.classList.add('hidden');
      return;
    }
    const canvas = $('previewCanvas');
    const box = $('stageBox');
    const cr = canvas.getBoundingClientRect();
    const br = box.getBoundingClientRect();
    line.style.left = `${(cr.left - br.left) + cr.width * state.wipe}px`;
    line.style.top = `${cr.top - br.top}px`;
    line.style.height = `${cr.height}px`;
    line.classList.remove('hidden');
  }

  function updateStageTags() {
    const tl = $('tagLeft'), tr = $('tagRight');
    if (state.peekOriginal) {
      tl.textContent = t('original');
      tl.classList.remove('hidden'); tr.classList.add('hidden');
      return;
    }
    if (state.view === 'single') {
      tl.classList.add('hidden');
      tr.textContent = state.lookA ? `[.bin] ${state.lookA.name}` : t('original');
      tr.classList.remove('hidden');
    } else if (state.ws === 'compare' && state.refCube) {
      tl.textContent = `[.bin] ${state.lookA ? state.lookA.name : '—'}`;
      tr.textContent = `[.cube] ${state.refCube.name}`;
      tl.classList.remove('hidden'); tr.classList.remove('hidden');
    } else {
      tl.textContent = t('original');
      tr.textContent = state.lookA ? `[.bin] ${state.lookA.name}` : '—';
      tl.classList.remove('hidden'); tr.classList.remove('hidden');
    }
  }

  function drawGammaCurve() {
    const c = $('gammaCanvas');
    const ctx = c.getContext('2d');
    const w = c.width, h = c.height;
    ctx.clearRect(0, 0, w, h);
    ctx.strokeStyle = '#242a36'; ctx.lineWidth = 1;
    for (let k = 1; k < 4; k++) {
      ctx.beginPath(); ctx.moveTo((w * k) / 4, 0); ctx.lineTo((w * k) / 4, h); ctx.stroke();
      ctx.beginPath(); ctx.moveTo(0, (h * k) / 4); ctx.lineTo(w, (h * k) / 4); ctx.stroke();
    }
    ctx.strokeStyle = 'rgba(148,163,184,0.45)';
    ctx.setLineDash([4, 3]);
    ctx.beginPath();
    for (let i = 0; i < 96; i++) {
      const x = (i / 95) * w;
      const y = h - (ENG.STOCK_GAMMA[i] / 1023) * (h - 8) - 4;
      if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
    }
    ctx.stroke();
    ctx.setLineDash([]);
    if (state.bakedA && state.bakedA.gammaSub0) {
      ctx.strokeStyle = '#f59e0b'; ctx.lineWidth = 2;
      ctx.beginPath();
      for (let i = 0; i < 96; i++) {
        const x = (i / 95) * w;
        const y = h - (state.bakedA.gammaSub0[i] / 1023) * (h - 8) - 4;
        if (i === 0) ctx.moveTo(x, y); else ctx.lineTo(x, y);
      }
      ctx.stroke();
    }
  }

  function updateDE00Card() {
    if (state.bakedA && state.bakedCube) {
      const res = ENG.compareLutsDE00(state.bakedA.data, state.bakedCube.data);
      $('deMeanVal').textContent = res.mean.toFixed(2);
      $('deP95Val').textContent = res.p95.toFixed(2);
      $('deMaxVal').textContent = res.max.toFixed(2);
    } else {
      $('deMeanVal').textContent = '—';
      $('deP95Val').textContent = '—';
      $('deMaxVal').textContent = '—';
    }
  }

  // --- Custom Pack Builder ---
  function toggleBuilderLook(look) {
    const idx = state.builderLooks.findIndex(l => l.id === look.id);
    if (idx >= 0) {
      state.builderLooks.splice(idx, 1);
    } else {
      if (state.builderLooks.length >= ENG.MAX_PACK_SLOTS) { showNotice(t('packFull'), 4000); return; }
      state.builderLooks.push(look);
    }
    renderBuilderList();
    renderLookList();
  }

  function renderBuilderList() {
    $('builderCount').textContent = `${state.builderLooks.length}/${ENG.MAX_PACK_SLOTS}`;
    const list = $('builderList');
    list.innerHTML = '';
    if (!state.builderLooks.length) {
      const p = document.createElement('p');
      p.className = 'drawer-desc';
      p.textContent = t('builderEmpty');
      list.appendChild(p);
      return;
    }
    state.builderLooks.forEach((look, idx) => {
      const row = document.createElement('div');
      row.className = 'builder-item';
      const label = document.createElement('span');
      label.textContent = `${String(idx + 1).padStart(2, '0')}. ${look.name}`;
      const grp = document.createElement('div');
      grp.className = 'look-actions';
      const up = document.createElement('button');
      up.className = 'icon-btn'; up.textContent = '↑';
      up.onclick = () => {
        if (idx > 0) {
          [state.builderLooks[idx - 1], state.builderLooks[idx]] = [state.builderLooks[idx], state.builderLooks[idx - 1]];
          renderBuilderList();
        }
      };
      const rm = document.createElement('button');
      rm.className = 'icon-btn'; rm.textContent = '✕';
      rm.onclick = () => { state.builderLooks.splice(idx, 1); renderBuilderList(); renderLookList(); };
      grp.append(up, rm);
      row.append(label, grp);
      list.appendChild(row);
    });
  }

  function exportCustomBin() {
    if (!state.builderLooks.length) { showNotice(t('builderEmpty'), 3000); return; }
    try {
      const bytes = ENG.packBundleV2(state.builderLooks);
      ENG.unpackBundle(bytes.buffer);
      let fname = ($('exportPackName').value || 'my-custom-pack.bin').trim();
      if (!fname.toLowerCase().endsWith('.bin')) fname += '.bin';
      const url = URL.createObjectURL(new Blob([bytes], { type: 'application/octet-stream' }));
      const a = document.createElement('a');
      a.href = url; a.download = fname; a.click();
      URL.revokeObjectURL(url);
    } catch (err) {
      showNotice(err.message, 5000);
    }
  }

  // --- Wire Events ---
  function wireEvents() {
    $('btnLang').onclick = () => {
      state.lang = state.lang === 'zh' ? 'zh-TW' : (state.lang === 'zh-TW' ? 'en' : 'zh');
      try { localStorage.setItem('zvc_web_lang', state.lang); } catch (_) {}
      applyI18n();
    };
    $('photoInput').onchange = e => { if (e.target.files[0]) loadPhotoFile(e.target.files[0]); e.target.value = ''; };
    $('binInput').onchange = e => { if (e.target.files.length) importCameraBinFiles(e.target.files); e.target.value = ''; };
    $('cubeInput').onchange = e => { if (e.target.files[0]) loadReferenceCubeFile(e.target.files[0]); e.target.value = ''; };
    $('btnClearCube').onclick = () => clearReferenceCube();
    $('sampleSelect').onchange = e => loadSample(e.target.value);

    $('lookSearch').oninput = () => renderLookList();

    $('workspaceTabs').querySelectorAll('.ws-tab').forEach(btn => {
      btn.onclick = () => setWorkspace(btn.dataset.ws);
    });
    $('viewSwitch').querySelectorAll('.seg-btn').forEach(btn => {
      btn.onclick = () => setView(btn.dataset.view);
    });

    const sliderBindings = [
      ['slStrength', 'valStrength', 'strength10'],
      ['slContrast', 'valContrast', 'contrast'],
      ['slHighlights', 'valHighlights', 'highlights'],
      ['slShadows', 'valShadows', 'shadows'],
      ['slFade', 'valFade', 'fade'],
      ['slSaturation', 'valSaturation', 'saturation'],
    ];
    for (const [id, valId, key] of sliderBindings) {
      $(id).oninput = e => {
        const v = parseInt(e.target.value, 10);
        $(valId).textContent = v;
        state.slidersA[key] = v;
        regradeCamera();
      };
    }

    $('btnResetSliders').onclick = () => {
      if (state.lookA) selectCameraLook(state.lookA);
    };

    $('cubeSpaceSelect').onchange = e => {
      if (!state.refCube) return;
      state.slidersCube.cubeSpace = e.target.value;
      const sp = state.slidersCube.cubeSpace;
      if (sp.endsWith('-zve10')) {
        state.slidersCube.cubeOutTransfer = 'gamma22';
        state.slidersCube.evShift = 0.0;
      } else if (sp === 'srgb' || sp === 'display-p3') {
        state.slidersCube.evShift = 0.0;
      } else {
        state.slidersCube.evShift = ENG.autoAlignCubeEv(state.refCube, sp, state.slidersCube.cubeOutTransfer || 'srgb');
      }
      syncCubeUI();
      regradeCube();
    };

    $('cubeOutTransferSelect').onchange = e => {
      if (!state.refCube) return;
      state.slidersCube.cubeOutTransfer = e.target.value;
      regradeCube();
    };

    $('slCubeEv').oninput = e => {
      if (!state.refCube) return;
      const ev = parseFloat(e.target.value);
      state.slidersCube.evShift = ev;
      $('valCubeEv').textContent = `${ev >= 0 ? '+' : ''}${ev.toFixed(1)} EV`;
      regradeCube();
    };

    $('btnAutoEv').onclick = () => {
      if (!state.refCube) return;
      state.slidersCube.evShift = ENG.autoAlignCubeEv(
        state.refCube, state.slidersCube.cubeSpace || 'srgb', state.slidersCube.cubeOutTransfer || 'srgb'
      );
      syncCubeUI();
      regradeCube();
    };

    $('wbGrid').querySelectorAll('.wb-btn').forEach(btn => {
      btn.onclick = () => {
        $('wbGrid').querySelectorAll('.wb-btn').forEach(b => b.classList.remove('active'));
        btn.classList.add('active');
        state.wb = { w1_q10: parseInt(btn.dataset.w1, 10), w2_q10: parseInt(btn.dataset.w2, 10) };
        regradeCamera();
      };
    });

    // Interactive split wipe drag
    let dragging = false;
    function updateWipeFromClientX(clientX) {
      const cr = $('previewCanvas').getBoundingClientRect();
      if (cr.width <= 0) return;
      state.wipe = Math.max(0.02, Math.min(0.98, (clientX - cr.left) / cr.width));
      compositeStage();
    }
    const stageBox = $('stageBox');
    $('sampleDropPill').addEventListener('pointerdown', e => e.stopPropagation());
    stageBox.addEventListener('pointerdown', e => {
      if (state.view === 'single') return;
      dragging = true;
      stageBox.setPointerCapture(e.pointerId);
      updateWipeFromClientX(e.clientX);
    });
    stageBox.addEventListener('pointermove', e => { if (dragging) updateWipeFromClientX(e.clientX); });
    stageBox.addEventListener('pointerup', () => { dragging = false; });
    window.addEventListener('resize', () => positionWipeLine());

    // Hold Space to peek Original
    window.addEventListener('keydown', e => {
      if (e.code === 'Space' && !['INPUT', 'TEXTAREA', 'SELECT'].includes(document.activeElement.tagName)) {
        e.preventDefault();
        if (!state.peekOriginal) { state.peekOriginal = true; compositeStage(); }
      }
    });
    window.addEventListener('keyup', e => {
      if (e.code === 'Space' && state.peekOriginal) { state.peekOriginal = false; compositeStage(); }
    });

    // Drag & drop: photos -> center, .bin/.zvelook -> left, .cube -> right reference
    const handleDrop = e => {
      e.preventDefault();
      $('dropOverlay').classList.add('hidden');
      const files = Array.from(e.dataTransfer.files || []);
      const bins = files.filter(f => /\.(bin|zvelook|json)$/i.test(f.name));
      const cubes = files.filter(f => /\.cube$/i.test(f.name));
      const imgs = files.filter(f => !/\.(bin|zvelook|cube|json)$/i.test(f.name));
      if (bins.length) importCameraBinFiles(bins);
      if (cubes.length) loadReferenceCubeFile(cubes[0]);
      if (imgs.length) loadPhotoFile(imgs[0]);
    };
    const dz = $('dropZone');
    dz.addEventListener('dragover', e => { e.preventDefault(); $('dropOverlay').classList.remove('hidden'); });
    dz.addEventListener('dragleave', e => { if (e.target === dz) $('dropOverlay').classList.add('hidden'); });
    dz.addEventListener('drop', handleDrop);

    const rc = $('cubeRefCard');
    rc.addEventListener('dragover', e => { e.preventDefault(); });
    rc.addEventListener('drop', handleDrop);

    // Export full-resolution graded JPEG (uses original resolution when in single/split mode)
    $('btnExportImg').onclick = () => {
      const name = state.lookA ? state.lookA.id : 'preview';
      let outCanvas = $('previewCanvas');
      if (state.origCanvas && state.bakedA && state.ws !== 'compare' &&
          state.origCanvas.width > outCanvas.width) {
        const ow = state.origCanvas.width, oh = state.origCanvas.height;
        const full = document.createElement('canvas');
        full.width = ow; full.height = oh;
        const fctx = full.getContext('2d');
        const srcImg = state.origCanvas.getContext('2d').getImageData(0, 0, ow, oh);
        const dstImg = new ImageData(ow, oh);
        ENG.applyLut33ToImageData(srcImg.data, dstImg.data, state.bakedA.data);
        fctx.putImageData(dstImg, 0, 0);
        outCanvas = full;
      }
      outCanvas.toBlob(blob => {
        const url = URL.createObjectURL(blob);
        const a = document.createElement('a');
        a.href = url; a.download = `zve10-${name}.jpg`; a.click();
        URL.revokeObjectURL(url);
      }, 'image/jpeg', 0.95);
    };

    const setDrawer = open => $('builderDrawer').classList.toggle('hidden', !open);
    $('btnToggleBuilder').onclick = () => setDrawer(true);
    $('btnCloseBuilder').onclick = () => setDrawer(false);
    $('drawerBackdrop').onclick = () => setDrawer(false);
    $('btnClearBuilder').onclick = () => { state.builderLooks = []; renderBuilderList(); renderLookList(); };
    $('btnExportBin').onclick = () => exportCustomBin();
  }

  async function init() {
    wireEvents();
    for (const meta of DATA.OFFICIAL_PACKS) {
      state.packs.set(meta.file, {
        group: meta.group || 'core',
        labelZh: meta.zh,
        labelZhTW: meta.zhTW || meta.zh,
        labelEn: meta.en,
        looks: [],
        loaded: false,
        expanded: false,
        meta,
      });
    }
    applyI18n();
    loadSample('studio');
    syncCubeUI();

    try {
      const firstKey = DATA.OFFICIAL_PACKS[0].file;
      await selectPack(firstKey);
      const looks = state.packs.get(firstKey).looks;
      if (looks.length) selectCameraLook(looks[0]);
    } catch (err) {
      showNotice(err.message, 6000);
    }
  }

  init();
})();
