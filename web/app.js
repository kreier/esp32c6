(() => {
  let currentPayload = null;
  let autoPollTimer = null;
  let serialPort = null;
  let serialReader = null;
  let serialWriter = null;
  let sensorAliases = {};

  const esc = (v) => String(v ?? '').replace(/[&<>"']/g, (c) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;'
  }[c]));

  function formatBytes(b) {
    if (b < 1024) return `${b} B`;
    if (b < 1048576) return `${(b / 1024).toFixed(1)} KB`;
    return `${(b / 1048576).toFixed(2)} MB`;
  }

  function displaySensorName(mac, fallbackName) {
    const m = (mac || '').toLowerCase();
    return sensorAliases[m] || fallbackName || m;
  }

  async function promptRenameSensor(mac, currentLabel = '') {
    const m = (mac || '').toLowerCase();
    if (!m) return;
    const existing = sensorAliases[m] || currentLabel || '';
    const next = prompt(`Custom name for sensor ${m} (leave empty to clear):`, existing);
    if (next === null) return;
    await SpectraDB.setSensorAlias(m, next);
    sensorAliases = SpectraDB.getSensorAliases();
    if (currentPayload) renderLive(currentPayload);
    if (document.getElementById('view-history').classList.contains('active')) {
      refreshHistoryView();
    }
  }

  function setStatus(text, state = 'idle') {
    document.getElementById('connStatus').textContent = text;
    const dot = document.getElementById('connDot');
    dot.className = 'dot' + (state === 'live' ? ' live' : state === 'warn' ? ' warn' : '');
  }

  function showNotice(html) {
    const el = document.getElementById('mixedContentNotice');
    if (!html) {
      el.classList.remove('show');
      el.innerHTML = '';
      return;
    }
    el.innerHTML = html;
    el.classList.add('show');
  }

  function badgeClass(val) {
    if (val === 'Wi-Fi 6') return 'bg-w6';
    if (val === 'Wi-Fi 4') return 'bg-w4';
    if (val === 'BLE 5.x') return 'bg-b5';
    if (val === 'BLE 4.x') return 'bg-b4';
    if (val === 'Zigbee') return 'bg-zb';
    if (val === 'Thread / Matter' || val === 'Thread' || val === 'Matter') return 'bg-th';
    return 'bg-w3';
  }

  // ==================== NAVIGATION ====================
  function activateView(viewName) {
    const target = document.getElementById(`view-${viewName}`);
    if (!target) return;
    document.querySelectorAll('.tab-btn').forEach((b) => {
      b.classList.toggle('active', b.dataset.view === viewName);
    });
    document.querySelectorAll('.view').forEach((v) => v.classList.remove('active'));
    target.classList.add('active');
    if (viewName === 'history') refreshHistoryView();
  }

  document.querySelectorAll('.tab-btn').forEach((btn) => {
    btn.addEventListener('click', () => {
      const viewName = btn.dataset.view;
      history.replaceState(null, '', `#${viewName}`);
      activateView(viewName);
    });
  });

  if (location.hash) {
    activateView(location.hash.slice(1));
  }

  // ==================== LIVE RENDER ====================
  function renderLive(data) {
    currentPayload = data;
    const snap = data.snapshot || data;
    document.getElementById('kWifi').textContent = snap.wifi_total ?? (snap.wifi || []).length;
    document.getElementById('kWifiSub').textContent = `Wi-Fi 6: ${snap.wifi6 ?? 0} • Wi-Fi 4: ${snap.wifi4 ?? 0}`;
    document.getElementById('kBle').textContent = snap.ble_total ?? (snap.ble || []).length;
    document.getElementById('kBleSub').textContent = `BLE 5.x: ${snap.ble5 ?? 0} • BLE 4.x: ${snap.ble4 ?? 0}`;

    const nodes154 = snap.ieee154 || [];
    const zbCnt = snap.zigbee_total ?? nodes154.filter((n) => n.proto === 'Zigbee').length;
    const thCnt = snap.thread_total ?? nodes154.filter((n) => String(n.proto).includes('Thread')).length;
    document.getElementById('k154').textContent = snap.z154_total ?? nodes154.length;
    document.getElementById('k154Sub').textContent = `Zigbee: ${zbCnt} • Thread/Matter: ${thCnt}`;

    const sensors = (snap.ble || []).filter((d) => d.sensor || d.temp_c !== undefined || d.humidity !== undefined);
    document.getElementById('kSensors').textContent = sensors.length;
    const histMeta = snap.hist_channels != null ? ` • C6 Log: ${snap.hist_channels}×10m` : '';
    document.getElementById('kMeta').textContent = `${snap.mode || 'Snapshot'} (${snap.scan_mode || 'passive'})${histMeta}`;

    // Wi-Fi Channel 1-13 chart
    const wChart = document.getElementById('wifiChart');
    const chWifi = snap.channels || new Array(13).fill(0);
    const maxW = Math.max(1, ...chWifi);
    wChart.innerHTML = chWifi.map((cnt, idx) => {
      const pct = Math.round((cnt / maxW) * 100);
      const cls = cnt >= 5 ? 'crowded' : cnt >= 2 ? 'moderate' : 'clear';
      return `<div class="bar-col">
        <div class="bar-num">${cnt}</div>
        <div class="bar ${cls}" style="height:${Math.max(4, pct)}%"></div>
        <div class="bar-lbl">CH${idx + 1}</div>
      </div>`;
    }).join('');

    // IEEE 802.15.4 Channel 11-26 chart
    const zChart = document.getElementById('z154Chart');
    const ch154 = snap.channels_154 || new Array(16).fill(0);
    const maxZ = Math.max(1, ...ch154);
    zChart.innerHTML = ch154.map((cnt, idx) => {
      const pct = Math.round((cnt / maxZ) * 100);
      return `<div class="bar-col">
        <div class="bar-num">${cnt}</div>
        <div class="bar zigbee" style="height:${Math.max(4, pct)}%"></div>
        <div class="bar-lbl">${idx + 11}</div>
      </div>`;
    }).join('');

    // Environmental sensor cards with Rename button
    const sCards = document.getElementById('sensorCards');
    if (sensors.length === 0) {
      sCards.innerHTML = '<p style="color:var(--muted);font-size:0.85rem;">No environmental sensor packets in current snapshot.</p>';
    } else {
      sCards.innerHTML = sensors.map((s) => {
        const label = displaySensorName(s.mac, s.name || s.vendor || 'Env Sensor');
        return `
        <div class="sensor-card">
          <div style="display:flex;justify-content:space-between;align-items:center;gap:6px;">
            <div class="s-title">${esc(label)}</div>
            <button class="subtab rename-btn" data-mac="${esc(s.mac)}" data-name="${esc(s.name || '')}">Rename</button>
          </div>
          <div class="s-mac">${esc(s.mac)} &bull; ${s.rssi} dBm</div>
          <div class="s-metrics"><span>${esc(s.sensor || `${s.temp_c ?? '?'}°C ${s.humidity ?? '?'}%`)}</span></div>
        </div>`;
      }).join('');
      sCards.querySelectorAll('.rename-btn').forEach((btn) => {
        btn.addEventListener('click', () => promptRenameSensor(btn.dataset.mac, btn.dataset.name));
      });
    }

    renderTables();
  }

  function renderTables() {
    if (!currentPayload) return;
    const snap = currentPayload.snapshot || currentPayload;

    const q154 = document.getElementById('filter154').value.trim().toLowerCase();
    const rows154 = (snap.ieee154 || [])
      .filter((n) => !q154 || JSON.stringify(n).toLowerCase().includes(q154))
      .sort((a, b) => (b.rssi ?? -99) - (a.rssi ?? -99));
    document.getElementById('tbl154').innerHTML = rows154.length
      ? rows154.map((n) => `<tr>
          <td><strong>${n.ch}</strong></td>
          <td><span class="badge ${badgeClass(n.proto)}">${esc(n.proto)}</span></td>
          <td>${esc(n.type)}</td>
          <td class="mono">${esc(n.pan)}</td>
          <td class="mono">${esc(n.src)}</td>
          <td class="mono">${esc(n.dst)}</td>
          <td class="mono">${n.rssi} dBm</td>
          <td class="mono">${n.lqi ?? '-'}</td>
          <td>${n.pkts ?? 1}</td>
        </tr>`).join('')
      : '<tr><td colspan="9" style="color:var(--muted);">No Zigbee or Thread/Matter frames captured in this cycle.</td></tr>';

    const qW = document.getElementById('filterWifi').value.trim().toLowerCase();
    const rowsW = (snap.wifi || [])
      .filter((ap) => !qW || `${ap.ssid} ${ap.bssid} ${ap.gen} ch${ap.ch}`.toLowerCase().includes(qW))
      .sort((a, b) => b.rssi - a.rssi);
    document.getElementById('tblWifi').innerHTML = rowsW.map((ap) => `<tr>
      <td><strong>${ap.ch}</strong></td>
      <td class="mono">${ap.rssi} dBm</td>
      <td><span class="badge ${badgeClass(ap.gen)}">${esc(ap.gen)}</span></td>
      <td><strong>${esc(ap.ssid)}</strong></td>
      <td class="mono">${esc(ap.bssid)}</td>
    </tr>`).join('');

    const qB = document.getElementById('filterBle').value.trim().toLowerCase();
    const onlyEnv = document.getElementById('onlySensors').checked;
    const rowsB = (snap.ble || [])
      .filter((d) => (!onlyEnv || d.sensor || d.temp_c !== undefined))
      .filter((d) => !qB || JSON.stringify(d).toLowerCase().includes(qB) || (sensorAliases[d.mac?.toLowerCase()] || '').toLowerCase().includes(qB))
      .sort((a, b) => b.rssi - a.rssi);
    document.getElementById('tblBle').innerHTML = rowsB.map((d) => {
      const info = d.sensor ? `<span class="sensor-text">${esc(d.sensor)}</span>` : esc(d.type);
      const customLabel = sensorAliases[(d.mac || '').toLowerCase()];
      const nameCol = customLabel ? `<strong>${esc(customLabel)}</strong> <span class="mono" style="color:var(--muted);">(${esc(d.name || '-')})</span>` : esc(d.name || '-');
      return `<tr>
        <td class="mono">${d.rssi} dBm</td>
        <td><span class="badge ${badgeClass(d.ver)}">${esc(d.ver)}</span> <span class="mono">${esc(d.phy || '1M')}</span></td>
        <td class="mono">${esc(d.pdu || 'Legacy')} &bull; ${esc(d.addr_type || '-')}</td>
        <td class="mono">${d.tx_pwr != null ? `${d.tx_pwr} dBm` : '-'}</td>
        <td><strong>${esc(d.vendor)}</strong></td>
        <td>${info}</td>
        <td>${nameCol}</td>
        <td class="mono">${esc(d.mac)}</td>
      </tr>`;
    }).join('');
  }

  ['filter154', 'filterWifi', 'filterBle', 'onlySensors'].forEach((id) => {
    document.getElementById(id).addEventListener('input', renderTables);
    document.getElementById(id).addEventListener('change', renderTables);
  });

  async function ingestAndRender(payload, sourceLabel) {
    if (!payload || typeof payload !== 'object') throw new Error('Invalid JSON payload');
    if (payload.snapshot || payload.wifi) renderLive(payload);
    await SpectraDB.ingestScan(payload);
    sensorAliases = SpectraDB.getSensorAliases();
    setStatus(`${sourceLabel} • Saved to SQLite`, 'live');
    if (document.getElementById('view-history').classList.contains('active')) {
      refreshHistoryView();
    }
  }

  // ==================== SOURCE 1: HTTP POLL & HISTORY SYNC ====================
  async function pollStation(endpoint = '/api/status', label = 'Live HTTP') {
    const base = document.getElementById('stationUrl').value.trim().replace(/\/+$/, '');
    if (!base) return;
    showNotice('');
    try {
      const res = await fetch(`${base}${endpoint}`, { mode: 'cors' });
      const data = await res.json();
      if (endpoint === '/api/history') {
        await SpectraDB.ingestHistory(data);
        setStatus(`Synced C6 History (${(data.channels_10m || []).length}×10m buckets)`, 'live');
        if (document.getElementById('view-history').classList.contains('active')) refreshHistoryView();
      } else {
        await ingestAndRender(data, `${label} (${base})`);
      }
    } catch (err) {
      setStatus('HTTP fetch blocked or unreachable', 'warn');
      if (location.protocol === 'https:' && base.startsWith('http://')) {
        showNotice(
          `Browser Mixed Content policy blocks <code>https://</code> GitHub Pages from fetching plain <code>http://</code> LAN addresses like <code>${esc(base)}</code>. ` +
          `Use <strong>Connect USB Serial</strong> above for live streaming + history sync over HTTPS, or click <strong>Export Full JSON</strong> on <code>${esc(base)}</code> and drop the file below.`
        );
      } else {
        showNotice(`Could not reach <code>${esc(base)}</code> (${esc(err.message)}).`);
      }
    }
  }

  document.getElementById('btnPollOnce').addEventListener('click', () => pollStation('/api/status', 'Live HTTP'));
  document.getElementById('btnSyncHist').addEventListener('click', async () => {
    if (serialWriter) {
      await serialWriter.write(new TextEncoder().encode('HIST\n'));
      setStatus('Requested C6 History via USB Serial...', 'live');
    } else {
      await pollStation('/api/history', 'C6 History');
    }
  });

  document.getElementById('btnAutoPoll').addEventListener('click', (e) => {
    if (autoPollTimer) {
      clearInterval(autoPollTimer);
      autoPollTimer = null;
      e.target.textContent = 'Auto Poll: Off';
    } else {
      pollStation('/api/status', 'Live HTTP');
      autoPollTimer = setInterval(() => pollStation('/api/status', 'Live HTTP'), 5000);
      e.target.textContent = 'Auto Poll: 5s';
    }
  });

  // ==================== SOURCE 2: WEB SERIAL ====================
  document.getElementById('btnSerial').addEventListener('click', async () => {
    if (!('serial' in navigator)) {
      showNotice('Web Serial is not supported in this browser. Use desktop Chrome or Edge.');
      return;
    }
    if (serialPort) {
      try {
        serialWriter?.releaseLock();
        await serialReader?.cancel();
        await serialPort.close();
      } catch {}
      serialPort = null;
      serialWriter = null;
      document.getElementById('btnSerial').textContent = 'Connect USB Serial';
      setStatus('USB Serial disconnected');
      return;
    }
    try {
      serialPort = await navigator.serial.requestPort();
      await serialPort.open({ baudRate: 115200 });
      document.getElementById('btnSerial').textContent = 'Disconnect USB';
      setStatus('USB Serial connected (syncing...)', 'live');
      showNotice('');

      serialWriter = serialPort.writable.getWriter();
      await serialWriter.write(new TextEncoder().encode('JSON\nHIST\n'));

      const decoder = new TextDecoderStream();
      serialPort.readable.pipeTo(decoder.writable);
      serialReader = decoder.readable.getReader();

      let buf = '';
      while (true) {
        const { value, done } = await serialReader.read();
        if (done) break;
        buf += value;
        const lines = buf.split('\n');
        buf = lines.pop();
        for (const line of lines) {
          const trimmed = line.trim();
          if (trimmed.startsWith('#SPECTRA:')) {
            try {
              await ingestAndRender(JSON.parse(trimmed.slice(9)), 'Live USB Serial');
            } catch {}
          } else if (trimmed.startsWith('#SPECTRA_HIST:')) {
            try {
              const hist = JSON.parse(trimmed.slice(14));
              await SpectraDB.ingestHistory(hist);
              setStatus(`Synced C6 History via USB (${(hist.channels_10m || []).length}×10m)`, 'live');
              if (document.getElementById('view-history').classList.contains('active')) refreshHistoryView();
            } catch {}
          }
        }
      }
    } catch (err) {
      setStatus('Serial error', 'warn');
      showNotice(`USB Serial error: ${esc(err.message)}`);
    }
  });

  // ==================== SOURCE 3: JSON IMPORT / DROP / PASTE ====================
  async function handleJsonText(text, label) {
    try {
      const data = JSON.parse(text);
      showNotice('');
      await ingestAndRender(data, label);
    } catch (err) {
      showNotice(`Invalid JSON: ${esc(err.message)}`);
    }
  }

  document.getElementById('jsonFileInput').addEventListener('change', async (e) => {
    const file = e.target.files[0];
    if (!file) return;
    await handleJsonText(await file.text(), `Imported ${file.name}`);
    e.target.value = '';
  });

  document.getElementById('btnPasteJson').addEventListener('click', async () => {
    const raw = prompt('Paste SpectraC6 JSON payload from /api/export:');
    if (raw) await handleJsonText(raw, 'Imported JSON');
  });

  const dz = document.getElementById('dropzone');
  dz.addEventListener('dragover', (e) => { e.preventDefault(); dz.classList.add('dragover'); });
  dz.addEventListener('dragleave', () => dz.classList.remove('dragover'));
  dz.addEventListener('drop', async (e) => {
    e.preventDefault();
    dz.classList.remove('dragover');
    const file = e.dataTransfer.files[0];
    if (file) await handleJsonText(await file.text(), `Dropped ${file.name}`);
  });

  document.getElementById('btnExportJson').addEventListener('click', () => {
    if (!currentPayload) return alert('No scan snapshot loaded yet.');
    const blob = new Blob([JSON.stringify(currentPayload, null, 2)], { type: 'application/json' });
    const a = document.createElement('a');
    a.href = URL.createObjectURL(blob);
    a.download = `spectrac6-${new Date().toISOString().replace(/[:.]/g, '-')}.json`;
    a.click();
  });

  // ==================== SOURCE 4: DEMO DATASET ====================
  document.getElementById('btnLoadDemo').addEventListener('click', async () => {
    const tBase = 23.4 + (Math.random() - 0.5) * 1.4;
    const hBase = 54 + Math.round((Math.random() - 0.5) * 6);
    const nowS = Math.floor(Date.now() / 1000);
    const b1 = Math.floor(nowS / 600) * 600 - 600;
    const demo = {
      app: 'SpectraC6',
      version: '0.4.0',
      utc: true,
      ts: nowS,
      snapshot: {
        app: 'SpectraC6',
        version: '0.4.0',
        scan_mode: 'passive',
        mode: 'Demo Simulation',
        uptime_s: 1428,
        hist_channels: 2,
        hist_sensors: 2,
        wifi_total: 6,
        wifi6: 3,
        wifi4: 2,
        wifi_legacy: 1,
        ble_total: 5,
        ble5: 3,
        ble4: 2,
        z154_total: 3,
        zigbee_total: 2,
        thread_total: 1,
        channels: [2, 0, 0, 0, 0, 2, 0, 0, 0, 0, 2, 0, 0],
        channels_154: [0, 0, 0, 0, 2, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0],
        wifi: [
          { ch: 1, rssi: -44, gen: 'Wi-Fi 6', bssid: '3c:84:6a:11:22:33', ssid: 'Home-WiFi6' },
          { ch: 1, rssi: -68, gen: 'Wi-Fi 4', bssid: 'c0:25:e9:44:55:66', ssid: 'IoT-Legacy' },
          { ch: 6, rssi: -52, gen: 'Wi-Fi 6', bssid: '78:45:58:99:aa:bb', ssid: 'Office-AX' },
          { ch: 6, rssi: -75, gen: 'Wi-Fi 3', bssid: '00:1a:2b:3c:4d:5e', ssid: 'Printer-Direct' },
          { ch: 11, rssi: -61, gen: 'Wi-Fi 6', bssid: 'a4:2b:b0:77:88:99', ssid: 'Guest-Mesh' },
          { ch: 11, rssi: -79, gen: 'Wi-Fi 4', bssid: 'd8:0d:17:12:34:56', ssid: '<Hidden SSID>' }
        ],
        ble: [
          {
            mac: 'a4:c1:38:10:20:30', rssi: -58, ver: 'BLE 4.x', pdu: 'Legacy', phy: '1M', addr_type: 'Public',
            vendor: 'Xiaomi/Qingping', type: 'Env Sensor', name: 'LYWSD03MMC',
            sensor: `${tBase.toFixed(1)}°C ${hBase.toFixed(1)}% Batt:87%`,
            temp_c: Number(tBase.toFixed(1)), humidity: Number(hBase.toFixed(1)), battery: 87
          },
          {
            mac: '58:2d:34:31:42:53', rssi: -64, ver: 'BLE 4.x', pdu: 'Legacy', phy: '1M', addr_type: 'Public',
            vendor: 'Xiaomi/Qingping', type: 'Env Sensor', name: 'ClearGrass',
            sensor: `${(tBase - 1.2).toFixed(1)}°C ${(hBase + 4).toFixed(1)}% Batt:92%`,
            temp_c: Number((tBase - 1.2).toFixed(1)), humidity: Number((hBase + 4).toFixed(1)), battery: 92
          },
          { mac: 'dc:a6:32:aa:bb:cc', rssi: -55, ver: 'BLE 5.x', pdu: 'Extended', phy: '1M/2M', addr_type: 'Random', tx_pwr: 4, vendor: 'Apple', type: 'Nearby Info', name: '', sensor: '' },
          { mac: 'f4:12:fa:01:02:03', rssi: -71, ver: 'BLE 5.x', pdu: 'Periodic', phy: '1M/Coded', addr_type: 'Random', tx_pwr: 0, vendor: 'Espressif', type: 'Matter BLE', name: 'Matter-Plug', sensor: '' },
          { mac: 'e0:9d:13:88:99:00', rssi: -77, ver: 'BLE 5.x', pdu: 'Extended', phy: '1M/2M', addr_type: 'Public', vendor: 'Google', type: 'Fast Pair', name: 'Nest Hub', sensor: '' }
        ],
        ieee154: [
          { ch: 15, rssi: -54, lqi: 224, proto: 'Zigbee', type: 'Coordinator Beacon', pan: '0x1A62', src: '0x0000', dst: '0xFFFF', pkts: 9 },
          { ch: 15, rssi: -66, lqi: 188, proto: 'Zigbee', type: 'NWK Encrypted Data', pan: '0x1A62', src: '0x4E21', dst: '0x0000', pkts: 4 },
          { ch: 25, rssi: -61, lqi: 205, proto: 'Thread / Matter', type: 'Thread/Matter Data', pan: '0xFACE', src: '0xB801', dst: '0xFFFF', pkts: 6 }
        ]
      },
      channels_10m: [
        { ts: b1 - 600, n: 20, w: [2.0, 0, 0, 0, 0, 2.2, 0, 0, 0, 0, 1.8, 0, 0], z: [0, 0, 0, 0, 4.5, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2.1, 0] },
        { ts: b1, n: 20, w: [2.1, 0, 0, 0, 0, 2.0, 0, 0, 0, 0, 2.0, 0, 0], z: [0, 0, 0, 0, 5.2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3.0, 0] }
      ],
      sensors_10m: [
        { mac: 'a4:c1:38:10:20:30', ts: b1 - 600, temp_c: Number((tBase - 0.3).toFixed(2)), humidity: hBase + 1, battery: 87, rssi: -59, n: 20 },
        { mac: 'a4:c1:38:10:20:30', ts: b1, temp_c: Number((tBase - 0.1).toFixed(2)), humidity: hBase, battery: 87, rssi: -58, n: 20 }
      ],
      daily_battery: [
        { mac: 'a4:c1:38:10:20:30', day_ts: Math.floor(nowS / 86400) * 86400, avg_batt: 87.0, n: 40 },
        { mac: '58:2d:34:31:42:53', day_ts: Math.floor(nowS / 86400) * 86400, avg_batt: 92.0, n: 20 }
      ]
    };
    await ingestAndRender(demo, 'Demo Snapshot');
  });

  // ==================== SQLITE HISTORY VIEW ====================
  async function refreshHistoryView() {
    await SpectraDB.init();
    sensorAliases = SpectraDB.getSensorAliases();

    const stats = SpectraDB.getDbStats();
    document.getElementById('dbSizeVal').textContent = formatBytes(stats.bytes);
    document.getElementById('dbSizeSub').textContent =
      `${stats.pageCount} pages × ${stats.pageSize}B (${stats.freelistCount} free) • ${stats.aliasCount} custom names`;
    document.getElementById('dbWifiCount').textContent = `${stats.wifiCount} / ${stats.z154Count}`;
    document.getElementById('dbChanCount').textContent = `${stats.chanBuckets} × 10-min channel buckets`;
    document.getElementById('dbSensorCount').textContent = stats.sensorCount;
    document.getElementById('dbBattCount').textContent = `${stats.battRows} daily battery averages`;

    const sel = document.getElementById('sensorSelect');
    const prev = sel.value;
    const sensors = SpectraDB.query('SELECT DISTINCT mac, MAX(name) AS name FROM sensor_readings GROUP BY mac ORDER BY MAX(recorded_at) DESC');
    sel.innerHTML = sensors.length
      ? sensors.map((s) => {
          const label = displaySensorName(s.mac, s.name);
          const suffix = label !== s.mac ? ` (${s.mac})` : '';
          return `<option value="${esc(s.mac)}">${esc(label)}${esc(suffix)}</option>`;
        }).join('')
      : '<option value="">No sensors recorded yet</option>';
    if (prev && sensors.some((s) => s.mac === prev)) sel.value = prev;

    renderSensorHistory(sel.value);
    renderDailyBatteryTable(sel.value);
    renderChannelHistoryTable();
    renderDbWifiTable();
    renderDb154Table();
  }

  document.getElementById('btnRenameSensor').addEventListener('click', () => {
    const mac = document.getElementById('sensorSelect').value;
    if (!mac) return alert('No sensor selected.');
    promptRenameSensor(mac);
  });

  function renderSensorHistory(mac) {
    const svg = document.getElementById('sensorChart');
    const tbody = document.getElementById('dbSensorRows');
    if (!mac) {
      svg.innerHTML = '<text x="400" y="125" fill="#94a3b8" text-anchor="middle" font-size="14">Log environmental sensor scans to plot Temperature &amp; Humidity history</text>';
      tbody.innerHTML = '';
      return;
    }
    const rows = SpectraDB.query(
      'SELECT * FROM sensor_readings WHERE mac = ? ORDER BY recorded_at DESC LIMIT 80',
      [mac]
    );
    tbody.innerHTML = rows.map((r) => `<tr>
      <td class="mono">${esc(r.recorded_at.replace('T', ' ').slice(0, 19))}</td>
      <td>${esc(displaySensorName(r.mac, r.name || r.vendor))}</td>
      <td>${r.temp_c ?? '-'}</td>
      <td>${r.humidity ?? '-'}</td>
      <td>${r.battery != null ? `${r.battery}%` : '-'}</td>
      <td class="mono">${r.rssi} dBm</td>
    </tr>`).join('');

    const pts = [...rows].reverse().filter((r) => r.temp_c != null);
    if (pts.length < 2) {
      svg.innerHTML = '<text x="400" y="125" fill="#94a3b8" text-anchor="middle" font-size="14">Need at least 2 temperature samples to draw trend chart</text>';
      return;
    }

    const temps = pts.map((p) => p.temp_c);
    const minT = Math.min(...temps) - 1;
    const maxT = Math.max(...temps) + 1;
    const w = 740, h = 180, ox = 40, oy = 20;

    const polyTemp = pts.map((p, i) => {
      const x = ox + (i / (pts.length - 1)) * w;
      const y = oy + h - ((p.temp_c - minT) / (maxT - minT)) * h;
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    }).join(' ');

    const humPts = pts.filter((p) => p.humidity != null);
    const polyHum = humPts.length >= 2 ? humPts.map((p, i) => {
      const x = ox + (i / (humPts.length - 1)) * w;
      const y = oy + h - (p.humidity / 100) * h;
      return `${x.toFixed(1)},${y.toFixed(1)}`;
    }).join(' ') : '';

    svg.innerHTML = `
      <text x="12" y="24" fill="#34d399" font-size="11">${maxT.toFixed(1)}°C</text>
      <text x="12" y="200" fill="#34d399" font-size="11">${minT.toFixed(1)}°C</text>
      <text x="740" y="24" fill="#38bdf8" font-size="11">100% RH</text>
      <text x="740" y="200" fill="#38bdf8" font-size="11">0% RH</text>
      <polyline fill="none" stroke="#34d399" stroke-width="2.5" points="${polyTemp}" />
      ${polyHum ? `<polyline fill="none" stroke="#38bdf8" stroke-width="2" stroke-dasharray="4 3" points="${polyHum}" />` : ''}
      <text x="400" y="228" fill="#94a3b8" text-anchor="middle" font-size="11">${esc(displaySensorName(mac))} • Green: Temp (°C) • Dashed Blue: Humidity (%)</text>
    `;
  }

  function renderDailyBatteryTable(macFilter = '') {
    const sql = macFilter
      ? 'SELECT * FROM daily_battery WHERE mac = ? ORDER BY day DESC LIMIT 30'
      : 'SELECT * FROM daily_battery ORDER BY day DESC LIMIT 60';
    const rows = SpectraDB.query(sql, macFilter ? [macFilter] : []);
    document.getElementById('dbBattRows').innerHTML = rows.length
      ? rows.map((r) => `<tr>
          <td class="mono">${esc(r.day)}</td>
          <td>${esc(displaySensorName(r.mac))}</td>
          <td><strong>${Number(r.avg_batt).toFixed(1)}%</strong></td>
          <td>${r.samples}</td>
        </tr>`).join('')
      : '<tr><td colspan="4" style="color:var(--muted);">No battery reports logged yet.</td></tr>';
  }

  function renderChannelHistoryTable() {
    const rows = SpectraDB.query('SELECT * FROM channel_history ORDER BY bucket_ts DESC LIMIT 48');
    document.getElementById('dbChanRows').innerHTML = rows.length
      ? rows.map((r) => {
          let w = [], z = [];
          try { w = JSON.parse(r.wifi_avg_json); } catch {}
          try { z = JSON.parse(r.z154_avg_json); } catch {}
          let topCh = '-', topVal = -1;
          w.forEach((v, idx) => { if (v > topVal) { topVal = v; topCh = `CH${idx + 1} (${v})`; } });
          const zActive = z.map((v, idx) => v > 0 ? `CH${idx + 11}:${v}` : null).filter(Boolean).join(', ') || 'None';
          return `<tr>
            <td class="mono">${esc(r.bucket_ts.replace('T', ' ').slice(0, 16))}</td>
            <td>${r.samples}</td>
            <td class="mono">${w[0] ?? 0} / ${w[5] ?? 0} / ${w[10] ?? 0}</td>
            <td class="mono">${esc(topCh)}</td>
            <td class="mono">${esc(zActive)}</td>
          </tr>`;
        }).join('')
      : '<tr><td colspan="5" style="color:var(--muted);">No 10-minute channel buckets synced yet.</td></tr>';
  }

  document.getElementById('sensorSelect').addEventListener('change', (e) => {
    renderSensorHistory(e.target.value);
    renderDailyBatteryTable(e.target.value);
  });

  function renderDbWifiTable() {
    const q = document.getElementById('dbWifiFilter').value.trim().toLowerCase();
    const rows = SpectraDB.query('SELECT * FROM wifi_networks ORDER BY is_live DESC, last_seen DESC LIMIT 200')
      .filter((r) => !q || `${r.ssid} ${r.bssid} ${r.gen}`.toLowerCase().includes(q));
    document.getElementById('dbWifiRows').innerHTML = rows.map((r) => `<tr>
      <td><span class="badge ${r.is_live ? 'bg-w6' : 'bg-w4'}">${r.is_live ? 'Live' : 'Last Seen'}</span></td>
      <td><strong>${esc(r.ssid)}</strong></td>
      <td class="mono">${esc(r.bssid)}</td>
      <td>${r.channel}</td>
      <td><span class="badge ${badgeClass(r.gen)}">${esc(r.gen)}</span></td>
      <td class="mono">${r.last_rssi} dBm</td>
      <td class="mono">${r.max_rssi} dBm</td>
      <td>${r.seen_count}</td>
      <td class="mono">${esc(r.last_seen.replace('T', ' ').slice(0, 19))}</td>
    </tr>`).join('');
  }
  document.getElementById('dbWifiFilter').addEventListener('input', renderDbWifiTable);

  function renderDb154Table() {
    const rows = SpectraDB.query('SELECT * FROM ieee154_nodes ORDER BY is_live DESC, last_seen DESC LIMIT 100');
    document.getElementById('db154Rows').innerHTML = rows.length ? rows.map((r) => `<tr>
      <td><span class="badge ${r.is_live ? 'bg-w6' : 'bg-w4'}">${r.is_live ? 'Live' : 'Last Seen'}</span></td>
      <td><span class="badge ${badgeClass(r.protocol)}">${esc(r.protocol)}</span></td>
      <td>${r.channel}</td>
      <td class="mono">${esc(r.pan_id)}</td>
      <td class="mono">${esc(r.src_addr)}</td>
      <td>${esc(r.frame_type)}</td>
      <td class="mono">${r.last_rssi} dBm</td>
      <td class="mono">${r.lqi}</td>
      <td>${r.packet_count}</td>
      <td class="mono">${esc(r.last_seen.replace('T', ' ').slice(0, 19))}</td>
    </tr>`).join('') : '<tr><td colspan="10" style="color:var(--muted);">No 802.15.4 nodes recorded yet.</td></tr>';
  }

  // SQL Console
  document.querySelectorAll('.sql-preset').forEach((btn) => {
    btn.addEventListener('click', () => {
      document.getElementById('sqlInput').value = btn.dataset.sql;
      runSqlQuery();
    });
  });

  function runSqlQuery() {
    const sql = document.getElementById('sqlInput').value.trim();
    const out = document.getElementById('sqlResult');
    try {
      const res = SpectraDB.execRaw(sql);
      if (!res.length) {
        out.innerHTML = '<p style="color:var(--ok);font-size:0.84rem;">Query executed (0 rows returned).</p>';
        return;
      }
      const { columns, values } = res[0];
      out.innerHTML = `<table><thead><tr>${columns.map((c) => `<th>${esc(c)}</th>`).join('')}</tr></thead>
        <tbody>${values.map((row) => `<tr>${row.map((v) => `<td class="mono">${esc(v)}</td>`).join('')}</tr>`).join('')}</tbody></table>`;
    } catch (err) {
      out.innerHTML = `<p style="color:#f87171;font-size:0.84rem;">SQL Error: ${esc(err.message)}</p>`;
    }
  }
  document.getElementById('btnRunSql').addEventListener('click', runSqlQuery);

  // SQLite file export / import / reset
  document.getElementById('btnDbDownload').addEventListener('click', () => {
    const bytes = SpectraDB.exportBytes();
    const a = document.createElement('a');
    a.href = URL.createObjectURL(new Blob([bytes], { type: 'application/x-sqlite3' }));
    a.download = `spectrac6-history-${new Date().toISOString().slice(0, 10)}.sqlite`;
    a.click();
  });

  document.getElementById('dbFileInput').addEventListener('change', async (e) => {
    const file = e.target.files[0];
    if (!file) return;
    await SpectraDB.importBytes(new Uint8Array(await file.arrayBuffer()));
    refreshHistoryView();
    e.target.value = '';
  });

  document.getElementById('btnDbReset').addEventListener('click', async () => {
    if (!confirm('Clear all locally saved Wi-Fi and sensor history in browser SQLite?')) return;
    await SpectraDB.reset();
    refreshHistoryView();
  });

  // ==================== INIT ====================
  (async () => {
    await SpectraDB.init();
    sensorAliases = SpectraDB.getSensorAliases();
    const stats = SpectraDB.getDbStats();
    setStatus(`SQLite ready (${formatBytes(stats.bytes)})`, 'idle');

    try {
      const r = await fetch('version.json', { cache: 'no-store' });
      if (r.ok) {
        const v = await r.json();
        document.getElementById('latestVersionInfo').textContent =
          `Latest Build: v${v.version} (${v.partition || 'min_spiffs'}) • Built ${v.built_at || 'CI'}`;
      }
    } catch {}
  })();
})();
