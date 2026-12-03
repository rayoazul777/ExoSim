#!/usr/bin/env python3
"""
Fetches ExoSim's real data from four public sources (no API keys needed)
and writes JSON files next to this script:

  exoplanets.json     NASA Exoplanet Archive, `ps` table (TAP)
  stellar_hosts.json  NASA Exoplanet Archive, `stellarhosts` table (TAP)
  dwarf_planets.json  NASA/JPL Small-Body Database API
  star_catalog.json   Hipparcos catalogue via NASA HEASARC (TAP), else CDS VizieR
  double_stars.json   Washington Double Star catalog via NASA HEASARC (TAP), else CDS VizieR

Any source that fails is skipped with a warning; ExoSim disables only the
feature that file feeds. See docs/DATA_SOURCES.md for citations and terms.

Usage:
    python fetch_exoplanets.py [--limit N] [--star-vmag-limit M]
                               [--skip-dwarf-planets] [--skip-star-catalog]
                               [--skip-double-stars]

Tip: `pip install certifi` fixes TLS verification failures against
VizieR on some Windows Python installs (used automatically when present).
"""

import argparse
import csv
import io
import json
import ssl
import sys
import urllib.error
import urllib.parse
import urllib.request

TAP_BASE = "https://exoplanetarchive.ipac.caltech.edu/TAP/sync"

# `ps` = Planetary Systems table. default_flag=1 keeps just the one
# "best" parameter set per planet instead of every historical entry.
COLUMNS = [
    "pl_name", "hostname",
    "pl_orbper", "pl_orbsmax", "pl_orbeccen", "pl_orbincl", "pl_orblper",
    "pl_tranmid",    # mid-transit time (BJD) - fixes WHERE a transiting planet is on its orbit
    "pl_orbtper",    # time of periastron (BJD) - same, for radial-velocity planets
    "pl_bmassj", "pl_radj",
    "pl_dens",       # bulk density, g/cm^3 - much more diagnostic of composition than radius alone
    "pl_eqt",        # equilibrium temperature, K - informs whether an atmosphere could survive
    "pl_insol",      # insolation flux, relative to Earth
    "st_mass", "st_rad", "st_teff", "st_spectype",
    "sy_snum",       # number of stars in the system - flags binaries/multiples
    "sy_dist", "sy_plx", "ra", "dec",
    "glat", "glon",  # galactic coordinates - used to orient the background skybox per system
]

# `stellarhosts` carries stellar parameters per star, including
# gravitationally-bound companion stars that don't host any known planet
# themselves. It does NOT include a physical/angular separation column -
# that data mostly lives in individual discovery papers, not a queryable
# bulk field - so this only gives us real per-star temperature/mass/radius
# where measured; companion *position* has to stay schematic in the app.
# sy_dist: the `ps` default parameter set sometimes has no distance (e.g.
# TRAPPIST-1), while another reference in `stellarhosts` does - the Milky
# Way map falls back to it.
STELLARHOSTS_COLUMNS = ["hostname", "st_teff", "st_rad", "st_mass", "st_spectype", "sy_snum", "sy_dist"]

# NASA/JPL's own Small-Body DataBase API (ssd-api.jpl.nasa.gov) - a
# DIFFERENT, official NASA data source from the Exoplanet Archive above.
# No key needed. Used here to pull REAL orbital + physical data for our
# Solar System's 5 IAU-recognized dwarf planets, rather than hand-typed
# constants. Docs: https://ssd-api.jpl.nasa.gov/doc/sbdb.html
SBDB_BASE = "https://ssd-api.jpl.nasa.gov/sbdb.api"
DWARF_PLANET_NAMES = ["Ceres", "Pluto", "Eris", "Haumea", "Makemake"]

