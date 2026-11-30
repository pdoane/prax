#!/usr/bin/env python3
"""Code generator for the time zones of lib/date_time.

Reads the zones and links of the IANA Time Zone Database at its pinned release (./dev.sh fetch tzdb), its main data
without backzone; CLDR's BCP 47 data of time zones (common/bcp47/timezone.xml), whose identifiers ECMA-402 takes as the
zones' primary identifiers, and their aliases as the zones' other names (ECMA-402 #sec-use-of-iana-time-zone-database);
and CLDR's map of Windows's time zones (common/supplemental/windowsZones.xml). CLDR keeps a link to a zone of another
country, such as Europe/Bratislava to Europe/Prague, as a zone of its own, whose offsets are its target's. The zones'
offsets are TZif files of them, which it compiles as the database's zic does. It emits:

    lib/date_time/include/pr/time_zones.h   the names of the zones' values, as PrTimeZone_America_New_York
    lib/date_time/src/time_zone_data.h, .cpp    the zones' names
    lib/date_time/src/time_zone_tzif_data.cpp   the TZif file of the zone of the database that gives each zone's
                                            offsets
    lib/app/backends/win32/src/app_win32_time_zones.h, .cpp     the zone of each of Windows's zones, by name

Usage: python3 -m tools.gen.gen_time_zone
"""

import os
import re
import struct

from tools.gen import cldr
from tools.gen import gen_common

TZDB = os.path.join(gen_common.ROOT, "third_party", "tzdb")
DATE_TIME = os.path.join(gen_common.ROOT, "lib", "date_time")
WINDOWS = os.path.join(gen_common.ROOT, "lib", "app", "backends", "win32")

# The files of the main data. backzone holds the history of zones before 1970 that the main data merges, which
# ECMA-402 does not ask for, and factory is a placeholder zone.
FILES = ("africa", "antarctica", "asia", "australasia", "europe", "northamerica", "southamerica", "etcetera",
         "backward")


def generated():
    return gen_common.banner(__file__, "the IANA Time Zone Database", "CLDR")


# ----------------------------------------------------------------------------------------------------------------------
# The database's zones and links

def read_database():
    """Returns the database's zones, as a set of their names, and its links by name as their targets."""
    zones = set()
    links = {}
    for file in FILES:
        with open(os.path.join(TZDB, file), encoding="utf-8") as f:
            for raw in f:
                fields = raw.split("#", 1)[0].split()
                if not fields or raw[0].isspace():
                    continue
                if fields[0] == "Zone":
                    assert fields[1] not in zones, fields[1]
                    zones.add(fields[1])
                elif fields[0] == "Link":
                    links[fields[2]] = fields[1]
    return zones, links


# ----------------------------------------------------------------------------------------------------------------------
# The zones' TZif files
#
# The database's zic compiles its zones into TZif files (RFC 9636). This is its compiler as `zic -b slim` runs it on
# the main data, without leap seconds, and writes what it writes byte for byte: the 64-bit data, and the TZ string that
# holds past it. The names follow zic.c's, so that a change upstream maps onto this.

# The largest and smallest of zic's times, which are 64-bit.
ZIC_MIN = -(1 << 63)
ZIC_MAX = (1 << 63) - 1

EPOCH_YEAR = 1970
# The day of the week of the epoch, Thursday, with Sunday as 0.
EPOCH_WDAY = 4
SECSPERDAY = 86400
# The years a zone's data runs on past its rules' when no TZ string can hold its future: a Gregorian cycle and two.
YEARS_OF_OBSERVATIONS = 402

MONTHS = ("January", "February", "March", "April", "May", "June", "July", "August", "September", "October",
          "November", "December")
WEEKDAYS = ("Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday")
LEN_MONTHS = ((31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31), (31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31))

# A rule's day: a day of the month, the first weekday on or after one, or the last on or before one.
DC_DOM, DC_DOWGEQ, DC_DOWLEQ = range(3)

# The letters of a format's %s that make no abbreviation, so that the format's own abbreviation is used alone.
DISABLE_PERCENT_S = object()


class Rule:
    """A Rule line, or the time that a Zone line holds until."""

    def __init__(self, name="", abbrvar=None, save=0, isdst=False):
        self.name = name
        self.abbrvar = abbrvar
        self.save = save
        self.isdst = isdst
        self.loyear = self.hiyear = 0
        self.hiwasnum = True
        self.month = 0
        self.dycode = DC_DOM
        self.dayofmonth = 1
        self.wday = 0
        self.tod = 0
        self.todisstd = self.todisut = False
        self.todo = False
        self.temp = 0


class Zone:
    """A Zone line, or one of its continuations, which has no name."""

    def __init__(self):
        self.name = None
        self.stdoff = 0
        self.rule = ""
        self.format = ""
        self.format_specifier = ""
        self.isdst = False
        self.save = 0
        self.rules = []
        self.untilrule = None
        self.untiltime = 0


