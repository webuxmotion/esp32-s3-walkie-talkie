#pragma once
#include <Arduino.h>

const char INDEX_HTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="uk">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>ESP32-S3 LoRa Walkie-Talkie DSP</title>
<style>
  :root { --bg:#0f172a; --card:#1e293b; --accent:#38bdf8; --green:#22c55e; --red:#ef4444; --text:#f8fafc; --muted:#94a3b8; }
  * { box-sizing: border-box; font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif; }
  body { background: var(--bg); color: var(--text); margin: 0; padding: 16px; }
  .container { max-width: 900px; margin: 0 auto; }
  header { display: flex; justify-content: space-between; align-items: center; margin-bottom: 16px; flex-wrap: wrap; gap: 10px; }
  h1 { font-size: 1.3rem; margin: 0; color: var(--accent); }
  .badge { padding: 6px 14px; border-radius: 20px; font-weight: bold; font-size: 0.85rem; background: #334155; }
  .badge.REC { background: var(--red); animation: pulse 1s infinite; }
  .badge.PLAY { background: var(--green); color: #052e16; }
  .badge.WAIT { background: #f59e0b; color: #451a03; }
  @keyframes pulse { 0%,100%{opacity:1} 50%{opacity:0.5} }
  .grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(190px, 1fr)); gap: 12px; margin-bottom: 16px; }
  .card { background: var(--card); padding: 14px; border-radius: 12px; border: 1px solid #334155; }
  .stat-label { color: var(--muted); font-size: 0.8rem; margin-bottom: 4px; }
  .stat-val { font-size: 1.35rem; font-weight: 700; color: var(--text); }
  .stat-sub { font-size: 0.75rem; color: var(--accent); margin-top: 2px; }
  .controls { display: grid; grid-template-columns: repeat(auto-fit, minmax(260px, 1fr)); gap: 14px; margin-bottom: 16px; }
  .ctrl-row { margin-bottom: 12px; }
  .ctrl-head { display: flex; justify-content: space-between; font-size: 0.9rem; margin-bottom: 6px; }
  input[type=range] { width: 100%; accent-color: var(--accent); cursor: pointer; }
  select, button { width: 100%; padding: 10px; border-radius: 8px; border: 1px solid #475569; background: #0f172a; color: var(--text); font-size: 0.95rem; }
  button { background: var(--accent); color: #0f172a; font-weight: bold; border: none; cursor: pointer; margin-top: 6px; }
  button:hover { opacity: 0.9; }
  canvas { width: 100%; height: 140px; background: #0b1120; border-radius: 8px; display: block; }
  .vu-bar-bg { width: 100%; height: 12px; background: #0b1120; border-radius: 6px; overflow: hidden; margin-top: 8px; }
  .vu-bar { height: 100%; width: 0%; background: linear-gradient(90deg, #22c55e 0%, #eab308 75%, #ef4444 95%); transition: width 0.2s; }
  .logs { background: #0b1120; padding: 12px; border-radius: 8px; height: 190px; overflow-y: auto; font-family: monospace; font-size: 0.8rem; line-height: 1.45; color: #cbd5e1; border: 1px solid #334155; }
</style>
</head>
<body>
<div class="container">
  <header>
    <h1>ESP32-S3 Codec2 DSP Рація</h1>
    <div id="statusBadge" class="badge">READY</div>
  </header>

  <div class="grid">
    <div class="card">
      <div class="stat-label">Сирий розмір (PCM 16k)</div>
      <div class="stat-val" id="rawBytes">0 Б</div>
      <div class="stat-sub" id="durSec">Тривалість: 0.00 с</div>
    </div>
    <div class="card">
      <div class="stat-label">Стиснений (Codec2)</div>
      <div class="stat-val" id="compBytes">0 Б</div>
      <div class="stat-sub" id="framesInfo">0 кадрів</div>
    </div>
    <div class="card">
      <div class="stat-label">Стиснення / Потік LoRa</div>
      <div class="stat-val" id="compRatio">0×</div>
      <div class="stat-sub" id="loraRate">0 Б/с</div>
    </div>
    <div class="card">
      <div class="stat-label">Піковий рівень входу</div>
      <div class="stat-val" id="peakVal">0%</div>
      <div class="vu-bar-bg"><div class="vu-bar" id="vuBar"></div></div>
    </div>
  </div>

  <div class="card" style="margin-bottom: 16px;">
    <div class="stat-label" style="margin-bottom: 8px;">Осцилограма останнього запису (після HPF-фільтра)</div>
    <canvas id="waveCanvas" width="800" height="140"></canvas>
  </div>

  <div class="controls">
    <div class="card">
      <div class="ctrl-row">
        <div class="ctrl-head"><span>Підсилення мікрофона (MIC_GAIN)</span><strong id="vMic">1.8</strong></div>
        <input type="range" id="sMic" min="0.5" max="5.0" step="0.1" value="1.8" oninput="vMic.innerText=this.value" onchange="sendCfg()">
      </div>
      <div class="ctrl-row">
        <div class="ctrl-head"><span>Гучність динаміка (SPK_VOLUME)</span><strong id="vSpk">1.2</strong></div>
        <input type="range" id="sSpk" min="0.1" max="3.0" step="0.1" value="1.2" oninput="vSpk.innerText=this.value" onchange="sendCfg()">
      </div>
      <div class="ctrl-row" style="margin-bottom:0">
        <div class="ctrl-head"><span>HPF фільтр гулу (Alpha)</span><strong id="vHpf">0.94</strong></div>
        <input type="range" id="sHpf" min="0.0" max="0.99" step="0.01" value="0.94" oninput="vHpf.innerText=this.value" onchange="sendCfg()">
      </div>
    </div>

    <div class="card">
      <div class="ctrl-row">
        <div class="ctrl-head"><span>Бітрейт вокодера Codec2</span></div>
        <select id="sBitrate" onchange="sendCfg()">
          <option value="3200" selected>3200 біт/с (400 Б/с — макс. якість)</option>
          <option value="2400">2400 біт/с (300 Б/с — баланс)</option>
          <option value="1600">1600 біт/с (200 Б/с — дальнобійний)</option>
          <option value="1200">1200 біт/с (150 Б/с — екстрим LoRa)</option>
        </select>
      </div>
      <div class="ctrl-row">
        <div class="ctrl-head"><span>Пауза перед відтворенням (мс)</span><strong id="vDelay">1000</strong></div>
        <input type="range" id="sDelay" min="0" max="5000" step="100" value="1000" oninput="vDelay.innerText=this.value" onchange="sendCfg()">
      </div>
      <button onclick="replayLast()">▶ Повторити останній запис</button>
    </div>
  </div>

  <div class="card">
    <div class="stat-label" style="margin-bottom: 6px;">Системні логи ESP32-S3</div>
    <div class="logs" id="logBox"></div>
  </div>
</div>

<script>
let initialized = false;

function sendCfg() {
  const params = new URLSearchParams({
    mic: document.getElementById('sMic').value,
    spk: document.getElementById('sSpk').value,
    hpf: document.getElementById('sHpf').value,
    delay: document.getElementById('sDelay').value,
    bitrate: document.getElementById('sBitrate').value
  });
  fetch('/api/config?' + params.toString());
}

function replayLast() {
  fetch('/api/replay');
}

function drawWave(points) {
  const canvas = document.getElementById('waveCanvas');
  const ctx = canvas.getContext('2d');
  const w = canvas.width, h = canvas.height, mid = h / 2;
  ctx.clearRect(0, 0, w, h);

  ctx.strokeStyle = '#1e293b';
  ctx.beginPath(); ctx.moveTo(0, mid); ctx.lineTo(w, mid); ctx.stroke();

  if (!points || points.length === 0) return;
  const barW = w / points.length;
  ctx.fillStyle = '#38bdf8';

  for (let i = 0; i < points.length; i++) {
    const amp = (points[i] / 32767) * (h * 0.45);
    ctx.fillRect(i * barW + 1, mid - amp, Math.max(2, barW - 2), Math.max(2, amp * 2));
  }
}

async function pollState() {
  try {
    const res = await fetch('/api/state');
    const d = await res.json();

    const badge = document.getElementById('statusBadge');
    badge.innerText = d.status;
    badge.className = 'badge ' + d.status;

    document.getElementById('rawBytes').innerText = d.rawBytes + ' Б';
    document.getElementById('durSec').innerText = 'Тривалість: ' + d.duration.toFixed(2) + ' с';
    document.getElementById('compBytes').innerText = d.compBytes + ' Б';
    document.getElementById('framesInfo').innerText = d.frames + ' кадрів по ' + d.bpf + ' Б';
    document.getElementById('compRatio').innerText = d.ratio.toFixed(1) + '×';
    document.getElementById('loraRate').innerText = Math.round(d.loraRate) + ' Б/с (' + d.encMs + ' мс)';

    const peakPct = Math.min(100, Math.round((d.peak / 32767) * 100));
    document.getElementById('peakVal').innerText = peakPct + '% (' + d.peak + ')';
    document.getElementById('vuBar').style.width = peakPct + '%';

    if (!initialized) {
      document.getElementById('sMic').value = d.cfgMic; document.getElementById('vMic').innerText = d.cfgMic;
      document.getElementById('sSpk').value = d.cfgSpk; document.getElementById('vSpk').innerText = d.cfgSpk;
      document.getElementById('sHpf').value = d.cfgHpf; document.getElementById('vHpf').innerText = d.cfgHpf;
      document.getElementById('sDelay').value = d.cfgDelay; document.getElementById('vDelay').innerText = d.cfgDelay;
      document.getElementById('sBitrate').value = d.cfgBitrate;
      initialized = true;
    }

    drawWave(d.wave);

    const logBox = document.getElementById('logBox');
    const isBottom = logBox.scrollHeight - logBox.clientHeight <= logBox.scrollTop + 20;
    logBox.innerHTML = d.logs.map(l => `<div>${l}</div>`).join('');
    if (isBottom) logBox.scrollTop = logBox.scrollHeight;
  } catch (e) {}
}

setInterval(pollState, 600);
pollState();
</script>
</body>
</html>
)rawliteral";
