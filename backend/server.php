<?php

declare(strict_types=1);

require_once __DIR__ . '/src/Database.php';
require_once __DIR__ . '/src/AdbBridge.php';
require_once __DIR__ . '/src/WebSocketFrame.php';

use TriadLink\AdbBridge;
use TriadLink\Database;
use TriadLink\WebSocketFrame;

set_time_limit(0);
error_reporting(E_ALL);

final class TriadLinkServer
{
    private const HEARTBEAT_SEC = 15.0;
    private const COMMAND_TIMEOUT_SEC = 12.0;

    private Database $store;
    private AdbBridge $adb;
    private string $webUiDir;
    private string $host;
    private int $port;

    /** @var resource */
    private $listenSocket;

    /** @var array<int, array<string, mixed>> */
    private array $clients = [];

    /** @var array<string, int> deviceId => clientId */
    private array $agentByDevice = [];

    /** @var array<string, array{producer: int|null, viewers: array<int, bool>, lastFrame: string|null}> */
    private array $streamChannels = [];

    /**
     * Pending async HTTP requests waiting on one or more WebSocket agent replies.
     *
     * @var array<int, array<string, mixed>>
     */
    private array $pendingHttp = [];

    /**
     * Request ID map: requestId => [httpId, deviceId]
     *
     * @var array<string, array{httpId: int, deviceId: string}>
     */
    private array $pendingByReqId = [];

    private int $nextHttpId = 1;
    private float $lastHeartbeatAt;

    public function __construct(string $host, int $port, string $webUiDir)
    {
        $this->host = $host;
        $this->port = $port;
        $this->webUiDir = realpath($webUiDir) ?: $webUiDir;
        $this->store = new Database(__DIR__ . DIRECTORY_SEPARATOR . 'data');
        $this->adb = new AdbBridge();
        $this->lastHeartbeatAt = microtime(true);

        $context = stream_context_create([
            'socket' => [
                'so_reuseaddr' => true,
            ],
        ]);

        $errno = 0;
        $errstr = '';
        $server = @stream_socket_server(
            "tcp://{$this->host}:{$this->port}",
            $errno,
            $errstr,
            STREAM_SERVER_BIND | STREAM_SERVER_LISTEN,
            $context
        );

        if (!is_resource($server)) {
            fwrite(STDERR, "[ERROR] Unable to bind {$this->host}:{$this->port}: {$errstr} ({$errno})\n");
            exit(1);
        }

        stream_set_blocking($server, false);
        $this->listenSocket = $server;
    }

    public function run(): void
    {
        echo "[TriadLink Core] PHP Backend & Web UI listening on http://localhost:{$this->port}\n";
        echo "[TriadLink Core] Agent WebSocket  : ws://localhost:{$this->port}/ws/agent\n";
        echo "[TriadLink Core] Stream Relay WS  : ws://localhost:{$this->port}/ws/stream/:id\n";
        echo "[TriadLink Core] PHP Version      : " . PHP_VERSION . "\n";
        echo "[TriadLink Core] ADB Binary       : {$this->adb->adbBinary}\n";
        echo "[TriadLink Core] SQLite Database  : {$this->store->dbPath}\n";

        while (true) {
            $read = [$this->listenSocket];
            $write = [];
            $except = null;

            foreach ($this->clients as $c) {
                $read[] = $c['socket'];
                if ($c['writeBuf'] !== '') {
                    $write[] = $c['socket'];
                }
            }

            $changed = @stream_select($read, $write, $except, 0, 150_000);
            if ($changed === false) {
                continue;
            }

            if (in_array($this->listenSocket, $read, true)) {
                $this->acceptClient();
            }

            foreach ($this->clients as $cid => $client) {
                $sock = $client['socket'];
                if (in_array($sock, $read, true)) {
                    $data = @fread($sock, 65536);
                    if ($data === '' || $data === false) {
                        if (feof($sock) || $data === false) {
                            $this->disconnectClient($cid);
                            continue;
                        }
                    } else {
                        $this->clients[$cid]['readBuf'] .= $data;
                        $this->processClientInput($cid);
                    }
                }
            }

            foreach ($this->clients as $cid => $client) {
                $sock = $client['socket'];
                if ($client['writeBuf'] !== '' && in_array($sock, $write, true)) {
                    $this->flushClientWrite($cid);
                }
                if (isset($this->clients[$cid]) && $this->clients[$cid]['closeAfterWrite'] && $this->clients[$cid]['writeBuf'] === '') {
                    $this->disconnectClient($cid);
                }
            }

            $now = microtime(true);
            $this->checkPendingTimeouts($now);
            if (($now - $this->lastHeartbeatAt) >= self::HEARTBEAT_SEC) {
                $this->sweepHeartbeats();
                $this->lastHeartbeatAt = $now;
            }
        }
    }

