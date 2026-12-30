'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { execFile } = require('node:child_process');

function resolveAdbBinary() {
  const candidates = [];
  if (process.env.ADB_PATH) candidates.push(process.env.ADB_PATH);
  if (process.env.LOCALAPPDATA) {
    candidates.push(path.join(process.env.LOCALAPPDATA, 'Android', 'Sdk', 'platform-tools', 'adb.exe'));
  }
  for (const c of candidates) {
    if (c && fs.existsSync(c)) return c;
  }
  return 'adb';
}

const ADB_BIN = resolveAdbBinary();

function runAdb(args, timeoutMs = 10000) {
  return new Promise((resolve) => {
    execFile(ADB_BIN, args, { timeout: timeoutMs, windowsHide: true, maxBuffer: 4 * 1024 * 1024 }, (err, stdout, stderr) => {
      if (err) {
        resolve({
          ok: false,
          stdout: (stdout || '').toString(),
          stderr: (stderr || err.message || '').toString(),
          exitCode: typeof err.code === 'number' ? err.code : 1
        });
        return;
      }
      resolve({
        ok: true,
        stdout: (stdout || '').toString(),
        stderr: (stderr || '').toString(),
        exitCode: 0
      });
    });
  });
}

function classifyAdbTransport(serial) {
  if (!serial.includes(':')) return 'USB';
  if (serial.startsWith('100.')) return 'Internet';
  if (serial.startsWith('192.168.43.') || serial.startsWith('192.168.137.')) return 'Hotspot';
  return 'Wi-Fi';
}

async function listAdbDevices() {
  const res = await runAdb(['devices', '-l'], 5000);
  if (!res.ok) return [];

  const devices = [];
  const lines = res.stdout.split(/\r?\n/);
  for (const raw of lines) {
    const line = raw.trim();
    if (!line || line.startsWith('List of devices')) continue;
    const parts = line.split(/\s+/);
    if (parts.length < 2 || parts[1] !== 'device') continue;

    const id = parts[0];
    const modelPart = parts.find((p) => p.startsWith('model:'));
    const model = modelPart ? modelPart.slice(6).replace(/_/g, ' ') : id;
    const transport = classifyAdbTransport(id);

    devices.push({
      id,
      name: model,
      model,
      battery: -1,
      transport,
      ip: transport === 'USB' ? 'local-usb' : id,
      online: true,
      lastSeen: new Date().toISOString()
    });
  }
  return devices;
}

function escapeAndroidInputText(text) {
  return String(text || '')
    .replace(/\\/g, '\\\\')
    .replace(/ /g, '%s')
    .replace(/"/g, '\\"')
    .replace(/'/g, "\\'")
    .replace(/&/g, '\\&')
    .replace(/</g, '\\<')
    .replace(/>/g, '\\>')
    .replace(/\|/g, '\\|')
    .replace(/;/g, '\\;')
    .replace(/\(/g, '\\(')
    .replace(/\)/g, '\\)');
}

async function runAdbAction(deviceId, payload) {
  const type = String(payload.type || payload.action || '').toLowerCase();
  let shellCmd = '';

  switch (type) {
    case 'tap': {
      const x = Math.round(Number(payload.x));
      const y = Math.round(Number(payload.y));
      if (!Number.isFinite(x) || !Number.isFinite(y)) {
        return { ok: false, stderr: 'Invalid tap coordinates', exitCode: 1, stdout: '' };
      }
      shellCmd = `input tap ${x} ${y}`;
      break;
    }
    case 'swipe': {
      const x1 = Math.round(Number(payload.x1));
      const y1 = Math.round(Number(payload.y1));
      const x2 = Math.round(Number(payload.x2));
      const y2 = Math.round(Number(payload.y2));
      const dur = Math.max(50, Math.min(3000, Math.round(Number(payload.duration || 250))));
      if (![x1, y1, x2, y2].every(Number.isFinite)) {
        return { ok: false, stderr: 'Invalid swipe coordinates', exitCode: 1, stdout: '' };
      }
      shellCmd = `input swipe ${x1} ${y1} ${x2} ${y2} ${dur}`;
      break;
    }
    case 'keyevent': {
      const code = payload.keycode ?? payload.code ?? payload.key;
      if (code === undefined || code === null || code === '') {
        return { ok: false, stderr: 'Missing keycode', exitCode: 1, stdout: '' };
      }
      shellCmd = `input keyevent ${String(code).replace(/[^A-Za-z0-9_]/g, '')}`;
      break;
    }
    case 'text': {
      const escaped = escapeAndroidInputText(payload.text || '');
      shellCmd = `input text "${escaped}"`;
      break;
    }
    default:
      return { ok: false, stderr: `Unsupported action type: ${type}`, exitCode: 1, stdout: '' };
  }

  return runAdb(['-s', deviceId, 'shell', shellCmd]);
}

async function runAdbShell(deviceId, command) {
  return runAdb(['-s', deviceId, 'shell', String(command || '')]);
}

module.exports = {
  ADB_BIN,
  runAdb,
  listAdbDevices,
  runAdbAction,
  runAdbShell
};
