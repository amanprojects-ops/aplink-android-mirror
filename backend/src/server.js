'use strict';

const crypto = require('node:crypto');
const http = require('node:http');
const path = require('node:path');
const { URL } = require('node:url');

const express = require('express');
const { WebSocketServer, WebSocket } = require('ws');

const { initDatabase } = require('./db');
const { ADB_BIN, listAdbDevices, runAdbAction, runAdbShell } = require('./adb');

const PORT = Number(process.env.PORT || 8080);
const HOST = process.env.HOST || '0.0.0.0';
const WEB_UI_DIR = path.join(__dirname, '..', '..', 'web-ui');
const HEARTBEAT_MS = 15000;
const COMMAND_TIMEOUT_MS = 12000;

const store = initDatabase();
const app = express();
const server = http.createServer(app);

// Active Android agent sockets: Map<deviceId, { ws, meta, isAlive }>
const agentSockets = new Map();
// Pending request/response promises for agent shell/action replies
const pendingRequests = new Map();
// Stream channels: Map<deviceId, { viewers: Set<WebSocket>, lastFrame: Buffer|null, producer: WebSocket|null }>
const streamChannels = new Map();

app.use(express.json({ limit: '2mb' }));

function getOrCreateStreamChannel(deviceId) {
  if (!streamChannels.has(deviceId)) {
    streamChannels.set(deviceId, { viewers: new Set(), lastFrame: null, producer: null });
  }
  return streamChannels.get(deviceId);
}

function normalizeRemoteIp(rawIp) {
  if (!rawIp) return 'unknown';
  return String(rawIp).replace(/^::ffff:/, '');
}

function inferTransportFromIp(ip, declared) {
  if (declared && String(declared).trim()) return String(declared).trim();
  if (!ip || ip === '127.0.0.1' || ip === '::1') return 'USB';
  if (ip.startsWith('100.')) return 'Internet';
  if (ip.startsWith('192.168.43.') || ip.startsWith('192.168.137.')) return 'Hotspot';
  if (ip.startsWith('10.') || ip.startsWith('192.168.') || ip.startsWith('172.')) return 'Wi-Fi';
  return 'Internet';
}

function sendToAgent(deviceId, messageObj, waitForReply = false, timeoutMs = COMMAND_TIMEOUT_MS) {
  const entry = agentSockets.get(deviceId);
  if (!entry || entry.ws.readyState !== WebSocket.OPEN) {
    return Promise.resolve({ ok: false, offline: true, stderr: `Agent ${deviceId} not connected via WebSocket.` });
  }

  const requestId = messageObj.requestId || crypto.randomUUID();
  const payload = { ...messageObj, requestId };

  if (!waitForReply) {
    entry.ws.send(JSON.stringify(payload));
    return Promise.resolve({ ok: true, requestId, queued: true });
  }

  return new Promise((resolve) => {
    const timer = setTimeout(() => {
      pendingRequests.delete(requestId);
      resolve({ ok: false, timeout: true, requestId, stdout: '', stderr: 'Agent response timed out.' });
    }, timeoutMs);

    pendingRequests.set(requestId, { resolve, timer });
    entry.ws.send(JSON.stringify(payload), (err) => {
      if (err) {
        clearTimeout(timer);
        pendingRequests.delete(requestId);
        resolve({ ok: false, requestId, stdout: '', stderr: err.message });
      }
    });
  });
}

async function collectMergedDevices() {
  const map = new Map();

  // 1. Persisted devices from SQLite
  for (const dev of store.getDevices()) {
    map.set(dev.id, { ...dev });
  }

  // 2. Live WebSocket agents override persisted metadata
  for (const [id, entry] of agentSockets.entries()) {
    if (entry.ws.readyState === WebSocket.OPEN) {
      map.set(id, { ...entry.meta, online: true });
    }
  }

  // 3. Live ADB devices (USB / wireless ADB)
  const adbDevices = await listAdbDevices();
  for (const dev of adbDevices) {
    if (!map.has(dev.id)) {
      map.set(dev.id, dev);
    } else {
      const existing = map.get(dev.id);
      if (!existing.online) {
        existing.online = true;
        existing.transport = dev.transport;
        existing.lastSeen = dev.lastSeen;
      }
      existing.adbAttached = true;
    }
  }

  return Array.from(map.values());
}