def is_leap(year):
    return year % 4 == 0 and (year % 100 != 0 or year % 400 == 0)


def byword(word, words):
    """Returns the index of `word` in `words`: the one that it is, ignoring case, or else the one that it begins."""
    lowered = word.lower()
    for index, candidate in enumerate(words):
        if candidate.lower() == lowered:
            return index
    found = [index for index, candidate in enumerate(words) if candidate.lower().startswith(lowered)]
    return found[0] if len(found) == 1 and word else None


def gethms(text):
    """Returns the seconds of a time, as [-]h[:mm[:ss[.fraction]]], rounding the fraction to the even second."""
    if not text:
        return 0
    sign = 1
    if text[0] == "-":
        sign = -1
        text = text[1:]
    match = re.fullmatch(r"(\d+)(?::(\d+)(?::(\d+)(?:\.(\d)(\d*))?)?)?", text)
    assert match, text
    hh, mm, ss = int(match.group(1)), int(match.group(2) or 0), int(match.group(3) or 0)
    assert mm < 60 and ss <= 60, text
    if match.group(4) is not None:
        tenths = int(match.group(4))
        # zic's scan reads the digits past the tenths as inexact only when zeros and then another digit follow them.
        rest = match.group(5)
        exact = not re.match(r"0+[1-9]", rest)
        ss += 5 + ((ss ^ 1) & exact) <= tenths
    return sign * (hh * 3600 + mm * 60 + ss)


def getsave(text):
    """Returns a saved time and whether it is daylight saving time: its suffix d or s says so, and else any saving
    is."""
    dst = None
    if text.endswith("d"):
        dst, text = True, text[:-1]
    elif text.endswith("s"):
        dst, text = False, text[:-1]
    save = gethms(text)
    return save, save != 0 if dst is None else dst


def rulesub(rule, loyear, hiyear, month, day, time):
    """Sets the years, the month, the day and the time of day of `rule` from their fields."""
    rule.month = byword(month, MONTHS)
    rule.todisstd = rule.todisut = False
    if time and time[-1].lower() in "swguz":
        suffix = time[-1].lower()
        rule.todisstd = suffix != "w"
        rule.todisut = suffix in "guz"
        time = time[:-1]
    rule.tod = gethms(time)
    rule.loyear = int(loyear)
    rule.hiwasnum = byword(hiyear, ("maximum", "only")) is None
    if rule.hiwasnum:
        rule.hiyear = int(hiyear)
    else:
        rule.hiyear = ZIC_MAX if byword(hiyear, ("maximum", "only")) == 0 else rule.loyear
    if day.lower().startswith("last") and len(day) > 4:
        rule.dycode = DC_DOWLEQ
        rule.wday = byword(day[4:], WEEKDAYS)
        rule.dayofmonth = LEN_MONTHS[1][rule.month]
    elif "<=" in day or ">=" in day:
        weekday, number = re.split(r"[<>]=", day)
        rule.dycode = DC_DOWLEQ if "<" in day else DC_DOWGEQ
        rule.wday = byword(weekday, WEEKDAYS)
        rule.dayofmonth = int(number)
    else:
        rule.dycode = DC_DOM
        rule.dayofmonth = int(day)


def days_before_year(year):
    """Returns the days from the epoch to the start of a year of the proleptic Gregorian calendar."""
    y = year - 1
    return y * 365 + y // 4 - y // 100 + y // 400 - 719162


def rpytime(rule, year):
    """Returns the time that a rule names in a year, in seconds since the epoch, as local time of the kind that the
    rule's time of day says."""
    leap = is_leap(year)
    dayoff = days_before_year(year) + sum(LEN_MONTHS[leap][:rule.month])
    i = rule.dayofmonth
    if rule.month == 1 and i == 29 and not leap:
        assert rule.dycode == DC_DOWLEQ, "use of 2/29 in non leap-year"
        i -= 1
    dayoff += i - 1
    if rule.dycode != DC_DOM:
        wday = (EPOCH_WDAY + dayoff) % 7
        step = 1 if rule.dycode == DC_DOWGEQ else -1
        dayoff += (rule.wday - wday) % 7 if step == 1 else -((wday - rule.wday) % 7)
    return dayoff * SECSPERDAY + rule.tod


