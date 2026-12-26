#!/usr/bin/env python3
"""Migrate legacy admin/cloud RaceBrick data to a 6.0 device.

Imports the admin snapshot (tracks, raw sessions with Format,3 CSV, and
summary-only legacy race logs) into the device's new racing storage:

  POST /api/track/import     (360/480-point tracks, UUID/revision/geo kept)
  POST /api/session/import   (Format,3 CSV -> raw racing v4, idempotent)
  POST /api/log/import       (legacy summary-only logs, no fake samples)

Examples:
  # offline snapshot (recommended; never commits the snapshot)
  python3 tools/migrate_admin_to_device.py \
      --snapshot-json /tmp/admin_snapshot_32D0A8.json \
      --device http://192.168.5.26 --prune-extra-tracks

  # pull live admin snapshot (credentials from env or args; never printed)
  RACEBRICK_PORTAL_USER=... RACEBRICK_PORTAL_PASSWORD=... \
      python3 tools/migrate_admin_to_device.py --device http://192.168.5.26

The device is reached over the normal LAN (e.g. ZTE 2.4G/5G); this script
never changes the host WiFi and never joins the RaceBrick SoftAP.
"""
import argparse
import json
import math
import os
import struct
import sys
import urllib.error
import urllib.parse
import urllib.request

DEFAULT_DEVICE = "http://192.168.5.26"
DEFAULT_EXPECT_UID = "esp32s3-774ED0"
DEFAULT_PORTAL = "https://racebrick.tfworks.cn"
DEFAULT_SOURCE_UID = "esp32s3-32D0A8"
TRACE_MAX = 160


def log(msg):
    print(msg, flush=True)


