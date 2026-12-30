'use strict';

(() => {
  const state = {
    devices: [],
    previewSockets: new Map(),
    modalDevice: null,
    modalSocket: null,
    dragStart: null,
    pollTimer: null
  };

  const els = {
    backendDot: document.getElementById('backend-dot'),
    backendText: document.getElementById('backend-text'),
    onlineCount: document.getElementById('online-count'),
    lastSync: document.getElementById('last-sync'),
    deviceGrid: document.getElementById('device-grid'),
    logsContainer: document.getElementById('logs-container'),
    broadcastInput: document.getElementById('broadcast-input'),
    btnBroadcastSend: document.getElementById('btn-broadcast-send'),
    btnRefresh: document.getElementById('btn-refresh'),
    modal: document.getElementById('control-modal'),
    modalDot: document.getElementById('modal-dot'),
    modalTitle: document.getElementById('modal-title'),
    modalSubtitle: document.getElementById('modal-subtitle'),
    modalStreamBadge: document.getElementById('modal-stream-badge'),
    modalScreen: document.getElementById('modal-screen'),
    modalScreenImg: document.getElementById('modal-screen-img'),
    modalScreenPlaceholder: document.getElementById('modal-screen-placeholder'),
    modalTextInput: document.getElementById('modal-text-input'),
    btnModalText: document.getElementById('btn-modal-text'),
    modalShellInput: document.getElementById('modal-shell-input'),
    btnModalShell: document.getElementById('btn-modal-shell'),
    modalShellOutput: document.getElementById('modal-shell-output'),
    btnCloseModal: document.getElementById('btn-close-modal'),
    toast: document.getElementById('toast')
  };

  function showToast(msg, isError = false) {
    els.toast.textContent = msg;
    els.toast.className = `fixed bottom-5 right-5 z-[60] px-4 py-2.5 rounded-xl border text-xs mono shadow-xl ${
      isError
        ? 'bg-rose-950/95 border-rose-500/40 text-rose-200'
        : 'bg-slate-900/95 border-sky-500/40 text-sky-200'
    }`;
    clearTimeout(showToast._t);
    showToast._t = setTimeout(() => {
      els.toast.classList.add('hidden');
    }, 3000);
  }

  function wsBaseUrl() {
    const proto = location.protocol === 'https:' ? 'wss:' : 'ws:';
    return `${proto}//${location.host}`;
  }

  function transportBadgeClass(transport) {
    const t = String(transport || '').toLowerCase();
    if (t.includes('usb')) return 'badge-usb';
    if (t.includes('hotspot')) return 'badge-hotspot';
    if (t.includes('blue')) return 'badge-bluetooth';
    if (t.includes('internet') || t.includes('tailscale')) return 'badge-internet';
    return 'badge-wifi';
  }

  function formatAgo(iso) {
    if (!iso) return '—';
    const diffSec = Math.max(0, Math.round((Date.now() - Date.parse(iso)) / 1000));
    if (diffSec < 5) return 'just now';
    if (diffSec < 60) return `${diffSec}s ago`;
    if (diffSec < 3600) return `${Math.floor(diffSec / 60)}m ago`;
    return `${Math.floor(diffSec / 3600)}h ago`;
  }

  function escapeHtml(str) {
    return String(str || '')
      .replace(/&/g, '&amp;')
      .replace(/</g, '&lt;')
      .replace(/>/g, '&gt;')
      .replace(/"/g, '&quot;');
  }

  function closeUnusedPreviewSockets(activeIds) {
    for (const [id, sock] of state.previewSockets.entries()) {
      if (!activeIds.has(id)) {
        try { sock.close(); } catch { /* noop */ }
        state.previewSockets.delete(id);
      }
    }
  }

  function ensurePreviewSocket(deviceId) {
    if (state.previewSockets.has(deviceId)) return;
    const sock = new WebSocket(`${wsBaseUrl()}/ws/stream/${encodeURIComponent(deviceId)}?role=viewer`);
    sock.binaryType = 'blob';
    let lastUrl = null;

    sock.onmessage = (evt) => {
      if (!(evt.data instanceof Blob)) return;
      const url = URL.createObjectURL(evt.data);
      const img = document.querySelector(`[data-preview-img="${CSS.escape(deviceId)}"]`);
      const ph = document.querySelector(`[data-preview-ph="${CSS.escape(deviceId)}"]`);
      if (img) {
        img.src = url;
        img.classList.remove('hidden');
        if (ph) ph.classList.add('hidden');
      }
      if (lastUrl) URL.revokeObjectURL(lastUrl);
      lastUrl = url;
    };

    sock.onclose = () => {
      state.previewSockets.delete(deviceId);
      if (lastUrl) URL.revokeObjectURL(lastUrl);
    };

    state.previewSockets.set(deviceId, sock);
  }

  function renderDevices(devices) {
    const onlineCount = devices.filter((d) => d.online).length;
    els.onlineCount.textContent = String(onlineCount);

    const slots = [...devices];
    while (slots.length < 3) {
      slots.push({ placeholder: true, slotNumber: slots.length + 1 });
    }

    const activeIds = new Set(devices.map((d) => d.id));
    closeUnusedPreviewSockets(activeIds);

    els.deviceGrid.innerHTML = slots.map((dev) => {
      if (dev.placeholder) {
        return `
          <article class="panel p-5 flex flex-col justify-between gap-4 opacity-70 border-dashed border-slate-700/70">
            <div class="flex items-center justify-between">
              <div class="flex items-center gap-2">
                <span class="status-dot offline"></span>
                <span class="text-sm font-medium text-slate-300">Phone Slot #${dev.slotNumber}</span>
              </div>
              <span class="badge bg-slate-800 text-slate-400 border-slate-700">Standby</span>
            </div>
            <div class="preview-frame">
              <div class="text-center px-5 space-y-2">
                <p class="text-xs font-medium text-slate-400">Awaiting Triad Agent</p>
                <p class="text-[11px] mono text-slate-500">Connect via USB (setup-bridges.bat), Wi-Fi, Hotspot, Tailscale, or Bluetooth</p>
              </div>
            </div>
            <div class="text-[11px] mono text-slate-500 flex justify-between">
              <span>WS /ws/agent</span>
              <span>TCP :9090</span>
            </div>
          </article>
        `;
      }

      const batVal = Number.isFinite(dev.battery) && dev.battery >= 0 ? dev.battery : null;
      const batColor = batVal === null ? 'bg-slate-600' : batVal < 20 ? 'bg-rose-500' : batVal < 50 ? 'bg-amber-400' : 'bg-emerald-400';

      return `
        <article class="panel device-card p-5 flex flex-col gap-4 cursor-pointer" data-open-device="${escapeHtml(dev.id)}">
          <div class="flex items-start justify-between gap-2">
            <div class="min-w-0">
              <div class="flex items-center gap-2">
                <span class="status-dot ${dev.online ? 'online' : 'offline'}"></span>
                <h3 class="text-sm font-semibold text-slate-100 truncate">${escapeHtml(dev.name || dev.id)}</h3>
              </div>
              <p class="text-[11px] mono text-slate-400 truncate mt-0.5">${escapeHtml(dev.id)}</p>
            </div>
            <span class="badge ${transportBadgeClass(dev.transport)} shrink-0">${escapeHtml(dev.transport || 'Wi-Fi')}</span>
          </div>

          <div class="preview-frame">
            <img data-preview-img="${escapeHtml(dev.id)}" alt="Preview ${escapeHtml(dev.name)}" class="hidden" />
            <div data-preview-ph="${escapeHtml(dev.id)}" class="text-center px-4 space-y-1.5">
              <p class="text-xs font-medium text-slate-300">${dev.online ? 'Ready for Live Stream' : 'Device Offline'}</p>
              <p class="text-[11px] mono text-slate-500">Click card to open remote control</p>
            </div>
          </div>

          <div class="space-y-2">
            <div class="flex items-center justify-between text-xs mono">
              <span class="text-slate-400">Battery</span>
              <span class="text-slate-200">${batVal === null ? 'N/A' : `${batVal}%`}</span>
            </div>
            <div class="w-full h-1.5 rounded-full bg-slate-800 overflow-hidden">
              <div class="h-full ${batColor}" style="width:${batVal === null ? 0 : Math.min(100, batVal)}%"></div>
            </div>
            <div class="flex items-center justify-between text-[11px] mono text-slate-400 pt-1">
              <span class="truncate">${escapeHtml(dev.ip || 'unknown')}</span>
              <span class="shrink-0">${formatAgo(dev.lastSeen)}</span>
            </div>
          </div>
        </article>
      `;
    }).join('');

    for (const dev of devices) {
      if (dev.online) ensurePreviewSocket(dev.id);
    }

    els.deviceGrid.querySelectorAll('[data-open-device]').forEach((card) => {
      card.addEventListener('click', () => {
        const id = card.getAttribute('data-open-device');
        const dev = state.devices.find((d) => d.id === id);
        if (dev) openControlModal(dev);
      });
    });
  }

  function renderLogs(logs) {
    if (!Array.isArray(logs) || logs.length === 0) {
      els.logsContainer.innerHTML = '<p class="text-slate-500">No commands recorded yet.</p>';
      return;
    }

    els.logsContainer.innerHTML = logs.map((l) => {
      const ok = l.status === 'ok';
      const ts = l.createdAt ? new Date(l.createdAt).toLocaleTimeString() : '—';
      return `
        <div class="flex items-start gap-2.5 px-2.5 py-1.5 rounded-lg bg-slate-950/60 border border-slate-800/70">
          <span class="text-slate-500 shrink-0">${escapeHtml(ts)}</span>
          <span class="badge ${ok ? 'badge-usb' : 'badge-hotspot'} shrink-0">${escapeHtml(l.channel)}</span>
          <span class="text-sky-300 shrink-0">${escapeHtml(l.deviceId)}</span>
          <span class="text-slate-300 truncate flex-1">${escapeHtml(l.commandType)}: ${escapeHtml(l.payload)}</span>
          <span class="${ok ? 'text-emerald-400' : 'text-rose-400'} shrink-0">${escapeHtml(l.status)}</span>
        </div>
      `;
    }).join('');
  }

  async function apiPost(url, body) {
    const res = await fetch(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body)
    });
    const data = await res.json().catch(() => ({ ok: false, error: 'Invalid JSON response' }));
    return { status: res.status, data };
  }

  async function syncState() {
    try {
      const [healthRes, devRes, logRes] = await Promise.all([
        fetch('/api/health'),
        fetch('/api/devices'),
        fetch('/api/logs?limit=25')
      ]);

      if (!healthRes.ok || !devRes.ok) throw new Error('API unhealthy');
      const health = await healthRes.json();
      const devices = await devRes.json();
      const logs = logRes.ok ? await logRes.json() : [];

      state.devices = devices;
      els.backendDot.className = 'status-dot online';
      els.backendText.textContent = `API Online • ${health.connectedAgents} WS Agent(s)`;
      els.lastSync.textContent = `Synced ${new Date().toLocaleTimeString()}`;

      renderDevices(devices);
      renderLogs(logs);
    } catch {
      els.backendDot.className = 'status-dot offline';
      els.backendText.textContent = 'Backend Offline';
    }
  }

  function mapPointToDevice(clientX, clientY) {
    const dev = state.modalDevice;
    const w = (dev && dev.screenWidth) || 1080;
    const h = (dev && dev.screenHeight) || 2400;
    const targetEl = !els.modalScreenImg.classList.contains('hidden') ? els.modalScreenImg : els.modalScreen;
    const rect = targetEl.getBoundingClientRect();
    const nx = Math.max(0, Math.min(1, (clientX - rect.left) / Math.max(1, rect.width)));
    const ny = Math.max(0, Math.min(1, (clientY - rect.top) / Math.max(1, rect.height)));
    return { x: Math.round(nx * w), y: Math.round(ny * h) };
  }

  function spawnRipple(clientX, clientY) {
    const rect = els.modalScreen.getBoundingClientRect();
    const dot = document.createElement('div');
    dot.className = 'tap-ripple';
    dot.style.left = `${clientX - rect.left}px`;
    dot.style.top = `${clientY - rect.top}px`;
    els.modalScreen.appendChild(dot);
    setTimeout(() => dot.remove(), 450);
  }

  async function sendDeviceAction(deviceId, payload) {
    const { data } = await apiPost(`/api/device/${encodeURIComponent(deviceId)}/action`, payload);
    if (data.ok) {
      showToast(`Action "${payload.type}" sent via ${data.via}`);
    } else {
      showToast(data.stderr || data.error || 'Action failed', true);
    }
    syncState();
  }

  function openControlModal(dev) {
    state.modalDevice = dev;
    els.modalDot.className = `status-dot ${dev.online ? 'online' : 'offline'}`;
    els.modalTitle.textContent = dev.name || dev.id;
    els.modalSubtitle.textContent = `${dev.id} • ${dev.transport} • ${dev.ip} • ${dev.screenWidth || 1080}×${dev.screenHeight || 2400}`;
    els.modalShellOutput.textContent = 'Ready.';
    els.modalScreenImg.classList.add('hidden');
    els.modalScreenPlaceholder.classList.remove('hidden');
    els.modal.classList.remove('hidden');
    els.modal.classList.add('flex');

    if (state.modalSocket) {
      try { state.modalSocket.close(); } catch { /* noop */ }
      state.modalSocket = null;
    }

    let lastUrl = null;
    const sock = new WebSocket(`${wsBaseUrl()}/ws/stream/${encodeURIComponent(dev.id)}?role=viewer`);
    sock.binaryType = 'blob';
    els.modalStreamBadge.textContent = 'WS Connecting';

    sock.onopen = () => {
      els.modalStreamBadge.textContent = 'WS Live Relay';
    };
    sock.onmessage = (evt) => {
      if (!(evt.data instanceof Blob)) return;
      const url = URL.createObjectURL(evt.data);
      els.modalScreenImg.src = url;
      els.modalScreenImg.classList.remove('hidden');
      els.modalScreenPlaceholder.classList.add('hidden');
      if (lastUrl) URL.revokeObjectURL(lastUrl);
      lastUrl = url;
    };
    sock.onclose = () => {
      els.modalStreamBadge.textContent = 'WS Closed';
      if (lastUrl) URL.revokeObjectURL(lastUrl);
    };
    state.modalSocket = sock;
  }

  function closeControlModal() {
    state.modalDevice = null;
    if (state.modalSocket) {
      try { state.modalSocket.close(); } catch { /* noop */ }
      state.modalSocket = null;
    }
    els.modal.classList.add('hidden');
    els.modal.classList.remove('flex');
  }

  // Modal pointer events: tap vs swipe
  els.modalScreen.addEventListener('pointerdown', (e) => {
    if (!state.modalDevice) return;
    els.modalScreen.focus();
    state.dragStart = {
      x: e.clientX,
      y: e.clientY,
      t: Date.now(),
      pt: mapPointToDevice(e.clientX, e.clientY)
    };
    spawnRipple(e.clientX, e.clientY);
  });

  els.modalScreen.addEventListener('pointerup', (e) => {
    if (!state.modalDevice || !state.dragStart) return;
    const start = state.dragStart;
    state.dragStart = null;
    const dist = Math.hypot(e.clientX - start.x, e.clientY - start.y);
    const endPt = mapPointToDevice(e.clientX, e.clientY);

    if (dist > 14) {
      const duration = Math.max(80, Math.min(1800, Date.now() - start.t));
      sendDeviceAction(state.modalDevice.id, {
        type: 'swipe',
        x1: start.pt.x,
        y1: start.pt.y,
        x2: endPt.x,
        y2: endPt.y,
        duration
      });
    } else {
      sendDeviceAction(state.modalDevice.id, {
        type: 'tap',
        x: endPt.x,
        y: endPt.y
      });
    }
  });

  // Real-time keyboard forwarding when live screen has focus
  els.modalScreen.addEventListener('keydown', (e) => {
    if (!state.modalDevice) return;
    const specialMap = {
      Enter: 66,
      Backspace: 67,
      Escape: 4,
      Home: 3,
      ArrowUp: 19,
      ArrowDown: 20,
      ArrowLeft: 21,
      ArrowRight: 22
    };
    if (specialMap[e.key] !== undefined) {
      e.preventDefault();
      sendDeviceAction(state.modalDevice.id, { type: 'keyevent', keycode: specialMap[e.key] });
      return;
    }
    if (e.key.length === 1 && !e.ctrlKey && !e.metaKey) {
      e.preventDefault();
      sendDeviceAction(state.modalDevice.id, { type: 'text', text: e.key });
    }
  });

  els.btnModalText.addEventListener('click', () => {
    if (!state.modalDevice) return;
    const text = els.modalTextInput.value;
    if (!text) return;
    sendDeviceAction(state.modalDevice.id, { type: 'text', text });
    els.modalTextInput.value = '';
  });

  els.btnModalShell.addEventListener('click', async () => {
    if (!state.modalDevice) return;
    const command = els.modalShellInput.value.trim();
    if (!command) return;
    els.modalShellOutput.textContent = `Running: ${command}\n…`;
    const { data } = await apiPost(`/api/device/${encodeURIComponent(state.modalDevice.id)}/shell`, { command });
    els.modalShellOutput.textContent =
      `[via ${data.via || 'n/a'} | exit ${data.exitCode ?? '?'}]\n` +
      (data.stdout || '') +
      (data.stderr ? `\n[stderr]\n${data.stderr}` : '');
    syncState();
  });

  els.modalShellInput.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') els.btnModalShell.click();
  });

  document.querySelectorAll('[data-modal-key]').forEach((btn) => {
    btn.addEventListener('click', () => {
      if (!state.modalDevice) return;
      sendDeviceAction(state.modalDevice.id, {
        type: 'keyevent',
        keycode: Number(btn.getAttribute('data-modal-key'))
      });
    });
  });

  els.btnCloseModal.addEventListener('click', closeControlModal);
  els.modal.addEventListener('click', (e) => {
    if (e.target === els.modal) closeControlModal();
  });

  // Broadcast bar handlers
  els.btnBroadcastSend.addEventListener('click', async () => {
    const command = els.broadcastInput.value.trim();
    if (!command) return;
    const { data } = await apiPost('/api/devices/broadcast', { type: 'shell', command });
    showToast(`Broadcast dispatched to ${data.count ?? 0} device(s)`);
    syncState();
  });

  els.broadcastInput.addEventListener('keydown', (e) => {
    if (e.key === 'Enter') els.btnBroadcastSend.click();
  });

  document.querySelectorAll('[data-broadcast-key]').forEach((btn) => {
    btn.addEventListener('click', async () => {
      const keycode = Number(btn.getAttribute('data-broadcast-key'));
      const { data } = await apiPost('/api/devices/broadcast', { type: 'keyevent', keycode });
      showToast(`Broadcast keyevent ${keycode} -> ${data.count ?? 0} device(s)`);
      syncState();
    });
  });

  els.btnRefresh.addEventListener('click', syncState);

  syncState();
  state.pollTimer = setInterval(syncState, 5000);
})();