def read_rules_and_zones():
    """Returns the main data's zones, as lists of their lines, and its rules by name, as zic reads them."""
    rules = {}
    zones = []
    for file in FILES:
        continuing = False
        with open(os.path.join(TZDB, file), encoding="utf-8") as f:
            for raw in f:
                fields = ["" if field == "-" else field for field in raw.split("#", 1)[0].split()]
                if not fields:
                    continue
                if continuing:
                    continuing = zone_line(zones, fields, True)
                elif fields[0] == "Rule":
                    rule = Rule(fields[1], fields[9])
                    rule.save, rule.isdst = getsave(fields[8])
                    rulesub(rule, fields[2], fields[3], fields[5], fields[6], fields[7])
                    rules.setdefault(rule.name, []).append(rule)
                elif fields[0] == "Zone":
                    zones.append([])
                    continuing = zone_line(zones, fields[2:], False, fields[1])
    for lines in zones:
        for zone in lines:
            zone.rules = rules.get(zone.rule, [])
            if not zone.rules:
                zone.save, zone.isdst = getsave(zone.rule)
    return zones


def zone_line(zones, fields, continuation, name=None):
    """Adds a Zone line or a continuation, as its fields from its offset on, to the last zone, and returns whether a
    continuation follows it."""
    zone = Zone()
    zone.name = name
    zone.stdoff = gethms(fields[0])
    zone.rule = fields[1]
    zone.format = fields[2]
    if "%" in zone.format:
        zone.format_specifier = zone.format[zone.format.index("%") + 1]
        zone.format = zone.format.replace("%z", "%s")
    if len(fields) > 3:
        zone.untilrule = Rule()
        rulesub(zone.untilrule, fields[3], "only", fields[4] if len(fields) > 4 else "Jan",
                fields[5] if len(fields) > 5 else "1", fields[6] if len(fields) > 6 else "0")
        zone.untiltime = rpytime(zone.untilrule, zone.untilrule.loyear)
        if continuation:
            assert zones[-1][-1].untiltime < zone.untiltime
    zones[-1].append(zone)
    return zone.untilrule is not None


def abbroffset(offset):
    """Returns a format's %z of an offset, as +hh[mm[ss]]."""
    assert -100 * 3600 < offset < 100 * 3600
    sign = "-" if offset < 0 else "+"
    minutes, seconds = divmod(abs(offset), 60)
    hours, minutes = divmod(minutes, 60)
    text = "%s%02d" % (sign, hours)
    if minutes or seconds:
        text += "%02d" % minutes
        if seconds:
            text += "%02d" % seconds
    return text


def doabbr(zone, letters, isdst, save, doquotes):
    """Returns the abbreviation that a zone's format makes of a rule's letters, quoted in angle brackets as a TZ
    string needs it when `doquotes` is and it is not all letters."""
    if "/" not in zone.format:
        if zone.format_specifier == "z":
            letters = abbroffset(zone.stdoff + save)
        elif letters is None:
            letters = "%s"
        elif letters is DISABLE_PERCENT_S:
            return ""
        abbr = zone.format.replace("%s", letters, 1)
    elif isdst:
        abbr = zone.format.split("/", 1)[1]
    else:
        abbr = zone.format.split("/", 1)[0]
    if not doquotes or (abbr and re.fullmatch(r"[A-Za-z]+", abbr)):
        return abbr
    return "<%s>" % abbr


def stringoffset(offset):
    """Returns an offset as a TZ string spells it, or None past a week."""
    sign = "-" if offset < 0 else ""
    minutes, seconds = divmod(abs(offset), 60)
    hours, minutes = divmod(minutes, 60)
    if hours >= 24 * 7:
        return None
    text = "%s%d" % (sign, hours)
    if minutes or seconds:
        text += ":%02d" % minutes
        if seconds:
            text += ":%02d" % seconds
    return text


def stringrule(rule, save, stdoff):
    """Returns a rule as a TZ string's date and time, and the first release of the database whose readers read it, or
    None if a TZ string cannot hold it."""
    tod = rule.tod
    compat = 0
    if rule.dycode == DC_DOM:
        if rule.dayofmonth == 29 and rule.month == 1:
            return None
        total = sum(LEN_MONTHS[0][:rule.month])
        # Without the J in January and February, which is shorter.
        text = "%d" % (total + rule.dayofmonth - 1) if rule.month <= 1 else "J%d" % (total + rule.dayofmonth)
    else:
        wday = rule.wday
        if rule.dycode == DC_DOWGEQ:
            wdayoff = (rule.dayofmonth - 1) % 7
            if wdayoff:
                compat = 2013
            wday -= wdayoff
            tod += wdayoff * SECSPERDAY
            week = 1 + (rule.dayofmonth - 1) // 7
        elif rule.dayofmonth == LEN_MONTHS[1][rule.month]:
            week = 5
        else:
            wdayoff = rule.dayofmonth % 7
            if wdayoff:
                compat = 2013
            wday -= wdayoff
            tod += wdayoff * SECSPERDAY
            week = rule.dayofmonth // 7
        if wday < 0:
            wday += 7
        text = "M%d.%d.%d" % (rule.month + 1, week, wday)
    if rule.todisut:
        tod += stdoff
    if rule.todisstd and not rule.isdst:
        tod += save
    if tod != 2 * 3600:
        offset = stringoffset(tod)
        if offset is None:
            return None
        text += "/" + offset
        if tod < 0:
            compat = max(compat, 2013)
        elif tod >= SECSPERDAY:
            compat = max(compat, 1994)
    return text, compat