    private function acceptClient(): void
    {
        $conn = @stream_socket_accept($this->listenSocket, 0);
        if (!is_resource($conn)) {
            return;
        }
        stream_set_blocking($conn, false);
        $cid = (int) $conn;
        $peer = stream_socket_get_name($conn, true) ?: 'unknown';
        $remoteIp = $this->normalizeRemoteIp($peer);

        $this->clients[$cid] = [
            'id' => $cid,
            'socket' => $conn,
            'mode' => 'http', // http | ws_agent | ws_stream_producer | ws_stream_viewer
            'readBuf' => '',
            'writeBuf' => '',
            'closeAfterWrite' => false,
            'remoteIp' => $remoteIp,
            'isAlive' => true,
            'deviceId' => null,
            'meta' => null,
            'streamDeviceId' => null,
            'fragOpcode' => null,
            'fragBuffer' => '',
        ];
    }

    private function normalizeRemoteIp(string $peer): string
    {
        if (str_starts_with($peer, '[')) {
            $end = strpos($peer, ']');
            if ($end !== false) {
                $ip = substr($peer, 1, $end - 1);
                return preg_replace('/^::ffff:/', '', $ip) ?? $ip;
            }
        }
        $lastColon = strrpos($peer, ':');
        $ip = $lastColon !== false ? substr($peer, 0, $lastColon) : $peer;
        return preg_replace('/^::ffff:/', '', $ip) ?? $ip;
    }

    private function inferTransportFromIp(string $ip, ?string $declared = null): string
    {
        if ($declared !== null && trim($declared) !== '') {
            return trim($declared);
        }
        if ($ip === '' || $ip === '127.0.0.1' || $ip === '::1') {
            return 'USB';
        }
        if (str_starts_with($ip, '100.')) {
            return 'Internet';
        }
        if (str_starts_with($ip, '192.168.43.') || str_starts_with($ip, '192.168.137.')) {
            return 'Hotspot';
        }
        if (str_starts_with($ip, '10.') || str_starts_with($ip, '192.168.') || str_starts_with($ip, '172.')) {
            return 'Wi-Fi';
        }
        return 'Internet';
    }

    private function queueWrite(int $cid, string $data, bool $closeAfter = false): void
    {
        if (!isset($this->clients[$cid])) {
            return;
        }
        $this->clients[$cid]['writeBuf'] .= $data;
        if ($closeAfter) {
            $this->clients[$cid]['closeAfterWrite'] = true;
        }
        $this->flushClientWrite($cid);
    }

    private function flushClientWrite(int $cid): void
    {
        if (!isset($this->clients[$cid])) {
            return;
        }
        $buf = $this->clients[$cid]['writeBuf'];
        if ($buf === '') {
            return;
        }
        $written = @fwrite($this->clients[$cid]['socket'], $buf);
        if ($written === false) {
            $this->disconnectClient($cid);
            return;
        }
        if ($written > 0) {
            $this->clients[$cid]['writeBuf'] = substr($buf, $written);
        }
    }

    private function disconnectClient(int $cid): void
    {
        if (!isset($this->clients[$cid])) {
            return;
        }
        $c = $this->clients[$cid];

        if ($c['mode'] === 'ws_agent' && $c['deviceId'] !== null) {
            $devId = $c['deviceId'];
            if (($this->agentByDevice[$devId] ?? null) === $cid) {
                unset($this->agentByDevice[$devId]);
                $this->store->setDeviceOffline($devId);
            }
        } elseif ($c['mode'] === 'ws_stream_producer' && $c['streamDeviceId'] !== null) {
            $devId = $c['streamDeviceId'];
            if (isset($this->streamChannels[$devId]) && $this->streamChannels[$devId]['producer'] === $cid) {
                $this->streamChannels[$devId]['producer'] = null;
            }
        } elseif ($c['mode'] === 'ws_stream_viewer' && $c['streamDeviceId'] !== null) {
            $devId = $c['streamDeviceId'];
            unset($this->streamChannels[$devId]['viewers'][$cid]);
        }

        // Remove any pending HTTP references bound to this HTTP socket
        foreach ($this->pendingHttp as $httpId => $pending) {
            if ($pending['cid'] === $cid) {
                foreach ($pending['reqIds'] as $reqId) {
                    unset($this->pendingByReqId[$reqId]);
                }
                unset($this->pendingHttp[$httpId]);
            }
        }

        @fclose($c['socket']);
        unset($this->clients[$cid]);
    }

