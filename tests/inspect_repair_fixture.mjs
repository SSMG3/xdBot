// Inspect a supplied legacy GDR and its exported Geometry Dash level.
import { readFileSync } from 'node:fs';
import { unzipSync } from 'node:zlib';
import { decodeLegacyReplay, extractInputs } from './extract_gdr_inputs.mjs';

const [macroPath, levelPath] = process.argv.slice(2);
if (!macroPath || !levelPath) throw Error('Pass a legacy .gdr and a .gdlvl file');

const macroBytes = readFileSync(macroPath);
const replay = decodeLegacyReplay(macroBytes);
const inputs = extractInputs(macroBytes);
if (!inputs.trim()) throw Error('The macro has no inputs');
if (!Number.isFinite(replay.framerate) || replay.framerate <= 0)
    throw Error('The macro has an invalid framerate');

const plist = unzipSync(Buffer.from(readFileSync(levelPath, 'utf8').trim(), 'base64url')).toString('utf8');
function stringValue(key) {
    const match = plist.match(new RegExp('<k>' + key + '</k>\\s*<s>([^<]*)</s>'));
    if (!match) throw Error('Missing level field ' + key);
    return match[1].replace(/&amp;/g, '&').replace(/&lt;/g, '<')
        .replace(/&gt;/g, '>').replace(/&quot;/g, '"').replace(/&apos;/g, "'");
}
const name = stringValue('k2');
if (name !== replay.level?.name)
    throw Error('Level name does not match the macro: ' + name);
const level = unzipSync(Buffer.from(stringValue('k4'), 'base64url')).toString('utf8');
const records = level.split(';').slice(1).filter(Boolean);
if (!records.length) throw Error('The level has no objects');
for (const record of records) {
    const fields = record.split(',');
    if (fields.length % 2) throw Error('Invalid level object fields');
    const object = new Map();
    for (let i = 0; i < fields.length; i += 2) object.set(fields[i], fields[i + 1]);
    if (!(Number(object.get('1')) > 0) || !object.has('2') || !object.has('3') ||
        !Number.isFinite(Number(object.get('2'))) || !Number.isFinite(Number(object.get('3'))))
        throw Error('Invalid level object ID or position');
}
console.log(JSON.stringify({
    level: name, macroLevelId: replay.level.id, framerate: replay.framerate,
    inputs: replay.inputs.length, levelObjects: records.length,
    note: 'Name and file structure checked. Gameplay physics and level identity are unverified.'
}, null, 2));
