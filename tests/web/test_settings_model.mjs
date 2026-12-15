// SPDX-License-Identifier: Apache-2.0
// The settings page's logic, against the device's real schema
// (components/p3a_settings/settings.json): a setting the page names that
// the firmware lacks, or an option the firmware would refuse, fails here.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import {
    BY_HOURS, PRESENTATION, SECRET_MASK, SUMMERS, TABS, ZONES, ZONE_HOURS, ZONE_MINUTES, browserZone, cityOf, controlFor, hoursOfZone, layout,
    ruleOf, secretState, validate, withCurrent, zoneFromHours, zoneLabel, zoneOffsets, zoneShown,
} from '../../components/p3a_net/static/static/settings-model.js';
import { RULES } from '../../components/p3a_net/static/static/zones.js';

const schema = JSON.parse(readFileSync(new URL('../../components/p3a_settings/settings.json', import.meta.url), 'utf8'));
const byKey = new Map(schema.settings.map((s) => [s.key, s]));
const entry = (key) => byKey.get(key);

test('everything the page names is a setting the firmware has', () => {
    for (const key of Object.keys(PRESENTATION)) assert.ok(byKey.has(key), `PRESENTATION names ${key}`);
    for (const tab of TABS) {
        for (const section of tab.sections) {
            for (const key of section.keys || []) assert.ok(byKey.has(key), `tab ${tab.id} names ${key}`);
        }
    }
});

test('every visible setting has exactly one place on the page', () => {
    const tabs = layout(schema);
    const placed = tabs.flatMap((t) => t.sections.flatMap((s) => s.keys));
    const visible = schema.settings.filter((s) => !s.advanced).map((s) => s.key);
    assert.deepEqual([...placed].sort(), [...visible].sort());
    assert.equal(new Set(placed).size, placed.length, 'none twice');
    // Advanced settings stay off the page.
    for (const s of schema.settings.filter((x) => x.advanced)) assert.ok(!placed.includes(s.key), s.key);
    assert.deepEqual(tabs.map((t) => t.id), ['display', 'network', 'giphy', 'klipy', 'museum', 'storage', 'makapix', 'system']);
});

test('a setting the page does not know yet still shows, in the tab of its group', () => {
    const grown = { settings: [...schema.settings,
        { key: 'giphy_new_thing', type: 'bool', default: false, group: 'giphy', label: 'A new thing' },
        { key: 'sound_volume', type: 'int', default: 5, min: 0, max: 10, group: 'sound', label: 'Volume' },
        { key: 'hidden_thing', type: 'bool', default: false, group: 'giphy', label: 'Hidden', advanced: true }] };
    const tabs = layout(grown);
    const giphy = tabs.find((t) => t.id === 'giphy');
    assert.deepEqual(giphy.sections.at(-1), { title: 'More', keys: ['giphy_new_thing'] });
    assert.deepEqual(tabs.at(-1).sections.at(-1), { title: 'Other settings', keys: ['sound_volume'] });
    // And one the firmware no longer has is dropped, not drawn empty.
    const shrunk = { settings: schema.settings.filter((s) => s.key !== 'brightness') };
    const display = layout(shrunk).find((t) => t.id === 'display');
    assert.deepEqual(display.sections.find((s) => s.title === 'Brightness').keys, []);
    assert.deepEqual(layout(null).flatMap((t) => t.sections.flatMap((s) => s.keys)), []);
});

test('each kind of setting gets its control', () => {
    assert.deepEqual(controlFor(entry('show_fps')).kind, 'toggle');
    const rating = controlFor(entry('giphy_rating'));
    assert.equal(rating.kind, 'select');
    assert.deepEqual(rating.options.map(([v]) => v), ['g', 'pg', 'pg-13', 'r']);
    assert.equal(rating.options[2][1], 'PG-13');
    const position = controlFor(entry('clock_position'));
    assert.deepEqual(position.options[0], ['top-left', 'top-left'], 'a value with no nicer name shows as itself');
    const edge = controlFor(entry('clock_edge_distance'));
    assert.deepEqual(edge.options, [['very-narrow', 'Very narrow'], ['narrow', 'Narrow'], ['moderate', 'Moderate'], ['wide', 'Wide'],
        ['very-wide', 'Very wide']]);
    assert.equal(entry('clock_edge_distance').default, 'moderate');
    const rotation = controlFor(entry('rotation'));
    assert.equal(rotation.kind, 'choices');
    assert.deepEqual(rotation.options, [[0, '0°'], [90, '90°'], [180, '180°'], [270, '270°']]);
    const brightness = controlFor(entry('brightness'));
    assert.deepEqual([brightness.kind, brightness.min, brightness.max, brightness.step], ['range', 0, 100, 1]);
    const dwell = controlFor(entry('dwell_s'));
    assert.deepEqual([dwell.kind, dwell.min, dwell.max], ['number', 0, 86400]);
    assert.equal(controlFor(entry('background_color')).kind, 'color');
    assert.equal(controlFor(entry('giphy_api_key')).kind, 'secret');
    assert.equal(controlFor(entry('timezone')).kind, 'zone');
    const name = controlFor(entry('device_name'));
    assert.deepEqual([name.kind, name.reboot, name.maxLength], ['text', true, 16]);
    const animation = controlFor(entry('intro_animation'), { 'intro-animations': ['iris-wipe', 'typewriter'] });
    assert.deepEqual(animation.options, [['', 'Random (per boot)'], ['iris-wipe', 'iris-wipe'], ['typewriter', 'typewriter']]);
    assert.equal(animation.instant, true);
    // Instant controls save when changed; the others have a Save button.
    for (const s of schema.settings) {
        const c = controlFor(s);
        assert.equal(!!c.instant, ['toggle', 'select', 'choices', 'color'].includes(c.kind), s.key);
        assert.equal(c.label, s.label);
    }
});