# CDS's VizieR TAP service (Strasbourg astronomical data center) - a
# THIRD distinct data source, different from both NASA services above.
# Used to pull the real Hipparcos star catalog (ESA mission, table
# I/239/hip_main) for the skybox's starfield, replacing the earlier
# purely-stylized hash-noise stars with real measured positions.
# No key needed. Docs: https://tapvizier.cds.unistra.fr/adql/
VIZIER_TAP_BASE = "https://tapvizier.cds.unistra.fr/TAPVizieR/tap/sync"
# Fallback for both star catalogs when VizieR (Strasbourg) is down or
# unreachable: NASA's HEASARC hosts the same Hipparcos and WDS tables.
HEASARC_TAP_BASE = "https://heasarc.gsfc.nasa.gov/xamin/vo/tap/sync"
# Vmag <= 6.5 is the traditional naked-eye visibility limit - about 9,000
# stars, a well-understood scope match for "the visible night sky" rather
# than the full ~118,000-star catalog (which goes much fainter than any
# eye could see, and would be gratuitous data volume for a background).
STAR_CATALOG_VMAG_LIMIT = 6.5


def build_query(limit: int | None) -> str:
    cols = ",".join(COLUMNS)
    query = f"SELECT {cols} FROM ps WHERE default_flag=1"
    if limit:
        query = f"SELECT TOP {limit} {cols} FROM ps WHERE default_flag=1"
    return query


def build_host_distances_query() -> str:
    # pscomppars ("composite parameters") merges values across references,
    # so it has a distance or parallax for hosts whose default `ps` row and
    # every `stellarhosts` row leave sy_dist empty (e.g. TRAPPIST-1).
    return "SELECT DISTINCT hostname, sy_dist, sy_plx FROM pscomppars"


def build_stellarhosts_query(limit: int | None) -> str:
    cols = ",".join(STELLARHOSTS_COLUMNS)
    query = f"SELECT {cols} FROM stellarhosts"
    if limit:
        query = f"SELECT TOP {limit} {cols} FROM stellarhosts"
    return query


def run_query(query: str, timeout: int = 60):
    params = {"query": query, "format": "json"}
    url = f"{TAP_BASE}?{urllib.parse.urlencode(params)}"
    print(f"Requesting: {url}")

    with urllib.request.urlopen(url, timeout=timeout) as resp:
        if resp.status != 200:
            raise RuntimeError(f"TAP request failed: HTTP {resp.status}")
        return json.loads(resp.read().decode("utf-8"))


def _to_float(x):
    try:
        return float(x)
    except (TypeError, ValueError):
        return None


def _with_retries(fn, label, tries=3, waits=(10, 30)):
    """
    Calls fn() and retries on failures that are usually temporary on the
    server's side - HTTP 5xx, timeouts, refused or dropped connections -
    waiting 10 s then 30 s. Other errors (HTTP 4xx, bad data) raise at once.
    """
    import time
    for attempt in range(tries):
        try:
            return fn()
        except urllib.error.HTTPError as e:
            if e.code < 500 or attempt == tries - 1:
                raise
            why = f"HTTP {e.code}"
        except (urllib.error.URLError, TimeoutError, ConnectionError, OSError) as e:
            if "CERTIFICATE_VERIFY_FAILED" in str(e) or attempt == tries - 1:
                raise
            why = str(getattr(e, "reason", e))
        wait = waits[min(attempt, len(waits) - 1)]
        print(f"  {label}: {why} - retrying in {wait} s ({attempt + 2}/{tries})", file=sys.stderr)
        time.sleep(wait)