def rule_cmp(a, b):
    """Orders rules by when they last apply: a missing rule first, and rules that apply forever alike."""
    if a is None:
        return -1 if b is not None else 0
    if b is None:
        return 1
    if a.hiyear != b.hiyear:
        return -1 if a.hiyear < b.hiyear else 1
    if a.hiyear == ZIC_MAX:
        return 0
    if a.month != b.month:
        return a.month - b.month
    return a.dayofmonth - b.dayofmonth


def stringzone(lines):
    """Returns the TZ string of a zone's future, and the first release of the database whose readers read it, or ""
    and -1 if no TZ string holds it."""
    zone = lines[-1]
    last = {False: None, True: None}
    for rule in zone.rules:
        cmp = rule_cmp(last[rule.isdst], rule)
        if cmp < 0:
            last[rule.isdst] = rule
        elif cmp == 0:
            return "", -1
    stdrp, dstrp = last[False], last[True]
    dstcmp = rule_cmp(dstrp, stdrp) if zone.rules else 1 if zone.isdst else -1
    stdzp = dstzp = zone
    if dstcmp < 0:
        # Standard time all year.
        dstrp = None
    elif dstcmp > 0:
        # Daylight saving time all year, as a zone with negative daylight saving time all year but a moment.
        save = dstrp.save if dstrp else zone.save
        if save >= 0:
            stdzp = Zone()
            stdzp.stdoff = zone.stdoff + 2 * save
            stdzp.format = "XXX"
            dstzp = Zone()
            dstzp.stdoff = stdzp.stdoff
            dstzp.format = zone.format
            dstzp.format_specifier = zone.format_specifier
        dstr = Rule(abbrvar=dstrp.abbrvar if dstrp else None, save=save if save < 0 else -save, isdst=True)
        dstr.month, dstr.dycode, dstr.dayofmonth, dstr.tod = 0, DC_DOM, 1, 0
        stdr = Rule(abbrvar=stdrp.abbrvar if save < 0 and stdrp else None, save=0, isdst=False)
        stdr.month, stdr.dycode, stdr.dayofmonth, stdr.tod = 11, DC_DOM, 31, SECSPERDAY + dstr.save
        dstrp, stdrp = dstr, stdr
    result = doabbr(stdzp, stdrp.abbrvar if stdrp else None, False, 0, True)
    offset = stringoffset(-stdzp.stdoff)
    if offset is None:
        return "", -1
    result += offset
    if dstrp is None:
        return result, 0
    result += doabbr(dstzp, dstrp.abbrvar, dstrp.isdst, dstrp.save, True)
    if dstrp.save != 3600:
        offset = stringoffset(-(dstzp.stdoff + dstrp.save))
        if offset is None:
            return "", -1
        result += offset
    compat = 0
    for rule in (dstrp, stdrp):
        ruled = stringrule(rule, dstrp.save, stdzp.stdoff)
        if ruled is None:
            return "", -1
        result += "," + ruled[0]
        compat = max(compat, ruled[1])
    return result, compat


class Types:
    """A zone's local time types and the characters of their abbreviations, as zic adds them."""

    def __init__(self):
        self.utoffs = []
        self.isdsts = []
        self.desigidx = []
        self.chars = bytearray()

    def add(self, utoff, abbr, isdst):
        """Returns the type of an offset, abbreviation and daylight saving time, adding it if it is new. A slim file
        holds no indicators of standard or universal time."""
        count = len(self.chars)
        j = addabbr(self.chars, abbr.encode("ascii"))
        if count < len(self.chars):
            # The abbreviations at or past the insertion moved by its size.
            for i, index in enumerate(self.desigidx):
                if j <= index:
                    self.desigidx[i] = index + len(self.chars) - count
        else:
            for i in range(len(self.utoffs)):
                if utoff == self.utoffs[i] and isdst == self.isdsts[i] and j == self.desigidx[i]:
                    return i
        assert len(self.utoffs) < 256, "too many local time types"
        self.utoffs.append(utoff)
        self.isdsts.append(isdst)
        self.desigidx.append(j)
        return len(self.utoffs) - 1

    def abbr(self, i):
        index = self.desigidx[i]
        return bytes(self.chars[index:self.chars.index(0, index)])


