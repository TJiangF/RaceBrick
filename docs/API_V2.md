# RaceBrick API v2 — Device and Cloud Contract

- Status: **Phase 1 draft for review**
- Companion to [THREE_TIER_ARCHITECTURE.md](THREE_TIER_ARCHITECTURE.md)
- No v1 endpoint is removed in Phase 1. V2 is additive until migration is complete.

---

## 1. Common Conventions

### 1.1 Roles

- **Device API**: RaceBrick local HTTP endpoint, reached over the device AP or the same LAN.
- **Cloud API**: account and manual cloud-sync API, reached over HTTPS.
- **App**: the only coordinator between them.

### 1.2 Encoding

- Metadata: UTF-8 JSON.
- Track payload hashes: canonical JSON per RFC 8785/JCS or the shared implementation agreed in Phase 2.
- Raw telemetry: binary chunks.
- Timestamps: UTC ISO-8601 for JSON, Unix milliseconds/seconds only where explicitly stated.
- UUIDs: lowercase canonical UUID strings.

### 1.3 Device headers

```http
Authorization: Bearer <device_pair_token>
X-RaceBrick-Protocol: 2
X-Client-Id: <android-install-id>
Idempotency-Key: <uuid>          # required on mutations
If-Match: <revision_id>          # required on Track commit/delete
```

### 1.4 Cloud headers

```http
Authorization: Bearer <account_token>
Idempotency-Key: <uuid>          # required on mutations
If-Match: <revision_id>          # required on Track writes
```

### 1.5 Error envelope

```json
{
  "error": {
    "code": "version_conflict",
    "message": "base revision is stale",
    "details": {
      "current_revision_id": "…",
      "current_version": 12,
      "current_content_hash": "…"
    }
  }
}
```

Error codes:

| HTTP | Code | Meaning |
|---|---|---|
| 400 | `invalid_payload` | validation failure |
| 401 | `unauthenticated` | missing/expired token |
| 403 | `forbidden` | wrong account/device owner |
| 404 | `not_found` | object missing |
| 409 | `version_conflict` | stale base revision |
| 409 | `race_active` | device is recording/racing |
| 409 | `object_exists` | immutable object/hash conflict |
| 409 | `track_history_full` | device revision history cannot accept commit |
| 412 | `precondition_failed` | If-Match mismatch |
| 413 | `chunk_too_large` | chunk above limit |
| 416 | `invalid_range` | resumable range invalid |
| 429 | `rate_limited` | retry after delay |
| 5xx | `server_error` | retry with backoff |

### 1.6 Idempotency

- Every mutation requires `Idempotency-Key`.
- Reusing the key returns the original result; it must not create a duplicate revision.
- Objects with immutable content (Session/Lap/Telemetry chunk) are also idempotent by object ID + SHA-256.
- A same ID with a different hash returns `409 object_exists`, never an overwrite.

### 1.7 Limits

- Manifest response target: less than 1 MiB.
- Telemetry chunk: 64 KiB logical chunks, maximum upload size 256 KiB.
- Track payload: maximum 512 KiB.
- Device transfer must refuse while a race is active.

---

## 2. Device Discovery And Pairing

### 2.1 Discovery

Existing UDP discovery may advertise:

```json
{
  "type": "racebrick",
  "protocol": 2,
  "device_id": "esp32s3-32D0A8",
  "name": "RaceBrick-D0A9",
  "ip": "192.168.1.42",
  "port": 80,
  "paired": true
}
```

Discovery is read-only and reveals no session data.

### 2.2 Pairing

The device displays a short one-time code in its UI.

`POST /api/v2/pair`

```json
{
  "code": "482913",
  "client_id": "android-install-uuid",
  "client_name": "Pixel 9"
}
```

Response:

```json
{
  "device_id": "esp32s3-32D0A8",
  "token": "device-scoped-token",
  "protocol": 2,
  "expires_at": "2027-11-26T00:00:00Z"
}
```

Rules:

- The code expires after a short window and after a small number of attempts.
- The token is scoped to the device and stored in Android Keystore.
- The token can be revoked from the device UI.
- Manifest and all sync endpoints require the token.
- BLE may be used to help discover/pair, but is not required for large transfers.

---

## 3. Device Manifest

`GET /api/v2/manifest`

Read-only. No business data is changed.

```json
{
  "protocol": 2,
  "device_id": "esp32s3-32D0A8",
  "firmware": "0.9.71",
  "generated_at": "2026-11-26T10:00:00Z",
  "dataset_generation": 42,
  "tracks": [
    {
      "track_id": "4d53f65d-31fa-4a54-89f2-80a92f8a9f60",
      "name": "Shanghai Kart",
      "version": 7,
      "revision_id": "c6b4e2d0-66e4-4d4b-a0f1-06f27f6e4c12",
      "parent_revision_id": "2c9d0a13-22a4-4ca5-90b8-94dc4d09e9af",
      "content_hash": "sha256:…",
      "updated_at": "2026-11-26T09:54:00Z",
      "deleted": false
    }
  ],
  "sessions": [
    {
      "session_id": "8f0c6b46-2b89-4bf5-aa72-70eae5aa5d41",
      "track_id": "4d53f65d-31fa-4a54-89f2-80a92f8a9f60",
      "track_revision_id": "c6b4e2d0-66e4-4d4b-a0f1-06f27f6e4c12",
      "track_version": 7,
      "start_time": "2026-11-26T09:12:00Z",
      "end_time": "2026-11-26T09:34:00Z",
      "session_type": "race",
      "total_laps": 12,
      "best_lap_time_ms": 42318,
      "metadata_hash": "sha256:…",
      "laps_hash": "sha256:…",
      "telemetry": {
        "available": true,
        "format_version": 3,
        "sample_rate_hz": 25,
        "sample_count": 33000,
        "size_bytes": 660000,
        "sha256": "sha256:…",
        "chunk_count": 11
      },
      "deleted": false
    }
  ]
}
```

