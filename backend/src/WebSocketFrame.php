<?php

declare(strict_types=1);

namespace TriadLink;

/**
 * Pure PHP RFC 6455 WebSocket handshake & frame codec.
 */
final class WebSocketFrame
{
    public const GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';

    public const OPCODE_CONT = 0x0;
    public const OPCODE_TEXT = 0x1;
    public const OPCODE_BINARY = 0x2;
    public const OPCODE_CLOSE = 0x8;
    public const OPCODE_PING = 0x9;
    public const OPCODE_PONG = 0xA;

    public static function buildHandshakeResponse(string $secWebSocketKey): string
    {
        $accept = base64_encode(sha1(trim($secWebSocketKey) . self::GUID, true));
        return "HTTP/1.1 101 Switching Protocols\r\n"
            . "Upgrade: websocket\r\n"
            . "Connection: Upgrade\r\n"
            . "Sec-WebSocket-Accept: {$accept}\r\n\r\n";
    }

    public static function encode(string $payload, int $opcode = self::OPCODE_TEXT): string
    {
        $firstByte = 0x80 | ($opcode & 0x0F);
        $len = strlen($payload);

        if ($len <= 125) {
            return chr($firstByte) . chr($len) . $payload;
        }
        if ($len <= 65535) {
            return chr($firstByte) . chr(126) . pack('n', $len) . $payload;
        }

        return chr($firstByte) . chr(127) . pack('J', $len) . $payload;
    }

    public static function encodeText(string $text): string
    {
        return self::encode($text, self::OPCODE_TEXT);
    }

    public static function encodeBinary(string $binary): string
    {
        return self::encode($binary, self::OPCODE_BINARY);
    }

    public static function encodePing(string $payload = ''): string
    {
        return self::encode($payload, self::OPCODE_PING);
    }

    public static function encodePong(string $payload = ''): string
    {
        return self::encode($payload, self::OPCODE_PONG);
    }

    public static function encodeClose(int $code = 1000, string $reason = ''): string
    {
        $payload = pack('n', $code) . $reason;
        return self::encode($payload, self::OPCODE_CLOSE);
    }

    /**
     * Extracts all complete WebSocket frames from the front of $buffer (mutated by reference).
     *
     * @return array<int, array{fin: bool, opcode: int, payload: string}>
     */
    public static function decodeAll(string &$buffer): array
    {
        $frames = [];

        while (true) {
            $bufLen = strlen($buffer);
            if ($bufLen < 2) {
                break;
            }

            $b0 = ord($buffer[0]);
            $b1 = ord($buffer[1]);
            $fin = ($b0 & 0x80) !== 0;
            $opcode = $b0 & 0x0F;
            $masked = ($b1 & 0x80) !== 0;
            $payloadLen = $b1 & 0x7F;
            $offset = 2;

            if ($payloadLen === 126) {
                if ($bufLen < 4) {
                    break;
                }
                $unpacked = unpack('nlen', substr($buffer, 2, 2));
                $payloadLen = $unpacked ? (int) $unpacked['len'] : 0;
                $offset = 4;
            } elseif ($payloadLen === 127) {
                if ($bufLen < 10) {
                    break;
                }
                $unpacked = unpack('Jlen', substr($buffer, 2, 8));
                $payloadLen = $unpacked ? (int) $unpacked['len'] : 0;
                $offset = 10;
            }

            $maskLen = $masked ? 4 : 0;
            $totalLen = $offset + $maskLen + $payloadLen;
            if ($bufLen < $totalLen) {
                break;
            }

            $mask = $masked ? substr($buffer, $offset, 4) : '';
            $payload = substr($buffer, $offset + $maskLen, $payloadLen);
            $buffer = substr($buffer, $totalLen);

            if ($masked && $payload !== '') {
                $unmasked = '';
                for ($i = 0; $i < $payloadLen; $i++) {
                    $unmasked .= $payload[$i] ^ $mask[$i & 3];
                }
                $payload = $unmasked;
            }

            $frames[] = [
                'fin' => $fin,
                'opcode' => $opcode,
                'payload' => $payload,
            ];
        }

        return $frames;
    }
}