def addabbr(chars, abbr):
    """Adds an abbreviation to the characters, NUL-terminated abbreviations none of which ends another, unless one ends
    with it, and returns its index. An abbreviation that ends the new one is replaced by it."""
    alen = len(abbr)
    increment = alen + 1
    i = 0
    while i < len(chars):
        clen = chars.index(0, i) - i
        if alen <= clen:
            if chars[i + clen - alen:i + clen] == abbr:
                return i + clen - alen
        elif chars[i:i + clen] == abbr[alen - clen:]:
            increment = alen - clen
            break
        i += clen + 1
    chars[i:i] = (abbr + b"\0")[:increment]
    assert len(chars) <= 256, "too many, or too long, time zone abbreviations"
    return i


def outzone(lines):
    """Returns the TZif file of a zone, as its lines."""
    types = Types()
    attypes = []
    starttime = 0
    nontzlimtime = ZIC_MIN
    nontzlimtype = -1
    defaulttype = -1
    min_year = max_year = EPOCH_YEAR

    def updateminmax(year):
        nonlocal min_year, max_year
        min_year = min(min_year, year)
        max_year = max(max_year, year)

    for i, zone in enumerate(lines):
        if i < len(lines) - 1:
            updateminmax(zone.untilrule.loyear)
        for rule in zone.rules:
            updateminmax(rule.loyear)
            if rule.hiwasnum:
                updateminmax(rule.hiyear)
    envvar, compat = stringzone(lines)
    version = b"2" if compat < 2013 else b"3"
    do_extend = compat < 0
    if do_extend:
        min_year -= YEARS_OF_OBSERVATIONS
        max_year += YEARS_OF_OBSERVATIONS
    max_year0 = max_year

    for i, zone in enumerate(lines):
        save = 0
        usestart = i > 0
        useuntil = i < len(lines) - 1
        stdoff = zone.stdoff
        startoff = stdoff
        startbuf = ""
        if not zone.rules:
            save = zone.save
            startbuf = doabbr(zone, None, zone.isdst, save, False)
            type = types.add(zone.stdoff + save, startbuf, zone.isdst)
            if usestart:
                attypes.append([starttime, False, type])
                if nontzlimtime < starttime:
                    nontzlimtime, nontzlimtype = starttime, type
                usestart = False
            else:
                defaulttype = type
        else:
            year = min_year
            try_next_year = True
            while try_next_year:
                if useuntil and year > zone.untilrule.hiyear:
                    break
                try_next_year = False
                next_year = max_year
                # The rules to do in the year, and when each applies in it, and the earliest year after it in which
                # one applies.
                for rule in zone.rules:
                    if year < rule.hiyear:
                        candidate = max(year + 1, rule.loyear)
                        if candidate <= next_year:
                            next_year = candidate
                            try_next_year = True
                    rule.todo = rule.loyear <= year <= rule.hiyear
                    if rule.todo:
                        rule.temp = rpytime(rule, year)
                        rule.todo = rule.temp < (1 << 31) or year <= max_year0
                while True:
                    if useuntil:
                        # The until time as universal time, by the current offset and saving.
                        untiltime = zone.untiltime
                        if not zone.untilrule.todisut:
                            untiltime -= stdoff
                        if not zone.untilrule.todisstd:
                            untiltime -= save
                    # The rule to do that applies earliest in the year.
                    k = None
                    ktime = 0
                    for rule in zone.rules:
                        if not rule.todo:
                            continue
                        offset = 0 if rule.todisut else stdoff
                        if not rule.todisstd:
                            offset += save
                        jtime = rule.temp - offset
                        assert k is None or jtime != ktime, "two rules for same instant"
                        if k is None or jtime < ktime:
                            k, ktime = rule, jtime
                    if k is None:
                        break
                    rule = k
                    rule.todo = False
                    if useuntil and ktime >= untiltime:
                        if not startbuf and zone.stdoff + rule.save == startoff:
                            startbuf = doabbr(zone, rule.abbrvar, rule.isdst, rule.save, False)
                        break
                    save = rule.save
                    if usestart and ktime == starttime:
                        usestart = False
                    if usestart:
                        if ktime < starttime:
                            startoff = zone.stdoff + save
                            startbuf = doabbr(zone, rule.abbrvar, rule.isdst, rule.save, False)
                            continue
                        if not startbuf and startoff == zone.stdoff + save:
                            startbuf = doabbr(zone, rule.abbrvar, rule.isdst, rule.save, False)
                    ab = doabbr(zone, rule.abbrvar, rule.isdst, rule.save, False)
                    type = types.add(zone.stdoff + rule.save, ab, rule.isdst)
                    if defaulttype < 0 and not rule.isdst:
                        defaulttype = type
                    attypes.append([ktime, False, type])
                    if nontzlimtime < ktime and (useuntil or rule.hiyear != ZIC_MAX):
                        nontzlimtime, nontzlimtype = ktime, type
                year = next_year
        if usestart:
            isdst = startoff != zone.stdoff
            if not startbuf and zone.format:
                startbuf = doabbr(zone, DISABLE_PERCENT_S, isdst, save, False)
            assert startbuf, "can't determine time zone abbreviation to use just after until time"
            type = types.add(startoff, startbuf, isdst)
            if defaulttype < 0 and not isdst:
                defaulttype = type
            attypes.append([starttime, False, type])
        # The start of the next line, as universal time.
        if useuntil:
            starttime = zone.untiltime
            if not zone.untilrule.todisstd:
                starttime -= save
            if not zone.untilrule.todisut:
                starttime -= stdoff
    if defaulttype < 0:
        defaulttype = 0
    if not do_extend:
        # Without the trailing transitions that the TZ string gives, from the earliest that it governs.
        tzstarttime = min((at for at, _, _ in attypes if nontzlimtime < at), default=nontzlimtime)
        attypes = [[at, at == tzstarttime and (nontzlimtype != type or "," in envvar), type]
                   for at, _, type in attypes if at <= tzstarttime]
    else:
        # The data runs on through the years past the rules', and says so with a transition at their end if none is
        # near it.
        rule = Rule()
        lastat = max(attypes, key=lambda attype: attype[0])
        if lastat[0] < rpytime(rule, max_year - 1):
            attypes.append([rpytime(rule, max_year + 1), True, lastat[2]])
    return writezone(types, attypes, envvar, version, defaulttype)