Manifest rules:

- Tracks include only metadata; geometry is fetched by revision.
- Sessions include metadata and telemetry availability/size; raw chunks are fetched separately.
- Device-local `histrec` preview is not exposed in v2 and is never synchronized to App or Cloud.
- Device must not include full telemetry in the manifest.

---

## 4. Device Track API

### 4.1 Read current Track or revision

```http
GET /api/v2/tracks/{track_id}
GET /api/v2/tracks/{track_id}/revisions/{revision_id}
GET /api/v2/tracks/{track_id}/revisions?limit=4
```

Current Track response:

```json
{
  "track_id": "…",
  "version": 7,
  "revision_id": "…",
  "parent_revision_id": "…",
  "content_hash": "sha256:…",
  "created_at": "2026-10-01T10:00:00Z",
  "updated_at": "2026-11-26T09:54:00Z",
  "payload": {
    "name": "Shanghai Kart",
    "location": {"label": "Shanghai", "lat": 31.23, "lon": 121.47},
    "layout": {"points": [], "closed": true, "length_m": 1200.0},
    "track_geometry": {"type": "centerline_width", "width_m": 7.0, "points": []},
    "start_finish_line": {"f": 0.12, "offset_m": 0.0, "width_m": 8.0, "heading": 1.2},
    "sector_lines": [
      {"index": 1, "f": 0.33, "start": [0.1, 0.2], "end": [0.2, 0.3]}
    ]
  }
}
```

Legacy tracks may have `location=null`, `track_geometry={type:"legacy"}`, and sector entries with fractions only.

### 4.2 Batch commit

`POST /api/v2/tracks/commit`

```json
{
  "track_id": "…",
  "base_revision_id": "…",
  "client_commit_id": "…",
  "payload": {
    "name": "Shanghai Kart",
    "location": {},
    "layout": {},
    "track_geometry": {},
    "start_finish_line": {},
    "sector_lines": []
  },
  "content_hash": "sha256:…"
}
```

Rules:

- New Track: `base_revision_id` is `null`, `track_id` is a new UUID.
- Existing Track: `base_revision_id` must equal the current head.
- Device validates geometry, ranges, sector ordering, and name.
- Device verifies `content_hash`.
- Device rejects while racing.
- Device commits one new revision atomically.
- Device retains the previous revision according to its retention policy.
- If the revision history is full, return `409 track_history_full`; do not silently evict.
- The request is idempotent by `client_commit_id`.

Response:

```json
{
  "track_id": "…",
  "version": 8,
  "revision_id": "…",
  "parent_revision_id": "…",
  "content_hash": "sha256:…",
  "committed_at": "2026-11-26T10:02:00Z"
}
```

Conflict response includes current head so the app can resolve:

```json
{
  "error": {
    "code": "version_conflict",
    "message": "base revision is stale",
    "details": {
      "current_version": 8,
      "current_revision_id": "…",
      "current_content_hash": "sha256:…",
      "current_payload": {}
    }
  }
}
```

### 4.3 Delete Track

Deletion requires explicit user authorization and an `If-Match` head.

`DELETE /api/v2/tracks/{track_id}`

- Rejected while racing.
- Creates a Track tombstone, not a Session cascade.
- Sessions retain their `track_id`/`track_revision_id` and remain readable.
- App must never delete Sessions/Laps as a side effect.

---

## 5. Device Session, Lap, And Telemetry API

All endpoints are read-only.

### 5.1 Session metadata + Lap Records

```http
GET /api/v2/sessions/{session_id}
```

Response:

```json
{
  "session_id": "…",
  "track_id": "…",
  "track_revision_id": "…",
  "track_version": 7,
  "device_id": "esp32s3-32D0A8",
  "start_time": "2026-11-26T09:12:00Z",
  "end_time": "2026-11-26T09:34:00Z",
  "session_type": "race",
  "total_laps": 12,
  "best_lap_time_ms": 42318,
  "metadata": {
    "vehicle": "DS Karting 200cc",
    "firmware": "0.9.71",
    "time_source": "gnss_utc"
  },
  "laps": [
    {
      "lap_id": "…",
      "lap_number": 1,
      "lap_time_ms": 43120,
      "sector_times_ms": [14500, 13800, 14820],
      "start_timestamp": "2026-11-26T09:13:00Z",
      "end_timestamp": "2026-11-26T09:13:43.120Z",
      "best_lap": false,
      "telemetry_reference": {
        "first_sample": 250,
        "last_sample": 3600,
        "chunk_ids": ["…"]
      },
      "content_hash": "sha256:…"
    }
  ],
  "deleted": false
}
```

Legacy sessions return empty `sector_times_ms` and a `legacy: true` marker; values are not fabricated.

### 5.2 Telemetry manifest

```http
GET /api/v2/sessions/{session_id}/telemetry
```

```json
{
  "session_id": "…",
  "format_version": 3,
  "sample_rate_hz": 25,
  "sample_count": 33000,
  "size_bytes": 660000,
  "sha256": "sha256:…",
  "chunks": [
    {
      "chunk_id": "…",
      "seq": 0,
      "offset": 0,
      "size": 65536,
      "sha256": "sha256:…"
    }
  ]
}
```

### 5.3 Telemetry chunk download

```http
GET /api/v2/sessions/{session_id}/telemetry/chunks/{chunk_id}
Range: bytes=0-262143
```