// ---------- REST API ----------

app.get('/api/health', (_req, res) => {
  res.json({
    ok: true,
    service: 'TriadLink Core Backend',
    adbBinary: ADB_BIN,
    connectedAgents: agentSockets.size,
    sqlitePath: store.dbPath,
    timestamp: new Date().toISOString()
  });
});

app.get('/api/devices', async (_req, res) => {
  try {
    const devices = await collectMergedDevices();
    res.json(devices);
  } catch (err) {
    res.status(500).json({ ok: false, error: err.message });
  }
});

app.get('/api/logs', (req, res) => {
  try {
    const logs = store.getRecentLogs(req.query.limit);
    res.json(logs);
  } catch (err) {
    res.status(500).json({ ok: false, error: err.message });
  }
});

app.post('/api/device/:id/action', async (req, res) => {
  const deviceId = req.params.id;
  const body = req.body || {};
  const actionType = String(body.type || body.action || '').toLowerCase();

  if (!actionType) {
    return res.status(400).json({ ok: false, error: 'Missing action "type" (tap, swipe, text, keyevent).' });
  }

  const wsMessage = { ...body, type: 'action', action: actionType, timestamp: Date.now() };
  let result;
  let via = 'ws';

  if (agentSockets.has(deviceId)) {
    result = await sendToAgent(deviceId, wsMessage, true, 6000);
  } else {
    via = 'adb';
    result = await runAdbAction(deviceId, { ...body, type: actionType });
  }

  store.logCommand({
    deviceId,
    channel: via,
    commandType: actionType,
    payload: body,
    status: result.ok ? 'ok' : 'error',
    output: result.stdout || result.stderr || ''
  });

  res.status(result.ok ? 200 : 502).json({ deviceId, via, ...result });
});

app.post('/api/device/:id/shell', async (req, res) => {
  const deviceId = req.params.id;
  const command = String((req.body && req.body.command) || '').trim();

  if (!command) {
    return res.status(400).json({ ok: false, error: 'Missing "command" in request body.' });
  }

  let result;
  let via = 'ws';

  if (agentSockets.has(deviceId)) {
    result = await sendToAgent(deviceId, { type: 'shell', command, timestamp: Date.now() }, true);
  } else {
    via = 'adb';
    result = await runAdbShell(deviceId, command);
  }

  store.logCommand({
    deviceId,
    channel: via,
    commandType: 'shell',
    payload: command,
    status: result.ok ? 'ok' : 'error',
    output: result.stdout || result.stderr || ''
  });

  res.status(result.ok ? 200 : 502).json({ deviceId, via, ...result });
});

app.post('/api/devices/broadcast', async (req, res) => {
  const body = req.body || {};
  const devices = await collectMergedDevices();
  const targets = devices.filter((d) => d.online);

  if (targets.length === 0) {
    return res.json({ ok: true, count: 0, results: [], message: 'No online devices available for broadcast.' });
  }

  const isShell = Boolean(body.command && (!body.type || body.type === 'shell'));
  const results = await Promise.all(
    targets.map(async (dev) => {
      if (isShell) {
        const via = agentSockets.has(dev.id) ? 'ws' : 'adb';
        const r = via === 'ws'
          ? await sendToAgent(dev.id, { type: 'shell', command: String(body.command), timestamp: Date.now() }, true)
          : await runAdbShell(dev.id, String(body.command));
        return { deviceId: dev.id, via, ...r };
      }
      const actionType = String(body.type || body.action || 'keyevent').toLowerCase();
      const via = agentSockets.has(dev.id) ? 'ws' : 'adb';
      const r = via === 'ws'
        ? await sendToAgent(dev.id, { ...body, type: 'action', action: actionType, timestamp: Date.now() }, true, 6000)
        : await runAdbAction(dev.id, { ...body, type: actionType });
      return { deviceId: dev.id, via, ...r };
    })
  );

  store.logCommand({
    deviceId: 'broadcast',
    channel: 'multi',
    commandType: isShell ? 'shell' : String(body.type || body.action || 'action'),
    payload: body,
    status: results.every((r) => r.ok) ? 'ok' : 'partial',
    output: `Dispatched to ${results.length} device(s)`
  });

  res.json({
    ok: results.some((r) => r.ok),
    count: results.length,
    results
  });
});