def writezone(types, attypes, envvar, version, defaulttype):
    """Returns the TZif file of a zone's types and transitions: a version 1 block of one type, which a slim file
    leaves empty, then the 64-bit data and the TZ string."""
    utoffs = types.utoffs
    attypes.sort(key=lambda attype: attype[0])
    # Without the transitions whose local time is not later than their predecessor's, and those to the same
    # timekeeping.
    kept = []
    for attype in attypes:
        if kept:
            type_2 = 0 if len(kept) == 1 else kept[-2][2]
            if attype[0] + utoffs[kept[-1][2]] <= kept[-1][0] + utoffs[type_2]:
                if attype[2] == type_2:
                    kept.pop()
                else:
                    kept[-1][2] = attype[2]
                continue
        if (not kept or attype[1] or utoffs[kept[-1][2]] != utoffs[attype[2]]
                or types.isdsts[kept[-1][2]] != types.isdsts[attype[2]]
                or types.desigidx[kept[-1][2]] != types.desigidx[attype[2]]):
            kept.append(attype)
    ats = [at for at, _, _ in kept]
    used = [type for _, _, type in kept]

    def header(timecnt, typecnt, charcnt):
        return b"TZif" + version + bytes(15) + struct.pack(">6l", 0, 0, 0, timecnt, typecnt, charcnt)

    out = header(0, 1, 1) + struct.pack(">lBBB", 0, 0, 0, 0)
    # The types that the data uses, in order, with the default type first in the place of the first that it uses.
    omitted = [True] * len(utoffs)
    omitted[defaulttype] = False
    for type in used:
        omitted[type] = False
    old0 = omitted.index(False)

    def swapped(i):
        return defaulttype if i == old0 else old0 if i == defaulttype else i

    typemap = {}
    for i in range(old0, len(utoffs)):
        if not omitted[i]:
            typemap[swapped(i)] = len(typemap)
    chars = bytearray()
    for i in range(old0, len(utoffs)):
        if not omitted[i]:
            addabbr(chars, types.abbr(i))
    indmap = {}
    for i in range(old0, len(utoffs)):
        if not omitted[i] and types.desigidx[i] not in indmap:
            indmap[types.desigidx[i]] = addabbr(chars, types.abbr(i))
    out += header(len(ats), len(typemap), len(chars))
    out += b"".join(struct.pack(">q", at) for at in ats)
    out += bytes(typemap[type] for type in used)
    for i in range(old0, len(utoffs)):
        h = swapped(i)
        if not omitted[h]:
            out += struct.pack(">lBB", utoffs[h], types.isdsts[h], indmap[types.desigidx[h]])
    out += bytes(chars)
    return out + b"\n" + envvar.encode("ascii") + b"\n"


def compile_zones(names):
    """Returns the TZif file of each of the database's zones, by name, as its zic compiles them: slim files, which hold
    the 64-bit data and the TZ string that holds past it, without the 32-bit data that RFC 9636 calls version 1's."""
    files = {}
    for lines in read_rules_and_zones():
        if lines[0].name in names:
            files[lines[0].name] = outzone(lines)
    return files


# ----------------------------------------------------------------------------------------------------------------------
# Names