def fetch_dwarf_planets():
    """
    Queries NASA/JPL's SBDB API (a separate, official NASA data source from
    the Exoplanet Archive) for each of the 5 IAU-recognized dwarf planets,
    returning a list of records shaped to match what Dataset::LoadDwarfPlanets
    expects on the C++ side: real orbital elements (a, e, i, argument of
    periapsis, longitude of ascending node, period) plus diameter and GM
    (standard gravitational parameter) where SBDB has them measured.
    """
    results = []
    for name in DWARF_PLANET_NAMES:
        url = f"{SBDB_BASE}?{urllib.parse.urlencode({'sstr': name, 'phys-par': '1'})}"
        print(f"Requesting: {url}")
        def _get(u=url):
            with urllib.request.urlopen(u, timeout=30) as resp:
                return json.loads(resp.read().decode("utf-8"))
        try:
            data = _with_retries(_get, f"SBDB {name}")
        except Exception as e:
            print(f"  WARNING: couldn't fetch {name} from SBDB: {e}", file=sys.stderr)
            continue

        if "object" not in data or "orbit" not in data:
            print(f"  WARNING: unexpected SBDB response for {name}, skipping", file=sys.stderr)
            continue

        elements = {el["name"]: el.get("value") for el in data["orbit"].get("elements", [])}
        phys = {p["name"]: p.get("value") for p in data.get("phys_par", [])}

        results.append({
            "pl_name": name,  # plain query name, not SBDB's numbered "134340 Pluto" style fullname
            "hostname": "Sun",
            "pl_orbsmax": _to_float(elements.get("a")),
            "pl_orbeccen": _to_float(elements.get("e")),
            "pl_orbincl": _to_float(elements.get("i")),
            "pl_orblper": _to_float(elements.get("w")),
            "pl_orbper": _to_float(elements.get("per")),
            "long_asc_node": _to_float(elements.get("om")),
            "mean_anomaly_deg": _to_float(elements.get("ma")),
            "epoch_jd": _to_float(data["orbit"].get("epoch")),
            "diameter_km": _to_float(phys.get("diameter")),
            "gm": _to_float(phys.get("GM")),
            "source": "NASA/JPL SBDB",
        })
    return results


def _https_context():
    """
    Preferred TLS setup: use certifi's CA bundle when it's installed - the
    proper fix for Windows Python installs whose local trust store can't
    verify some servers (e.g. VizieR). `pip install certifi` enables it.
    Falls back to the system default context otherwise.
    """
    try:
        import certifi  # optional dependency
        return ssl.create_default_context(cafile=certifi.where())
    except ImportError:
        return ssl.create_default_context()


def _vizier_csv_rows(adql, label, timeout=120, base=VIZIER_TAP_BASE, fmt="CSV", service="VizieR"):
    """
    Runs one ADQL query against CDS VizieR's TAP service and returns parsed
    CSV rows (header first), or [] on failure. Certificate handling, in order:
    certifi bundle if installed -> system store -> ONE retry without
    verification, only after a genuine CERTIFICATE_VERIFY_FAILED, only for
    this public, non-sensitive astronomical data - and always logged.
    """
    params = {"REQUEST": "doQuery", "LANG": "ADQL", "FORMAT": fmt, "MAXREC": "1000000", "QUERY": adql}
    url = f"{base}?{urllib.parse.urlencode(params)}"
    print(f"Requesting: {url}")

    def _get(ctx):
        with urllib.request.urlopen(url, timeout=timeout, context=ctx) as resp:
            if resp.status != 200:
                raise RuntimeError(f"{service} TAP request failed: HTTP {resp.status}")
            return resp.read().decode("utf-8", errors="replace")

    try:
        text = _with_retries(lambda: _get(_https_context()), label, tries=2, waits=(30,))
    except urllib.error.URLError as e:
        is_cert_error = isinstance(getattr(e, "reason", None), ssl.SSLCertVerificationError) \
            or "CERTIFICATE_VERIFY_FAILED" in str(e)
        if not is_cert_error:
            print(f"WARNING: couldn't fetch {label} ({e}).", file=sys.stderr)
            return []
        print(f"WARNING: TLS certificate verification failed for {service} ({e}) - retrying this "
              f"one public-data request without verification. For the proper fix, run "
              f"`pip install certifi` (this script uses it automatically when present).",
              file=sys.stderr)
        insecure = ssl.create_default_context()
        insecure.check_hostname = False
        insecure.verify_mode = ssl.CERT_NONE
        try:
            text = _get(insecure)
        except Exception as e2:
            print(f"WARNING: retry for {label} also failed ({e2}).", file=sys.stderr)
            return []
    except Exception as e:
        print(f"WARNING: couldn't fetch {label} ({e}).", file=sys.stderr)
        return []

    rows = [r for r in csv.reader(io.StringIO(text)) if r and not r[0].startswith("#")]
    if len(rows) < 2:
        print(f"WARNING: {label} response had no data rows. First 300 chars of response:\n{text[:300]}",
              file=sys.stderr)
        return []
    return rows