// Serve Web UI SPA
app.use(express.static(WEB_UI_DIR));
app.get('/', (_req, res) => {
  res.sendFile(path.join(WEB_UI_DIR, 'index.html'));
});

// ---------- WebSocket Servers (/ws/agent and /ws/stream/:id) ----------

const wssAgent = new WebSocketServer({ noServer: true });
const wssStream = new WebSocketServer({ noServer: true });

wssAgent.on('connection', (ws, req) => {
  const remoteIp = normalizeRemoteIp(req.socket.remoteAddress);
  let deviceId = null;

  const entryRef = {
    ws,
    isAlive: true,
    meta: {
      id: '',
      name: 'Android Agent',
      model: '',
      battery: -1,
      transport: inferTransportFromIp(remoteIp),
      ip: remoteIp,
      screenWidth: 1080,
      screenHeight: 2400,
      online: true,
      lastSeen: new Date().toISOString()
    }
  };

  ws.on('pong', () => {
    entryRef.isAlive = true;
    entryRef.meta.lastSeen = new Date().toISOString();
  });

  ws.on('message', (raw) => {
    let msg;
    try {
      msg = JSON.parse(raw.toString());
    } catch {
      ws.send(JSON.stringify({ type: 'error', error: 'Invalid JSON payload' }));
      return;
    }

    const type = String(msg.type || '').toLowerCase();

    if (type === 'register' || type === 'hello') {
      deviceId = String(msg.deviceId || msg.id || `android-${remoteIp}`);
      entryRef.meta = {
        id: deviceId,
        name: String(msg.name || msg.model || deviceId),
        model: String(msg.model || ''),
        battery: Number.isFinite(Number(msg.battery)) ? Math.round(Number(msg.battery)) : -1,
        transport: inferTransportFromIp(remoteIp, msg.transport),
        ip: String(msg.ip || remoteIp),
        screenWidth: Number(msg.screenWidth) || 1080,
        screenHeight: Number(msg.screenHeight) || 2400,
        online: true,
        lastSeen: new Date().toISOString()
      };
      agentSockets.set(deviceId, entryRef);
      store.upsertDevice(entryRef.meta);

      ws.send(JSON.stringify({
        type: 'registered',
        deviceId,
        serverTime: new Date().toISOString()
      }));
      return;
    }

    if (type === 'heartbeat' || type === 'status') {
      entryRef.isAlive = true;
      if (deviceId) {
        if (msg.battery !== undefined && Number.isFinite(Number(msg.battery))) {
          entryRef.meta.battery = Math.round(Number(msg.battery));
        }
        if (msg.transport) entryRef.meta.transport = String(msg.transport);
        if (msg.ip) entryRef.meta.ip = String(msg.ip);
        entryRef.meta.lastSeen = new Date().toISOString();
        entryRef.meta.online = true;
        store.upsertDevice(entryRef.meta);
      }
      ws.send(JSON.stringify({ type: 'pong', serverTime: Date.now() }));
      return;
    }

    if (type === 'shell_result' || type === 'action_ack' || type === 'result') {
      const reqId = msg.requestId;
      if (reqId && pendingRequests.has(reqId)) {
        const pending = pendingRequests.get(reqId);
        clearTimeout(pending.timer);
        pendingRequests.delete(reqId);
        pending.resolve({
          ok: msg.ok !== false,
          requestId: reqId,
          stdout: String(msg.stdout || ''),
          stderr: String(msg.stderr || ''),
          exitCode: Number.isFinite(Number(msg.exitCode)) ? Number(msg.exitCode) : (msg.ok === false ? 1 : 0)
        });
      }
    }
  });

  ws.on('close', () => {
    if (deviceId && agentSockets.get(deviceId) === entryRef) {
      agentSockets.delete(deviceId);
      store.setDeviceOffline(deviceId);
    }
  });

  ws.on('error', () => {
    if (deviceId && agentSockets.get(deviceId) === entryRef) {
      agentSockets.delete(deviceId);
      store.setDeviceOffline(deviceId);
    }
  });
});

