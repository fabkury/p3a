// SPDX-License-Identifier: Apache-2.0
// Names in any script through the pages: the playset editor's load and save
// round trip against a device that answers raw UTF-8 with no charset (as the
// firmware did before D125), and the cuts made to fit the device's limits.
//
// In December 2026 a playset's "·" gained a layer of mojibake with each hand
// restore from the workstation. The pages were not the cause; this keeps it so.
import assert from 'node:assert/strict';
import { test } from 'node:test';

import { get, put } from '../../components/p3a_net/static/static/api.js';
import { cutToBytes, utf8Bytes } from '../../components/p3a_net/static/static/lib.js';
import { DISPLAY_NAME_MAX, makeChannel, toDevice } from '../../components/p3a_net/static/static/playset-model.js';
import { composeDisplayName } from '../../components/p3a_net/static/static/museum/browse.js';

const NAMES = ['Mia · Paintings', 'café', '漢字', 'art 🎨'];
const utf8 = (text) => Buffer.from(text, 'utf8');

// A device holding one playset, answering as the firmware does: raw UTF-8,
// no \u escapes, and every PUT kept as the bytes that arrived.
function fakeDevice(contentType) {
    const device = {
        stored: utf8(JSON.stringify({
            name: 'Work mix',
            channels: NAMES.map((n, i) => ({ id: `${i}`, source: 'museum', kind: 'mia:classification', identifier: n, display_name: n, weight: 100, offset: 0, cache_size: 0, refresh_s: 0 })),
        })),
        puts: 0,
    };
    globalThis.fetch = async (path, options) => {
        if (options.method === 'PUT') {
            // What the browser sends for a string body: its UTF-8 bytes.
            device.stored = Buffer.from(new TextEncoder().encode(options.body));
            device.puts += 1;
            return new Response(utf8('{"ok":true,"data":{}}'), { headers: { 'Content-Type': contentType } });
        }
        const body = Buffer.concat([utf8('{"ok":true,"data":'), device.stored, utf8('}')]);
        return new Response(body, { headers: { 'Content-Type': contentType } });
    };
    return device;
}

for (const contentType of ['application/json', 'application/json; charset=utf-8']) {
    test(`the editor's load and save leave every byte as it was (${contentType})`, async () => {
        const device = fakeDevice(contentType);
        const before = Buffer.from(device.stored);
        for (let round = 0; round < 3; round++) {
            const playset = await get('/api/v2/playsets/Work%20mix');
            assert.deepEqual(playset.channels.map((c) => c.display_name), NAMES);
            await put('/api/v2/playsets/Work%20mix', toDevice(playset.name, playset.channels));
        }
        assert.equal(device.puts, 3);
        for (const name of NAMES) {
            assert.equal(device.stored.indexOf(utf8(`"display_name":"${name}"`)) >= 0, true, name);
        }
        // The editor sends only what the device takes (no "id"), so compare what it keeps.
        const kept = (raw) => JSON.parse(raw.toString('utf8')).channels.map((c) => [c.identifier, c.display_name]);
        assert.deepEqual(kept(device.stored), kept(before));
    });
}

test('utf8Bytes counts what the device counts', () => {
    assert.equal(utf8Bytes(''), 0);
    assert.equal(utf8Bytes('Mia · Paintings'), 16);
    assert.equal(utf8Bytes('漢字'), 6);
    assert.equal(utf8Bytes('🎨'), 4);
    assert.equal('🎨'.length, 2, 'what a string length would have said');
});

test('cutToBytes cuts between characters, within the bytes given, tail included', () => {
    assert.equal(cutToBytes('short', 63), 'short');
    assert.equal(cutToBytes('abcdef', 4), 'abcd');
    assert.equal(cutToBytes('abcdef', 4, '…'), 'a…');  // the ellipsis is 3 bytes
    assert.equal(cutToBytes('🎨🎨🎨', 7), '🎨', 'never half an emoji');
    assert.equal(cutToBytes('漢字漢字', 8), '漢字');
    for (let max = 0; max < 30; max++) {
        const cut = cutToBytes('a·é漢🎨'.repeat(4), max, '…');
        assert.equal(cut.isWellFormed(), true, `no lone surrogate at ${max}`);
        if (max >= 3) assert.equal(utf8Bytes(cut) <= max, true, `${max}: ${cut}`);
    }
});

test('the museum browser names a channel within the device’s bytes', () => {
    const mia = { shortName: 'Mia' };
    assert.equal(composeDisplayName(mia, 'Paintings'), 'Mia · Paintings');
    assert.deepEqual([...utf8(composeDisplayName(mia, 'Paintings'))].slice(3, 6), [0x20, 0xc2, 0xb7], 'U+00B7 as UTF-8');
    for (const label of ['x'.repeat(100), '漢'.repeat(40), '🎨'.repeat(40), 'é'.repeat(60)]) {
        const name = composeDisplayName(mia, label);
        assert.equal(utf8Bytes(name) <= DISPLAY_NAME_MAX, true, name);
        assert.equal(name.isWellFormed(), true, name);
        assert.equal(name.startsWith('Mia · '), true);
        assert.equal(name.endsWith('…'), true);
        assert.equal(makeChannel('museum', 'mia:classification', { identifier: 'x', display_name: name }).display_name, name,
            'the editor keeps it whole');
    }
});
