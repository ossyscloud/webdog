/*
 * Copyright 2026 The OSSys authors
 *
 * This file is part of NetSurf, http://www.netsurf-browser.org/
 *
 * NetSurf is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; version 2 of the License.
 *
 * NetSurf is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * \file
 * ICU's default time zone for Intl (intl.c), from TZ's POSIX rule, so that Intl's local times are those of
 * the C library's, and so of Date's (OSSys has no zone files: TZ is a rule such as
 * "GMT0BST,M3.5.0/1,M10.5.0"). The zone is named as intl.c chose (the first zone of OSSys's own table with the
 * same rule), which is what resolvedOptions().timeZone says, and what ICU looks up its zone's names by.
 */

#include <unicode/rbtz.h>
#include <unicode/tzrule.h>
#include <unicode/dtrule.h>
#include <unicode/timezone.h>
#include <unicode/simpletz.h>
#include <unicode/unistr.h>
#include <cstdlib>
#include <cstring>

using namespace icu;

namespace {

/* A zone's name, POSIX's form: letters, or anything in <>. */
bool name(const char *&p, UnicodeString &out)
{
	const char *s = p;
	if (*p == '<') {
		const char *e = std::strchr(p, '>');
		if (e == nullptr) return false;
		out = UnicodeString(p + 1, (int32_t)(e - p - 1), US_INV);
		p = e + 1;
		return true;
	}
	while ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) p++;
	if (p - s < 3) return false;
	out = UnicodeString(s, (int32_t)(p - s), US_INV);
	return true;
}

/* [+-]hh[:mm[:ss]] as seconds. */
bool clock(const char *&p, long &secs)
{
	int sign = 1;
	if (*p == '+' || *p == '-') { if (*p == '-') sign = -1; p++; }
	if (*p < '0' || *p > '9') return false;
	char *e;
	long h = std::strtol(p, &e, 10), m = 0, s = 0;
	p = e;
	if (*p == ':') { m = std::strtol(p + 1, &e, 10); p = e; if (*p == ':') { s = std::strtol(p + 1, &e, 10); p = e; } }
	secs = sign * (h * 3600 + m * 60 + s);
	return true;
}

/* ",Mm.w.d[/time]" as a rule of ICU's (wall time; a time past 24 hours, or before 0, as POSIX allows, kept). */
DateTimeRule *when(const char *&p)
{
	if (*p != ',' || p[1] != 'M') return nullptr;
	p += 2;
	char *e;
	long m = std::strtol(p, &e, 10);
	if (*e != '.') return nullptr;
	long w = std::strtol(e + 1, &e, 10);
	if (*e != '.') return nullptr;
	long d = std::strtol(e + 1, &e, 10);
	p = e;
	long t = 2 * 3600;
	if (*p == '/' && (p++, !clock(p, t))) return nullptr;
	if (m < 1 || m > 12 || w < 1 || w > 5 || d < 0 || d > 6) return nullptr;
	return new DateTimeRule((int32_t)(m - 1), w == 5 ? -1 : (int32_t)w, (int32_t)(d + 1), (int32_t)(t * 1000), DateTimeRule::WALL_TIME);
}

TimeZone *from_rule(const char *rule, const UnicodeString &id)
{
	const char *p = rule;
	UnicodeString std_name, dst_name;
	long std_off, dst_off;
	if (!name(p, std_name) || !clock(p, std_off)) return nullptr;
	int32_t raw = (int32_t)(-std_off * 1000);
	if (*p == '\0') return new SimpleTimeZone(raw, id);
	if (!name(p, dst_name)) return nullptr;
	dst_off = std_off - 3600;
	if (*p != ',' && *p != '\0' && !clock(p, dst_off)) return nullptr;
	const char *rules = *p == '\0' ? ",M3.2.0,M11.1.0" : p;
	DateTimeRule *start = when(rules);
	DateTimeRule *end = start ? when(rules) : nullptr;
	if (start == nullptr || end == nullptr || *rules != '\0') { delete start; delete end; return nullptr; }
	int32_t save = (int32_t)((std_off - dst_off) * 1000);
	UErrorCode e = U_ZERO_ERROR;
	RuleBasedTimeZone *z = new RuleBasedTimeZone(id, new InitialTimeZoneRule(std_name, raw, 0));
	z->addTransitionRule(new AnnualTimeZoneRule(dst_name, raw, save, start, 1900, AnnualTimeZoneRule::MAX_YEAR), e);
	z->addTransitionRule(new AnnualTimeZoneRule(std_name, raw, 0, end, 1900, AnnualTimeZoneRule::MAX_YEAR), e);
	z->complete(e);
	if (U_FAILURE(e)) { delete z; return nullptr; }
	return z;
}

} // namespace

/* Sets ICU's default zone from the rule, named id; failing that, ICU's own zone of that name. */
extern "C" int ossys_intl_zone(const char *rule, const char *id)
{
	UnicodeString uid(id, -1, US_INV);
	TimeZone *z = from_rule(rule, uid);
	if (z == nullptr) z = TimeZone::createTimeZone(uid);
	TimeZone::adoptDefault(z);
	return 0;
}
