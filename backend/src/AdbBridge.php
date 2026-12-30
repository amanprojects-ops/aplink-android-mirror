<?php

declare(strict_types=1);

namespace TriadLink;

final class AdbBridge
{
    public readonly string $adbBinary;

    public function __construct()
    {
        $this->adbBinary = self::resolveAdbBinary();
    }

    private static function resolveAdbBinary(): string
    {
        $envAdb = getenv('ADB_PATH');
        if ($envAdb !== false && $envAdb !== '' && is_file($envAdb)) {
            return $envAdb;
        }

        $localAppData = getenv('LOCALAPPDATA');
        if ($localAppData !== false && $localAppData !== '') {
            $candidate = $localAppData . '\\Android\\Sdk\\platform-tools\\adb.exe';
            if (is_file($candidate)) {
                return $candidate;
            }
        }

        return 'adb';
    }

    /**
     * @param array<int, string> $args
     * @return array{ok: bool, stdout: string, stderr: string, exitCode: int}
     */
    public function run(array $args, float $timeoutSeconds = 10.0): array
    {
        $cmd = array_merge([$this->adbBinary], $args);
        $descriptors = [
            0 => ['pipe', 'r'],
            1 => ['pipe', 'w'],
            2 => ['pipe', 'w'],
        ];

        $options = ['bypass_shell' => true];
        $proc = @proc_open($cmd, $descriptors, $pipes, null, null, $options);
        if (!is_resource($proc)) {
            return [
                'ok' => false,
                'stdout' => '',
                'stderr' => 'Failed to execute adb binary: ' . $this->adbBinary,
                'exitCode' => 1,
            ];
        }

        fclose($pipes[0]);
        stream_set_blocking($pipes[1], false);
        stream_set_blocking($pipes[2], false);

        $stdout = '';
        $stderr = '';
        $deadline = microtime(true) + $timeoutSeconds;
        $timedOut = false;

        while (true) {
            $outChunk = stream_get_contents($pipes[1]);
            if ($outChunk !== false && $outChunk !== '') {
                $stdout .= $outChunk;
            }

            $errChunk = stream_get_contents($pipes[2]);
            if ($errChunk !== false && $errChunk !== '') {
                $stderr .= $errChunk;
            }

            $status = proc_get_status($proc);
            if (!$status['running']) {
                break;
            }

            if (microtime(true) >= $deadline) {
                $timedOut = true;
                proc_terminate($proc);
                break;
            }

            usleep(20_000);
        }

        $outTail = stream_get_contents($pipes[1]);
        if ($outTail !== false) {
            $stdout .= $outTail;
        }
        $errTail = stream_get_contents($pipes[2]);
        if ($errTail !== false) {
            $stderr .= $errTail;
        }

        fclose($pipes[1]);
        fclose($pipes[2]);

        $exitCode = proc_close($proc);
        if ($timedOut) {
            return [
                'ok' => false,
                'stdout' => $stdout,
                'stderr' => $stderr . "\nADB command timed out.",
                'exitCode' => 124,
            ];
        }

        $finalCode = ($exitCode === -1 && isset($status['exitcode'])) ? (int) $status['exitcode'] : (int) $exitCode;
        return [
            'ok' => $finalCode === 0,
            'stdout' => $stdout,
            'stderr' => $stderr,
            'exitCode' => $finalCode,
        ];
    }

    private static function classifyTransport(string $serial): string
    {
        if (!str_contains($serial, ':')) {
            return 'USB';
        }
        if (str_starts_with($serial, '100.')) {
            return 'Internet';
        }
        if (str_starts_with($serial, '192.168.43.') || str_starts_with($serial, '192.168.137.')) {
            return 'Hotspot';
        }
        return 'Wi-Fi';
    }