Response:

```http
200 OK / 206 Partial Content
Content-Type: application/octet-stream
Content-Length: 65536
ETag: "sha256:…"
X-Chunk-SHA256: sha256:…
Accept-Ranges: bytes
```

Rules:

- The app verifies each chunk hash.
- Interrupted chunks resume with `Range`.
- The app verifies the final telemetry SHA-256 before acknowledging.
- Raw telemetry is immutable; there is no upload/write endpoint.

### 5.4 Export

`GET /api/v2/sessions/{session_id}/export.csv`

- Read-only compatibility export.
- Includes timestamp, lap, elapsed, latitude, longitude, speed, and available quality fields.
- The app may also generate exports locally from raw chunks.

### 5.5 No session/lap mutations

The device must not expose:

- edit Session;
- delete Session from the app;
- edit Lap;
- delete Lap from the app;
- upload raw telemetry.

Deletion is an explicit device-side operation that produces a tombstone.

---

## 6. Device Acknowledgment

`POST /api/v2/sync/ack`

```json
{
  "client_id": "android-install-uuid",
  "objects": [
    {"type": "track", "id": "…", "revision_id": "…", "hash": "sha256:…"},
    {"type": "session", "id": "…", "hash": "sha256:…"},
    {"type": "telemetry", "id": "…", "chunk_ids": ["…"], "hash": "sha256:…"}
  ]
}
```

The device records successful delivery for diagnostics. It does not edit the immutable objects.

---

## 7. Cloud API v2

Base URL: `https://racebrick.tfworks.cn/api/v2`

Existing `/api/platform`, `/api/phone/v1`, and disabled `/api/device/v1` remain until migration.
Legacy `/api/device/v1/*` stays disabled (`410`); direct RaceBrick uploads use the additive
`/api/device/v2/*` endpoints in Section 11 (device-secret auth + bound account required).

### 7.1 Authentication

| Method | Path | Purpose |
|---|---|---|
| POST | `/auth/register` | register |
| POST | `/auth/login` | obtain account token |
| POST | `/auth/refresh` | refresh/renew |
| POST | `/auth/logout` | revoke |
| GET | `/me` | current user |

### 7.2 Devices

| Method | Path | Purpose |
|---|---|---|
| GET | `/devices` | owned devices |
| POST | `/devices/bind` | bind device ID |
| GET | `/devices/{device_id}` | device status |
| GET | `/devices/{device_id}/manifest` | latest cloud manifest |
| POST | `/devices/{device_id}/tombstones` | relay explicit device deletion event |

Cloud object ownership is enforced for every request. No cross-account reads.

### 7.3 Track revisions

| Method | Path | Purpose |
|---|---|---|
| GET | `/tracks/{track_id}` | current head |
| GET | `/tracks/{track_id}/revisions` | revision history |
| GET | `/tracks/{track_id}/revisions/{revision_id}` | exact revision |
| PUT | `/tracks/{track_id}/revisions/{revision_id}` | upload committed revision |
| POST | `/tracks/{track_id}/restore` | restore an old revision as new head |
| DELETE | `/tracks/{track_id}` | explicit tombstone |

Upload revision:

```json
{
  "base_revision_id": "…",
  "version": 8,
  "parent_revision_id": "…",
  "payload": {},
  "content_hash": "sha256:…",
  "created_by": "app"
}
```

Rules:

- `If-Match`/`base_revision_id` must match cloud head.
- Divergent head returns `409 version_conflict` with the cloud head and hash.
- Uncommitted app Drafts are rejected unless the app marks them committed and includes the device commit result.
- A revision already stored with the same hash is idempotent; a different hash for the same revision ID returns `409`.

Restore:

```json
{
  "source_revision_id": "…",
  "idempotency_key": "…"
}
```

- Creates a new head revision whose parent is the current head.
- Does not rewrite history.
- Does not touch Sessions.

### 7.4 Sessions, laps, and telemetry

| Method | Path | Purpose |
|---|---|---|
| GET | `/sessions/{session_id}` | metadata + laps |
| PUT | `/sessions/{session_id}` | upload immutable metadata |
| PUT | `/sessions/{session_id}/laps` | upload immutable Lap Records batch |
| GET | `/sessions/{session_id}/telemetry` | telemetry manifest |
| PUT | `/sessions/{session_id}/telemetry/chunks/{chunk_id}` | upload chunk |
| GET | `/sessions/{session_id}/telemetry/chunks/{chunk_id}` | download chunk |

Rules:

- Session/Lap/Telemetry uploads are manual cloud backup only; no client may alter an existing original.
- Re-upload with the same hash is idempotent.
- Same ID + different hash returns `409 object_exists`.
- No normal app deletion of Sessions/Laps.
- Device-originated tombstones are relayed separately and marked with origin `device`.

### 7.5 Manual cloud sync

Cloud upload and restore are user-triggered only. There is no background scheduler, automatic upload, automatic download, or automatic overwrite.

| Method | Path | Purpose |
|---|---|---|
| POST | `/cloud-sync/upload` | user-triggered incremental upload |
| GET | `/cloud-sync/status` | last upload/restore, queued objects, last error |
| GET | `/cloud-sync/manifest` | objects/chunks the cloud currently has |
| POST | `/cloud-sync/restore/preview` | dry-run restore summary |
| POST | `/cloud-sync/restore` | explicit restore after confirmation |
| GET | `/cloud-sync/jobs` | job list/status |
| GET | `/cloud-sync/jobs/{job_id}` | job detail |

Status example:

```json
{
  "last_successful_upload_at": "2026-11-20T10:00:00Z",
  "last_restore_at": null,
  "pending_object_count": 14,
  "pending_bytes": 18234123,
  "last_error": null
}
```

Restore preview:

```json
{
  "scope": "all",
  "tracks": 5,
  "sessions": 7,
  "laps": 61,
  "telemetry_bytes": 18234123,
  "conflicts": [],
  "replaces_local": true
}
```

Restore rules:

- The app must show the preview and obtain explicit confirmation before replacing local data.
- The app should keep a local rollback snapshot until the restored state is verified.
- Restore never writes to RaceBrick.
- Restoring a Track revision creates a new Track head locally; pushing it to RaceBrick still uses Draft/commit.
- There is no seven-day reminder and no automatic restore/upload in the current scope.

### 7.6 Cloud manifest

`GET /devices/{device_id}/manifest` returns the same object inventory shape as the device manifest, plus cloud revision heads.

`GET /sync/tasks` and `POST /sync/ack` support persistent queue diagnostics/acknowledgment.

### 7.7 Leaderboard

Manual only:

| Method | Path | Purpose |
|---|---|---|
| POST | `/leaderboard/entries` | submit selected lap |
| GET | `/leaderboard/tracks/{track_id}` | public rankings |

Submission includes:

- `track_id`
- `track_revision_id`
- `session_id`
- `lap_id`
- `vehicle_class`
- `lap_time_ms`
- `sector_times_ms`

Public payload must not include raw telemetry or private backup data. Server validates ownership, immutable hashes, track revision, lap time, and sector times before accepting.

---

## 8. Transfer Sequences

### 8.1 Track import

```mermaid
sequenceDiagram
    participant A as App
    participant D as RaceBrick
    A->>D: GET /manifest
    A->>D: GET /tracks/{id}/revisions/{rev}
    D-->>A: payload + hash
    A->>A: verify + store TrackRevision
    A->>D: POST /sync/ack
```

### 8.2 Track commit

```mermaid
sequenceDiagram
    participant A as App DraftManager
    participant D as RaceBrick
    A->>D: GET /tracks/{id}
    A->>A: compare head with Draft base
    A->>D: POST /tracks/commit (Idempotency-Key)
    D->>D: validate + atomic revision write
    D-->>A: revision_id + hash
    A->>A: verify + clear sent Draft generation
```

### 8.3 Session metadata and raw telemetry

```mermaid
sequenceDiagram
    participant A as App
    participant D as RaceBrick
    A->>D: GET /sessions/{id}
    D-->>A: metadata + Lap Records
    A->>D: GET /sessions/{id}/telemetry
    D-->>A: chunk manifest
    loop missing chunks
        A->>D: GET chunk (Range)
        D-->>A: bytes + SHA-256
        A->>A: verify chunk
    end
    A->>A: verify final telemetry hash
    A->>D: POST /sync/ack
```

---

## 9. Migration Notes

- V1 endpoints remain during migration.
- No v1 full-snapshot replacement may be used by the new app.
- Device v2 records retain legacy slot/epoch fields only for one-time migration:
  - `legacy_slot`
  - `legacy_epoch_id`
- Existing Sessions get deterministic UUIDs during device migration:
  `uuidv5(device_id, "session:" + legacy_epoch_id + ":" + slot + ":" + content_hash)`.
- Existing Tracks get generated `track_id` UUIDs and revision `v1`; the original slot is retained as `legacy_slot`.
- Device `histrec` records stay local and are excluded from v2 manifests, App storage, and Cloud backup.
- The App must render canonical Raw RaceSessions directly; it must not depend on `/api/logs` or `histrec` for Race Log display.

---

## 10. Security And Integrity Requirements

- Pairing tokens are stored in Android Keystore; account tokens are never logged.
- All cloud object requests enforce owner/device scope.
- Telemetry and Track payloads are content-hashed before acknowledgment.
- No silent overwrite on version mismatch.
- No cascade deletion of immutable Sessions when a Track is deleted.
- Transfer writes are atomic: temporary file/chunk + verify + rename.
- Device commit is atomic across header/index/data slot.
- App preserves Drafts across restart, network loss, and commit failure.
- Manual cloud-sync tasks survive app restart.
- Idempotency keys are retained long enough to cover retry windows.
- Request bodies and raw telemetry are not written to logs.

---

## 11. Direct Device Race Upload (4G / WiFi, Phase 1)

This section is the shared contract for automatic/manual RaceBrick device uploads to the
bound account space. It is additive to the existing `/api/platform/*`, `/api/phone/v1/*`
and `/api/v2/*` endpoints; legacy `/api/device/v1/*` remains disabled (`410`).

### 11.1 Roles And Account Binding

- The device owns a stable `device_uid` (MAC-derived, e.g. `esp32s3-774ED0`) and a random
  `device_secret` persisted in device NVS. The secret is sent only over TLS in the
  `X-Device-Secret` header and is never logged.
- The account binds the device by UID using existing `POST /api/platform/bind` (web/Android
  login). A device row may already exist with `owner_id` set and `secret_hash` empty; the
  first device registration attaches/verifies `secret_hash` without changing `owner_id`.
  Once a `secret_hash` exists it can never be replaced by a different secret (`401`).
- Device uploads are only accepted when `devices.owner_id IS NOT NULL` and the secret
  matches `devices.secret_hash`. An unbound device gets `409 device_not_bound` and keeps
  its upload queue local. Bound device data belongs to the owning account and is scoped
  by `device_uid`.
- No device-scoped account token is stored on the device in Phase 1; the device only uses
  its own secret. Account web/Android see uploaded data through the existing account APIs.

