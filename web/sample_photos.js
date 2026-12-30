// Built-in copyright-free studio & landscape photographic test scenes for instant zero-upload preview.
(function (root) {
  'use strict';

  const COLORCHECKER_24 = [
    '#735244', '#c29682', '#627a9d', '#576c43', '#8580b1', '#67bdaa',
    '#d67e2c', '#505ba6', '#c15a63', '#5e3c6c', '#9dbc40', '#e0a32e',
    '#383d96', '#469449', '#af363c', '#e7c71f', '#bb5695', '#0885a1',
    '#f3f3f2', '#c8c8c8', '#a0a0a0', '#7a7a79', '#555555', '#343434',
  ];

  function drawSceneStudio(ctx, w, h) {
    // Soft studio background gradient
    const bg = ctx.createLinearGradient(0, 0, w, h);
    bg.addColorStop(0, '#d8d4ce');
    bg.addColorStop(0.55, '#a8a39b');
    bg.addColorStop(1, '#262528');
    ctx.fillStyle = bg;
    ctx.fillRect(0, 0, w, h);

    // 3 realistic illuminated skin-tone spheres (fair / warm-medium / deep)
    const skins = [
      { cx: w * 0.22, cy: h * 0.34, r: h * 0.19, hi: '#fce7d8', mid: '#dca78b', sh: '#684336' },
      { cx: w * 0.50, cy: h * 0.34, r: h * 0.19, hi: '#f2c9a6', mid: '#bd835e', sh: '#4a2b1d' },
      { cx: w * 0.78, cy: h * 0.34, r: h * 0.19, hi: '#b87d5b', mid: '#724631', sh: '#24120c' },
    ];
    for (const s of skins) {
      // Soft floor shadow
      ctx.save();
      ctx.fillStyle = 'rgba(12,10,12,0.32)';
      ctx.beginPath();
      ctx.ellipse(s.cx + s.r * 0.12, s.cy + s.r * 0.98, s.r * 0.92, s.r * 0.18, 0, 0, Math.PI * 2);
      ctx.fill();
      ctx.restore();
      const grad = ctx.createRadialGradient(
        s.cx - s.r * 0.35, s.cy - s.r * 0.35, s.r * 0.06,
        s.cx, s.cy, s.r
      );
      grad.addColorStop(0, s.hi);
      grad.addColorStop(0.52, s.mid);
      grad.addColorStop(1, s.sh);
      ctx.fillStyle = grad;
      ctx.beginPath();
      ctx.arc(s.cx, s.cy, s.r, 0, Math.PI * 2);
      ctx.fill();
    }

    // 24-patch ColorChecker card at bottom left
    const cw = w * 0.54, ch = h * 0.34;
    const cx0 = w * 0.06, cy0 = h * 0.59;
    ctx.fillStyle = '#1b1b1d';
    ctx.fillRect(cx0 - 10, cy0 - 10, cw + 20, ch + 20);
    const pad = 6;
    const pw = (cw - pad * 5) / 6;
    const ph = (ch - pad * 3) / 4;
    for (let row = 0; row < 4; row++) {
      for (let col = 0; col < 6; col++) {
        ctx.fillStyle = COLORCHECKER_24[row * 6 + col];
        ctx.fillRect(cx0 + col * (pw + pad), cy0 + row * (ph + pad), pw, ph);
      }
    }

    // Continuous 256-level grayscale ramp + RGBCMY hue strip at bottom right
    const rx = w * 0.65, rw = w * 0.29;
    const grayGrad = ctx.createLinearGradient(rx, 0, rx + rw, 0);
    grayGrad.addColorStop(0, '#000000');
    grayGrad.addColorStop(0.5, '#808080');
    grayGrad.addColorStop(1, '#ffffff');
    ctx.fillStyle = grayGrad;
    ctx.fillRect(rx, cy0, rw, ch * 0.42);

    const hueGrad = ctx.createLinearGradient(rx, 0, rx + rw, 0);
    hueGrad.addColorStop(0.00, '#e53935');
    hueGrad.addColorStop(0.17, '#fdd835');
    hueGrad.addColorStop(0.33, '#43a047');
    hueGrad.addColorStop(0.50, '#00acc1');
    hueGrad.addColorStop(0.67, '#1e88e5');
    hueGrad.addColorStop(0.83, '#8e24aa');
    hueGrad.addColorStop(1.00, '#e53935');
    ctx.fillStyle = hueGrad;
    ctx.fillRect(rx, cy0 + ch * 0.52, rw, ch * 0.48);
  }

  function drawSceneLandscape(ctx, w, h) {
    // Rich golden-hour sky gradient (deep cobalt zenith -> cyan -> warm peach horizon)
    const sky = ctx.createLinearGradient(0, 0, 0, h * 0.62);
    sky.addColorStop(0.0, '#184a90');
    sky.addColorStop(0.38, '#4e91ce');
    sky.addColorStop(0.74, '#bcd8e6');
    sky.addColorStop(0.92, '#f5d2a4');
    sky.addColorStop(1.0, '#f7ae72');
    ctx.fillStyle = sky;
    ctx.fillRect(0, 0, w, h * 0.62);

    // Warm sun glow (highlight shoulder roll-off test)
    const sun = ctx.createRadialGradient(w * 0.72, h * 0.44, 4, w * 0.72, h * 0.44, h * 0.34);
    sun.addColorStop(0.0, 'rgba(255,254,245,1)');
    sun.addColorStop(0.15, 'rgba(255,235,190,0.85)');
    sun.addColorStop(0.55, 'rgba(250,185,115,0.22)');
    sun.addColorStop(1.0, 'rgba(250,185,115,0)');
    ctx.fillStyle = sun;
    ctx.fillRect(0, 0, w, h * 0.65);

    // Soft sunlit clouds
    const clouds = [
      [0.24, 0.24, 0.16, 0.045], [0.33, 0.26, 0.11, 0.036],
      [0.58, 0.18, 0.14, 0.035], [0.16, 0.35, 0.12, 0.03],
    ];
    for (const [cx, cy, rx, ry] of clouds) {
      const cg = ctx.createLinearGradient(0, (cy - ry) * h, 0, (cy + ry) * h);
      cg.addColorStop(0, 'rgba(255,252,246,0.92)');
      cg.addColorStop(1, 'rgba(205,212,226,0.58)');
      ctx.fillStyle = cg;
      ctx.beginPath();
      ctx.ellipse(cx * w, cy * h, rx * w, ry * h, 0, 0, Math.PI * 2);
      ctx.fill();
    }

    // Distant blue-slate mountain range
    ctx.fillStyle = '#4f6482';
    ctx.beginPath();
    ctx.moveTo(0, h * 0.62);
    ctx.lineTo(w * 0.18, h * 0.42);
    ctx.lineTo(w * 0.34, h * 0.52);
    ctx.lineTo(w * 0.54, h * 0.37);
    ctx.lineTo(w * 0.78, h * 0.54);
    ctx.lineTo(w, h * 0.45);
    ctx.lineTo(w, h * 0.64);
    ctx.closePath();
    ctx.fill();

    // Midground emerald pine ridge
    const ridge = ctx.createLinearGradient(0, h * 0.48, 0, h * 0.72);
    ridge.addColorStop(0, '#2e5938');
    ridge.addColorStop(1, '#1a3824');
    ctx.fillStyle = ridge;
    ctx.beginPath();
    ctx.moveTo(0, h * 0.56);
    ctx.quadraticCurveTo(w * 0.25, h * 0.48, w * 0.52, h * 0.59);
    ctx.quadraticCurveTo(w * 0.80, h * 0.68, w, h * 0.55);
    ctx.lineTo(w, h * 0.74);
    ctx.lineTo(0, h * 0.74);
    ctx.closePath();
    ctx.fill();

    // Calm lake reflection with golden water shimmer
    const water = ctx.createLinearGradient(0, h * 0.62, 0, h);
    water.addColorStop(0.0, '#8ba8ba');
    water.addColorStop(0.35, '#3b5f7a');
    water.addColorStop(1.0, '#132535');
    ctx.fillStyle = water;
    ctx.fillRect(0, h * 0.62, w, h * 0.38);

    const refl = ctx.createRadialGradient(w * 0.72, h * 0.65, 8, w * 0.72, h * 0.82, h * 0.28);
    refl.addColorStop(0, 'rgba(255,212,140,0.65)');
    refl.addColorStop(1, 'rgba(255,212,140,0)');
    ctx.fillStyle = refl;
    ctx.fillRect(0, h * 0.62, w, h * 0.38);

    // Foreground meadow & warm terracotta roof cabin accent
    const meadow = ctx.createLinearGradient(0, h * 0.72, 0, h);
    meadow.addColorStop(0, '#5a7e35');
    meadow.addColorStop(0.6, '#395724');
    meadow.addColorStop(1, '#162411');
    ctx.fillStyle = meadow;
    ctx.beginPath();
    ctx.moveTo(0, h * 0.70);
    ctx.quadraticCurveTo(w * 0.35, h * 0.76, w * 0.62, h);
    ctx.lineTo(0, h);
    ctx.closePath();
    ctx.fill();

    // Red-roofed cottage for warm red/foliage contrast
    ctx.fillStyle = '#e7dfd1';
    ctx.fillRect(w * 0.14, h * 0.73, w * 0.11, h * 0.10);
    ctx.fillStyle = '#b43c2e';
    ctx.beginPath();
    ctx.moveTo(w * 0.125, h * 0.735);
    ctx.lineTo(w * 0.195, h * 0.665);
    ctx.lineTo(w * 0.265, h * 0.735);
    ctx.closePath();
    ctx.fill();
    ctx.fillStyle = '#f8c852';
    ctx.fillRect(w * 0.178, h * 0.765, w * 0.032, h * 0.038);
  }

  function drawSceneNeon(ctx, w, h) {
    // Deep night street ambient (tests matte lift, 500T tungsten shadows, & monochrome contrast)
    const bg = ctx.createLinearGradient(0, 0, 0, h);
    bg.addColorStop(0, '#070b14');
    bg.addColorStop(0.55, '#101828');
    bg.addColorStop(1, '#090b10');
    ctx.fillStyle = bg;
    ctx.fillRect(0, 0, w, h);

    // City silhouettes
    const bldgs = [
      [0.02, 0.18, 0.16, 0.56, '#121a28'], [0.18, 0.10, 0.18, 0.64, '#182235'],
      [0.37, 0.24, 0.20, 0.50, '#141d2c'], [0.58, 0.12, 0.19, 0.62, '#1a2438'],
      [0.78, 0.20, 0.20, 0.54, '#121926'],
    ];
    for (const [x, y, bw, bh, col] of bldgs) {
      ctx.fillStyle = col;
      ctx.fillRect(x * w, y * h, bw * w, bh * h);
      // Warm tungsten & cool fluorescent windows
      for (let wy = y + 0.04; wy < y + bh - 0.05; wy += 0.065) {
        for (let wx = x + 0.02; wx < x + bw - 0.03; wx += 0.045) {
          const hash = Math.sin(wx * 913 + wy * 577) * 43758.5453;
          const frac = hash - Math.floor(hash);
          if (frac > 0.35) {
            ctx.fillStyle = frac > 0.72 ? '#ffcf86' : (frac > 0.52 ? '#8ce3ff' : '#3a4962');
            ctx.fillRect(wx * w, wy * h, w * 0.024, h * 0.032);
          }
        }
      }
    }

    // Vibrant neon signs (cyan, magenta-red, warm amber)
    const glows = [
      [0.24, 0.44, 0.20, 'rgba(0,225,255,0.45)', '#7cf4ff'],
      [0.64, 0.40, 0.22, 'rgba(255,52,92,0.48)', '#ff7894'],
      [0.46, 0.54, 0.17, 'rgba(255,176,40,0.45)', '#ffe088'],
    ];
    for (const [cx, cy, r, halo, core] of glows) {
      const g = ctx.createRadialGradient(cx * w, cy * h, 4, cx * w, cy * h, r * h);
      g.addColorStop(0, core);
      g.addColorStop(0.28, halo);
      g.addColorStop(1, 'rgba(0,0,0,0)');
      ctx.fillStyle = g;
      ctx.fillRect(0, 0, w, h);
    }

    // Wet asphalt reflections at bottom
    const road = ctx.createLinearGradient(0, h * 0.72, 0, h);
    road.addColorStop(0, '#0d1320');
    road.addColorStop(1, '#05070b');
    ctx.fillStyle = road;
    ctx.fillRect(0, h * 0.72, w, h * 0.28);
    const streaks = [
      [0.20, 0.75, 0.10, 0.22, 'rgba(0,225,255,0.38)'],
      [0.43, 0.74, 0.07, 0.24, 'rgba(255,180,60,0.36)'],
      [0.60, 0.75, 0.11, 0.22, 'rgba(255,56,96,0.38)'],
    ];
    for (const [x, y, sw, sh, col] of streaks) {
      const sg = ctx.createLinearGradient(0, y * h, 0, (y + sh) * h);
      sg.addColorStop(0, col);
      sg.addColorStop(1, 'rgba(0,0,0,0)');
      ctx.fillStyle = sg;
      ctx.fillRect(x * w, y * h, sw * w, sh * h);
    }
  }

  function renderSampleToCanvas(key, w = 1200, h = 800) {
    const c = document.createElement('canvas');
    c.width = w;
    c.height = h;
    const ctx = c.getContext('2d');
    if (key === 'landscape') drawSceneLandscape(ctx, w, h);
    else if (key === 'neon') drawSceneNeon(ctx, w, h);
    else drawSceneStudio(ctx, w, h);
    return c;
  }

  root.ZVE10Samples = {
    list: [
      { key: 'studio', zh: '人像肤色 + 24色卡', en: 'Skin Tones + ColorChecker' },
      { key: 'landscape', zh: '晴空山湖风光', en: 'Golden Hour Landscape' },
      { key: 'neon', zh: '霓虹夜景高反差', en: 'Neon Night & Shadows' },
    ],
    renderSampleToCanvas,
  };
})(window);