    private function processClientInput(int $cid): void
    {
        if (!isset($this->clients[$cid])) {
            return;
        }
        if ($this->clients[$cid]['mode'] === 'http') {
            $this->processHttp($cid);
        } else {
            $this->processWebSocket($cid);
        }
    }

    private function processHttp(int $cid): void
    {
        $buf = $this->clients[$cid]['readBuf'];
        $headerEnd = strpos($buf, "\r\n\r\n");
        if ($headerEnd === false) {
            if (strlen($buf) > 65536) {
                $this->sendHttpJson($cid, 413, ['ok' => false, 'error' => 'Headers too large']);
            }
            return;
        }

        $headerBlock = substr($buf, 0, $headerEnd);
        $lines = explode("\r\n", $headerBlock);
        $requestLine = array_shift($lines) ?? '';
        $parts = explode(' ', $requestLine, 3);
        if (count($parts) < 2) {
            $this->sendHttpJson($cid, 400, ['ok' => false, 'error' => 'Malformed HTTP request']);
            return;
        }

        $method = strtoupper($parts[0]);
        $target = $parts[1];
        $headers = [];
        foreach ($lines as $line) {
            $colon = strpos($line, ':');
            if ($colon === false) {
                continue;
            }
            $name = strtolower(trim(substr($line, 0, $colon)));
            $value = trim(substr($line, $colon + 1));
            $headers[$name] = $value;
        }

        $contentLength = isset($headers['content-length']) ? max(0, (int) $headers['content-length']) : 0;
        if ($contentLength > 2 * 1024 * 1024) {
            $this->sendHttpJson($cid, 413, ['ok' => false, 'error' => 'Payload too large']);
            return;
        }

        $totalNeeded = $headerEnd + 4 + $contentLength;
        if (strlen($buf) < $totalNeeded) {
            return;
        }

        $body = substr($buf, $headerEnd + 4, $contentLength);
        $this->clients[$cid]['readBuf'] = substr($buf, $totalNeeded);

        $parsedUrl = parse_url($target);
        $path = rawurldecode($parsedUrl['path'] ?? '/');
        $query = [];
        if (isset($parsedUrl['query'])) {
            parse_str($parsedUrl['query'], $query);
        }

        // Check WebSocket upgrade
        $upgrade = strtolower($headers['upgrade'] ?? '');
        if ($upgrade === 'websocket' && isset($headers['sec-websocket-key'])) {
            $this->handleWebSocketUpgrade($cid, $path, $query, $headers['sec-websocket-key']);
            return;
        }

        $this->routeHttp($cid, $method, $path, $query, $body);
    }

    /**
     * @param array<string, mixed> $query
     */
    private function handleWebSocketUpgrade(int $cid, string $path, array $query, string $wsKey): void
    {
        if ($path === '/ws/agent') {
            $this->clients[$cid]['mode'] = 'ws_agent';
            $this->clients[$cid]['isAlive'] = true;
            $this->clients[$cid]['meta'] = [
                'id' => '',
                'name' => 'Android Agent',
                'model' => '',
                'battery' => -1,
                'transport' => $this->inferTransportFromIp($this->clients[$cid]['remoteIp']),
                'ip' => $this->clients[$cid]['remoteIp'],
                'screenWidth' => 1080,
                'screenHeight' => 2400,
                'online' => true,
                'lastSeen' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ];
            $this->queueWrite($cid, WebSocketFrame::buildHandshakeResponse($wsKey));
            return;
        }

        if (preg_match('#^/ws/stream/([^/]+)$#', $path, $m)) {
            $deviceId = $m[1];
            $role = strtolower((string) ($query['role'] ?? 'viewer'));
            if (!isset($this->streamChannels[$deviceId])) {
                $this->streamChannels[$deviceId] = [
                    'producer' => null,
                    'viewers' => [],
                    'lastFrame' => null,
                ];
            }

            $this->clients[$cid]['streamDeviceId'] = $deviceId;
            if ($role === 'producer') {
                $this->clients[$cid]['mode'] = 'ws_stream_producer';
                $this->streamChannels[$deviceId]['producer'] = $cid;
                $this->queueWrite($cid, WebSocketFrame::buildHandshakeResponse($wsKey));
            } else {
                $this->clients[$cid]['mode'] = 'ws_stream_viewer';
                $this->streamChannels[$deviceId]['viewers'][$cid] = true;
                $this->queueWrite($cid, WebSocketFrame::buildHandshakeResponse($wsKey));
                $lastFrame = $this->streamChannels[$deviceId]['lastFrame'];
                if ($lastFrame !== null) {
                    $this->queueWrite($cid, WebSocketFrame::encodeBinary($lastFrame));
                }
            }
            return;
        }

        $this->sendHttpJson($cid, 404, ['ok' => false, 'error' => 'Unknown WebSocket endpoint']);
    }