### 11.2 Device Upload Endpoints

All endpoints require HTTPS and `X-Device-Secret: <device_secret>` (except `register` may
also accept it in the same header). Error bodies use FastAPI `{"detail": "..."}` or the
Section 1.5 envelope; status codes below are normative.

#### Register / refresh device identity

`POST /api/device/v2/register`

```json
{
  "device_uid": "esp32s3-774ED0",
  "board": "ESP32-S3",
  "fw": "0.9.x"
}
```

Response `200`:

```json
{"ok": true, "created": false, "device_uid": "esp32s3-774ED0", "bound": true,
 "account": "admin"}
```

- Creates the device row if missing (`owner_id` stays null until account binds it).
- If the row exists with `secret_hash=null`, stores the hash of the supplied secret.
- If `secret_hash` exists and does not match, returns `401 device_auth_failed`.
- Updates `fw`/`board`/`last_seen`; `account` is the owning account's username
  (`null` when unbound) so the device `ACCOUNT` page can display the logged-in
  account status. No email, token, or other account data is returned.

#### Cloud state for device sync markers

`GET /api/device/v2/devices/{uid}/state`

Response `200`:

```json
{
  "ok": true,
  "bound": true,
  "account": "admin",
  "revision": 42,
  "data_version": 7,
  "sessions": [{"session_uuid": "…", "device_hash": "…"}],
  "tracks": [{"track_uuid": "…", "revision_id": "…"}]
}
```

- `sessions` lists non-deleted cloud sessions for this device; `device_hash` is the
  session's `payload.content_hash` when present (may be null for legacy phone uploads).
- `bound=false` returns `account=null` and empty `sessions`/`tracks` arrays (still
  authenticated as the device; unbound devices may use this to discover when binding
  completes). `account` is the owner username when bound, else `null`.
- The device marks a local session uploaded if its `session_uuid` appears in `sessions`
  (UUID presence is authoritative; hashes are diagnostic only because legacy phone
  uploads may have a different canonical digest).

#### Upload one committed race session

`POST /api/device/v2/devices/{uid}/sessions`

Request body (same session/track payload shape as phone relay, single object):

```json
{
  "fw": "0.9.x",
  "board": "ESP32-S3",
  "track": {
    "local_id": 5,
    "payload": {
      "id": 5,
      "uuid": "…",
      "version": 3,
      "revision_id": "…",
      "name": "Kangqiao",
      "geo": true,
      "length_m": 1234.5,
      "width": 7.0,
      "start_width": 8.0,
      "start_f": 0.12,
      "reverse": false,
      "start_offset": 0.0,
      "glat0": 31.23,
      "glon0": 121.47,
      "nscale": 0.1,
      "nox": 0.0,
      "noy": 0.0,
      "sections": [],
      "points": [[0.0, 0.0]]
    }
  },
  "session": {
    "local_slot": 15,
    "payload": {
      "slot": 15,
      "id": 1796216224,
      "session_uuid": "…",
      "track": 5,
      "track_uuid": "…",
      "track_revision_id": "…",
      "track_version": 3,
      "track_name": "Kangqiao",
      "start": 1796216224,
      "end": 1796216567,
      "duration_ms": 343565,
      "samples": 5518,
      "sample_size": 24,
      "laps": 5,
      "deleted_laps": 0,
      "lap_times": [42.1, 41.8],
      "lap_ids": ["…"],
      "content_hash": "<device data_hash hex>"
    },
    "csv_gzip_b64": "<base64(gzip(Format,3 CSV))>"
  }
}
```

- `track` is optional but recommended so the account can draw a track that was never
  phone-synced; server upserts it idempotently by `content_hash`.
- `session.csv_gzip_b64` is the gzip-compressed `Format,3` CSV produced by the device
  (timestamp, lap, elapsed, lat, lon, speed, accuracy, sats, fix_type). Server decodes it
  and reuses existing `_process_session()` parsing for laps/statistics/traces. Body limit
  5 MiB; otherwise `413 chunk_too_large`.
- `local_slot` is a hint only. Identity is `session_uuid`; server must never overwrite a
  different session UUID. If a different UUID already occupies the incoming `local_slot`,
  move/retire that existing row to a free slot before inserting the new session.
- Idempotency: same `session_uuid` + same canonical content/CSV digest returns `200`
  with `"already": true` and does not bump revision/data_version. Same `session_uuid` with
  a different digest returns `409 object_exists` without overwriting the stored session
  (device treats `object_exists` as "cloud already has this session" and marks it uploaded
  after refreshing state). A retried request must not create duplicate rows or history.
- Origin protection for phone relay: rows created/updated by direct device upload carry
  origin `device` (e.g. `uploaded_via='device'` on tracks/sessions). A legacy
  `POST /api/phone/v1/devices/{uid}/sync` with `replace=true` must not mark
  `origin='device'` rows deleted; legacy/phone rows keep existing replace behavior.
- On a successful new upload: bump `devices.data_version`, update `last_seen` /
  `last_sync_at`, return the global/device revision. The server may store a lightweight
  sync-history marker or leave full-snapshot history to legacy phone sync, but must not
  lose the session from account APIs (`/api/platform/devices/{uid}`, `/snapshot`, `/state`).

Response `200`:

```json
{
  "ok": true,
  "session_uuid": "…",
  "already": false,
  "revision": 43,
  "data_version": 8,
  "synced_at": 1796216600
}
```

Error codes: `400 invalid_payload`, `401 device_auth_failed`, `403 forbidden`,
`409 device_not_bound`, `409 object_exists`, `413 chunk_too_large`, `429 rate_limited`,
`5xx server_error`.