test('a named option the device would refuse is never offered', () => {
    for (const s of schema.settings) {
        const c = controlFor(s);
        if (c.kind !== 'select' || !c.numeric) continue;
        assert.ok(c.options.length >= 2, `${s.key} offers a choice`);
        for (const [value] of c.options) {
            assert.ok(Number.isInteger(value) && value >= s.min && value <= s.max, `${s.key}: ${value}`);
        }
        assert.ok(c.options.some(([v]) => v === s.default), `${s.key}: the default is among the options`);
    }
    // An option outside the schema's range is left out.
    const narrow = { ...entry('giphy_refresh_s'), max: 7200 };
    assert.deepEqual(controlFor(narrow).options.map(([v]) => v), [3600, 7200]);
    // A stored value that is not an option (set through the API) is shown as itself.
    assert.deepEqual(withCurrent([[3600, '1 hour']], 5000), [[3600, '1 hour'], [5000, '5000']]);
    assert.deepEqual(withCurrent([[3600, '1 hour']], 3600), [[3600, '1 hour']]);
});

test('every default in the schema passes the page’s own check', () => {
    for (const s of schema.settings) {
        const checked = validate(s, s.default);
        assert.equal(checked.error, undefined, `${s.key}: ${checked.error}`);
    }
});

test('what a person types is checked before it is sent', () => {
    assert.deepEqual(validate(entry('dwell_s'), ' 45 '), { value: 45 });
    assert.match(validate(entry('dwell_s'), '86401').error, /must be 0 to 86400/);
    assert.match(validate(entry('dwell_s'), '-1').error, /must be 0 to 86400/);
    assert.match(validate(entry('dwell_s'), '4.5').error, /whole number/);
    assert.match(validate(entry('dwell_s'), '').error, /whole number/);
    assert.match(validate(entry('dwell_s'), '1e3').error, /whole number/);
    assert.deepEqual(validate(entry('rotation'), '270'), { value: 270 });
    assert.match(validate(entry('rotation'), '45').error, /one of 0, 90, 180, 270/);
    assert.deepEqual(validate(entry('pick_mode'), 'recency'), { value: 'recency' });
    assert.ok(validate(entry('pick_mode'), 'sideways').error);
    assert.deepEqual(validate(entry('background_color'), '#AABBCC'), { value: '#aabbcc' });
    assert.ok(validate(entry('background_color'), 'red').error);
    assert.deepEqual(validate(entry('show_fps'), 1), { value: true });

    assert.deepEqual(validate(entry('device_name'), ''), { value: '' });
    assert.deepEqual(validate(entry('device_name'), 'living-room-2'), { value: 'living-room-2' });
    for (const bad of ['Bedroom', '-bed', 'bed-', 'bed room', 'béd']) {
        assert.ok(validate(entry('device_name'), bad).error, bad);
    }
    assert.match(validate(entry('device_name'), 'a'.repeat(17)).error, /at most 16/);
    assert.deepEqual(validate(entry('giphy_country'), 'br'), { value: 'BR' });
    assert.deepEqual(validate(entry('giphy_country'), ''), { value: '' });
    assert.match(validate(entry('giphy_country'), 'B').error, /2 letters/);
    assert.match(validate(entry('giphy_country'), 'B1').error, /2 letters/);
    assert.deepEqual(validate(entry('sd_root'), ''), { value: '' });
    assert.deepEqual(validate(entry('sd_root'), '/art'), { value: '/art' });
    assert.match(validate(entry('sd_root'), 'art').error, /start with/);
    assert.match(validate(entry('sd_root'), '/').error, /just \//);
    assert.match(validate(entry('sd_root'), '/a/../b').error, /\.\./);
    // A key is trimmed (it was pasted); other text is kept as typed.
    assert.deepEqual(validate(entry('giphy_api_key'), '  abc123\n'), { value: 'abc123' });
    assert.match(validate(entry('giphy_api_key'), 'k'.repeat(65)).error, /at most 64/);
    // Length is counted in characters, as the device counts it.
    assert.deepEqual(validate(entry('giphy_country'), 'DE').value, 'DE');
});

test('a key is shown as set or not, never as itself', () => {
    assert.equal(secretState(SECRET_MASK), 'set');
    assert.equal(secretState(''), 'none');
    assert.equal(secretState(undefined), 'none');
});

test('the time zones offered are strings the device can take', () => {
    const tz = entry('timezone');
    const seen = new Set();
    for (const [posix, label] of ZONES) {
        assert.ok(label.length > 0);
        assert.ok(posix.length <= tz.max_len, `${label}: ${posix} is longer than the setting holds`);
        // Name, offset, and optionally a second name with two rules.
        assert.match(posix, /^(<[+-]\d\d(:\d\d)?>|[A-Z]{3,5})-?\d{1,2}(:\d\d)?((<[+-]\d\d>|[A-Z]{3,5})(,M\d{1,2}\.\d\.\d(\/\d{1,2})?){2})?$/, label);
        assert.ok(!seen.has(posix), `${posix} twice`);
        seen.add(posix);
    }
    assert.ok(seen.has(tz.default), 'the default zone is on the list');
});

test('a zone is listed with what its clock is set to, not its cities alone', () => {
    const label = (posix) => zoneLabel(posix, ZONES.find(([p]) => p === posix)[1]);
    assert.equal(label('UTC0'), 'UTC');
    assert.equal(label('EST5EDT,M3.2.0,M11.1.0'), 'New York, Toronto (UTC-5, UTC-4 in summer)');
    assert.equal(label('<-05>5'), 'Bogotá, Lima (UTC-5)');
    assert.equal(label('GMT0BST,M3.5.0/1,M10.5.0'), 'London, Dublin, Lisbon (UTC+0, UTC+1 in summer)');
    assert.equal(label('IST-5:30'), 'India (UTC+5:30)');
    assert.equal(label('ACST-9:30ACDT,M10.1.0,M4.1.0/3'), 'Adelaide (UTC+9:30, UTC+10:30 in summer)');
    assert.equal(label('<-04>4<-03>,M9.1.6/24,M4.1.6/24'), 'Santiago (UTC-4, UTC-3 in summer)');
    assert.equal(label('NZST-12NZDT,M9.5.0,M4.1.0/3'), 'Auckland (UTC+12, UTC+13 in summer)');
    // The sign is POSIX's, west positive, and a summer offset of its own is taken.
    assert.deepEqual(zoneOffsets('EST5'), { std: -300, dst: null });
    assert.deepEqual(zoneOffsets('AAA+3BBB2:30,M3.2.0,M11.1.0'), { std: -180, dst: -150 });
    assert.equal(zoneOffsets('New York'), null);
    assert.equal(zoneLabel('New York', 'Somewhere'), 'Somewhere', 'what cannot be read is listed by its name');
    // Every zone on the list can be read, and the list runs from west to east.
    const offsets = ZONES.slice(1).map(([posix]) => zoneOffsets(posix));
    assert.ok(offsets.every((at) => at !== null));
    for (let i = 1; i < offsets.length; i++) {
        assert.ok(offsets[i].std >= offsets[i - 1].std, `${ZONES[i + 1][1]} is listed before a zone west of it`);
    }
});

test('the table of places holds only what the device can take, each place once', () => {
    const seen = new Set();
    for (const [posix, names] of Object.entries(RULES)) {
        assert.ok(posix.length <= entry('timezone').max_len, posix);
        assert.notEqual(zoneOffsets(posix), null, posix);
        assert.ok(!posix.includes('/-'), `${posix}: the device reads no negative hour`);
        for (const name of names.split(' ')) {
            assert.ok(name.length <= entry('timezone_city').max_len, name);
            assert.ok(!seen.has(name), name);
            seen.add(name);
        }
    }
    // The page's own list says the same as the database.
    for (const [posix, label] of ZONES) assert.ok(posix in RULES, `${label}: ${posix} is no place's rule now`);
});

test('a zone set by its hours is the string the device takes', () => {
    assert.equal(zoneFromHours(0, 0, 'none'), 'UTC0');
    assert.equal(zoneFromHours(5, 45, 'none'), '<+0545>-5:45');
    assert.equal(zoneFromHours(-3, 30, 'none'), '<-0330>3:30');
    assert.equal(zoneFromHours(-5, 0, 'us'), '<-05>5<-04>,M3.2.0,M11.1.0');
    assert.equal(zoneFromHours(1, 0, 'eu'), '<+01>-1<+02>,M3.5.0/2,M10.5.0/3');
    assert.equal(zoneFromHours(-1, 0, 'eu'), '<-01>1<+00>,M3.5.0/0,M10.5.0/1');
    assert.equal(zoneFromHours(-2, 0, 'eu'), '<-02>2<-01>,M3.5.0/0,M10.5.0/0', 'as the table has Greenland');
    for (const h of ZONE_HOURS) {
        for (const m of ZONE_MINUTES) {
            for (const [summer] of SUMMERS) {
                const posix = zoneFromHours(h, m, summer);
                assert.equal(validate(entry('timezone'), posix).error, undefined, posix);
                const std = h < 0 ? h * 60 - m : h * 60 + m;
                assert.deepEqual(zoneOffsets(posix), { std, dst: summer === 'none' ? null : std + 60 }, posix);
                assert.deepEqual(hoursOfZone(posix), { hours: h, minutes: m, summer }, posix);
            }
        }
    }
});

test('the boxes show a zone that was picked another way', () => {
    assert.deepEqual(hoursOfZone('EST5EDT,M3.2.0,M11.1.0'), { hours: -5, minutes: 0, summer: 'us' });
    assert.deepEqual(hoursOfZone('IST-5:30'), { hours: 5, minutes: 30, summer: 'none' });
    assert.deepEqual(hoursOfZone('EET-2EEST,M3.5.0/3,M10.5.0/4'), { hours: 2, minutes: 0, summer: 'eu' });
    assert.deepEqual(hoursOfZone('NZST-12NZDT,M9.5.0,M4.1.0/3'), { hours: 12, minutes: 0, summer: null }, 'not one of ours');
    assert.deepEqual(hoursOfZone('nonsense'), { hours: 0, minutes: 0, summer: null });
});

test('the browser’s zone is offered when the device is on another', () => {
    const ny = 'EST5EDT,M3.2.0,M11.1.0';
    assert.deepEqual(browserZone('America/New_York', 'UTC0', RULES), { posix: ny, label: 'New York', city: '' }, 'the list names it');
    assert.equal(browserZone('America/New_York', ny, RULES), null);
    assert.equal(browserZone('America/Detroit', ny, RULES), null, 'the same clock');
    assert.deepEqual(browserZone('Asia/Katmandu', 'UTC0', RULES), { posix: '<+0545>-5:45', label: 'Kathmandu', city: 'Asia/Katmandu' });
    assert.deepEqual(browserZone('Europe/Vienna', 'UTC0', RULES).city, 'Europe/Vienna', 'listed, but not by its name');
    assert.deepEqual(browserZone('Etc/GMT+5', 'UTC0', RULES), { posix: '<-05>5', label: 'UTC-5', city: '' });
    assert.deepEqual(browserZone('Etc/GMT+2', 'UTC0', RULES), { posix: '<-02>2', label: 'UTC-2', city: BY_HOURS });
    assert.equal(browserZone('Mars/Olympus', 'UTC0', RULES), null);
    assert.equal(browserZone(undefined, 'UTC0', RULES), null);
    assert.equal(cityOf('America/Argentina/Buenos_Aires'), 'Buenos Aires');
    assert.equal(ruleOf('Asia/Kolkata', RULES), 'IST-5:30');
});

test('a zone is shown as it was picked', () => {
    assert.deepEqual(zoneShown('<+0545>-5:45', 'Asia/Kathmandu', RULES), { kind: 'city', name: 'Asia/Kathmandu' });
    assert.deepEqual(zoneShown('CET-1CEST,M3.5.0,M10.5.0/3', 'Europe/Vienna', RULES), { kind: 'city', name: 'Europe/Vienna' });
    assert.deepEqual(zoneShown('UTC0', '', RULES), { kind: 'listed' });
    assert.deepEqual(zoneShown('<-05>5', BY_HOURS, RULES), { kind: 'hours' }, 'not Lima to someone who set hours');
    assert.deepEqual(zoneShown('<+0545>-5:45', '', RULES), { kind: 'hours' });
    // The zone was set through the API since: the old name is not shown.
    assert.deepEqual(zoneShown('UTC0', 'Asia/Kathmandu', RULES), { kind: 'listed' });
});