def cldr_names():
    """Returns the primary identifiers that CLDR gives the zones, and the zone of each of their names, by name. UTC and
    the names of GMT are UTC, and Etc/Unknown is no zone."""
    text = open(os.path.join(cldr.CLDR, "common", "bcp47", "timezone.xml"), encoding="utf-8").read()
    types = {}
    for attributes in re.findall(r"<type ([^>]*?)/?>", text):
        types_fields = dict(re.findall(r'(\w+)="([^"]*)"', attributes))
        if "alias" in types_fields and types_fields["name"] != "unk":
            types[types_fields["name"]] = types_fields
    primary = {}
    for key, fields in types.items():
        if fields.get("deprecated") != "true":
            name = fields.get("iana") or fields["alias"].split()[0]
            primary[key] = "UTC" if key in ("utc", "gmt") else name
    names = {}
    for key, fields in types.items():
        target = primary.get(key) or primary.get(fields.get("preferred"))
        if target is None:
            continue
        for alias in fields["alias"].split() + [target]:
            names[alias] = target
    return sorted(set(primary.values())), names


def zone_names(zones, links):
    """Returns the primary identifiers, sorted, and the primary identifier of each name of a zone. A name of the
    database that CLDR does not have is a zone of its own if it is one in the database, and else a name of its
    target's zone."""
    primaries, names = cldr_names()
    primaries = set(primaries)
    for name in zones:
        if name not in names:
            print("time zones: %s is not in CLDR, and is a zone of its own" % name)
            primaries.add(name)
            names[name] = name
    for name, target in links.items():
        if name not in names:
            while target in links:
                target = links[target]
            names[name] = names[target]
    return sorted(primaries), names


def database_zone(name, names, zones, links):
    """Returns the zone of the database that gives the offsets of a primary identifier: the zone of its name, or of one
    of its other names, through the links."""
    candidates = [name] + sorted(n for n, p in names.items() if p == name and n != name)
    for candidate in candidates:
        while candidate in links:
            candidate = links[candidate]
        if candidate in zones:
            return candidate
    raise SystemExit("time zones: no zone of the database gives the offsets of %s" % name)


# ----------------------------------------------------------------------------------------------------------------------
# Output

HEADER = """
// The time zones (pr/time_zone.h): their names, and the TZif file of the zone of the IANA Time Zone Database that
// gives each one's offsets.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A name of a zone: the offset of its text in kTimeZoneText, its size, and its zone. The names are sorted by their
// ASCII lowercase, which a name is matched in.
struct TimeZoneName {
    uint16_t offset;
    uint8_t size;
    uint16_t zone;
};

// The text of the names, one after another, and the names.
extern const char kTimeZoneText[];
constexpr uint32_t kTimeZoneNameCount = %(names)d;
extern const TimeZoneName kTimeZoneNames[kTimeZoneNameCount];

// The zones by PrTimeZone, UTC's among them: the name of each zone's primary identifier, an index into kTimeZoneNames.
constexpr uint32_t kTimeZoneCount = %(zones)d;
extern const uint16_t kTimeZonePrimaryNames[kTimeZoneCount];

// The TZif files (RFC 9636) of the zones of the database that give the zones' offsets, one after another, and the
// offset and size of each zone's, which zones that keep the same offsets share.
struct TimeZoneTzifSpan {
    uint32_t offset;
    uint32_t size;
};
constexpr uint32_t kTimeZoneTzifSize = %(tzif)d;
extern const uint8_t kTimeZoneTzif[kTimeZoneTzifSize];
extern const TimeZoneTzifSpan kTimeZoneTzifSpans[kTimeZoneCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def constant(name):
    """Returns the name of a zone's value, as PrTimeZone_America_New_York for America/New_York and
    PrTimeZone_Etc_GmtMinus14 for Etc/GMT-14."""
    text = re.sub(r"GMT([+-])", lambda m: "Gmt" + ("Plus" if m.group(1) == "+" else "Minus"), name)
    return "PrTimeZone_" + re.sub(r"[/-]", "_", text)


ZONES_HEADER = """
// The values of the time zones (pr/time_zone.h), by their primary identifiers, as PrTimeZone_America_New_York names
// America/New_York. A value is the zone's index among the zones' primary identifiers, sorted, which a release of the
// database that adds or removes a zone changes.

#pragma once

#include "pr/time_zone.h"

PR_ASSUME_NONNULL_BEGIN

// The zones.
enum {
%(members)s};

PR_ASSUME_NONNULL_END
"""


def zones_header(primaries):
    names = [constant(p) for p in primaries]
    assert len(set(names)) == len(names), "two zones have one value's name"
    assert all(re.match(r"^\w+$", n) for n in names)
    members = "".join("    %s = %d,\n" % (n, i) for i, n in enumerate(names))
    return [generated(), ZONES_HEADER % {"members": members}]


WINDOWS_HEADER = """
// The time zones that Windows's zones keep (prAppTimeZone), as CLDR maps them: by the zone's key name in the registry
// and the territory, a region subtag, or 001 for any territory that the map does not name.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A Windows zone in a territory, and the primary identifier of the time zone that it keeps.
struct Win32TimeZone {
    const char* key;
    char territory[4];
    const char* zone;
};

