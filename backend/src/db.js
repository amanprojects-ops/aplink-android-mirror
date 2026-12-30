'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { DatabaseSync } = require('node:sqlite');

const DATA_DIR = path.join(__dirname, '..', 'data');
const DB_PATH = path.join(DATA_DIR, 'triadlink.db');

function initDatabase() {
  if (!fs.existsSync(DATA_DIR)) {
    fs.mkdirSync(DATA_DIR, { recursive: true });
  }

  const db = new DatabaseSync(DB_PATH);
  db.exec('PRAGMA journal_mode = WAL;');
  db.exec('PRAGMA synchronous = NORMAL;');

  db.exec(`
    CREATE TABLE IF NOT EXISTS devices (
      id TEXT PRIMARY KEY,
      name TEXT NOT NULL,
      model TEXT DEFAULT '',
      battery INTEGER DEFAULT -1,
      transport TEXT DEFAULT 'Wi-Fi',
      ip TEXT DEFAULT 'unknown',
      screen_width INTEGER DEFAULT 1080,
      screen_height INTEGER DEFAULT 2400,
      online INTEGER DEFAULT 0,
      last_seen TEXT NOT NULL
    );

    CREATE TABLE IF NOT EXISTS command_logs (
      id INTEGER PRIMARY KEY AUTOINCREMENT,
      device_id TEXT NOT NULL,
      channel TEXT NOT NULL,
      command_type TEXT NOT NULL,
      payload TEXT NOT NULL,
      status TEXT NOT NULL,
      output TEXT DEFAULT '',
      created_at TEXT NOT NULL
    );
  `);

  const upsertDeviceStmt = db.prepare(`
    INSERT INTO devices (id, name, model, battery, transport, ip, screen_width, screen_height, online, last_seen)
    VALUES (@id, @name, @model, @battery, @transport, @ip, @screenWidth, @screenHeight, @online, @lastSeen)
    ON CONFLICT(id) DO UPDATE SET
      name = excluded.name,
      model = excluded.model,
      battery = excluded.battery,
      transport = excluded.transport,
      ip = excluded.ip,
      screen_width = excluded.screen_width,
      screen_height = excluded.screen_height,
      online = excluded.online,
      last_seen = excluded.last_seen
  `);

  const setOfflineStmt = db.prepare(`
    UPDATE devices SET online = 0, last_seen = ? WHERE id = ?
  `);

  const markAllOfflineStmt = db.prepare(`
    UPDATE devices SET online = 0
  `);

  const getAllDevicesStmt = db.prepare(`
    SELECT id, name, model, battery, transport, ip,
           screen_width AS screenWidth, screen_height AS screenHeight,
           online, last_seen AS lastSeen
    FROM devices
    ORDER BY online DESC, last_seen DESC
  `);

  const insertLogStmt = db.prepare(`
    INSERT INTO command_logs (device_id, channel, command_type, payload, status, output, created_at)
    VALUES (@deviceId, @channel, @commandType, @payload, @status, @output, @createdAt)
  `);

  const getLogsStmt = db.prepare(`
    SELECT id, device_id AS deviceId, channel, command_type AS commandType,
           payload, status, output, created_at AS createdAt
    FROM command_logs
    ORDER BY id DESC
    LIMIT ?
  `);

  // Reset stale online flags after server restart until agents reconnect.
  markAllOfflineStmt.run();

  return {
    dbPath: DB_PATH,
    upsertDevice(dev) {
      upsertDeviceStmt.run({
        id: String(dev.id),
        name: String(dev.name || dev.id),
        model: String(dev.model || ''),
        battery: Number.isFinite(dev.battery) ? Math.round(dev.battery) : -1,
        transport: String(dev.transport || 'Wi-Fi'),
        ip: String(dev.ip || 'unknown'),
        screenWidth: Number.isFinite(dev.screenWidth) && dev.screenWidth > 0 ? Math.round(dev.screenWidth) : 1080,
        screenHeight: Number.isFinite(dev.screenHeight) && dev.screenHeight > 0 ? Math.round(dev.screenHeight) : 2400,
        online: dev.online ? 1 : 0,
        lastSeen: dev.lastSeen || new Date().toISOString()
      });
    },
    setDeviceOffline(id) {
      setOfflineStmt.run(new Date().toISOString(), String(id));
    },
    getDevices() {
      return getAllDevicesStmt.all().map((row) => ({
        ...row,
        online: Boolean(row.online)
      }));
    },
    logCommand({ deviceId, channel, commandType, payload, status, output }) {
      insertLogStmt.run({
        deviceId: String(deviceId || 'broadcast'),
        channel: String(channel || 'ws'),
        commandType: String(commandType || 'command'),
        payload: typeof payload === 'string' ? payload : JSON.stringify(payload),
        status: String(status || 'sent'),
        output: String(output || '').slice(0, 8192),
        createdAt: new Date().toISOString()
      });
    },
    getRecentLogs(limit = 60) {
      const safeLimit = Math.max(1, Math.min(200, Number(limit) || 60));
      return getLogsStmt.all(safeLimit);
    }
  };
}

module.exports = { initDatabase };
