<?php

declare(strict_types=1);

namespace TriadLink;

use PDO;

final class Database
{
    private PDO $pdo;
    public readonly string $dbPath;

    public function __construct(?string $dataDir = null)
    {
        $dir = $dataDir ?? dirname(__DIR__) . DIRECTORY_SEPARATOR . 'data';
        if (!is_dir($dir)) {
            mkdir($dir, 0775, true);
        }

        $this->dbPath = $dir . DIRECTORY_SEPARATOR . 'triadlink.db';
        $this->pdo = new PDO('sqlite:' . $this->dbPath, null, null, [
            PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
            PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
        ]);

        $this->pdo->exec('PRAGMA journal_mode = WAL;');
        $this->pdo->exec('PRAGMA synchronous = NORMAL;');
        $this->initSchema();

        // Reset stale online flags after server restart until agents reconnect.
        $this->pdo->exec('UPDATE devices SET online = 0');
    }

    private function initSchema(): void
    {
        $this->pdo->exec(<<<'SQL'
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
        SQL);
    }

    /**
     * @param array<string, mixed> $dev
     */
    public function upsertDevice(array $dev): void
    {
        $stmt = $this->pdo->prepare(<<<'SQL'
            INSERT INTO devices (id, name, model, battery, transport, ip, screen_width, screen_height, online, last_seen)
            VALUES (:id, :name, :model, :battery, :transport, :ip, :screenWidth, :screenHeight, :online, :lastSeen)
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
        SQL);

        $battery = isset($dev['battery']) && is_numeric($dev['battery']) ? (int) round((float) $dev['battery']) : -1;
        $sw = isset($dev['screenWidth']) && is_numeric($dev['screenWidth']) && (int) $dev['screenWidth'] > 0
            ? (int) round((float) $dev['screenWidth'])
            : 1080;
        $sh = isset($dev['screenHeight']) && is_numeric($dev['screenHeight']) && (int) $dev['screenHeight'] > 0
            ? (int) round((float) $dev['screenHeight'])
            : 2400;

        $stmt->execute([
            ':id' => (string) ($dev['id'] ?? ''),
            ':name' => (string) ($dev['name'] ?? ($dev['id'] ?? 'Android Device')),
            ':model' => (string) ($dev['model'] ?? ''),
            ':battery' => $battery,
            ':transport' => (string) ($dev['transport'] ?? 'Wi-Fi'),
            ':ip' => (string) ($dev['ip'] ?? 'unknown'),
            ':screenWidth' => $sw,
            ':screenHeight' => $sh,
            ':online' => !empty($dev['online']) ? 1 : 0,
            ':lastSeen' => (string) ($dev['lastSeen'] ?? gmdate('Y-m-d\TH:i:s.v\Z')),
        ]);
    }

    public function setDeviceOffline(string $id): void
    {
        $stmt = $this->pdo->prepare('UPDATE devices SET online = 0, last_seen = :lastSeen WHERE id = :id');
        $stmt->execute([
            ':lastSeen' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ':id' => $id,
        ]);
    }

    /**
     * @return array<int, array<string, mixed>>
     */
    public function getDevices(): array
    {
        $stmt = $this->pdo->query(<<<'SQL'
            SELECT
                id,
                name,
                model,
                battery,
                transport,
                ip,
                screen_width AS screenWidth,
                screen_height AS screenHeight,
                online,
                last_seen AS lastSeen
            FROM devices
            ORDER BY online DESC, last_seen DESC
        SQL);

        $rows = $stmt ? $stmt->fetchAll() : [];
        foreach ($rows as &$row) {
            $row['battery'] = (int) $row['battery'];
            $row['screenWidth'] = (int) $row['screenWidth'];
            $row['screenHeight'] = (int) $row['screenHeight'];
            $row['online'] = (bool) $row['online'];
        }
        unset($row);

        return $rows;
    }

    /**
     * @param array<string, mixed>|string $payload
     */
    public function logCommand(
        string $deviceId,
        string $channel,
        string $commandType,
        array|string $payload,
        string $status,
        string $output = ''
    ): void {
        $stmt = $this->pdo->prepare(<<<'SQL'
            INSERT INTO command_logs (device_id, channel, command_type, payload, status, output, created_at)
            VALUES (:deviceId, :channel, :commandType, :payload, :status, :output, :createdAt)
        SQL);

        $payloadStr = is_string($payload) ? $payload : (json_encode($payload, JSON_UNESCAPED_SLASHES) ?: '{}');

        $stmt->execute([
            ':deviceId' => $deviceId !== '' ? $deviceId : 'broadcast',
            ':channel' => $channel !== '' ? $channel : 'ws',
            ':commandType' => $commandType !== '' ? $commandType : 'command',
            ':payload' => $payloadStr,
            ':status' => $status !== '' ? $status : 'sent',
            ':output' => substr($output, 0, 8192),
            ':createdAt' => gmdate('Y-m-d\TH:i:s.v\Z'),
        ]);
    }

    /**
     * @return array<int, array<string, mixed>>
     */
    public function getRecentLogs(int $limit = 60): array
    {
        $safeLimit = max(1, min(200, $limit));
        $stmt = $this->pdo->prepare(<<<'SQL'
            SELECT
                id,
                device_id AS deviceId,
                channel,
                command_type AS commandType,
                payload,
                status,
                output,
                created_at AS createdAt
            FROM command_logs
            ORDER BY id DESC
            LIMIT :limit
        SQL);
        $stmt->bindValue(':limit', $safeLimit, PDO::PARAM_INT);
        $stmt->execute();

        $rows = $stmt->fetchAll();
        foreach ($rows as &$row) {
            $row['id'] = (int) $row['id'];
        }
        unset($row);

        return $rows;
    }
}