    private function processWebSocket(int $cid): void
    {
        if (!isset($this->clients[$cid])) {
            return;
        }

        $frames = WebSocketFrame::decodeAll($this->clients[$cid]['readBuf']);
        foreach ($frames as $frame) {
            if (!isset($this->clients[$cid])) {
                return;
            }
            $opcode = $frame['opcode'];
            $payload = $frame['payload'];

            // Control frames may arrive interleaved inside fragmented messages.
            if ($opcode === WebSocketFrame::OPCODE_CLOSE) {
                $this->queueWrite($cid, WebSocketFrame::encodeClose(1000), true);
                return;
            }
            if ($opcode === WebSocketFrame::OPCODE_PING) {
                $this->clients[$cid]['isAlive'] = true;
                $this->queueWrite($cid, WebSocketFrame::encodePong($payload));
                continue;
            }
            if ($opcode === WebSocketFrame::OPCODE_PONG) {
                $this->clients[$cid]['isAlive'] = true;
                if ($this->clients[$cid]['mode'] === 'ws_agent' && is_array($this->clients[$cid]['meta'])) {
                    $this->clients[$cid]['meta']['lastSeen'] = gmdate('Y-m-d\TH:i:s.v\Z');
                }
                continue;
            }

            // Handle RFC 6455 fragmentation
            if (!$frame['fin']) {
                if ($opcode !== WebSocketFrame::OPCODE_CONT) {
                    $this->clients[$cid]['fragOpcode'] = $opcode;
                    $this->clients[$cid]['fragBuffer'] = $payload;
                } else {
                    $this->clients[$cid]['fragBuffer'] .= $payload;
                }
                continue;
            }

            if ($opcode === WebSocketFrame::OPCODE_CONT && $this->clients[$cid]['fragOpcode'] !== null) {
                $opcode = $this->clients[$cid]['fragOpcode'];
                $payload = $this->clients[$cid]['fragBuffer'] . $payload;
                $this->clients[$cid]['fragOpcode'] = null;
                $this->clients[$cid]['fragBuffer'] = '';
            }

            $mode = $this->clients[$cid]['mode'];
            if ($mode === 'ws_agent' && $opcode === WebSocketFrame::OPCODE_TEXT) {
                $this->handleAgentMessage($cid, $payload);
            } elseif ($mode === 'ws_stream_producer' && $opcode === WebSocketFrame::OPCODE_BINARY) {
                $devId = $this->clients[$cid]['streamDeviceId'];
                if ($devId !== null && isset($this->streamChannels[$devId])) {
                    $this->streamChannels[$devId]['lastFrame'] = $payload;
                    $encoded = WebSocketFrame::encodeBinary($payload);
                    foreach (array_keys($this->streamChannels[$devId]['viewers']) as $viewerCid) {
                        $this->queueWrite($viewerCid, $encoded);
                    }
                }
            }
        }
    }

