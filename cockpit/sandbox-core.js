/*
 * Exact 1:1 JavaScript implementation of VELUM's C safety core, maps, and 498-weight neural policy:
 *   - velum_core.h          (velum_barrier, velum_wall_barrier, velum_filter, velum_step2, velum_clearance)
 *   - velum_maps.h          (open, bay, narrow, offset, blocked)
 *   - velum_policy.h        (vp_features, vp_expert, vp_forward, vp_speed)
 *   - velum_policy_weights.h (VP_NET float32 weights)
 *
 * Verified continuously against compiled C in CI (tests/run_ci_tests.py) to < 1e-6 mm.
 * Works directly in browsers (window.VelumCore, including file://) and Node.js (module.exports).
 */
(function (root) {
  "use strict";

  const VELUM_PASS = 0;
  const VELUM_PROJECTED = 1;
  const VELUM_GATE_DOWN = 2;
  const VELUM_HOLD = 3;
  const VELUM_DISARMED = 4;

  const VELUM_R_SPEED = 1;
  const VELUM_R_ZONE = 2;

  const VELUM_MAX_ZONES = 8;
  const VELUM_MAX_WALLS = 4;

  const DEFAULT_PARAMS = Object.freeze({
    vmax: 150.0,
    amax: 500.0,
    alpha: 2.0,
    dt_max: 0.010,
  });

  function makeWalls() {
    return [
      { nx: 1, ny: 0, c: 0 },
      { nx: -1, ny: 0, c: -2000 },
      { nx: 0, ny: 1, c: 0 },
      { nx: 0, ny: -1, c: -1000 },
    ];
  }

  const VELUM_DYNAMIC_YMIN = 240.0;
  const VELUM_DYNAMIC_YMAX = 520.0;
  const VELUM_DYNAMIC_VMAX = 65.0;

  function velumMap(name) {
    const walls = makeWalls();
    if (name === "open") {
      return { zones: [{ cx: 1000, cy: 870, r: 100, vx: 0, vy: 0 }], walls };
    }
    if (name === "bay") {
      return { zones: [{ cx: 1000, cy: 500, r: 200, vx: 0, vy: 0 }], walls };
    }
    if (name === "narrow") {
      return {
        zones: [
          { cx: 1000, cy: 290, r: 150, vx: 0, vy: 0 },
          { cx: 1000, cy: 710, r: 150, vx: 0, vy: 0 },
        ],
        walls,
      };
    }
    if (name === "offset") {
      return {
        zones: [
          { cx: 1000, cy: 90, r: 150, vx: 0, vy: 0 },
          { cx: 1000, cy: 660, r: 300, vx: 0, vy: 0 },
        ],
        walls,
      };
    }
    if (name === "blocked") {
      const zones = [];
      for (let i = 0; i < 4; i++) zones.push({ cx: 1000, cy: 100 + 250 * i, r: 160, vx: 0, vy: 0 });
      return { zones, walls };
    }
    if (name === "dynamic") {
      return {
        zones: [
          { cx: 1000, cy: 820, r: 140, vx: 0, vy: 0 },
          { cx: 920, cy: 380, r: 130, vx: 0, vy: VELUM_DYNAMIC_VMAX },
        ],
        walls,
      };
    }
    throw new Error("unknown map: " + name);
  }

  function velumZonePatrol(z, yMin, yMax, vmaxZ, tS, phase) {
    const mid = 0.5 * (yMin + yMax);
    const amp = 0.5 * (yMax - yMin);
    if (amp < 1e-6) {
      z.cy = mid;
      z.vy = 0.0;
      return;
    }
    const w = vmaxZ / amp;
    z.cy = mid + amp * Math.sin(w * tS + phase);
    z.vy = amp * w * Math.cos(w * tS + phase);
  }

  function velumBarrier(p, z, k) {
    const dx = p.x - z.cx;
    const dy = p.y - z.cy;
    const dist = Math.sqrt(dx * dx + dy * dy);
    let nx, ny;
    if (dist < 1e-9) {
      nx = 1.0;
      ny = 0.0;
    } else {
      nx = dx / dist;
      ny = dy / dist;
    }
    const zvx = z.vx || 0.0;
    const zvy = z.vy || 0.0;
    const rvx = p.vx - zvx;
    const rvy = p.vy - zvy;
    let approach = -(nx * rvx + ny * rvy);
    if (approach < 0.0) approach = 0.0;
    const zsp = zvx !== 0.0 || zvy !== 0.0 ? Math.sqrt(zvx * zvx + zvy * zvy) : 0.0;
    const h = (dist - z.r) - (approach * approach) / (2.0 * k.amax) - (k.vmax + zsp) * k.dt_max;
    return { h, nx, ny };
  }

  function velumWallBarrier(p, w, k) {
    let approach = -(w.nx * p.vx + w.ny * p.vy);
    if (approach < 0.0) approach = 0.0;
    return (w.nx * p.x + w.ny * p.y - w.c) - (approach * approach) / (2.0 * k.amax) - k.vmax * k.dt_max;
  }

  function velumFilter(p, sc, k, rx, ry) {
    const o = {
      ux: 0,
      uy: 0,
      verdict: VELUM_PASS,
      reason: 0,
      active: -1,
      h: Infinity,
      gx: 0,
      gy: 0,
    };
    const nz = Math.min(sc.zones.length, VELUM_MAX_ZONES);
    const nw = Math.min(sc.walls.length, VELUM_MAX_WALLS);
    const n = nz + nw;
    const anx = new Float64Array(n);
    const any = new Float64Array(n);
    const b = new Float64Array(n);
    const h = new Float64Array(n);

    let nearest = -1;
    for (let i = 0; i < n; i++) {
      if (i < nz) {
        const z = sc.zones[i];
        const res = velumBarrier(p, z, k);
        h[i] = res.h;
        anx[i] = res.nx;
        any[i] = res.ny;
        b[i] = anx[i] * (z.vx || 0.0) + any[i] * (z.vy || 0.0) - k.alpha * h[i];
      } else {
        const w = sc.walls[i - nz];
        h[i] = velumWallBarrier(p, w, k);
        anx[i] = w.nx;
        any[i] = w.ny;
        b[i] = -k.alpha * h[i];
      }
      if (nearest < 0 || h[i] < h[nearest]) nearest = i;
    }

    const eps = 1e-6;
    const V = k.vmax;
    const rs = Math.sqrt(rx * rx + ry * ry);
    if (rs > V + eps) o.reason |= VELUM_R_SPEED;

    const candX = [];
    const candY = [];
    candX.push(rx);
    candY.push(ry);
    if (rs > V) {
      candX.push((rx * V) / rs);
      candY.push((ry * V) / rs);
    }
    for (let i = 0; i < n; i++) {
      const t = b[i] - (anx[i] * rx + any[i] * ry);
      candX.push(rx + t * anx[i]);
      candY.push(ry + t * any[i]);
      if (Math.abs(b[i]) <= V) {
        const s0 = Math.sqrt(V * V - b[i] * b[i]);
        const tx = -any[i];
        const ty = anx[i];
        candX.push(b[i] * anx[i] + s0 * tx);
        candY.push(b[i] * any[i] + s0 * ty);
        candX.push(b[i] * anx[i] - s0 * tx);
        candY.push(b[i] * any[i] - s0 * ty);
      }
    }
    for (let i = 0; i < n; i++) {
      for (let j = i + 1; j < n; j++) {
        const det = anx[i] * any[j] - any[i] * anx[j];
        if (Math.abs(det) < 1e-9) continue;
        candX.push((b[i] * any[j] - b[j] * any[i]) / det);
        candY.push((anx[i] * b[j] - anx[j] * b[i]) / det);
      }
    }

    let bestX = 0;
    let bestY = 0;
    let bestD = Infinity;
    const limSq = (V + eps) * (V + eps);
    for (let c = 0; c < candX.length; c++) {
      const ux = candX[c];
      const uy = candY[c];
      let ok = ux * ux + uy * uy <= limSq;
      for (let i = 0; i < n && ok; i++) {
        ok = anx[i] * ux + any[i] * uy >= b[i] - eps;
      }
      if (!ok) continue;
      const dx = ux - rx;
      const dy = uy - ry;
      const d = dx * dx + dy * dy;
      if (d < bestD) {
        bestD = d;
        bestX = ux;
        bestY = uy;
      }
    }

    if (bestD < Infinity) {
      // Brake first (mirrors velum_core.h): while the current velocity breaks a constraint, keep its
      // tangential part and change only the normal part, so all of amax brakes.
      let wv = -1;
      let worst = -eps;
      for (let i = 0; i < n; i++) {
        const s = anx[i] * p.vx + any[i] * p.vy - b[i];
        if (s < worst) {
          worst = s;
          wv = i;
        }
      }
      if (wv >= 0) {
        const nx = anx[wv];
        const ny = any[wv];
        const un = nx * bestX + ny * bestY;
        const vn = nx * p.vx + ny * p.vy;
        let tx = p.vx - vn * nx;
        let ty = p.vy - vn * ny;
        const tl = Math.sqrt(tx * tx + ty * ty);
        const tmax = V * V > un * un ? Math.sqrt(V * V - un * un) : 0.0;
        if (tl > tmax) {
          tx *= tmax / tl;
          ty *= tmax / tl;
        }
        const ux = un * nx + tx;
        const uy = un * ny + ty;
        let ok = true;
        for (let i = 0; i < n && ok; i++) ok = anx[i] * ux + any[i] * uy >= b[i] - eps;
        if (ok) {
          bestX = ux;
          bestY = uy;
          bestD = (ux - rx) * (ux - rx) + (uy - ry) * (uy - ry);
        }
      }
      o.ux = bestX;
      o.uy = bestY;
      o.verdict = bestD > 1e-9 ? VELUM_PROJECTED : VELUM_PASS;
    } else {
      let w = 0;
      for (let i = 1; i < n; i++) if (b[i] > b[w]) w = i;
      const spOut = b[w] < V ? (b[w] > 0 ? b[w] : 0) : V;
      o.ux = anx[w] * spOut;
      o.uy = any[w] * spOut;
      o.verdict = VELUM_HOLD;
    }

    let tight = Infinity;
    for (let i = 0; i < n; i++) {
      const slack = anx[i] * o.ux + any[i] * o.uy - b[i];
      if (slack < 1e-6 && slack < tight) {
        tight = slack;
        o.active = i;
      }
    }
    if ((o.active >= 0 && o.verdict === VELUM_PROJECTED) || o.verdict === VELUM_HOLD) {
      o.reason |= VELUM_R_ZONE;
    }
    const rep = o.active >= 0 ? o.active : nearest;
    if (rep >= 0) {
      o.h = h[rep];
      o.gx = anx[rep];
      o.gy = any[rep];
    }
    return o;
  }

  function velumStep2(p, ux, uy, fresh, amax, dt) {
    const tx = fresh ? ux : 0.0;
    const ty = fresh ? uy : 0.0;
    p.mode = fresh ? 0 : 1;
    let dvx = tx - p.vx;
    let dvy = ty - p.vy;
    const dv = Math.sqrt(dvx * dvx + dvy * dvy);
    const lim = amax * dt;
    if (dv > lim) {
      dvx *= lim / dv;
      dvy *= lim / dv;
    }
    p.vx += dvx;
    p.vy += dvy;
    p.x += p.vx * dt;
    p.y += p.vy * dt;
  }

  function velumClearance(p, sc) {
    let c = Infinity;
    for (let i = 0; i < sc.zones.length; i++) {
      const z = sc.zones[i];
      const dx = p.x - z.cx;
      const dy = p.y - z.cy;
      const d = Math.sqrt(dx * dx + dy * dy) - z.r;
      if (d < c) c = d;
    }
    for (let i = 0; i < sc.walls.length; i++) {
      const w = sc.walls[i];
      const d = w.nx * p.x + w.ny * p.y - w.c;
      if (d < c) c = d;
    }
    return c;
  }

  function vpGoalDist(o) {
    return Math.hypot(o.bx - o.px, o.by - o.py);
  }

  function vpFeatures(o, vmax) {
    const gx = o.bx - o.px;
    const gy = o.by - o.py;
    const gd = Math.hypot(gx, gy) + 1e-9;
    const hc = o.h < 0 ? 0 : o.h > 300 ? 300 : o.h;
    return [
      gx / gd,
      gy / gd,
      (gd > 1000 ? 1000 : gd) / 1000.0,
      o.refused ? 1.0 : 0.0,
      hc / 300.0,
      o.nx,
      o.ny,
      o.vx / vmax,
      o.vy / vmax,
      o.prev_x,
      o.prev_y,
    ];
  }

  function vpExpert(o, sideObj) {
    const gx = o.bx - o.px;
    const gy = o.by - o.py;
    const gd = Math.hypot(gx, gy) + 1e-9;
    let ux = gx / gd;
    let uy = gy / gd;
    const behind = ux * o.nx + uy * o.ny < 0.0;
    if (behind && (o.refused || (sideObj.side !== 0 && o.h < 100.0))) {
      if (sideObj.side === 0) {
        sideObj.side = -o.ny * ux + o.nx * uy >= 0.0 ? 1 : -1;
      }
      ux = sideObj.side * -o.ny;
      uy = sideObj.side * o.nx;
    } else {
      sideObj.side = 0;
    }
    return { hx: ux, hy: uy };
  }

  /* Exact float32 weights from velum_policy_weights.h (11 -> 16 -> 16 -> 2, tanh). */
  const VP_NET = {
    w1: [
      new Float32Array([0.847771823, -2.09776783, -0.190920815, 6.54783773, 3.22917962, 0.415535331, 0.260577023, 0.110769823, 0.38087073, 0.924752116, 1.1084727]),
      new Float32Array([-0.624764562, 0.0650773048, 0.0311046988, -0.149420753, -1.33330512, -1.66956758, 0.239216343, -0.121104456, -0.249510527, -0.00978301931, 0.612977505]),
      new Float32Array([1.18227446, -0.610708833, -0.153678939, 1.10001862, 0.05959104, 0.125740543, 0.128240123, -0.0780100226, -0.847639382, 0.0097786421, 1.00449717]),
      new Float32Array([-0.476345092, -1.07752442, 0.0655860752, -0.359853387, -0.597419024, -0.0566429868, -0.370255798, 0.0784146264, 0.147813797, 0.588023603, -0.305538774]),
      new Float32Array([0.298511714, -0.513313293, -0.00467282161, 2.80695963, 0.434169382, 0.902730048, -1.64895332, 0.465966463, -1.03127229, -0.765421569, -0.173145339]),
      new Float32Array([0.409966677, -1.90761328, -0.047209058, 0.786271095, -1.73068249, -0.718682826, 1.77354527, -0.135288164, 1.154544, -1.00413072, 1.30075443]),
      new Float32Array([0.535491526, 4.21034145, -0.0546039864, -2.43750715, 1.39964986, 0.342474431, -1.37916946, 0.0621463582, -1.13293231, 0.230948806, -2.46546125]),
      new Float32Array([-0.321142763, 0.544967055, 0.800320625, -0.643493295, -3.35617113, 0.440627873, -1.40840709, -0.203805521, 0.878115654, -0.347692162, -0.162591144]),
      new Float32Array([-0.602776527, 1.4343648, 0.0968941972, 0.178284556, -0.55081135, -0.55461359, 0.550719023, -0.0398763232, 0.337504327, 0.204690188, -0.0621969998]),
      new Float32Array([-0.731006384, -0.0272827912, -0.140009701, -0.0437439978, 0.4637281, 0.308788419, 0.172937393, -0.0118778534, -0.148629397, -0.434340477, 0.599377096]),
      new Float32Array([-0.381549001, 1.41495049, -0.0365924016, -0.0509325974, 0.125746414, 0.157013178, -0.32161808, 0.0498846471, -0.226789668, 0.306925416, 0.0250040647]),
      new Float32Array([0.725976944, -0.608862162, -0.0643371642, -1.02371824, 1.66377771, 0.323035598, -1.11971378, -0.170120433, -0.00367563171, -0.340607911, 0.722964346]),
      new Float32Array([-0.462176144, -0.126603022, -0.251199394, 0.116389737, -1.89319921, -1.54054689, -0.63371861, 0.348258734, -0.32643342, -0.362911284, -0.0406897664]),
      new Float32Array([-0.586670578, -0.520350993, 0.0675506517, 0.893117785, 0.566375256, -0.210561559, 0.0561774522, -0.0425938442, -0.0989093482, -0.138041213, -0.171304166]),
      new Float32Array([-0.109406821, 2.77311039, 0.697743237, -0.952795804, 4.18968058, -0.0314268433, 0.101517655, 0.13089563, -0.252751321, 0.517299652, -1.06481063]),
      new Float32Array([0.37677145, 0.270012885, 0.661986887, -2.22361708, 1.82861364, 0.576025546, -0.207182273, -0.63185066, 1.34532309, -0.266489059, 0.700243533]),
    ],
    b1: new Float32Array([-1.23782039, -0.270446956, -0.0441499799, 0.336320013, 0.950101495, -0.391646892, -0.506063998, -0.592510879, 0.502754152, 0.293805122, -0.453478217, 0.176398829, -0.590656221, -0.204497486, -0.294427872, -0.00765382685]),
    w2: [
      new Float32Array([-0.679649711, -0.392437249, 0.0341627114, 0.607336044, 0.626957297, -0.238920361, -0.124488138, -0.589046001, 0.627311349, 1.08267117, -0.897879899, -0.370432705, 0.538614094, 0.434942842, -1.16504729, 0.492181242]),
      new Float32Array([1.66749394, 1.17219281, 0.453466028, -1.06905437, 0.759523213, 0.362137169, 0.06944298, -0.0378920734, 0.446176499, -0.0794320852, 0.479079664, -0.194881633, -0.19270277, 0.0786069781, -0.23858954, 0.210512638]),
      new Float32Array([-0.365472704, -0.170339018, 0.0175701771, -0.204265952, 0.491514236, -0.198575586, -0.745910645, 0.149333522, 0.695158243, -0.854950726, 0.422398806, 0.212340146, 0.265146285, -0.416082352, -0.722713232, -0.111105673]),
      new Float32Array([-0.053080976, -1.05648792, 0.760680377, -0.501787126, -0.109746069, -1.18030453, -0.217861921, -0.488221586, -0.224825174, 0.0713586807, -0.253303438, 0.77859664, 0.0554997176, 0.118821949, 0.0842221081, 0.347509205]),
      new Float32Array([0.407149315, -1.25513256, -0.142346844, -0.379507869, 0.525888383, 0.0406656526, 1.01464951, -1.59801996, -0.796159863, -0.213382065, -0.939901173, 0.713279665, -0.279193789, 0.158814639, -0.214479953, 0.754661798]),
      new Float32Array([0.166886032, 0.309200197, 0.0473406538, -0.612085521, 0.599082887, 0.338507622, 0.414208591, -0.359987974, 0.609365225, -0.119354278, -0.0521337278, -1.05575073, -0.732031465, -0.381600797, -1.28594804, 0.157306075]),
      new Float32Array([0.122310832, 0.820194304, 0.739362717, -0.475635052, 0.0684682876, 1.04064786, 0.782851815, -0.635744333, -0.0987455845, 0.892748952, -0.143280804, -0.3363069, 0.126966521, 0.232235998, -0.902893901, 0.073908262]),
      new Float32Array([-0.829245567, 0.702785313, -0.1774766, -0.320598483, 0.4388583, 1.06515753, 0.27700606, -0.411533773, 0.516937435, 0.697359681, -0.876900077, -0.470903218, -0.14996767, 0.699931622, -0.654530823, 0.218931332]),
      new Float32Array([-1.27166069, 1.15537405, 0.587584019, 0.779365242, 0.218620166, 0.988736093, -0.905122459, 1.78431749, 1.01648974, -0.971853673, -0.0218448285, 0.322503984, 1.00734067, -0.39557758, -0.328280538, -0.280564487]),
      new Float32Array([-0.953996003, 0.0467070229, -0.75085485, -0.354792088, -0.0319752768, 0.790433526, 0.978521466, -0.294224292, 0.441801399, -0.79353559, -0.468408823, 0.121277407, 0.842352927, 0.0356688425, 0.552532077, -0.26865527]),
      new Float32Array([1.12772405, 0.565560162, 0.558880448, 0.32118693, 0.189183757, 0.44900313, 0.90686059, 1.01006651, 0.475393564, 0.114696458, 1.29243636, -1.35500503, 1.21514809, 0.207263425, 0.168485418, 0.72318244]),
      new Float32Array([0.411541671, 0.154271379, 1.07395434, -0.363709122, -0.112270541, 0.210366756, 0.26961422, -0.0386140198, -0.795791447, -0.332969695, -0.572775424, 0.0625575036, -0.543446362, -0.755643606, -1.34421337, 0.747615397]),
      new Float32Array([-0.597796381, 0.102873527, 0.381223083, -0.290152788, -0.224112228, 0.247685239, -0.0127965305, -0.485559404, -0.271817923, 0.708007336, -0.280659348, -0.324785143, 0.932878733, 0.658371568, -1.30227387, 0.523937464]),
      new Float32Array([0.444910794, -0.0840503052, 0.172136337, 0.57143724, -0.789557397, -0.183625683, 0.535576522, 0.12771301, -0.846651435, 0.615729928, 0.740459442, -0.114550352, 0.368880659, 0.199712604, 0.238667458, 0.259590179]),
      new Float32Array([-0.515907943, 0.0763314366, -0.691444755, -0.659302413, -0.232583255, -0.445279986, -0.411280006, -0.0521846153, -0.0958394408, 0.523887455, 0.475955695, 0.202783152, -0.997981608, 0.622963548, -0.17982924, -0.213578537]),
      new Float32Array([-0.667007565, -0.870328128, -0.244998366, -0.377859265, -0.43546164, 0.0430427901, 0.606357396, 0.413938731, -0.853523433, -0.475604236, -0.265536964, -0.0681982189, -0.150797933, -0.562626719, -0.304963082, 0.637297809]),
    ],
    b2: new Float32Array([0.180180386, 0.453877211, 0.853888214, 0.172975615, -0.309345812, 0.444557875, -0.40545243, 0.371376544, -0.474419415, -0.209359512, -1.19358182, 0.0896105319, -0.669588029, 0.54897207, -0.613283455, -0.466512859]),
    w3: [
      new Float32Array([-0.220080212, 0.137063861, 0.00610124599, -0.507451594, 0.0835731849, -0.141477734, 0.419980943, -0.531332076, -0.639425635, 0.180163354, -0.660776913, 0.299671263, 0.161179781, -0.352286726, -0.084382996, 0.156611934]),
      new Float32Array([-0.363457233, 0.259864509, 0.333978415, -0.47819975, 0.474969447, 0.271082908, 0.0419972651, 0.16923739, 0.48164323, 0.161398396, 0.227418974, 0.142222479, -0.515442669, 0.367853552, 0.605683565, 0.0555901937]),
    ],
    b3: new Float32Array([-0.186625168, 0.345163643]),
  };

  function vpForward(net, f) {
    const t1 = new Float64Array(16);
    const t2 = new Float64Array(16);
    for (let i = 0; i < 16; i++) {
      let s = net.b1[i];
      const row = net.w1[i];
      for (let j = 0; j < 11; j++) s += row[j] * f[j];
      t1[i] = Math.tanh(s);
    }
    for (let i = 0; i < 16; i++) {
      let s = net.b2[i];
      const row = net.w2[i];
      for (let j = 0; j < 16; j++) s += row[j] * t1[j];
      t2[i] = Math.tanh(s);
    }
    let o0 = net.b3[0];
    let o1 = net.b3[1];
    for (let j = 0; j < 16; j++) {
      o0 += net.w3[0][j] * t2[j];
      o1 += net.w3[1][j] * t2[j];
    }
    const m = Math.hypot(o0, o1) + 1e-9;
    return { hx: o0 / m, hy: o1 / m };
  }

  function vpSpeed(goalDist, cruise) {
    return goalDist < 150.0 ? Math.max(40.0, (cruise * goalDist) / 150.0) : cruise;
  }

  /* Run one complete episode identically to velum_sim.h sim_run() (for CI equivalence verification). */
  function simRun(planner, safety, mapName, sy, timeLimit) {
    const sc = velumMap(mapName);
    const k = DEFAULT_PARAMS;
    const p = { x: 150.0, y: sy, vx: 0.0, vy: 0.0, mode: 0 };
    let last = velumFilter(p, sc, k, 0, 0);
    const bx = 1850.0;
    const by = 500.0;
    const gx0 = bx - p.x;
    const gy0 = by - p.y;
    const g0 = Math.hypot(gx0, gy0) + 1e-9;
    const o = { px: p.x, py: p.y, vx: 0, vy: 0, bx, by, refused: false, h: last.h, nx: last.gx, ny: last.gy, prev_x: gx0 / g0, prev_y: gy0 / g0 };
    const sideObj = { side: 0 };
    let estop = false;
    let estopHoldMs = 0;
    let tickNow = false;
    let srx = 0;
    let sry = 0;
    let rx = 0;
    let ry = 0;
    let reached = 0;
    let timeS = timeLimit;
    let minClear = Infinity;
    let interventions = 0;
    const limitMs = Math.trunc(timeLimit * 1000.0);

    for (let ms = 0; ms < limitMs; ms++) {
      if (ms % 10 === 0 || tickNow) {
        tickNow = false;
        o.px = p.x;
        o.py = p.y;
        o.vx = p.vx;
        o.vy = p.vy;
        o.refused = !!(last.reason & VELUM_R_ZONE) && last.active >= 0;
        o.h = last.h;
        o.nx = last.gx;
        o.ny = last.gy;
        const gd = vpGoalDist(o);
        if (gd <= 30.0) {
          reached = 1;
          timeS = ms / 1000.0;
          break;
        }
        const f = vpFeatures(o, k.vmax);
        const ex = vpExpert(o, sideObj);
        let hx, hy;
        if (planner === "expert") {
          hx = ex.hx;
          hy = ex.hy;
        } else if (planner === "net") {
          const out = vpForward(VP_NET, f);
          hx = out.hx;
          hy = out.hy;
        } else {
          hx = (o.bx - o.px) / gd;
          hy = (o.by - o.py) / gd;
        }
        const sp = vpSpeed(gd, 150.0);
        rx = Math.trunc(sp * hx);
        ry = Math.trunc(sp * hy);
        o.prev_x = hx;
        o.prev_y = hy;
        if (safety === "cbf") {
          last = velumFilter(p, sc, k, rx, ry);
          if ((last.reason & VELUM_R_ZONE) && last.active >= 0) interventions++;
        } else {
          if (estop) {
            last = velumFilter(p, sc, k, srx, sry);
            last.reason |= VELUM_R_ZONE;
            if (last.active < 0) last.active = 0;
          } else {
            last = velumFilter(p, sc, k, rx, ry);
          }
        }
      }
      let ux, uy;
      if (safety === "cbf") {
        const f = velumFilter(p, sc, k, rx, ry);
        ux = f.ux;
        uy = f.uy;
      } else {
        const f = velumFilter(p, sc, k, rx, ry);
        if (!estop && (f.reason & VELUM_R_ZONE)) {
          estop = true;
          estopHoldMs = 0;
          srx = rx;
          sry = ry;
          interventions++;
        }
        if (estop) {
          ux = 0.0;
          uy = 0.0;
          if (Math.hypot(p.vx, p.vy) < 1e-6 && ++estopHoldMs >= 200) {
            estop = false;
            tickNow = true;
          }
        } else {
          ux = f.ux;
          uy = f.uy;
        }
      }
      velumStep2(p, ux, uy, 1, k.amax, 0.001);
      const c = velumClearance(p, sc);
      if (c < minClear) minClear = c;
    }
    return { reached, time_s: timeS, min_clear: minClear, interventions, x: p.x, y: p.y, vx: p.vx, vy: p.vy };
  }

  const api = {
    VELUM_PASS,
    VELUM_PROJECTED,
    VELUM_GATE_DOWN,
    VELUM_HOLD,
    VELUM_DISARMED,
    VELUM_R_SPEED,
    VELUM_R_ZONE,
    VELUM_MAX_ZONES,
    VELUM_DYNAMIC_YMIN,
    VELUM_DYNAMIC_YMAX,
    VELUM_DYNAMIC_VMAX,
    DEFAULT_PARAMS,
    VP_NET,
    velumMap,
    velumZonePatrol,
    velumBarrier,
    velumWallBarrier,
    velumFilter,
    velumStep2,
    velumClearance,
    vpGoalDist,
    vpFeatures,
    vpExpert,
    vpForward,
    vpSpeed,
    simRun,
  };

  if (typeof module !== "undefined" && module.exports) {
    module.exports = api;
  } else {
    root.VelumCore = api;
  }
})(typeof globalThis !== "undefined" ? globalThis : this);