// The zones, sorted by their key names, then their territories.
constexpr uint32_t kWin32TimeZoneCount = %(count)d;
extern const Win32TimeZone kWin32TimeZones[kWin32TimeZoneCount];

} // namespace pr_impl

PR_ASSUME_NONNULL_END
"""


def windows_files(names):
    """Returns the files of Windows's zones: each zone of CLDR's map in a territory, other than ZZ, with the zone of the
    first name that CLDR gives it."""
    text = open(os.path.join(cldr.SUPPLEMENTAL, "windowsZones.xml"), encoding="utf-8").read()
    rows = []
    for key, territory, types in re.findall(r'<mapZone other="([^"]+)" territory="([^"]+)" type="([^"]+)"', text):
        if territory == "ZZ":
            continue
        name = types.split()[0]
        assert name in names, name
        rows.append((key, territory, names[name]))
    rows.sort()
    header = [generated(), WINDOWS_HEADER % {"count": len(rows)}]
    source = [generated(), '\n#include "app/backends/win32/src/app_win32_time_zones.h"\n',
              "\nnamespace pr_impl {\n\nconst Win32TimeZone kWin32TimeZones[] = {\n"]
    source += ['    {"%s", "%s", "%s"},\n' % row for row in rows]
    source.append("};\n\n} // namespace pr_impl\n")
    return header, source


def main():
    zones, links = read_database()
    primaries, names = zone_names(zones, links)
    ordered = sorted(names, key=lambda n: n.lower())
    assert len({n.lower() for n in ordered}) == len(ordered), "two names differ only in case"
    text = ""
    name_rows = []
    name_index = {}
    zone_index = {p: i for i, p in enumerate(primaries)}
    for i, name in enumerate(ordered):
        name_index[name] = i
        name_rows.append("    {%d, %d, %d},\n" % (len(text), len(name), zone_index[names[name]]))
        text += name
    assert len(text) < 1 << 16

    # The TZif file of each zone of the database that gives a zone's offsets, once each.
    files = compile_zones(zones)
    tzif = b""
    spans = {}
    rows = []
    for primary in primaries:
        source = database_zone(primary, names, zones, links)
        if source not in spans:
            spans[source] = (len(tzif), len(files[source]))
            tzif += files[source]
        rows.append("{%d, %d}" % spans[source])

    header = [generated(), HEADER % {"names": len(ordered), "zones": len(primaries), "tzif": len(tzif)}]
    out = [generated(), '\n#include "date_time/src/time_zone_data.h"\n\nnamespace pr_impl {\n']
    out.append("\nconst char kTimeZoneText[] =\n")
    for start in range(0, len(text), 100):
        out.append('    "%s"\n' % text[start:start + 100])
    out.append("    ;\n\nconst TimeZoneName kTimeZoneNames[] = {\n")
    out += name_rows
    out.append("};\n")
    out.append(gen_common.table("extern const uint16_t kTimeZonePrimaryNames[kTimeZoneCount]",
                                ["%d" % name_index[p] for p in primaries], 12))
    out.append("\n} // namespace pr_impl\n")
    tzif_out = [generated(), '\n#include "date_time/src/time_zone_data.h"\n\nnamespace pr_impl {\n',
                gen_common.table("const uint8_t kTimeZoneTzif[kTimeZoneTzifSize]", ["%d" % b for b in tzif], 24),
                gen_common.table("const TimeZoneTzifSpan kTimeZoneTzifSpans[kTimeZoneCount]", rows, 6),
                "\n} // namespace pr_impl\n"]
    gen_common.write(os.path.join(DATE_TIME, "src", "time_zone_data.h"), header)
    gen_common.write(os.path.join(DATE_TIME, "src", "time_zone_data.cpp"), out)
    gen_common.write(os.path.join(DATE_TIME, "src", "time_zone_tzif_data.cpp"), tzif_out)
    gen_common.write(os.path.join(DATE_TIME, "include", "pr", "time_zones.h"), zones_header(primaries))
    windows_header, windows_source = windows_files(names)
    gen_common.write(os.path.join(WINDOWS, "src", "app_win32_time_zones.h"), windows_header)
    gen_common.write(os.path.join(WINDOWS, "src", "app_win32_time_zones.cpp"), windows_source)
    print("time zones: %d zones of %d names, %d bytes of TZif" % (len(primaries), len(ordered), len(tzif)))


if __name__ == "__main__":
    main()