    private function handleAgentMessage(int $cid, string $raw): void
    {
        $msg = json_decode($raw, true);
        if (!is_array($msg)) {
            $this->queueWrite($cid, WebSocketFrame::encodeText(json_encode([
                'type' => 'error',
                'error' => 'Invalid JSON payload',
            ]) ?: '{}'));
            return;
        }

        $type = strtolower((string) ($msg['type'] ?? ''));

        if ($type === 'register' || $type === 'hello') {
            $remoteIp = $this->clients[$cid]['remoteIp'];
            $deviceId = (string) ($msg['deviceId'] ?? $msg['id'] ?? "android-{$remoteIp}");
            $meta = [
                'id' => $deviceId,
                'name' => (string) ($msg['name'] ?? $msg['model'] ?? $deviceId),
                'model' => (string) ($msg['model'] ?? ''),
                'battery' => isset($msg['battery']) && is_numeric($msg['battery']) ? (int) round((float) $msg['battery']) : -1,
                'transport' => $this->inferTransportFromIp($remoteIp, isset($msg['transport']) ? (string) $msg['transport'] : null),
                'ip' => (string) ($msg['ip'] ?? $remoteIp),
                'screenWidth' => isset($msg['screenWidth']) && is_numeric($msg['screenWidth']) ? (int) $msg['screenWidth'] : 1080,
                'screenHeight' => isset($msg['screenHeight']) && is_numeric($msg['screenHeight']) ? (int) $msg['screenHeight'] : 2400,
                'online' => true,
                'lastSeen' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ];

            $this->clients[$cid]['deviceId'] = $deviceId;
            $this->clients[$cid]['meta'] = $meta;
            $this->clients[$cid]['isAlive'] = true;
            $this->agentByDevice[$deviceId] = $cid;
            $this->store->upsertDevice($meta);

            $this->queueWrite($cid, WebSocketFrame::encodeText(json_encode([
                'type' => 'registered',
                'deviceId' => $deviceId,
                'serverTime' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ], JSON_UNESCAPED_SLASHES) ?: '{}'));
            return;
        }

        if ($type === 'heartbeat' || $type === 'status') {
            $this->clients[$cid]['isAlive'] = true;
            $devId = $this->clients[$cid]['deviceId'];
            if ($devId !== null && is_array($this->clients[$cid]['meta'])) {
                if (isset($msg['battery']) && is_numeric($msg['battery'])) {
                    $this->clients[$cid]['meta']['battery'] = (int) round((float) $msg['battery']);
                }
                if (isset($msg['transport']) && $msg['transport'] !== '') {
                    $this->clients[$cid]['meta']['transport'] = (string) $msg['transport'];
                }
                if (isset($msg['ip']) && $msg['ip'] !== '') {
                    $this->clients[$cid]['meta']['ip'] = (string) $msg['ip'];
                }
                $this->clients[$cid]['meta']['online'] = true;
                $this->clients[$cid]['meta']['lastSeen'] = gmdate('Y-m-d\TH:i:s.v\Z');
                $this->store->upsertDevice($this->clients[$cid]['meta']);
            }
            $this->queueWrite($cid, WebSocketFrame::encodeText(json_encode([
                'type' => 'pong',
                'serverTime' => (int) round(microtime(true) * 1000),
            ]) ?: '{}'));
            return;
        }

        if ($type === 'shell_result' || $type === 'action_ack' || $type === 'result') {
            $reqId = (string) ($msg['requestId'] ?? '');
            if ($reqId !== '' && isset($this->pendingByReqId[$reqId])) {
                $ref = $this->pendingByReqId[$reqId];
                unset($this->pendingByReqId[$reqId]);
                $ok = ($msg['ok'] ?? true) !== false;
                $result = [
                    'ok' => $ok,
                    'requestId' => $reqId,
                    'stdout' => (string) ($msg['stdout'] ?? ''),
                    'stderr' => (string) ($msg['stderr'] ?? ''),
                    'exitCode' => isset($msg['exitCode']) && is_numeric($msg['exitCode'])
                        ? (int) $msg['exitCode']
                        : ($ok ? 0 : 1),
                ];
                $this->recordPendingResult($ref['httpId'], $ref['deviceId'], $result);
            }
        }
    }

    /**
     * @param array<string, mixed> $result
     */
    private function recordPendingResult(int $httpId, string $deviceId, array $result): void
    {
        if (!isset($this->pendingHttp[$httpId])) {
            return;
        }
        $this->pendingHttp[$httpId]['results'][$deviceId] = $result;
        $this->pendingHttp[$httpId]['remaining']--;

        if ($this->pendingHttp[$httpId]['remaining'] <= 0) {
            $this->finalizePendingHttp($httpId);
        }
    }

    private function finalizePendingHttp(int $httpId): void
    {
        if (!isset($this->pendingHttp[$httpId])) {
            return;
        }
        $p = $this->pendingHttp[$httpId];
        unset($this->pendingHttp[$httpId]);

        foreach ($p['reqIds'] as $reqId) {
            unset($this->pendingByReqId[$reqId]);
        }

        $cid = $p['cid'];
        if ($p['kind'] === 'single') {
            $devId = $p['deviceId'];
            $result = $p['results'][$devId] ?? [
                'ok' => false,
                'timeout' => true,
                'stdout' => '',
                'stderr' => 'Agent response timed out.',
            ];
            $this->store->logCommand(
                $devId,
                'ws',
                $p['commandType'],
                $p['payload'],
                !empty($result['ok']) ? 'ok' : 'error',
                (string) (($result['stdout'] ?? '') !== '' ? $result['stdout'] : ($result['stderr'] ?? ''))
            );
            $this->sendHttpJson($cid, !empty($result['ok']) ? 200 : 502, array_merge(
                ['deviceId' => $devId, 'via' => 'ws'],
                $result
            ));
            return;
        }

        // Broadcast response
        $finalResults = [];
        $allOk = true;
        $anyOk = false;
        foreach ($p['orderedTargets'] as $entry) {
            $devId = $entry['id'];
            $via = $entry['via'];
            $res = $p['results'][$devId] ?? [
                'ok' => false,
                'timeout' => true,
                'stdout' => '',
                'stderr' => 'Agent response timed out.',
            ];
            $isOk = !empty($res['ok']);
            $allOk = $allOk && $isOk;
            $anyOk = $anyOk || $isOk;
            $finalResults[] = array_merge(['deviceId' => $devId, 'via' => $via], $res);
        }

        $count = count($finalResults);
        $this->store->logCommand(
            'broadcast',
            'multi',
            $p['commandType'],
            $p['payload'],
            $allOk ? 'ok' : 'partial',
            "Dispatched to {$count} device(s)"
        );

        $this->sendHttpJson($cid, 200, [
            'ok' => $anyOk,
            'count' => $count,
            'results' => $finalResults,
        ]);
    }