### 11.3 Firmware Upload UX And Sync State

- After a race log is committed by the device, the device asks the user whether to upload:
  `UPLOAD TO CLOUD?` with `YES`/`NO` and an estimated time/bytes line. In 4G mode the
  estimate is calculated from the compressed CSV size (measured ~14 gzip bytes/sample,
  base64 ~19 bytes/sample + ~10 KB metadata) and a conservative 4G upload rate (default
  ~2 KiB/s + ~5 s connection overhead; updated from the last successful upload with a
  floor of 256 B/s; values >=60 s display as minutes, e.g. `~1M2S` / `~1分2秒`); WiFi mode
  shows a WiFi estimate when STA is connected. If no network is available the prompt
  indicates no network and saves locally only.
- Upload transport prefers WiFi STA when connected to an internet-capable network and
  falls back to ML307C 4G DTU TLS; the device uses the same request body/endpoint.
- The device persists per-session upload state keyed by `session_uuid` (uploaded vs not
  uploaded) and reconciles with `GET /state` on register/online. It shows a visible sync
  marker per row on the RACE LOG list and shows status in RACE LOG detail; opening an
  unuploaded session provides a manual re-upload action. Upload runs in a background
  task (UI/nav not blocked), is retried with backoff when offline/network error, survives
  reboot for queued uploads, and never treats `device_not_bound` as success.
- 4G/WiFi are unavailable in power-save mode; pending uploads stay queued until network
  returns. CSVs, secrets, and raw telemetry are never logged.

### 11.4 Android Client Data Policy (Phase 1)

- Android is a **cloud pull client** for race data: it reads server data via existing
  `GET /api/phone/v1/devices/{uid}/snapshot`, `/state`, `/changes` and caches it locally
  for offline viewing. Android must **not** call `POST /api/phone/v1/devices/{uid}/sync`
  or otherwise push device snapshots to the cloud.
- Normal Android ↔ device interaction is Bluetooth-only (navigation frames, media
  commands, device keys/settings commands already carried over BLE). Android must not
  perform device HTTP data sync (no hotspot device snapshot/import/export/upload, no
  device track/session mutation HTTP calls, no remote track image/font HTTP transfers).
  Features that require writing data to the device over HTTP are hidden/disabled in this
  phase (or explicitly reported as unsupported); server-backed library/sharing/public
  leaderboard and offline cloud cache remain.
- Android app version increments for the build (current 1.0.39/165 → next patch) and
  produces a debug APK; report its absolute path and SHA-256.

### 11.5 Race Start Clap Slate Sync Code

- At race start the device shows a theme-independent, full-screen high-contrast slate
  (white background, thick black border, large black text) for ~2.0 seconds so a GoPro /
  action camera filming the screen can capture multiple clean frames despite rolling
  shutter and LCD/PWM flicker. Avoid QR codes, checkerboards, thin lines, or animations
  for this marker.
- The slate shows `RACE START`, a large **sync code**, the track name, and the local
  UTC+8 date/time. The sync code is deterministic from the session UUID:
  `sync_code = uppercase(hex(session_uuid with dashes removed)[0:8])`
  (example UUID `a1b2c3d4-…` → `A1B2C3D4`). No extra wire field is required.
- The same `SYNC <code>` is displayed in the device Race Log detail, Android Race Log
  cards/details, and the account web Race Log cards so a video clip's slate frame can be
  matched to its Race Log unambiguously.
- The slate is triggered when entering the RACE screen (after vehicle selection and
  `race_store_begin`, before the start-line crossing/outlap) so it does not hide the
  live race timer at the start-line crossing. Input is ignored during the 2-second slate
  and the normal race screen resumes afterward.


### 11.6 Race Log G Values And T0 Anchor (Phase 1)

- New raw race sessions use a 28-byte sample record (`sample_size=28`, `race_sample_v4_t`):
  `t_ms` (uint32), `lat_e7` (int32), `lon_e7` (int32), `speed10` (uint16, 0.1 km/h),
  `accuracy_cm` (uint16), `lap` (uint16), `sats` (uint8), `fix_type` (uint8),
  `flags` (uint8), `reserved` (uint8), `reserved2[2]` (uint8[2]),
  `g_lat_mg` (int16, milli-g, +right), `g_long_mg` (int16, milli-g, +forward).
  Legacy 24-byte sessions remain readable; their G values are treated as unavailable/0.
  G values come from the calibrated MPU6050 vehicle-frame `right`/`forward` acceleration
  (`app_imu_axes`) and are sampled with the GNSS sample; 0 when IMU is unavailable.
- CSV export/upload for sessions with `sample_size >= 28` appends two columns after
  `fix_type`: `g_lat_g,g_long_g` (values in g = mg/1000, 3 decimals). Legacy sessions
  keep their existing 10-column CSV. Consumers must ignore unknown trailing columns.
- Uploaded session payload adds `g_available: true` plus:
  - `t0_anchor: "first_lap_flash"`
  - `t0_offset_ms`: milliseconds from race screen entry / `start_epoch` to the first
    start-line crossing LED lap flash (the race-data t0 anchor).
  The raw sample `t_ms` time base is the same first start-line crossing (`t0 = LED lap
  flash onset`), so future video overlays can align the first lap LED flash frame to
  Race Log t=0. Legacy sessions have no t0 anchor (`t0_offset_ms` absent, header
  reserved fields 0). On-device `race_hdr_t` stores the anchor in `reserved_v =
  t0_offset_ms` and `reserved_w = 0x5430464C` ("T0LF" magic) when valid.
- Server summary lap `points` keep `[x, y, kmh, elapsed]` for legacy CSVs and append
  `[g_lat_g, g_long_g]` when the uploaded CSV carries G columns.
