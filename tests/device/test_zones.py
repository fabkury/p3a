# SPDX-License-Identifier: Apache-2.0
"""The device's clock library reads every time zone the settings page can send
as it is meant: the table of places (zones.js, which holds the page's own list
too, see test_settings_model.mjs) as the IANA database has them, and the zones
set by their hours from UTC. Needs node, for the page's own code."""

import datetime as dt
import json
import pathlib
import re
import subprocess
import zoneinfo

STATIC = pathlib.Path(__file__).resolve().parents[2] / "components/p3a_net/static/static"
YEARS = (2027, 2028)


def changes_and_months(zone):
    """Moments of two years worth asking about: mid-month, and 30 minutes either side of each change."""
    at = []
    for year in YEARS:
        hour = int(dt.datetime(year, 1, 1, tzinfo=dt.timezone.utc).timestamp())
        end = int(dt.datetime(year + 1, 1, 1, tzinfo=dt.timezone.utc).timestamp())
        at += [int(dt.datetime(year, m, 15, 12, tzinfo=dt.timezone.utc).timestamp()) for m in (1, 4, 7, 10)]
        while hour < end:
            if minutes(zone, hour) != minutes(zone, hour - 3600):
                at += [hour - 5400, hour + 1800]
            hour += 3600
    return sorted(at)


def minutes(zone, at):
    return int(dt.datetime.fromtimestamp(at, zone).utcoffset().total_seconds() // 60)


def rules():
    text = (STATIC / "zones.js").read_text(encoding="ascii")
    found = re.findall(r"^    '([^']+)': '([^']+)',$", text, re.M)
    assert len(found) > 80
    return [(posix, names.split()[0]) for posix, names in found]


# Morocco's clock goes back an hour for Ramadan, which no POSIX string can say.
NOT_IN_POSIX = {"Africa/Casablanca"}
# Greenland's change is at 23:00 the day before; the device is told midnight
# (gen_zones.py), and is wrong for that hour.
HOUR_LATE = {"America/Godthab"}


def test_the_device_reads_every_zone_as_the_database_means_it(uart):
    wrong = []
    for posix, name in rules():
        if name in NOT_IN_POSIX:
            continue
        zone = zoneinfo.ZoneInfo(name)
        at = changes_and_months(zone)
        if name in HOUR_LATE:
            at = [t for t in at if minutes(zone, t) == minutes(zone, t - 3600)]
        got = uart.command(f"tz {posix} " + " ".join(map(str, at)))["minutes"]
        want = [minutes(zone, t) for t in at]
        if got != want:
            wrong.append((name, posix, [(str(dt.datetime.fromtimestamp(t, dt.timezone.utc))[:16], g, w)
                                        for t, g, w in zip(at, got, want) if g != w][:3]))
    assert not wrong, "\n".join(map(str, wrong))


def test_a_zone_set_by_its_hours_changes_when_it_should(uart):
    """Europe changes everywhere at 1:00 UTC, as Paris does; the US at 2:00 by each place's own clock, as New York does."""
    model = (STATIC / "settings-model.js").as_uri()
    script = f"""import {{ zoneFromHours }} from {json.dumps(model)};
        const out = [];
        for (const h of [-12, -8, -3, -1, 0, 1, 5, 9, 14]) for (const m of [0, 30, 45]) for (const s of ['none', 'us', 'eu'])
            out.push([h < 0 ? h * 60 - m : h * 60 + m, s, zoneFromHours(h, m, s)]);
        console.log(JSON.stringify(out));"""
    made = json.loads(subprocess.run(["node", "--input-type=module", "-e", script], capture_output=True, text=True,
                                     encoding="utf-8", check=True).stdout)
    paris, york = zoneinfo.ZoneInfo("Europe/Paris"), zoneinfo.ZoneInfo("America/New_York")
    wrong = []
    for std, summer, posix in made:
        if summer == "us":
            shift = (std + 300) * 60  # the moment New York's clock says what this one says
            at = [t - shift for t in changes_and_months(york)]
            want = [std + minutes(york, t + shift) + 300 for t in at]
        else:
            at = changes_and_months(paris)
            want = [std + (minutes(paris, t) - 60 if summer == "eu" else 0) for t in at]
            if summer == "eu" and std < -60:  # midnight, not the evening before: hours late, twice a year
                far = [i for i, t in enumerate(at) if minutes(paris, t) == minutes(paris, t - 43200)]
                at, want = [at[i] for i in far], [want[i] for i in far]
        got = uart.command(f"tz {posix} " + " ".join(map(str, at)))["minutes"]
        if got != want:
            wrong.append((posix, got, want))
    assert not wrong, "\n".join(map(str, wrong))
