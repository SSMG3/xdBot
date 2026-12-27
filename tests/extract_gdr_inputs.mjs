// Extract legacy MessagePack GDR inputs for the standalone repair tests.
// Usage: node tests/extract_gdr_inputs.mjs path/to/macro.gdr inputs.txt
import { readFileSync, writeFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';

export function decodeLegacyReplay(buffer) {
    let offset = 0;
    const take = n => {
        if (n < 0 || offset + n > buffer.length) throw Error('Truncated MessagePack data');
        const result = buffer.subarray(offset, offset + n);
        offset += n;
        return result;
    };
    const number = (n, method) => take(n)[method](0);
    const string = n => take(n).toString('utf8');
    const array = n => Array.from({ length: n }, () => value());
    const map = n => {
        const result = Object.create(null);
        while (n--) {
            const key = value();
            result[key] = value();
        }
        return result;
    };
    function value() {
        const c = number(1, 'readUInt8');
        if (c <= 0x7f) return c;
        if (c >= 0xe0) return c - 256;
        if ((c & 0xe0) === 0xa0) return string(c & 31);
        if ((c & 0xf0) === 0x90) return array(c & 15);
        if ((c & 0xf0) === 0x80) return map(c & 15);
        switch (c) {
            case 0xc0: return null;
            case 0xc2: return false;
            case 0xc3: return true;
            case 0xca: return number(4, 'readFloatBE');
            case 0xcb: return number(8, 'readDoubleBE');
            case 0xcc: return number(1, 'readUInt8');
            case 0xcd: return number(2, 'readUInt16BE');
            case 0xce: return number(4, 'readUInt32BE');
            case 0xcf: return Number(number(8, 'readBigUInt64BE'));
            case 0xd0: return number(1, 'readInt8');
            case 0xd1: return number(2, 'readInt16BE');
            case 0xd2: return number(4, 'readInt32BE');
            case 0xd3: return Number(number(8, 'readBigInt64BE'));
            case 0xd9: return string(number(1, 'readUInt8'));
            case 0xda: return string(number(2, 'readUInt16BE'));
            case 0xdb: return string(number(4, 'readUInt32BE'));
            case 0xdc: return array(number(2, 'readUInt16BE'));
            case 0xdd: return array(number(4, 'readUInt32BE'));
            case 0xde: return map(number(2, 'readUInt16BE'));
            case 0xdf: return map(number(4, 'readUInt32BE'));
            default: throw Error('Unsupported MessagePack type ' + c);
        }
    }
    const replay = value();
    if (offset !== buffer.length) throw Error('Unexpected trailing MessagePack data');
    return replay;
}

export function extractInputs(buffer) {
    const replay = decodeLegacyReplay(buffer);
    if (!Array.isArray(replay.inputs)) throw Error('Expected legacy GDR inputs');
    return replay.inputs.map(input => {
        if (!Number.isSafeInteger(input.frame) || input.frame < 0 ||
            !Number.isInteger(input.btn) || typeof input['2p'] !== 'boolean' ||
            typeof input.down !== 'boolean') throw Error('Invalid input');
        return [input.frame, input.btn, Number(input['2p']), Number(input.down)].join(' ');
    }).join('\n') + '\n';
}

if (typeof process !== 'undefined' && process.argv[1] &&
    import.meta.url === pathToFileURL(process.argv[1]).href) {
    if (!process.argv[2]) throw Error('Pass a legacy .gdr file');
    const inputs = extractInputs(readFileSync(process.argv[2]));
    if (process.argv[3]) writeFileSync(process.argv[3], inputs);
    else process.stdout.write(inputs);
}