- The existing crossing LED lap flash is reused as the visual t0 anchor; no extra
  start-line flash/marker is added. The start-screen clap slate still identifies the
  session code; `start_epoch + t0_offset_ms` gives the coarse absolute t0 time.


### 11.7 Cloud Track Edit Sync (Web → Server → Device; App cloud-pull)

Track geometry/start-line edits made in the account web (`PATCH /api/platform/devices/{uid}/tracks/{local_id}`)
are authoritative cloud revisions and must be discoverable by the device without an
inbound connection:

- **Revision marker**: every successful web edit increments the track's
  `version` (`track_version`) by 1, assigns a new `revision_id` UUID with
  `parent_revision_id = previous revision_id`, writes the same `uuid/version/
  revision_id/parent_revision_id` into `payload`, inserts a `track_revisions` row
  (`created_by='web'`), and sets `tracks.uploaded_via='web'`. The payload also
  contains computed WGS84 start-line fields `line_lat`, `line_lon` (degrees) and
  `line_hdg` (radians, includes `reverse` and `start_offset`), plus optional `start`.
- **Cloud state**: `GET /api/device/v2/devices/{uid}/state` keeps its shape and
  extends each entry in `tracks` to:
  `{"track_uuid":"…","local_id":17,"version":14,"revision_id":"…","name":"Lisu"}`.
  `revision_id` is the modification marker the device compares with its local
  track revision UUID. `local_id` is informational only (device store slots may
  differ; always match by `track_uuid`).
- **Track fetch**:
  `GET /api/device/v2/devices/{uid}/tracks/{track_uuid}` with `X-Device-Secret`
  (same auth as state; bound required → unbound `409 device_not_bound`; missing or
  deleted `404 not_found`). Response `200`:
  ```json
  {"ok": true, "track": {
    "local_id": 17, "track_uuid": "…", "name": "Lisu",
    "version": 14, "revision_id": "…", "parent_revision_id": "…",
    "content_hash": "sha256-hex", "updated_at": 1798560000,
    "payload": {
      "id": 17, "uuid": "…", "version": 14, "revision_id": "…",
      "parent_revision_id": "…", "name": "Lisu", "geo": true,
      "length_m": 443.2, "width": 5.0, "start_width": 14.2,
      "start_f": 0.219, "start_offset": 1.4, "reverse": false,
      "glat0": 31.1875, "glon0": 121.5013, "nscale": 0.009631008,
      "nox": 0.803393, "noy": 0.493793,
      "line_lat": 31.1875123, "line_lon": 121.5013456, "line_hdg": 1.2345,
      "sections": [], "points": [[0.8153, 0.5061], "…"]
    }
  }}
  ```
  The payload is the canonical normalized track (`points` cyclic, ~480 points)
  enriched with `line_lat/line_lon/line_hdg` if not already present. Body stays
  below the device 64 KiB RX buffer (~15–20 KB per track).
- **Device auto sync** (no user action): on boot / network-online and whenever
  `/state` succeeds (existing 120 s bound poll), the device compares each cloud
  `revision_id` with its local track `rev_id` (matched by `track_uuid`):
  - equal → `SYNCED`;
  - different and `cloud.version > local.revision` or (`cloud.version == local.revision`
    and revision differs) → `UPDATE` (cloud wins) → download payload and apply;
  - `cloud.version < local.revision` → `LOCAL_NEWER` (do not auto-downgrade local
    track);
  - no matching cloud `track_uuid` → `LOCAL_ONLY`;
  - before a state response / unbound → `UNKNOWN`.
  Applying a downloaded track preserves the local store slot (race logs reference
  `track_slot`), local best/hasBest/lapTarget when absent, validates points/georef/
  UUID/revision, updates flash track in place, refreshes `g.tracks[]` / current
  engine track and map, and defers while a race/new-track recording is active.
- **Manual sync**: account page PUSH triggers state+track sync; track list/detail
  long-press PUSH triggers a manual force sync (downloads changed tracks even if
  cloud version is lower; explicit user action). Track list/detail shows a sync
  badge/status (`SYNCED`/`UPDATE`/`LOCAL`/`LOCAL NEWER`/`SYNCING`/`UNKNOWN`).
- **Web edit authority**: direct device session uploads include a track snapshot
  (`track`), but must not overwrite an existing cloud track with `uploaded_via='web'`
  (web-edited geometry stays authoritative; session upload still succeeds).
  `/api/phone/v1/devices/{uid}/snapshot` returns the updated track payload and
  revision; Android's read-only snapshot refresh and iOS device load/pull-to-refresh
  pick up the new track without any device HTTP call.


### 11.8 Device Track Upload (local track → cloud)

Manual per-track upload from the device (Track Edit → edit page → `UPLOAD TRACK`),
separate from the existing race-session upload prompt (which is unchanged).
Endpoint uses the same device-secret auth as Section 11.2 and requires a bound
account.

`POST /api/device/v2/devices/{uid}/tracks`

Headers: `X-Device-Secret: <device_secret>`, `Content-Type: application/json`.
Body limit 512 KiB (`413 chunk_too_large`).

```json
{
  "fw": "0.9.x",
  "board": "ESP32-S3",
  "track": {
    "local_id": 12,
    "payload": {
      "id": 12,
      "uuid": "d5ea9fcc-4bd6-4ff2-b361-fd9ef6afb74a",
      "version": 18,
      "revision_id": "365b18f6-1991-4bfe-8b2b-11fd8eb34e03",
      "parent_revision_id": "…",
      "name": "康桥",
      "geo": true,
      "length_m": 925.6,
      "width": 5.0,
      "start_width": 10.0,
      "start_f": 0.0687,
      "reverse": false,
      "start_offset": 0.0,
      "glat0": 31.7873027,
      "glon0": 119.8739743,
      "nscale": 0.003965799,
      "nox": 0.236643,
      "noy": 0.763914,
      "sections": [],
      "points": [[0.2417, 0.767], "…"]
    }
  }
}
```