    /**
     * @return array<int, array<string, mixed>>
     */
    public function listDevices(): array
    {
        $res = $this->run(['devices', '-l'], 4.0);
        if (!$res['ok']) {
            return [];
        }

        $devices = [];
        $lines = preg_split('/\r?\n/', $res['stdout']) ?: [];
        foreach ($lines as $raw) {
            $line = trim($raw);
            if ($line === '' || str_starts_with($line, 'List of devices')) {
                continue;
            }
            $parts = preg_split('/\s+/', $line) ?: [];
            if (count($parts) < 2 || $parts[1] !== 'device') {
                continue;
            }

            $id = $parts[0];
            $model = $id;
            foreach ($parts as $part) {
                if (str_starts_with($part, 'model:')) {
                    $model = str_replace('_', ' ', substr($part, 6));
                    break;
                }
            }

            $transport = self::classifyTransport($id);
            $devices[] = [
                'id' => $id,
                'name' => $model,
                'model' => $model,
                'battery' => -1,
                'transport' => $transport,
                'ip' => $transport === 'USB' ? 'local-usb' : $id,
                'screenWidth' => 1080,
                'screenHeight' => 2400,
                'online' => true,
                'lastSeen' => gmdate('Y-m-d\TH:i:s.v\Z'),
            ];
        }

        return $devices;
    }

    private static function escapeAndroidInputText(string $text): string
    {
        $map = [
            '\\' => '\\\\',
            ' ' => '%s',
            '"' => '\\"',
            "'" => "\\'",
            '&' => '\\&',
            '<' => '\\<',
            '>' => '\\>',
            '|' => '\\|',
            ';' => '\\;',
            '(' => '\\(',
            ')' => '\\)',
        ];
        return strtr($text, $map);
    }

    /**
     * @param array<string, mixed> $payload
     * @return array{ok: bool, stdout: string, stderr: string, exitCode: int}
     */
    public function runAction(string $deviceId, array $payload): array
    {
        $type = strtolower((string) ($payload['type'] ?? $payload['action'] ?? ''));
        $shellCmd = '';

        switch ($type) {
            case 'tap':
                if (!isset($payload['x'], $payload['y']) || !is_numeric($payload['x']) || !is_numeric($payload['y'])) {
                    return ['ok' => false, 'stdout' => '', 'stderr' => 'Invalid tap coordinates', 'exitCode' => 1];
                }
                $x = (int) round((float) $payload['x']);
                $y = (int) round((float) $payload['y']);
                $shellCmd = "input tap {$x} {$y}";
                break;

            case 'swipe':
                if (
                    !isset($payload['x1'], $payload['y1'], $payload['x2'], $payload['y2']) ||
                    !is_numeric($payload['x1']) || !is_numeric($payload['y1']) ||
                    !is_numeric($payload['x2']) || !is_numeric($payload['y2'])
                ) {
                    return ['ok' => false, 'stdout' => '', 'stderr' => 'Invalid swipe coordinates', 'exitCode' => 1];
                }
                $x1 = (int) round((float) $payload['x1']);
                $y1 = (int) round((float) $payload['y1']);
                $x2 = (int) round((float) $payload['x2']);
                $y2 = (int) round((float) $payload['y2']);
                $dur = (int) max(50, min(3000, round((float) ($payload['duration'] ?? 250))));
                $shellCmd = "input swipe {$x1} {$y1} {$x2} {$y2} {$dur}";
                break;

            case 'keyevent':
                $code = $payload['keycode'] ?? $payload['code'] ?? $payload['key'] ?? '';
                $sanitized = preg_replace('/[^A-Za-z0-9_]/', '', (string) $code) ?? '';
                if ($sanitized === '') {
                    return ['ok' => false, 'stdout' => '', 'stderr' => 'Missing keycode', 'exitCode' => 1];
                }
                $shellCmd = "input keyevent {$sanitized}";
                break;

            case 'text':
                $escaped = self::escapeAndroidInputText((string) ($payload['text'] ?? ''));
                $shellCmd = 'input text "' . $escaped . '"';
                break;

            default:
                return ['ok' => false, 'stdout' => '', 'stderr' => "Unsupported action type: {$type}", 'exitCode' => 1];
        }

        return $this->run(['-s', $deviceId, 'shell', $shellCmd]);
    }

    /**
     * @return array{ok: bool, stdout: string, stderr: string, exitCode: int}
     */
    public function runShell(string $deviceId, string $command): array
    {
        return $this->run(['-s', $deviceId, 'shell', $command]);
    }
}