    private function checkPendingTimeouts(float $now): void
    {
        $expired = [];
        foreach ($this->pendingHttp as $httpId => $p) {
            if ($now >= $p['deadline']) {
                $expired[] = $httpId;
            }
        }
        foreach ($expired as $httpId) {
            $this->finalizePendingHttp($httpId);
        }
    }

    private function sweepHeartbeats(): void
    {
        foreach ($this->clients as $cid => $c) {
            if ($c['mode'] !== 'ws_agent') {
                continue;
            }
            if (!$c['isAlive']) {
                $this->disconnectClient($cid);
                continue;
            }
            $this->clients[$cid]['isAlive'] = false;
            $this->queueWrite($cid, WebSocketFrame::encodePing());
        }
    }

    /**
     * @return array<int, array<string, mixed>>
     */
    private function collectMergedDevices(): array
    {
        $map = [];

        foreach ($this->store->getDevices() as $dev) {
            $map[$dev['id']] = $dev;
        }

        foreach ($this->agentByDevice as $devId => $cid) {
            if (isset($this->clients[$cid]) && is_array($this->clients[$cid]['meta'])) {
                $meta = $this->clients[$cid]['meta'];
                $meta['online'] = true;
                $map[$devId] = $meta;
            }
        }

        foreach ($this->adb->listDevices() as $dev) {
            $id = $dev['id'];
            if (!isset($map[$id])) {
                $map[$id] = $dev;
            } else {
                if (empty($map[$id]['online'])) {
                    $map[$id]['online'] = true;
                    $map[$id]['transport'] = $dev['transport'];
                    $map[$id]['lastSeen'] = $dev['lastSeen'];
                }
                $map[$id]['adbAttached'] = true;
            }
        }

        return array_values($map);
    }

    /**
     * @param array<string, mixed> $query
     */
    private function routeHttp(int $cid, string $method, string $path, array $query, string $rawBody): void
    {
        if ($method === 'OPTIONS') {
            $this->queueWrite(
                $cid,
                "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: GET,POST,OPTIONS\r\nAccess-Control-Allow-Headers: Content-Type\r\nConnection: close\r\n\r\n",
                true
            );
            return;
        }

        if ($method === 'GET' && $path === '/api/health') {
            $this->sendHttpJson($cid, 200, [
                'ok' => true,
                'service' => 'TriadLink Core Backend (PHP)',
                'phpVersion' => PHP_VERSION,
                'adbBinary' => $this->adb->adbBinary,
                'connectedAgents' => count($this->agentByDevice),
                'sqlitePath' => $this->store->dbPath,
                'timestamp' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ]);
            return;
        }

        if ($method === 'GET' && $path === '/api/devices') {
            $this->sendHttpJson($cid, 200, $this->collectMergedDevices());
            return;
        }

        if ($method === 'GET' && $path === '/api/logs') {
            $limit = isset($query['limit']) ? (int) $query['limit'] : 60;
            $this->sendHttpJson($cid, 200, $this->store->getRecentLogs($limit));
            return;
        }

        if ($method === 'POST' && preg_match('#^/api/device/([^/]+)/action$#', $path, $m)) {
            $deviceId = $m[1];
            $body = json_decode($rawBody, true);
            if (!is_array($body)) {
                $body = [];
            }
            $actionType = strtolower((string) ($body['type'] ?? $body['action'] ?? ''));
            if ($actionType === '') {
                $this->sendHttpJson($cid, 400, ['ok' => false, 'error' => 'Missing action "type" (tap, swipe, text, keyevent).']);
                return;
            }

            if (isset($this->agentByDevice[$deviceId])) {
                $wsMsg = array_merge($body, [
                    'type' => 'action',
                    'action' => $actionType,
                    'timestamp' => (int) round(microtime(true) * 1000),
                ]);
                $this->dispatchSingleWs($cid, $deviceId, $actionType, $body, $wsMsg, 6.0);
                return;
            }

            $result = $this->adb->runAction($deviceId, array_merge($body, ['type' => $actionType]));
            $this->store->logCommand(
                $deviceId,
                'adb',
                $actionType,
                $body,
                $result['ok'] ? 'ok' : 'error',
                $result['stdout'] !== '' ? $result['stdout'] : $result['stderr']
            );
            $this->sendHttpJson($cid, $result['ok'] ? 200 : 502, array_merge(['deviceId' => $deviceId, 'via' => 'adb'], $result));
            return;
        }

        if ($method === 'POST' && preg_match('#^/api/device/([^/]+)/shell$#', $path, $m)) {
            $deviceId = $m[1];
            $body = json_decode($rawBody, true);
            $command = is_array($body) ? trim((string) ($body['command'] ?? '')) : '';
            if ($command === '') {
                $this->sendHttpJson($cid, 400, ['ok' => false, 'error' => 'Missing "command" in request body.']);
                return;
            }

            if (isset($this->agentByDevice[$deviceId])) {
                $wsMsg = [
                    'type' => 'shell',
                    'command' => $command,
                    'timestamp' => (int) round(microtime(true) * 1000),
                ];
                $this->dispatchSingleWs($cid, $deviceId, 'shell', $command, $wsMsg, self::COMMAND_TIMEOUT_SEC);
                return;
            }

            $result = $this->adb->runShell($deviceId, $command);
            $this->store->logCommand(
                $deviceId,
                'adb',
                'shell',
                $command,
                $result['ok'] ? 'ok' : 'error',
                $result['stdout'] !== '' ? $result['stdout'] : $result['stderr']
            );
            $this->sendHttpJson($cid, $result['ok'] ? 200 : 502, array_merge(['deviceId' => $deviceId, 'via' => 'adb'], $result));
            return;
        }

        if ($method === 'POST' && $path === '/api/devices/broadcast') {
            $body = json_decode($rawBody, true);
            if (!is_array($body)) {
                $body = [];
            }
            $this->handleBroadcast($cid, $body);
            return;
        }

        if ($method === 'GET') {
            $this->serveStaticFile($cid, $path);
            return;
        }

        $this->sendHttpJson($cid, 404, ['ok' => false, 'error' => 'Not found']);
    }