def _col(header, *names):
    for n in names:
        if n in header:
            return header.index(n)
    return None


def _norm_header(row):
    return [h.strip().lstrip("_").upper() for h in row]


LAST_STAR_SOURCE = "CDS VizieR TAP"  # which service the last star-catalog query was answered by


def _first_source(*fetchers):
    """Returns the rows from the first fetcher that produces any."""
    global LAST_STAR_SOURCE
    for fetch in fetchers:
        LAST_STAR_SOURCE = "CDS VizieR TAP"  # _heasarc_csv_rows overrides this when it answers
        rows = fetch()
        if rows:
            return rows
    return []
# Source order for the two star catalogs: NASA HEASARC first (it has been
# the more reachable server, and its Hipparcos copy is identical), CDS
# VizieR as the fallback. --prefer-vizier flips it (VizieR's WDS positions
# are arcsecond-precise for every row; HEASARC's copy is 1' for most).
PREFER_VIZIER = False
SKIP_VIZIER = False  # --skip-vizier: never try VizieR


def _decode_binary_votable(stream_b64, fields, binary2):
    """
    Decodes a VOTable BINARY / BINARY2 stream (IVOA VOTable 1.3, sec. 5.4-5.5):
    rows of big-endian fields; arrays with arraysize "*" (or "N*") carry an
    int32 element count first; BINARY2 rows start with a null-flag bitmask.
    `fields` is a list of (datatype, arraysize). Returns rows of strings.
    """
    import base64
    import struct
    sizes = {"boolean": 1, "bit": 1, "unsignedByte": 1, "short": 2, "int": 4, "long": 8, "char": 1,
             "unicodeChar": 2, "float": 4, "double": 8, "floatComplex": 8, "doubleComplex": 16}
    fmts = {"unsignedByte": ">B", "short": ">h", "int": ">i", "long": ">q", "float": ">f", "double": ">d"}
    data = base64.b64decode("".join(stream_b64.split()))
    pos, out, n = 0, [], len(fields)
    while pos < len(data):
        nulls = set()
        if binary2:
            nbytes = (n + 7) // 8
            mask = data[pos:pos + nbytes]
            pos += nbytes
            nulls = {i for i in range(n) if mask[i // 8] & (0x80 >> (i % 8))}
        row = []
        for i, (dtype, arraysize) in enumerate(fields):
            size = sizes.get(dtype)
            if size is None:
                raise ValueError(f"unsupported VOTable datatype {dtype}")
            if arraysize is None or arraysize == "":
                count = 1
            elif arraysize.endswith("*"):
                count = struct.unpack(">i", data[pos:pos + 4])[0]
                pos += 4
            else:
                count = 1
                for dim in arraysize.split("x"):
                    count *= int(dim)
            raw = data[pos:pos + size * count]
            pos += size * count
            if i in nulls:
                row.append("")
            elif dtype == "char":
                row.append(raw.split(b"\0", 1)[0].decode("ascii", errors="replace").strip())
            elif dtype == "unicodeChar":
                row.append(raw.decode("utf-16-be", errors="replace").split("\0", 1)[0].strip())
            elif dtype in fmts and count == 1:
                v = struct.unpack(fmts[dtype], raw)[0]
                row.append("" if isinstance(v, float) and v != v else repr(v))
            elif dtype == "boolean":
                row.append(raw[:1].decode("ascii", errors="replace"))
            else:
                row.append("")  # arrays of numbers: not needed here
        out.append(row)
    return out


def _votable_rows(text):
    """
    Parses a VOTable (TAP's native XML reply) into [header, row, ...]:
    TABLEDATA, BINARY or BINARY2 encodings. Returns (rows, None) on success
    or ([], error message) if the server reported an error
    (INFO name="QUERY_STATUS" value="ERROR") or the reply can't be read.
    """
    import xml.etree.ElementTree as ET
    try:
        root = ET.fromstring(text)
    except ET.ParseError as e:
        return [], f"unreadable XML reply ({e})"
    def local(tag):
        return tag.rsplit("}", 1)[-1]
    for el in root.iter():
        if local(el.tag) == "INFO" and el.get("name") == "QUERY_STATUS" and el.get("value") == "ERROR":
            return [], (el.text or "").strip() or "server reported an error"
    field_els = [el for el in root.iter() if local(el.tag) == "FIELD"]
    rows = [[el.get("name", "") for el in field_els]]
    for tr in root.iter():
        if local(tr.tag) == "TR":
            rows.append([(td.text or "").strip() for td in tr if local(td.tag) == "TD"])
    if len(rows) < 2:
        for el in root.iter():
            if local(el.tag) in ("BINARY", "BINARY2"):
                stream = next((c for c in el.iter() if local(c.tag) == "STREAM"), None)
                if stream is None or not (stream.text or "").strip():
                    return [], "binary VOTable without an inline data stream"
                if stream.get("encoding", "base64") != "base64":
                    return [], f"unsupported stream encoding {stream.get('encoding')}"
                try:
                    rows += _decode_binary_votable(stream.text, [(f.get("datatype"), f.get("arraysize")) for f in field_els],
                                                   local(el.tag) == "BINARY2")
                except (ValueError, IndexError) as e:
                    return [], f"couldn't decode the binary VOTable ({e})"
                break
    if len(rows) < 2:
        return [], "reply had no data rows"
    return rows, None


def _heasarc_csv_rows(adql, label, timeout=180):
    """
    The same query against NASA HEASARC's TAP service. Asks for CSV, and
    also understands VOTable XML (TAP's default), which some servers send
    regardless of the FORMAT requested.
    """
    global LAST_STAR_SOURCE
    print(f"Asking NASA HEASARC for {label}...")
    # TAP servers differ in which output formats they accept. HEASARC
    # answers "votable" with a binary VOTable (decoded above) and rejects
    # CSV; the others are fallbacks for other servers.
    for fmt in ("votable", "votable/td", "text/csv"):
        params = {"REQUEST": "doQuery", "LANG": "ADQL", "FORMAT": fmt, "MAXREC": "1000000", "QUERY": adql}
        url = f"{HEASARC_TAP_BASE}?{urllib.parse.urlencode(params)}"
        print(f"Requesting: {url}")

        def _get(u=url):
            with urllib.request.urlopen(u, timeout=timeout, context=_https_context()) as resp:
                return resp.read().decode("utf-8", errors="replace")
        try:
            text = _with_retries(_get, f"HEASARC {label}", tries=2, waits=(20,))
        except Exception as e:
            print(f"WARNING: HEASARC request for {label} failed ({e}).", file=sys.stderr)
            continue
        if text.lstrip().startswith("<"):
            rows, err = _votable_rows(text)
            if err:
                print(f"WARNING: HEASARC ({fmt}) for {label}: {err}", file=sys.stderr)
                continue
        else:
            rows = list(csv.reader(io.StringIO(text)))
            rows = [r for r in rows if r and not r[0].startswith("#")]
            if len(rows) < 2:
                print(f"WARNING: HEASARC ({fmt}) for {label} returned no data rows. First 300 chars:\n{text[:300]}",
                      file=sys.stderr)
                continue
        LAST_STAR_SOURCE = "NASA HEASARC TAP"
        return rows
    return []


def fetch_star_catalog(vmag_limit):
    """
    Real Hipparcos catalog (ESA; VizieR table I/239/hip_main): position,
    magnitude, B-V color, proper motion (pmRA includes cos(dec), per
    Hipparcos convention) and parallax, for every star down to vmag_limit.
    Rows that don't parse cleanly are skipped rather than aborting.
    """
    adql = ('SELECT HIP, RAICRS, DEICRS, Vmag, "B-V", pmRA, pmDE, Plx '
            f'FROM "I/239/hip_main" WHERE Vmag<={vmag_limit}')
    global LAST_STAR_SOURCE
    LAST_STAR_SOURCE = "CDS VizieR TAP"
    label = "the Hipparcos star catalog"
    # HEASARC's copy is the same catalog (positions also ICRS, epoch J1991.25).
    heasarc = lambda: _heasarc_csv_rows("SELECT hip_number, ra, dec, vmag, bv_color, pm_ra, pm_dec, parallax "
                                        f"FROM hipparcos WHERE vmag <= {vmag_limit}", label)
    vizier = lambda: [] if SKIP_VIZIER else _vizier_csv_rows(adql, label)
    rows = _first_source(vizier, heasarc) if PREFER_VIZIER else _first_source(heasarc, vizier)
    if not rows:
        return []
    header = _norm_header(rows[0])
    ra_i = _col(header, "RAICRS", "RA_ICRS", "RA(ICRS)", "RA_DEG", "RA")
    de_i = _col(header, "DEICRS", "DE_ICRS", "DE(ICRS)", "DEC_DEG", "DEC")
    vm_i = _col(header, "VMAG")
    bv_i = _col(header, "B-V", "B_V", "BV", "BV_COLOR")
    pr_i = _col(header, "PMRA", "PM_RA")
    pd_i = _col(header, "PMDE", "PM_DEC")
    px_i = _col(header, "PLX", "PARALLAX")
    if ra_i is None or de_i is None or vm_i is None:
        print(f"WARNING: unexpected Hipparcos CSV header {header!r} - skipping star catalog.", file=sys.stderr)
        return []

    def cell(row, i):
        return _to_float(row[i]) if (i is not None and i < len(row)) else None

    out = []
    for row in rows[1:]:
        if max(ra_i, de_i) >= len(row):
            continue
        ra, dec, vmag = _parse_angle(row[ra_i], True), _parse_angle(row[de_i], False), cell(row, vm_i)
        if ra is None or dec is None or vmag is None:
            continue
        out.append({"ra_deg": ra, "dec_deg": dec, "vmag": vmag, "bv": cell(row, bv_i),
                    "pm_ra_mas_yr": cell(row, pr_i), "pm_dec_mas_yr": cell(row, pd_i),
                    "parallax_mas": cell(row, px_i)})
    return out


def _parse_angle(text, is_ra):
    """Decimal degrees, or sexagesimal ('hh mm ss.s' / 'dd:mm:ss') if needed."""
    v = _to_float(text)
    if v is not None:
        return v
    parts = text.replace(":", " ").split()
    if len(parts) < 2:
        return None
    try:
        sign = -1.0 if parts[0].strip().startswith("-") else 1.0
        a, b = abs(float(parts[0])), float(parts[1])
        c = float(parts[2]) if len(parts) > 2 else 0.0
        val = a + b / 60.0 + c / 3600.0
        return val * 15.0 if is_ra else sign * val
    except ValueError:
        return None


def fetch_double_stars():
    """
    Washington Double Star catalog (USNO; VizieR table B/wds/wds): position
    and most recent measured angular separation (arcsec) for each pair.
    ExoSim cross-matches these to multi-star exoplanet hosts by position,
    and converts separation x distance -> real PROJECTED separation in AU.
    """
    global LAST_STAR_SOURCE
    LAST_STAR_SOURCE = "CDS VizieR TAP"
    label = "the Washington Double Star catalog"
    vizier = lambda: [] if SKIP_VIZIER else _vizier_csv_rows('SELECT RAJ2000, DEJ2000, sep1, sep2 FROM "B/wds/wds"',
                                                             label, timeout=180)
    heasarc = lambda: _heasarc_csv_rows("SELECT ra, dec, separation_date1, separation_date2, precision_flag FROM wds",
                                        label)
    rows = _first_source(vizier, heasarc) if PREFER_VIZIER else _first_source(heasarc, vizier)
    if not rows:
        return []
    header = _norm_header(rows[0])
    ra_i = _col(header, "RAJ2000", "RA_J2000", "RA")
    de_i = _col(header, "DEJ2000", "DE_J2000", "DEC")
    s1_i = _col(header, "SEP1", "SEPARATION_DATE1")
    s2_i = _col(header, "SEP2", "SEPARATION_DATE2")
    # HEASARC flags each row: H = RA to 0.1 s and Dec to 1", L = RA to 0.1 min
    # and Dec to 1'. ExoSim widens its position match for the coarse rows.
    pf_i = _col(header, "PRECISION_FLAG")
    if ra_i is None or de_i is None or (s1_i is None and s2_i is None):
        print(f"WARNING: unexpected WDS CSV header {header!r} - skipping double stars.", file=sys.stderr)
        return []
    out = []
    for row in rows[1:]:
        if len(row) <= max(i for i in (ra_i, de_i, s1_i, s2_i) if i is not None):
            continue
        ra = _parse_angle(row[ra_i], True)
        dec = _parse_angle(row[de_i], False)
        sep = _to_float(row[s2_i]) if s2_i is not None else None  # sep2 = most recent measurement
        if sep is None and s1_i is not None:
            sep = _to_float(row[s1_i])
        if ra is None or dec is None or sep is None or sep <= 0:
            continue
        rec = {"ra_deg": ra, "dec_deg": dec, "sep_arcsec": sep}
        if pf_i is not None and pf_i < len(row):
            rec["pos_err_arcsec"] = 2.0 if row[pf_i].strip().upper() == "H" else 100.0
        out.append(rec)
    return out


def fetch_archive(args, summary):
    """The three NASA Exoplanet Archive queries (planets, stellar hosts, composite distances)."""
    try:
        rows = run_query(build_query(args.limit))
    except Exception as e:
        print(f"ERROR fetching planet table: {e}", file=sys.stderr)
        sys.exit(1)

    with open(args.out, "w", encoding="utf-8") as f:
        json.dump(rows, f)

    summary[args.out] = (True, f"{len(rows)} planets")
    usable = sum(1 for r in rows if r.get("pl_orbsmax") and r.get("pl_orbper"))
    print(f"Wrote {len(rows)} planet records to {args.out}")
    print(f"({usable} have both semi-major axis and period, so are drawable)")

    try:
        # This table is large (tens of thousands of rows, unfiltered) and
        # slower than the planet query above, hence the longer timeout.
        star_rows = run_query(build_stellarhosts_query(args.limit), timeout=120)
        with open(args.stellarhosts_out, "w", encoding="utf-8") as f:
            json.dump(star_rows, f)
        print(f"Wrote {len(star_rows)} stellar host records to {args.stellarhosts_out}")
        summary[args.stellarhosts_out] = (True, f"{len(star_rows)} rows")
        print("(used to render real companion-star temperature/mass/radius in multi-star systems -")
        print(" note the Archive has no bulk separation field, so companion POSITION is schematic)")
    except Exception as e:
        print(f"WARNING: couldn't fetch stellar hosts table ({e}) - "
              f"companion stars won't be modeled, but the app still runs fine without it.",
              file=sys.stderr)
        summary[args.stellarhosts_out] = (False, str(e))

    try:
        dist_rows = run_query(build_host_distances_query(), timeout=120)
        with open("host_distances.json", "w", encoding="utf-8") as f:
            json.dump(dist_rows, f)
        have = sum(1 for r in dist_rows if r.get("sy_dist") or r.get("sy_plx"))
        print(f"Wrote {len(dist_rows)} host distances to host_distances.json ({have} with a distance or parallax)")
        summary["host_distances.json"] = (True, f"{have} hosts with distance/parallax")
    except Exception as e:
        print(f"WARNING: couldn't fetch composite host distances ({e}) - a few hosts "
              f"won't appear on the Milky Way map.", file=sys.stderr)
        summary["host_distances.json"] = (False, str(e))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--limit", type=int, default=None,
                         help="Only fetch the first N rows of each table (useful while testing)")
    parser.add_argument("--out", type=str, default="exoplanets.json",
                         help="Output path for the planet table, relative to this script's directory")
    parser.add_argument("--stellarhosts-out", type=str, default="stellar_hosts.json",
                         help="Output path for the stellar hosts table, relative to this script's directory")
    parser.add_argument("--dwarf-planets-out", type=str, default="dwarf_planets.json",
                         help="Output path for NASA/JPL SBDB dwarf-planet data, relative to this script's directory")
    parser.add_argument("--skip-dwarf-planets", action="store_true",
                         help="Skip the NASA/JPL SBDB dwarf-planet fetch (5 quick extra requests)")
    parser.add_argument("--star-catalog-out", type=str, default="star_catalog.json",
                         help="Output path for the Hipparcos star catalog, relative to this script's directory")
    parser.add_argument("--skip-star-catalog", action="store_true",
                         help="Skip the VizieR/Hipparcos star catalog fetch (~9,000-row CSV request)")
    parser.add_argument("--star-vmag-limit", type=float, default=STAR_CATALOG_VMAG_LIMIT,
                         help="Faintest star magnitude to fetch (default 6.5 = naked eye, ~9k stars; "
                              "8.0 ~ 40k stars; 12.4 = full Hipparcos, ~118k)")
    parser.add_argument("--skip-double-stars", action="store_true",
                         help="Skip the Washington Double Star catalog fetch (real companion separations)")
    parser.add_argument("--skip-archive", action="store_true",
                        help="Keep the existing Exoplanet Archive files (planets, stellar hosts, distances) - "
                             "use it to re-run only sources that failed")
    parser.add_argument("--skip-vizier", action="store_true",
                        help="Never fall back to CDS VizieR (if it times out on your network)")
    parser.add_argument("--prefer-vizier", action="store_true",
                        help="Try CDS VizieR before NASA HEASARC for the star catalogs "
                             "(VizieR's double-star positions are more precise)")
    args = parser.parse_args()
    global SKIP_VIZIER, PREFER_VIZIER
    SKIP_VIZIER = args.skip_vizier
    PREFER_VIZIER = args.prefer_vizier and not args.skip_vizier
    summary = {}  # file -> (ok, detail), printed at the end so a failure can't scroll away
    if not args.skip_archive:
        fetch_archive(args, summary)

    if not args.skip_dwarf_planets:
        dwarf_rows = fetch_dwarf_planets()
        if dwarf_rows:
            with open(args.dwarf_planets_out, "w", encoding="utf-8") as f:
                json.dump(dwarf_rows, f)
            print(f"Wrote {len(dwarf_rows)} dwarf planet records to {args.dwarf_planets_out} "
                  f"(NASA/JPL SBDB - a different NASA source from the Exoplanet Archive above)")
        summary[args.dwarf_planets_out] = (bool(dwarf_rows), f"{len(dwarf_rows or [])} bodies")

    if not args.skip_star_catalog:
        star_catalog_rows = fetch_star_catalog(args.star_vmag_limit)
        if star_catalog_rows:
            with open(args.star_catalog_out, "w", encoding="utf-8") as f:
                json.dump(star_catalog_rows, f)
            print(f"Wrote {len(star_catalog_rows)} real star positions to {args.star_catalog_out} "
                  f"(Hipparcos catalog via {LAST_STAR_SOURCE})")
        summary[args.star_catalog_out] = (bool(star_catalog_rows),
                                          f"{len(star_catalog_rows)} stars" if star_catalog_rows
                                          else "FAILED - see the WARNING above; the old file (if any) was kept")



    if not args.skip_double_stars:
        pairs = fetch_double_stars()
        if pairs:
            with open("double_stars.json", "w", encoding="utf-8") as f:
                json.dump(pairs, f)
            print(f"Wrote {len(pairs)} double-star separations to double_stars.json "
                  f"(Washington Double Star catalog via {LAST_STAR_SOURCE})")
        summary["double_stars.json"] = (bool(pairs), f"{len(pairs)} pairs" if pairs
                                        else "FAILED - see the WARNING above")

    print("\nSummary:")
    failed = 0
    for name, (ok, detail) in summary.items():
        print(f"  {'OK    ' if ok else 'FAILED'}  {name:<22} {detail}")
        failed += 0 if ok else 1
    if failed:
        print(f"\n{failed} source(s) failed. If a WARNING says 'timed out', 'failed to respond' or "
              f"'HTTP 5xx', that server is down or busy - try again later; add --skip-archive to keep the "
              f"Archive files you just got. If it says CERTIFICATE_VERIFY_FAILED, run `pip install certifi`.")


if __name__ == "__main__":
    main()