def http_request(url, method="GET", data=None, headers=None, timeout=180):
    """Return (status, body bytes). Never logs headers/credentials."""
    req = urllib.request.Request(url, data=data, headers=headers or {}, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            return resp.status, resp.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()
    except Exception as e:
        raise RuntimeError("request failed: %s %s (%s)" % (method, url.split("?", 1)[0], e))


def parse_json_body(body, what):
    try:
        return json.loads(body.decode("utf-8"))
    except Exception as e:
        raise RuntimeError("%s: invalid JSON response (%s)" % (what, e))


def fetch_snapshot_from_portal(args):
    user = args.username or os.environ.get("RACEBRICK_PORTAL_USER") or os.environ.get("RACEBRICK_ADMIN_USER")
    password = args.password or os.environ.get("RACEBRICK_PORTAL_PASSWORD") or os.environ.get("RACEBRICK_ADMIN_PASSWORD")
    token = os.environ.get("RACEBRICK_PORTAL_TOKEN")
    portal = args.portal.rstrip("/")
    if not token:
        if not user or not password:
            raise RuntimeError(
                "portal credentials required: --username/--password or "
                "RACEBRICK_PORTAL_USER/RACEBRICK_PORTAL_PASSWORD (or RACEBRICK_PORTAL_TOKEN)"
            )
        payload = json.dumps({"username": user, "password": password}).encode("utf-8")
        code, body = http_request(
            portal + "/api/platform/login",
            method="POST",
            data=payload,
            headers={"Content-Type": "application/json"},
            timeout=30,
        )
        if code != 200:
            raise RuntimeError("portal login failed (HTTP %d)" % code)
        data = parse_json_body(body, "portal login")
        token = data.get("token") or ""
        if not token:
            raise RuntimeError("portal login response missing token")
    try:
        url = "%s/api/phone/v1/devices/%s/snapshot" % (
            portal, urllib.parse.quote(args.source_uid, safe=""))
        code, body = http_request(
            url,
            headers={"Authorization": "Bearer " + token},
            timeout=120,
        )
        if code != 200:
            raise RuntimeError("portal snapshot failed (HTTP %d)" % code)
        return parse_json_body(body, "portal snapshot")
    finally:
        if not os.environ.get("RACEBRICK_PORTAL_TOKEN") and not args.snapshot_json:
            # best effort logout; token is never printed
            try:
                http_request(
                    portal + "/api/platform/logout",
                    method="POST",
                    data=b"",
                    headers={"Authorization": "Bearer " + token},
                    timeout=10,
                )
            except Exception:
                pass


def device_get(base, path, timeout=30):
    code, body = http_request(base + path, timeout=timeout)
    if code != 200:
        raise RuntimeError("GET %s failed (HTTP %d)" % (path.split("?", 1)[0], code))
    return json.loads(body.decode("utf-8"))


def device_post(base, path, body=b"", headers=None, timeout=180):
    code, resp = http_request(base + path, method="POST", data=body,
                              headers=headers or {}, timeout=timeout)
    try:
        obj = json.loads(resp.decode("utf-8")) if resp else {}
    except Exception:
        obj = {}
    return code, obj


def qs(params):
    return urllib.parse.urlencode([(k, str(v)) for k, v in params if v is not None])


def fmt_float(v, digits):
    return ("%%.%df" % digits) % float(v or 0.0)


def csv_rows(csv_text):
    """Return parsed numeric rows of a Format,3 CSV (mirrors firmware)."""
    rows = []
    for line in csv_text.splitlines():
        if not line or not (line[0].isdigit() or line[0] == "-"):
            continue
        parts = line.split(",")
        if len(parts) < 7:
            continue
        rows.append(parts)
    return rows


def expected_csv_row_count(csv_text):
    return len(csv_rows(csv_text))


def session_lap_times(sess):
    summary = sess.get("summary") or {}
    laps = summary.get("laps") or []
    times = []
    for lap in laps:
        if isinstance(lap, dict) and "time" in lap:
            times.append(float(lap["time"]))
    if not times:
        payload = sess.get("payload") or {}
        for t in payload.get("lap_times") or []:
            times.append(float(t))
    return times


class Migration:
    def __init__(self, args, snapshot):
        self.args = args
        self.device = args.device.rstrip("/")
        self.snap = snapshot
        self.tracks = sorted(snapshot.get("tracks") or [], key=lambda t: t.get("local_id", 0))
        self.sessions = sorted(snapshot.get("sessions") or [], key=lambda s: s.get("local_slot", 0))
        self.logs = sorted(snapshot.get("logs") or [], key=lambda l: l.get("local_index", 0))
        self.stats = {"tracks_imported": 0, "tracks_skipped": 0, "tracks_removed": 0,
                      "sessions_imported": 0, "sessions_skipped": 0,
                      "logs_imported": 0, "logs_skipped": 0}

    def check_device(self):
        st = device_get(self.device, "/api/status")
        uid = st.get("uid", "")
        log("device: %s uid=%s tracks=%s" % (self.device, uid, st.get("tracks")))
        if self.args.expect_uid and uid != self.args.expect_uid:
            raise RuntimeError("unexpected device uid %r (expected %r)" % (uid, self.args.expect_uid))
        return st

    def current_tracks(self):
        data = device_get(self.device, "/api/tracks")
        return data.get("tracks") or []

    def current_sessions(self):
        data = device_get(self.device, "/api/sessions")
        return data.get("sessions") or []

    def prune_extra_tracks(self):
        if not self.args.prune_extra_tracks:
            return
        admin_uuids = set()
        for t in self.tracks:
            p = t.get("payload") or {}
            admin_uuids.add((p.get("uuid") or t.get("track_uuid") or "").lower())
        referenced = set()
        for s in self.sessions:
            p = s.get("payload") or {}
            tu = (s.get("track_uuid") or p.get("track_uuid") or "").lower()
            if tu:
                referenced.add(tu)
        for t in self.current_tracks():
            uuid = (t.get("uuid") or "").lower()
            if uuid and uuid in admin_uuids:
                continue
            if uuid and uuid in referenced:
                log("keeping extra track id=%s '%s' (referenced by sessions)" % (t.get("id"), t.get("name")))
                continue
            code, raw = http_request(self.device + "/api/track?id=%d" % int(t.get("id", -1)),
                                     method="DELETE", timeout=30)
            try:
                obj = json.loads(raw.decode("utf-8")) if raw else {}
            except Exception:
                obj = {}
            if code == 200 and int(obj.get("ok", 0)) == 1:
                log("removed extra track id=%s uuid=%s '%s'" % (t.get("id"), uuid, t.get("name")))
                self.stats["tracks_removed"] += 1
            else:
                log("WARN failed to remove extra track id=%s (HTTP %d)" % (t.get("id"), code))

    def import_tracks(self):
        existing = {}
        for t in self.current_tracks():
            existing[(t.get("uuid") or "").lower()] = t
        for t in self.tracks:
            p = t.get("payload") or {}
            uuid = (p.get("uuid") or t.get("track_uuid") or "").lower()
            name = p.get("name") or t.get("name") or "TRACK"
            rev_id = p.get("revision_id") or t.get("revision_id") or ""
            version = int(p.get("version") or t.get("version") or 1)
            if uuid in existing:
                log("track exists: local_id=%s '%s' uuid=%s rev=%s" %
                    (t.get("local_id"), name, uuid, rev_id))
                self.stats["tracks_skipped"] += 1
                continue
            points = p.get("points") or []
            if len(points) not in (360, 480):
                raise RuntimeError("track %s has unsupported point count %d" % (name, len(points)))
            sections = p.get("sections") or []
            body = bytearray()
            for pt in points:
                body += struct.pack("<ff", float(pt[0]), float(pt[1]))
            for sec in sections:
                body += struct.pack("<f", float(sec))
            params = [
                ("id", "-1"),
                ("npts", str(len(points))),
                ("name", name),
                ("geo", "1" if p.get("geo") else "0"),
                ("length_m", fmt_float(p.get("length_m", 1.0), 2)),
                ("width", fmt_float(p.get("width", 5.0), 2)),
                ("start_width", fmt_float(p.get("start_width", 10.0), 2)),
                ("start_f", fmt_float(p.get("start_f", 0.0), 6)),
                ("offset", fmt_float(p.get("start_offset", 0.0), 3)),
                ("reverse", "1" if p.get("reverse") else "0"),
                ("vehicle", str(int(p.get("vehicle", 0) or 0))),
                ("revision", str(max(1, version))),
                ("uuid", p.get("uuid") or t.get("track_uuid") or ""),
                ("revision_id", rev_id),
                ("nsec", str(len(sections))),
                ("glat0", fmt_float(p.get("glat0", 0.0), 9)),
                ("glon0", fmt_float(p.get("glon0", 0.0), 9)),
                ("nscale", fmt_float(p.get("nscale", 0.0), 12)),
                ("nox", fmt_float(p.get("nox", 0.0), 8)),
                ("noy", fmt_float(p.get("noy", 0.0), 8)),
            ]
            parent = t.get("parent_revision_id") or p.get("parent_revision_id")
            if parent:
                params.append(("parent_revision", parent))
            code, obj = device_post(
                self.device, "/api/track/import?" + qs(params), bytes(body),
                headers={"Content-Type": "application/octet-stream"}, timeout=60)
            if code != 200 or int(obj.get("ok", 0)) != 1:
                raise RuntimeError("track import failed '%s' HTTP %d: %s" %
                                   (name, code, obj.get("error", "?")))
            log("track imported: '%s' npts=%d slot=%s uuid=%s rev=%s exists=%s" %
                (name, len(points), obj.get("id"), obj.get("uuid"), obj.get("revision_id"),
                 obj.get("exists", 0)))
            existing[uuid] = obj
            if int(obj.get("exists", 0)):
                self.stats["tracks_skipped"] += 1
            else:
                self.stats["tracks_imported"] += 1

    def import_sessions(self):
        existing = {}
        for s in self.current_sessions():
            existing[(s.get("session_uuid") or "").lower()] = s
        for s in self.sessions:
            p = s.get("payload") or {}
            uuid = (s.get("session_uuid") or p.get("session_uuid") or "").lower()
            name = s.get("track_name") or p.get("track_name") or ""
            csv_text = s.get("csv") or ""
            if not uuid or not csv_text:
                raise RuntimeError("session %s missing uuid or csv" % (s.get("local_slot")))
            if uuid in existing:
                log("session exists: slot=%s '%s' uuid=%s" % (s.get("local_slot"), name, uuid))
                self.stats["sessions_skipped"] += 1
                continue
            lap_times = session_lap_times(s)
            params = [
                ("session_uuid", s.get("session_uuid") or p.get("session_uuid")),
                ("track_uuid", s.get("track_uuid") or p.get("track_uuid") or ""),
                ("track_revision_id", s.get("track_revision_id") or p.get("track_revision_id") or ""),
                ("track_version", str(int(s.get("track_version") or p.get("track_version") or 0))),
                ("track_name", name),
                ("start_epoch", str(int(s.get("start_epoch") or p.get("start") or 0))),
                ("duration_ms", str(int(s.get("duration_ms") or p.get("duration_ms") or 0))),
                ("content_hash", s.get("content_hash") or p.get("content_hash") or ""),
                ("mode", "1"),
                ("vehicle", "0"),
                ("reverse", "0"),
            ]
            if lap_times:
                params.append(("lap_times", ",".join("%.3f" % t for t in lap_times)))
            code, obj = device_post(
                self.device, "/api/session/import?" + qs(params),
                csv_text.encode("utf-8"),
                headers={"Content-Type": "text/csv"}, timeout=240)
            if code != 200 or int(obj.get("ok", 0)) != 1:
                raise RuntimeError("session import failed slot=%s '%s' HTTP %d: %s" %
                                   (s.get("local_slot"), name, code, obj.get("error", "?")))
            log("session imported: local=%s '%s' uuid=%s device_slot=%s samples=%s laps=%s exists=%s" %
                (s.get("local_slot"), name, uuid, obj.get("slot"), obj.get("samples"),
                 obj.get("laps"), obj.get("exists", 0)))
            existing[uuid] = obj
            if int(obj.get("exists", 0)):
                self.stats["sessions_skipped"] += 1
            else:
                self.stats["sessions_imported"] += 1

    def import_logs(self):
        for l in self.logs:
            p = l.get("payload") or {}
            name = p.get("track_name") or l.get("track_name") or ""
            date = p.get("date") or "REC"
            laps = int(p.get("laps") or l.get("laps") or 0)
            lap_times = [float(x) for x in (p.get("lap_times") or [])]
            trace = p.get("trace") or []
            if laps < 1 or len(lap_times) != laps:
                raise RuntimeError("legacy log %s inconsistent laps=%d lap_times=%d" %
                                   (l.get("local_index"), laps, len(lap_times)))
            if len(trace) > TRACE_MAX:
                trace = trace[:TRACE_MAX]
            body = bytearray()
            for pt in trace:
                body += struct.pack("<ff", float(pt[0]), float(pt[1]))
            idx = int(l.get("local_index") if l.get("local_index") is not None else p.get("index", 0))
            params = [
                ("index", str(idx)),
                ("hash", l.get("hash") or ""),
                ("track_name", name),
                ("date", date),
                ("mode", str(int(p.get("mode") or 1))),
                ("duration", fmt_float(p.get("duration") or 0.0, 3)),
                ("laps", str(laps)),
                ("best", fmt_float(p.get("best") or l.get("best_time") or 0.0, 3)),
                ("best_index", str(int(p.get("best_index") or l.get("best_lap") or 0))),
                ("has_best", str(int(p.get("has_best") if p.get("has_best") is not None else 1))),
                ("vehicle", str(int(p.get("vehicle") or 0))),
                ("lap_times", ",".join("%.3f" % t for t in lap_times)),
                ("npts", str(len(trace))),
            ]
            code, obj = device_post(
                self.device, "/api/log/import?" + qs(params), bytes(body),
                headers={"Content-Type": "application/octet-stream"}, timeout=60)
            if code != 200 or int(obj.get("ok", 0)) != 1:
                raise RuntimeError("legacy log import failed index=%s '%s' HTTP %d: %s" %
                                   (idx, name, code, obj.get("error", "?")))
            log("legacy log imported: index=%s '%s' laps=%d npts=%d slot=%s exists=%s" %
                (idx, name, laps, len(trace), obj.get("slot"), obj.get("exists", 0)))
            if int(obj.get("exists", 0)):
                self.stats["logs_skipped"] += 1
            else:
                self.stats["logs_imported"] += 1

    def verify(self):
        # status / tracks
        st = self.check_device()
        if int(st.get("tracks", -1)) != len(self.tracks):
            raise RuntimeError("status tracks=%s expected=%d" % (st.get("tracks"), len(self.tracks)))
        tracks = self.current_tracks()
        if len(tracks) != len(self.tracks):
            raise RuntimeError("device tracks=%d expected=%d" % (len(tracks), len(self.tracks)))
        by_uuid = {(t.get("uuid") or "").lower(): t for t in tracks}
        for t in self.tracks:
            p = t.get("payload") or {}
            uuid = (p.get("uuid") or t.get("track_uuid") or "").lower()
            if uuid not in by_uuid:
                raise RuntimeError("track missing on device: %s" % uuid)
            d = by_uuid[uuid]
            exp_name = p.get("name") or t.get("name")
            exp_rev = p.get("revision_id") or t.get("revision_id")
            exp_ver = int(p.get("version") or t.get("version") or 1)
            if d.get("name") != exp_name:
                raise RuntimeError("track name mismatch %s: %r != %r" % (uuid, d.get("name"), exp_name))
            if d.get("revision_id") != exp_rev:
                raise RuntimeError("track revision mismatch %s" % uuid)
            if int(d.get("version", 0)) != exp_ver:
                raise RuntimeError("track version mismatch %s: %s != %s" % (uuid, d.get("version"), exp_ver))
        log("verify tracks OK: %d tracks match admin UUID/name/revision" % len(tracks))

        # sessions metadata + detail
        sess = self.current_sessions()
        if len(sess) != len(self.sessions):
            raise RuntimeError("device sessions=%d expected=%d" % (len(sess), len(self.sessions)))
        s_by_uuid = {(s.get("session_uuid") or "").lower(): s for s in sess}
        for s in self.sessions:
            p = s.get("payload") or {}
            uuid = (s.get("session_uuid") or p.get("session_uuid") or "").lower()
            if uuid not in s_by_uuid:
                raise RuntimeError("session missing on device: %s" % uuid)
            d = s_by_uuid[uuid]
            exp_rows = expected_csv_row_count(s.get("csv") or "")
            exp_laps = len(session_lap_times(s))
            if int(d.get("samples", -1)) != exp_rows:
                raise RuntimeError("session samples mismatch %s: %s != %d" %
                                   (uuid, d.get("samples"), exp_rows))
            if int(d.get("laps", -1)) != exp_laps:
                raise RuntimeError("session laps mismatch %s: %s != %d" %
                                   (uuid, d.get("laps"), exp_laps))
            if (d.get("track_uuid") or "").lower() != (s.get("track_uuid") or p.get("track_uuid") or "").lower():
                raise RuntimeError("session track uuid mismatch %s" % uuid)
            exp_trid = (s.get("track_revision_id") or p.get("track_revision_id") or "").lower()
            if exp_trid and (d.get("track_revision_id") or "").lower() != exp_trid:
                raise RuntimeError("session track revision mismatch %s" % uuid)
            exp_tver = int(s.get("track_version") or p.get("track_version") or 0)
            if exp_tver and int(d.get("track_version", 0)) != exp_tver:
                raise RuntimeError("session track version mismatch %s" % uuid)
            exp_start = int(s.get("start_epoch") or p.get("start") or 0)
            if exp_start and int(d.get("start", 0)) != exp_start:
                raise RuntimeError("session start epoch mismatch %s" % uuid)
            exp_dur = int(s.get("duration_ms") or p.get("duration_ms") or 0)
            if exp_dur and int(d.get("duration_ms", 0)) != exp_dur:
                raise RuntimeError("session duration mismatch %s" % uuid)
            src_hash = (s.get("content_hash") or p.get("content_hash") or "").lower()
            if src_hash and (d.get("source_hash") or "").lower() != src_hash:
                raise RuntimeError("session source hash mismatch %s" % uuid)
            slot = int(d.get("slot"))
            detail = device_get(self.device, "/api/session?id=%d" % slot)
            times = [float(x) for x in detail.get("lap_times") or []]
            exp_times = session_lap_times(s)
            if len(times) != len(exp_times):
                raise RuntimeError("session lap_times len mismatch slot=%d" % slot)
            for a, b in zip(times, exp_times):
                if abs(a - b) > 0.002:
                    raise RuntimeError("session lap time mismatch slot=%d: %.3f != %.3f" %
                                       (slot, a, b))
            if len(detail.get("lap_ids") or []) != exp_laps:
                raise RuntimeError("session lap_ids mismatch slot=%d" % slot)
            if int(detail.get("samples", -1)) != exp_rows:
                raise RuntimeError("session detail samples mismatch slot=%d" % slot)
        log("verify sessions OK: %d sessions, laps/samples/source_hash match admin" %
            len(sess))

        # sampled raw CSV round-trip: first, longest, and a multi-lap session
        by_rows = sorted(self.sessions, key=lambda s: expected_csv_row_count(s.get("csv") or ""))
        samples = {id(by_rows[0]): None, id(by_rows[-1]): None}
        multi = next((s for s in self.sessions if len(session_lap_times(s)) >= 6), None)
        if multi is not None:
            samples[id(multi)] = None
        checked_csv = 0
        for s in self.sessions:
            if id(s) not in samples:
                continue
            p = s.get("payload") or {}
            uuid = (s.get("session_uuid") or p.get("session_uuid") or "").lower()
            slot = int(s_by_uuid[uuid].get("slot"))
            code, body = http_request(self.device + "/api/session/file?id=%d" % slot, timeout=120)
            if code != 200:
                raise RuntimeError("session file fetch failed slot=%d HTTP %d" % (slot, code))
            text = body.decode("utf-8", "replace")
            dev_rows = csv_rows(text)
            src_rows = csv_rows(s.get("csv") or "")
            if len(dev_rows) != len(src_rows):
                raise RuntimeError("session file rows mismatch slot=%d: %d != %d" %
                                   (slot, len(dev_rows), len(src_rows)))
            for idx in (0, len(src_rows) - 1):
                a, b = dev_rows[idx], src_rows[idx]
                if int(a[2]) != int(b[2]):
                    raise RuntimeError("csv lap mismatch slot=%d row=%d" % (slot, idx))
                if abs(float(a[0]) - float(b[0])) > 0.002 or abs(float(a[3]) - float(b[3])) > 0.002:
                    raise RuntimeError("csv time mismatch slot=%d row=%d" % (slot, idx))
                if abs(float(a[4]) - float(b[4])) > 2e-6 or abs(float(a[5]) - float(b[5])) > 2e-6:
                    raise RuntimeError("csv coord mismatch slot=%d row=%d" % (slot, idx))
                if abs(float(a[6]) - float(b[6])) > 0.02:
                    raise RuntimeError("csv speed mismatch slot=%d row=%d" % (slot, idx))
            checked_csv += 1
            log("verify session/file OK: slot=%d '%s' rows=%d (matches CSV)" %
                (slot, s.get("track_name"), len(dev_rows)))

        # logs (legacy + raw-derived)
        data = device_get(self.device, "/api/logs")
        entries = data.get("logs") or []
        legacy = [e for e in entries if int(e.get("legacy", 0)) == 1]
        raw_derived = [e for e in entries if int(e.get("legacy", 0)) != 1]
        if len(legacy) != len(self.logs):
            raise RuntimeError("legacy logs=%d expected=%d" % (len(legacy), len(self.logs)))
        if len(raw_derived) != len(self.sessions):
            raise RuntimeError("raw-derived logs=%d expected=%d" %
                               (len(raw_derived), len(self.sessions)))
        for l in self.logs:
            p = l.get("payload") or {}
            idx = int(l.get("local_index") if l.get("local_index") is not None else p.get("index", 0))
            matches = [e for e in legacy if int(e.get("legacy_index", -1)) == idx]
            if len(matches) != 1:
                raise RuntimeError("legacy log index=%d missing/duplicated on device" % idx)
            d = matches[0]
            if d.get("track_name") != (p.get("track_name") or l.get("track_name")):
                raise RuntimeError("legacy log name mismatch index=%d" % idx)
            if int(d.get("laps", -1)) != len(p.get("lap_times") or []):
                raise RuntimeError("legacy log laps mismatch index=%d" % idx)
            exp_lt = [float(x) for x in p.get("lap_times") or []]
            dev_lt = [float(x) for x in d.get("lap_times") or []]
            if len(dev_lt) != len(exp_lt) or any(abs(a - b) > 0.002 for a, b in zip(dev_lt, exp_lt)):
                raise RuntimeError("legacy log lap_times mismatch index=%d" % idx)
            if abs(float(d.get("duration", 0)) - float(p.get("duration") or 0)) > 0.01:
                raise RuntimeError("legacy log duration mismatch index=%d" % idx)
        # /api/log?id= for one legacy and one raw-derived
        leg_entry = legacy[0]
        detail = device_get(self.device, "/api/log?id=%d" % int(leg_entry["index"]))
        if int(detail.get("legacy", 0)) != 1:
            raise RuntimeError("legacy /api/log detail missing legacy flag")
        src_log = next(l for l in self.logs if int(l.get("local_index") if l.get("local_index") is not None
                                                   else (l.get("payload") or {}).get("index", -1)) ==
                       int(detail.get("legacy_index", -2)))
        src_trace = (src_log.get("payload") or {}).get("trace") or []
        if len(detail.get("trace") or []) < min(2 * len(src_trace), 2 * TRACE_MAX):
            raise RuntimeError("legacy /api/log trace missing")
        raw_entry = raw_derived[0]
        raw_detail = device_get(self.device, "/api/log?id=%d" % int(raw_entry["index"]))
        if int(raw_detail.get("legacy", 0)) != 0 or len(raw_detail.get("trace") or []) < 4:
            raise RuntimeError("raw-derived /api/log detail missing trace")
        log("verify logs OK: %d total = %d legacy + %d raw-derived; /api/log trace OK" %
            (len(entries), len(legacy), len(raw_derived)))

        log("VERIFY PASS tracks=%d sessions=%d legacy_logs=%d total_logs=%d csv_sampled=%d" %
            (len(tracks), len(sess), len(legacy), len(entries), checked_csv))

    def run(self):
        self.check_device()
        if self.args.verify_only:
            self.verify()
            return
        self.prune_extra_tracks()
        self.import_tracks()
        self.import_sessions()
        self.import_logs()
        self.verify()
        log("MIGRATION DONE: tracks_imported=%d skipped=%d removed=%d; "
            "sessions_imported=%d skipped=%d; logs_imported=%d skipped=%d" %
            (self.stats["tracks_imported"], self.stats["tracks_skipped"],
             self.stats["tracks_removed"], self.stats["sessions_imported"],
             self.stats["sessions_skipped"], self.stats["logs_imported"],
             self.stats["logs_skipped"]))


def main():
    ap = argparse.ArgumentParser(description="Migrate admin RaceBrick data to a 6.0 device")
    ap.add_argument("--snapshot-json", help="offline admin snapshot JSON file")
    ap.add_argument("--device", default=DEFAULT_DEVICE, help="device base URL (LAN)")
    ap.add_argument("--expect-uid", default=DEFAULT_EXPECT_UID)
    ap.add_argument("--portal", default=DEFAULT_PORTAL)
    ap.add_argument("--source-uid", default=DEFAULT_SOURCE_UID)
    ap.add_argument("--username", help="portal username (or env RACEBRICK_PORTAL_USER)")
    ap.add_argument("--password", help="portal password (or env RACEBRICK_PORTAL_PASSWORD)")
    ap.add_argument("--prune-extra-tracks", action="store_true",
                    help="delete device tracks whose UUID is not in the snapshot and unreferenced")
    ap.add_argument("--verify-only", action="store_true")
    args = ap.parse_args()

    try:
        if args.snapshot_json:
            with open(args.snapshot_json, "r", encoding="utf-8") as f:
                snapshot = json.load(f)
            log("snapshot loaded: %s (%d tracks, %d sessions, %d logs)" %
                (args.snapshot_json, len(snapshot.get("tracks") or []),
                 len(snapshot.get("sessions") or []), len(snapshot.get("logs") or [])))
        else:
            snapshot = fetch_snapshot_from_portal(args)
            log("portal snapshot loaded: %d tracks, %d sessions, %d logs" %
                (len(snapshot.get("tracks") or []), len(snapshot.get("sessions") or []),
                 len(snapshot.get("logs") or [])))
        Migration(args, snapshot).run()
        return 0
    except Exception as e:
        log("ERROR: %s" % e)
        return 1


if __name__ == "__main__":
    sys.exit(main())