    /**
     * @param array<string, mixed>|string $logPayload
     * @param array<string, mixed> $wsMsg
     */
    private function dispatchSingleWs(
        int $httpCid,
        string $deviceId,
        string $commandType,
        array|string $logPayload,
        array $wsMsg,
        float $timeoutSec
    ): void {
        $agentCid = $this->agentByDevice[$deviceId] ?? null;
        if ($agentCid === null || !isset($this->clients[$agentCid])) {
            $this->sendHttpJson($httpCid, 502, [
                'deviceId' => $deviceId,
                'via' => 'ws',
                'ok' => false,
                'stderr' => "Agent {$deviceId} not connected via WebSocket.",
            ]);
            return;
        }

        $reqId = self::uuidV4();
        $wsMsg['requestId'] = $reqId;
        $httpId = $this->nextHttpId++;

        $this->pendingHttp[$httpId] = [
            'cid' => $httpCid,
            'kind' => 'single',
            'deviceId' => $deviceId,
            'commandType' => $commandType,
            'payload' => $logPayload,
            'reqIds' => [$reqId],
            'results' => [],
            'remaining' => 1,
            'deadline' => microtime(true) + $timeoutSec,
        ];
        $this->pendingByReqId[$reqId] = ['httpId' => $httpId, 'deviceId' => $deviceId];

        $this->queueWrite($agentCid, WebSocketFrame::encodeText(json_encode($wsMsg, JSON_UNESCAPED_SLASHES) ?: '{}'));
    }