Rules:

- `payload.uuid` is required (canonical UUID); payload must contain name/geo/
  points etc. and passes the same sanitisation as other track uploads
  (`invalid_payload` → `400`).
- Identity is `track_uuid`: an existing cloud track with the same UUID is
  updated to the incoming payload (manual explicit upload makes local the cloud
  head, even if the old row had `uploaded_via='web'`); `uploaded_via` becomes
  `'device'`, `track_version`/`revision_id`/`parent_revision_id` are taken from
  the payload (fallback deterministic revision UUID if absent), and the track
  row is un-deleted.
- New local tracks (`track_uuid` not yet on server) are inserted with
  `uploaded_via='device'`; if the requested `local_id` is already used by a
  different track UUID, the server assigns the next free `local_id`
  (`max(local_id)+1`) and returns it in the response (device matches by UUID).
- Derived cached fields normalization: before content-hash comparison or
  storage, the server enriches the cleaned payload with the same server-derived
  fields written by web track edits: `line_lat/line_lon/line_hdg` via
  `_payload_line_fields()` and `start` (`{lat,lon,hdg}`) via
  `_edit_start_info()` when the track is geo-valid and those fields are absent.
  Existing `line_*`/`start` values already present in the payload are preserved.
  Device payloads do not carry these derived fields, so uploading an unchanged
  local track (e.g. after web edit) must still be recognized as idempotent and
  must not strip the stored derived fields.
- Same UUID with identical canonical payload content hash (after the derived
  fields normalization above; compare normalized existing vs normalized incoming)
  is idempotent: `already: true`, no DB revision/data_version bump, stored
  payload/derived fields untouched.
- Slot/id normalization for comparison and updates: the cloud row `local_id`
  is server-side metadata and may differ from the device store slot (the device
  matches tracks by UUID). When updating an existing UUID row, keep the existing
  cloud `local_id` unchanged; normalize both existing and incoming payload
  `id` fields to that effective cloud `local_id` before content-hash comparison
  and storage. Uploading an unchanged local track from a device slot different
  from the cloud `local_id` must therefore still return `already: true` and must
  not move `local_id` or bump revision/data_version. For a new UUID, assign the
  requested `local_id` if free (else next free `max+1`) and store that effective
  `local_id` in payload `id`.
- Numeric precision normalization for comparison: device payloads serialize
  numbers with device precision (`length_m/width/start_width` 1 decimal,
  `start_offset` 2, `start_f` 4, `glat0/glon0` 7, `nscale` 9, `nox/noy` 6,
  `points` 4, `line_lat/line_lon/line_hdg` 7, `start.hdg` 5, etc.) while web
  edited rows may store more decimals (e.g. `nscale` 12, `nox/noy` 8,
  `length_m` 2). Before comparing normalized existing vs normalized incoming
  hashes, quantize those numeric fields on both copies to the device precision
  above (`points` each coordinate 4 decimals; `length_m/width/start_width` 1;
  `start_f` 4; `start_offset` 2; `glat0/glon0/line_lat/line_lon` 7;
  `nscale` 9; `nox/noy` 6; `line_hdg` 7; `start.hdg` 5). Hash equality after
  derived-field + slot/id + precision normalization means `already: true` and
  leaves stored payload/precision untouched. When content actually changes,
  store the enriched incoming payload (device precision) so later identical
  uploads also match.
- When an existing cloud track is updated and its name changed, linked
  `sessions.track_name` rows for that `track_uuid` are updated to the new name
  (immutable session payload/csv/hash are not modified).
- On a successful new/updated upload: bump global revision + `devices.data_version`,
  update `devices.last_seen/last_sync_at/fw/board`; response includes the new
  values so the device can update its cloud state cache to `SYNCED`.
- Auth/errors: `401 device_auth_failed`, `409 device_not_bound`,
  `400 invalid_payload`, `413 chunk_too_large`, `5xx server_error`.

Response `200`:

```json
{
  "ok": true,
  "track_uuid": "d5ea9fcc-4bd6-4ff2-b361-fd9ef6afb74a",
  "local_id": 12,
  "name": "康桥",
  "version": 18,
  "revision_id": "365b18f6-1991-4bfe-8b2b-11fd8eb34e03",
  "created": false,
  "already": false,
  "revision": 43,
  "data_version": 8,
  "synced_at": 1798800000
}
```

- Device UX: `UPLOAD TRACK` in the per-track edit page (one track at a time,
  non-blocking worker; toast `UPLOADING TRACK...` / `TRACK UPLOADED` /
  `TRACK UPLOAD FAILED` / `NOT BOUND` / `NO NETWORK` / `POWER SAVE` /
  `TRACK UPLOAD BUSY`; success updates local cloud-track cache so the badge
  shows `SYNCED`).
- Global cloud pull (all tracks latest) remains the existing
  `cloud_sync_request_track_sync(false)` via a dedicated top item on the Track
  Edit list page (`CLOUD SYNC`), not inside each track's edit page.
- Existing session upload track snapshots and the `UPLOAD TO CLOUD?` race-log
  prompt remain unchanged; session snapshot uploads still do not overwrite
  `uploaded_via='web'` tracks (web authority for automatic snapshots only).