wssStream.on('connection', (ws, _req, { deviceId, role }) => {
  const channel = getOrCreateStreamChannel(deviceId);

  if (role === 'producer') {
    channel.producer = ws;
    ws.on('message', (data, isBinary) => {
      if (!isBinary) return;
      const frame = Buffer.isBuffer(data) ? data : Buffer.from(data);
      channel.lastFrame = frame;
      for (const viewer of channel.viewers) {
        if (viewer.readyState === WebSocket.OPEN) {
          viewer.send(frame, { binary: true });
        }
      }
    });
    ws.on('close', () => {
      if (channel.producer === ws) channel.producer = null;
    });
    return;
  }

  // Default role: viewer (Web UI)
  channel.viewers.add(ws);
  if (channel.lastFrame) {
    ws.send(channel.lastFrame, { binary: true });
  }
  ws.on('close', () => {
    channel.viewers.delete(ws);
  });
  ws.on('error', () => {
    channel.viewers.delete(ws);
  });
});

server.on('upgrade', (req, socket, head) => {
  let parsed;
  try {
    parsed = new URL(req.url, `http://${req.headers.host || 'localhost'}`);
  } catch {
    socket.destroy();
    return;
  }

  if (parsed.pathname === '/ws/agent') {
    wssAgent.handleUpgrade(req, socket, head, (ws) => {
      wssAgent.emit('connection', ws, req);
    });
    return;
  }

  const streamMatch = parsed.pathname.match(/^\/ws\/stream\/([^/]+)$/);
  if (streamMatch) {
    const deviceId = decodeURIComponent(streamMatch[1]);
    const role = parsed.searchParams.get('role') || 'viewer';
    wssStream.handleUpgrade(req, socket, head, (ws) => {
      wssStream.emit('connection', ws, req, { deviceId, role });
    });
    return;
  }

  socket.destroy();
});

// Heartbeat sweep to prune dead agent connections
const heartbeatTimer = setInterval(() => {
  for (const [id, entry] of agentSockets.entries()) {
    if (!entry.isAlive) {
      agentSockets.delete(id);
      store.setDeviceOffline(id);
      entry.ws.terminate();
      continue;
    }
    entry.isAlive = false;
    entry.ws.ping();
  }
}, HEARTBEAT_MS);

server.on('close', () => {
  clearInterval(heartbeatTimer);
});

server.listen(PORT, HOST, () => {
  console.log(`[TriadLink Core] Backend & Web UI listening on http://localhost:${PORT}`);
  console.log(`[TriadLink Core] Agent WebSocket  : ws://localhost:${PORT}/ws/agent`);
  console.log(`[TriadLink Core] Stream Relay WS  : ws://localhost:${PORT}/ws/stream/:id`);
  console.log(`[TriadLink Core] ADB Binary       : ${ADB_BIN}`);
  console.log(`[TriadLink Core] SQLite Database  : ${store.dbPath}`);
});