    /**
     * @param array<string, mixed> $body
     */
    private function handleBroadcast(int $httpCid, array $body): void
    {
        $devices = $this->collectMergedDevices();
        $targets = array_values(array_filter($devices, static fn(array $d): bool => !empty($d['online'])));

        if (count($targets) === 0) {
            $this->sendHttpJson($httpCid, 200, [
                'ok' => true,
                'count' => 0,
                'results' => [],
                'message' => 'No online devices available for broadcast.',
            ]);
            return;
        }

        $isShell = !empty($body['command']) && (empty($body['type']) || strtolower((string) $body['type']) === 'shell');
        $actionType = strtolower((string) ($body['type'] ?? $body['action'] ?? 'keyevent'));
        $commandType = $isShell ? 'shell' : $actionType;

        $httpId = $this->nextHttpId++;
        $orderedTargets = [];
        $reqIds = [];
        $results = [];
        $wsCount = 0;

        foreach ($targets as $dev) {
            $devId = $dev['id'];
            if (isset($this->agentByDevice[$devId], $this->clients[$this->agentByDevice[$devId]])) {
                $orderedTargets[] = ['id' => $devId, 'via' => 'ws'];
                $reqId = self::uuidV4();
                $reqIds[] = $reqId;
                $wsCount++;

                $wsMsg = $isShell
                    ? [
                        'type' => 'shell',
                        'command' => (string) $body['command'],
                        'timestamp' => (int) round(microtime(true) * 1000),
                        'requestId' => $reqId,
                    ]
                    : array_merge($body, [
                        'type' => 'action',
                        'action' => $actionType,
                        'timestamp' => (int) round(microtime(true) * 1000),
                        'requestId' => $reqId,
                    ]);

                $this->pendingByReqId[$reqId] = ['httpId' => $httpId, 'deviceId' => $devId];
                $this->queueWrite(
                    $this->agentByDevice[$devId],
                    WebSocketFrame::encodeText(json_encode($wsMsg, JSON_UNESCAPED_SLASHES) ?: '{}')
                );
            } else {
                $orderedTargets[] = ['id' => $devId, 'via' => 'adb'];
                $results[$devId] = $isShell
                    ? $this->adb->runShell($devId, (string) $body['command'])
                    : $this->adb->runAction($devId, array_merge($body, ['type' => $actionType]));
            }
        }

        $this->pendingHttp[$httpId] = [
            'cid' => $httpCid,
            'kind' => 'broadcast',
            'commandType' => $commandType,
            'payload' => $body,
            'orderedTargets' => $orderedTargets,
            'reqIds' => $reqIds,
            'results' => $results,
            'remaining' => $wsCount,
            'deadline' => microtime(true) + ($isShell ? self::COMMAND_TIMEOUT_SEC : 6.0),
        ];

        if ($wsCount === 0) {
            $this->finalizePendingHttp($httpId);
        }
    }

    private function serveStaticFile(int $cid, string $path): void
    {
        $rel = ($path === '/' || $path === '') ? 'index.html' : ltrim($path, '/');
        $candidate = realpath($this->webUiDir . DIRECTORY_SEPARATOR . str_replace('/', DIRECTORY_SEPARATOR, $rel));

        if (
            $candidate === false ||
            !is_file($candidate) ||
            !str_starts_with(strtolower($candidate), strtolower($this->webUiDir))
        ) {
            $this->sendHttpJson($cid, 404, ['ok' => false, 'error' => 'File not found']);
            return;
        }

        $ext = strtolower(pathinfo($candidate, PATHINFO_EXTENSION));
        $mime = match ($ext) {
            'html', 'htm' => 'text/html; charset=UTF-8',
            'css' => 'text/css; charset=UTF-8',
            'js', 'mjs' => 'application/javascript; charset=UTF-8',
            'json' => 'application/json; charset=UTF-8',
            'svg' => 'image/svg+xml',
            'png' => 'image/png',
            'jpg', 'jpeg' => 'image/jpeg',
            'ico' => 'image/x-icon',
            default => 'application/octet-stream',
        };

        $content = file_get_contents($candidate);
        if ($content === false) {
            $this->sendHttpJson($cid, 500, ['ok' => false, 'error' => 'Failed to read static file']);
            return;
        }

        $len = strlen($content);
        $resp = "HTTP/1.1 200 OK\r\n"
            . "Content-Type: {$mime}\r\n"
            . "Content-Length: {$len}\r\n"
            . "Connection: close\r\n\r\n"
            . $content;
        $this->queueWrite($cid, $resp, true);
    }

    /**
     * @param mixed $data
     */
    private function sendHttpJson(int $cid, int $status, mixed $data): void
    {
        $reason = match ($status) {
            200 => 'OK',
            400 => 'Bad Request',
            404 => 'Not Found',
            413 => 'Payload Too Large',
            502 => 'Bad Gateway',
            default => 'Internal Server Error',
        };
        $body = json_encode($data, JSON_UNESCAPED_SLASHES) ?: '{}';
        $len = strlen($body);
        $resp = "HTTP/1.1 {$status} {$reason}\r\n"
            . "Content-Type: application/json; charset=UTF-8\r\n"
            . "Access-Control-Allow-Origin: *\r\n"
            . "Content-Length: {$len}\r\n"
            . "Connection: close\r\n\r\n"
            . $body;
        $this->queueWrite($cid, $resp, true);
    }

    private static function uuidV4(): string
    {
        $bytes = random_bytes(16);
        $bytes[6] = chr((ord($bytes[6]) & 0x0F) | 0x40);
        $bytes[8] = chr((ord($bytes[8]) & 0x3F) | 0x80);
        return vsprintf('%s%s-%s-%s-%s-%s%s%s', str_split(bin2hex($bytes), 4));
    }
}

$host = getenv('HOST') ?: '0.0.0.0';
$port = (int) (getenv('PORT') ?: 8080);
$webUiDir = dirname(__DIR__) . DIRECTORY_SEPARATOR . 'web-ui';

$server = new TriadLinkServer($host, $port, $webUiDir);
$server->run();
