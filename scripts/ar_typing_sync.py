#!/usr/bin/env python3
"""
AR Typing Platform -> Firebase Realtime Database Daily Sync (Free Tier Compliant, 05:00 AM IST).

Rules strictly followed:
  1. Never requests the last 6 days (today-0d .. today-6d), respecting free account platform restrictions.
  2. Uses the 4-day eligible rolling window starting 7 days ago: [today-7d, today-8d, today-9d, today-10d].
  3. Requests at most 3 passages per language per date (en, hi Mangal Inscript) -- never 6/lang.
     Attempts up to 3 English + 3 Hindi (prioritizing 1E + 1M + 1H authentically), gracefully stopping
     if free daily quota stops partway through (preserving everything fetched so far).
  4. Keeps valid rolling passages separated strictly by language ('en' vs 'hi', never mixed).
  5. Never fails the workflow when passages are unavailable or quota limits are hit: preserves
     existing Firebase data safely and exits 0 (success).
"""
import argparse
import base64
import datetime
import http.cookiejar
import json
import os
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

try:
    from zoneinfo import ZoneInfo
    IST = ZoneInfo("Asia/Kolkata")
except Exception:
    IST = datetime.timezone(datetime.timedelta(hours=5, minutes=30), "IST")

FREE_MIN_LAG_DAYS = 7
WINDOW_DAYS = 4
DEFAULT_PER_LANG_LIMIT = 3

DIFF_BUCKET = {"E": "easy", "M": "medium", "H": "hard"}
DIFF_LABEL = {"E": "Easy", "M": "Moderate", "H": "Hard"}
LANG_MAP = {
    "en": {"id": 1, "name": "English", "layout": "Standard"},
    "hi": {"id": 3, "name": "Hindi", "layout": "Mangal Inscript"},
}


class QuotaOrUnavailableStop(Exception):
    """Raised cleanly when free-account quota or upstream unavailability prevents further fetches."""


def b64url(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def ist_today_date(override_today: str = "") -> datetime.date:
    if override_today:
        return datetime.date.fromisoformat(override_today)
    return datetime.datetime.now(IST).date()


def eligible_window_dates(today_ist: datetime.date) -> list[str]:
    """Return [today-7d, today-8d, today-9d, today-10d] in Asia/Kolkata."""
    return [
        (today_ist - datetime.timedelta(days=FREE_MIN_LAG_DAYS + i)).isoformat()
        for i in range(WINDOW_DAYS)
    ]


def assert_free_eligible_date(date_iso: str, today_ist: datetime.date):
    lag = (today_ist - datetime.date.fromisoformat(date_iso)).days
    if lag < FREE_MIN_LAG_DAYS:
        raise RuntimeError(f"Policy violation: refusing to query restricted date {date_iso} (lag={lag} < 7)")


def get_firebase_auth_param(sa_json_str: str, token_override: str) -> tuple[str, str]:
    """Return ('access_token'|'auth', token) for Firebase RTDB Admin REST API."""
    if token_override:
        return ("access_token", token_override) if "." in token_override and len(token_override) > 80 else ("auth", token_override)
    if not sa_json_str:
        return "", ""

    sa = json.loads(sa_json_str) if sa_json_str.strip().startswith("{") else json.load(open(sa_json_str, "r", encoding="utf-8"))
    now = int(time.time())
    hdr = b64url(json.dumps({"alg": "RS256", "typ": "JWT"}).encode("utf-8"))
    claims = b64url(json.dumps({
        "iss": sa["client_email"],
        "scope": "https://www.googleapis.com/auth/userinfo.email https://www.googleapis.com/auth/firebase.database",
        "aud": sa.get("token_uri", "https://oauth2.googleapis.com/token"),
        "exp": now + 3600,
        "iat": now,
    }).encode("utf-8"))
    signing_input = f"{hdr}.{claims}".encode("ascii")

    with tempfile.NamedTemporaryFile("w", delete=False, encoding="utf-8") as kf:
        kf.write(sa["private_key"])
        kpath = kf.name
    try:
        proc = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", kpath],
            input=signing_input,
            capture_output=True,
            check=True,
        )
        sig = b64url(proc.stdout)
    finally:
        try:
            os.remove(kpath)
        except OSError:
            pass

    assertion = f"{hdr}.{claims}.{sig}"
    body = urllib.parse.urlencode({
        "grant_type": "urn:ietf:params:oauth:grant-type:jwt-bearer",
        "assertion": assertion,
    }).encode("utf-8")
    req = urllib.request.Request(sa.get("token_uri", "https://oauth2.googleapis.com/token"), data=body, method="POST")
    with urllib.request.urlopen(req, timeout=20) as resp:
        tok = json.loads(resp.read().decode("utf-8"))["access_token"]
    return "access_token", tok


def http_json_with_retry(opener, method: str, url: str, payload=None, headers=None, retries: int = 3):
    last_err = None
    for attempt in range(retries):
        try:
            data = None if payload is None else json.dumps(payload).encode("utf-8")
            hdrs = {"User-Agent": "TypingMaestro-ARSync/2.0"}
            if headers:
                hdrs.update(headers)
            if data is not None and "Content-Type" not in hdrs:
                hdrs["Content-Type"] = "application/json"
            req = urllib.request.Request(url, data=data, headers=hdrs, method=method)
            with opener.open(req, timeout=25) as resp:
                raw = resp.read().decode("utf-8")
                return resp.status, (json.loads(raw) if raw and raw != "null" else None)
        except urllib.error.HTTPError as e:
            body = e.read().decode("utf-8", errors="replace")
            if e.code in (401, 403, 404, 429):
                return e.code, body
            last_err = RuntimeError(f"HTTP {e.code} on {url}: {body[:240]}")
        except Exception as e:
            last_err = e
        if attempt + 1 < retries:
            time.sleep(1.5 * (2 ** attempt))
    raise last_err


class FirebaseRtdb:
    def __init__(self, db_url: str, auth_param: str, auth_val: str, retries: int = 3):
        self.db_url = db_url.rstrip("/")
        self.auth_param = auth_param
        self.auth_val = auth_val
        self.retries = retries
        self.opener = urllib.request.build_opener()

    def _url(self, path: str) -> str:
        p = path.strip("/")
        base = f"{self.db_url}/{p}.json" if p else f"{self.db_url}/.json"
        if self.auth_param and self.auth_val:
            return f"{base}?{self.auth_param}={urllib.parse.quote(self.auth_val, safe='')}"
        return base

    def get(self, path: str):
        code, res = http_json_with_retry(self.opener, "GET", self._url(path), retries=self.retries)
        if code == 404:
            return None
        if code >= 400:
            raise RuntimeError(f"RTDB GET {path} failed ({code}): {res}")
        return res

    def put(self, path: str, obj):
        code, res = http_json_with_retry(self.opener, "PUT", self._url(path), payload=obj, retries=self.retries)
        if code >= 400:
            raise RuntimeError(f"RTDB PUT {path} failed ({code}): {res}")
        return res

    def patch(self, path: str, obj: dict):
        code, res = http_json_with_retry(self.opener, "PATCH", self._url(path), payload=obj, retries=self.retries)
        if code >= 400:
            raise RuntimeError(f"RTDB PATCH {path} failed ({code}): {res}")
        return res


class ArPlatformClient:
    def __init__(self, web_base: str, api_base: str, today_ist: datetime.date, retries: int = 3):
        self.web_base = web_base.rstrip("/")
        self.api_base = api_base.rstrip("/")
        self.today_ist = today_ist
        self.retries = retries
        self.cj = http.cookiejar.CookieJar()
        self.opener = urllib.request.build_opener(urllib.request.HTTPCookieProcessor(self.cj))
        self.opener.addheaders = [("User-Agent", "Mozilla/5.0 (TypingMaestro-Sync)")]
        self.jwt = ""
        self.is_subscribed = False

    def login(self, email: str, password: str) -> dict:
        _, csrf_obj = http_json_with_retry(self.opener, "GET", f"{self.web_base}/api/auth/csrf", retries=self.retries)
        csrf = csrf_obj["csrfToken"]
        form = urllib.parse.urlencode({
            "email": email,
            "password": password,
            "csrfToken": csrf,
            "json": "true",
            "callbackUrl": f"{self.web_base}/",
        }).encode("utf-8")
        req = urllib.request.Request(
            f"{self.web_base}/api/auth/callback/credentials",
            data=form,
            headers={"Content-Type": "application/x-www-form-urlencoded"},
            method="POST",
        )
        with self.opener.open(req, timeout=25) as resp:
            if resp.status >= 400:
                raise RuntimeError(f"Login callback failed HTTP {resp.status}")

        _, sess = http_json_with_retry(self.opener, "GET", f"{self.web_base}/api/auth/session", retries=self.retries)
        if not isinstance(sess, dict) or not sess.get("user"):
            raise RuntimeError("AR Typing session missing user after login")
        user = sess["user"]
        tokens = user.get("tokens") or {}
        self.jwt = tokens.get("access", "")
        self.is_subscribed = bool(user.get("is_subscribed", False))
        if not self.jwt:
            raise RuntimeError("AR Typing JWT access token missing in session")
        return user

    def list_passages(self, lang_id: int, date_iso: str) -> list[dict]:
        assert_free_eligible_date(date_iso, self.today_ist)
        hdr = {"Authorization": f"JWT {self.jwt}"}
        url = f"{self.api_base}/learning/passages/?language={lang_id}&created_at={date_iso}"
        code, res = http_json_with_retry(self.opener, "GET", url, headers=hdr, retries=self.retries)
        if code == 404:
            return []
        if code in (403, 429):
            raise QuotaOrUnavailableStop(f"Listing blocked (HTTP {code}) for lang={lang_id} date={date_iso}: {res}")
        if code >= 400:
            raise RuntimeError(f"Passage list HTTP {code} for lang={lang_id} date={date_iso}: {res}")
        if isinstance(res, dict):
            return res.get("results") or []
        return res if isinstance(res, list) else []

    def fetch_passage_detail(self, pid) -> dict:
        hdr = {"Authorization": f"JWT {self.jwt}"}
        url = f"{self.api_base}/learning/passages/?id={urllib.parse.quote(str(pid))}"
        code, res = http_json_with_retry(self.opener, "GET", url, headers=hdr, retries=self.retries)
        if code in (403, 429, 404):
            raise QuotaOrUnavailableStop(f"Detail quota/limit reached (HTTP {code}) for id={pid}: {res}")
        if code >= 400:
            raise RuntimeError(f"Passage detail HTTP {code} for id={pid}: {res}")
        item = res[0] if isinstance(res, list) and res else res
        if not isinstance(item, dict):
            raise QuotaOrUnavailableStop(f"Unexpected detail payload for id={pid}: {res}")
        detail_msg = str(item.get("detail") or item.get("message") or "").lower()
        if not (item.get("passage_text") or "").strip() and any(k in detail_msg for k in ("limit", "quota", "subscrib", "exceed")):
            raise QuotaOrUnavailableStop(f"Platform free-tier limit note for id={pid}: {detail_msg}")
        return item


def select_up_to_limit(raw_list: list[dict], limit: int = DEFAULT_PER_LANG_LIMIT) -> tuple[list[dict], dict]:
    """
    Strictly preserves authentic platform difficulty codes (E, M, H).
    Selects up to `limit` (default 3) passages per language prioritizing 1 E + 1 M + 1 H,
    then filling remaining authentic slots up to `limit` if a difficulty bucket is absent.
    Never fabricates or reclassifies difficulty codes.
    """
    seen_ids = set()
    by_code = {"E": [], "M": [], "H": []}
    for item in raw_list:
        pid = str(item.get("id", "")).strip()
        diff = str(item.get("difficulty", "")).strip().upper()
        if not pid or pid in seen_ids or diff not in by_code:
            continue
        seen_ids.add(pid)
        by_code[diff].append(item)

    chosen = []
    chosen_ids = set()
    # Round 1: pick 1 from each difficulty bucket (1 E, 1 M, 1 H = 3)
    for code in ("E", "M", "H"):
        if len(chosen) >= limit:
            break
        if by_code[code]:
            x = by_code[code][0]
            chosen.append(x)
            chosen_ids.add(str(x["id"]).strip())

    # Round 2: if a bucket was empty, top up up to `limit` from remaining genuine passages
    if len(chosen) < limit:
        for code in ("M", "E", "H"):
            for x in by_code[code]:
                if len(chosen) >= limit:
                    break
                pid = str(x["id"]).strip()
                if pid not in chosen_ids:
                    chosen.append(x)
                    chosen_ids.add(pid)

    counts = {"E": 0, "M": 0, "H": 0}
    for x in chosen:
        counts[str(x["difficulty"]).upper()] += 1
    return chosen, counts


def count_existing_lang_passages(day_obj: dict | None, lang_key: str) -> int:
    if not isinstance(day_obj, dict):
        return 0
    lo = day_obj.get(lang_key) or {}
    if not isinstance(lo, dict):
        return 0
    seen = set()
    for b in ("easy", "medium", "hard"):
        bo = lo.get(b) or {}
        if isinstance(bo, dict):
            for p in bo.values():
                if isinstance(p, dict) and p.get("id") and p.get("text"):
                    seen.add(str(p["id"]))
    return len(seen)


def count_day_total(day_obj: dict | None) -> int:
    return count_existing_lang_passages(day_obj, "en") + count_existing_lang_passages(day_obj, "hi")


def fetch_lang_bundle(client: ArPlatformClient, lang_key: str, date_iso: str, per_lang_limit: int,
                      imported_ts: int) -> tuple[dict | None, dict, bool]:
    """Return (bucketed_dict_or_None, report, hit_quota_stop)."""
    info = LANG_MAP[lang_key]
    hit_stop = False
    try:
        listing = client.list_passages(info["id"], date_iso)
    except QuotaOrUnavailableStop as e:
        print(f"  [{date_iso}][{lang_key}] Quota/unavailability stop during list: {e}")
        return None, {"language": lang_key, "date": date_iso, "available": 0, "selected": 0, "counts": {"E": 0, "M": 0, "H": 0}, "stopped": str(e)}, True

    chosen, _ = select_up_to_limit(listing, per_lang_limit)
    if not chosen:
        return None, {"language": lang_key, "date": date_iso, "available": len(listing), "selected": 0, "counts": {"E": 0, "M": 0, "H": 0}}, False

    bucketed = {
        "easy": {}, "medium": {}, "hard": {},
        "meta": {
            "date": date_iso,
            "language": lang_key,
            "layout": info["layout"],
            "total": 0,
            "counts": {"E": 0, "M": 0, "H": 0},
            "importedAt": imported_ts,
        },
    }
    slot_idx = {"easy": 0, "medium": 0, "hard": 0}

    for meta_item in chosen:
        pid = str(meta_item["id"]).strip()
        try:
            detail = meta_item if (meta_item.get("passage_text") or "").strip() else client.fetch_passage_detail(pid)
        except QuotaOrUnavailableStop as e:
            print(f"  [{date_iso}][{lang_key}] Quota/limit reached at id={pid}: {e}")
            hit_stop = True
            break
        except Exception as e:
            print(f"  [{date_iso}][{lang_key}] Transient detail skip id={pid}: {e}")
            continue

        text = " ".join(str(detail.get("passage_text") or "").split())
        if not text:
            continue
        diff = str(detail.get("difficulty") or meta_item.get("difficulty")).strip().upper()
        if diff not in DIFF_BUCKET:
            continue
        bname = DIFF_BUCKET[diff]
        slot_idx[bname] += 1
        slot_key = f"passage{slot_idx[bname]}"
        title = str(detail.get("title") or detail.get("passage_title") or meta_item.get("title") or f"AR Passage {pid}").strip()
        cat = str(detail.get("category") or meta_item.get("category") or "").strip()
        bucketed[bname][slot_key] = {
            "id": pid,
            "title": title,
            "text": text,
            "difficulty": diff,
            "difficultyLabel": DIFF_LABEL[diff],
            "category": cat,
            "wordCount": len(text.split()),
            "charCount": len(text),
            "language": lang_key,
            "layout": info["layout"],
            "sourcePlatform": "artypingplatform.com",
            "passageDate": date_iso,
            "importedAt": imported_ts,
        }
        bucketed["meta"]["counts"][diff] += 1
        bucketed["meta"]["total"] += 1

    rep = {
        "language": lang_key,
        "date": date_iso,
        "available": len(listing),
        "selected": bucketed["meta"]["total"],
        "counts": bucketed["meta"]["counts"],
        "quotaStopped": hit_stop,
    }
    return (bucketed if bucketed["meta"]["total"] > 0 else None), rep, hit_stop


def record_info_note(rtdb: FirebaseRtdb | None, date_iso: str, reason: str, details: dict, webhook_url: str = ""):
    payload = {"date": date_iso, "reason": reason, "details": details, "timestampMs": int(time.time() * 1000)}
    print(f"[INFO] {reason}: {json.dumps(details, ensure_ascii=False)}")
    if rtdb is not None:
        try:
            rtdb.put(f"arTypingAlerts/{date_iso}", payload)
        except Exception as e:
            print(f"[WARN] Could not write arTypingAlerts/{date_iso}: {e}", file=sys.stderr)
    if webhook_url:
        try:
            req = urllib.request.Request(
                webhook_url,
                data=json.dumps({"text": f"AR Typing Sync ({date_iso}): {reason}", "payload": payload}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            urllib.request.urlopen(req, timeout=10).read()
        except Exception as e:
            print(f"[WARN] Alert webhook failed: {e}", file=sys.stderr)


def main() -> int:
    ap = argparse.ArgumentParser(description="AR Typing Free-Tier Daily Importer (-7d..-10d rolling, max 3/lang/day)")
    ap.add_argument("--date", default="", help="Override IST Today YYYY-MM-DD (testing only)")
    ap.add_argument("--web-base", default=os.environ.get("AR_WEB_BASE", "https://www.artypingplatform.com"))
    ap.add_argument("--api-base", default=os.environ.get("AR_API_BASE", "https://artypingplatform-efb5438ddb1b.herokuapp.com/api/v1"))
    ap.add_argument("--firebase-url", default=os.environ.get("FIREBASE_DB_URL", ""))
    ap.add_argument("--firebase-sa", default=os.environ.get("FIREBASE_SERVICE_ACCOUNT_JSON", ""))
    ap.add_argument("--firebase-token", default=os.environ.get("FIREBASE_AUTH_TOKEN", ""))
    ap.add_argument("--per-lang-limit", type=int, default=DEFAULT_PER_LANG_LIMIT, help="Max passages per language per day (default 3)")
    ap.add_argument("--force", action="store_true", help="Re-import even if eligible dates already contain passages")
    ap.add_argument("--dry-run", action="store_true", help="Validate without writing Firebase RTDB")
    ap.add_argument("--retries", type=int, default=3)
    args = ap.parse_args()

    limit = max(1, min(3, args.per_lang_limit))
    today_ist = ist_today_date(args.date)
    today_iso = today_ist.isoformat()
    win_dates = eligible_window_dates(today_ist)  # [-7d, -8d, -9d, -10d]
    imported_ts = int(time.time() * 1000)
    webhook_url = os.environ.get("AR_ALERT_WEBHOOK_URL", "")

    print(f"=== AR Typing Free Sync | Today(IST): {today_iso} | Window(-7d..-10d): {win_dates} | Max/lang: {limit} ===")

    rtdb = None
    if args.firebase_url and not args.dry_run:
        try:
            aparam, aval = get_firebase_auth_param(args.firebase_sa, args.firebase_token)
            rtdb = FirebaseRtdb(args.firebase_url, aparam, aval, retries=args.retries)
        except Exception as e:
            print(f"[INFO] Firebase client init skipped/offline ({e}); exiting cleanly without modifying data.")
            return 0

    existing_dates = {}
    if rtdb is not None:
        try:
            existing_dates = rtdb.get("arTypingDaily/dates") or {}
        except Exception as e:
            print(f"[INFO] Could not read existing arTypingDaily/dates ({e}); preserving data & exiting 0.")
            return 0

    email = os.environ.get("AR_TYPING_EMAIL", "").strip()
    password = os.environ.get("AR_TYPING_PASSWORD", "")
    if not email or not password:
        record_info_note(rtdb, today_iso, "SKIPPED_MISSING_CREDENTIALS",
                         {"hint": "Configure AR_TYPING_EMAIL and AR_TYPING_PASSWORD secrets; old data preserved."}, webhook_url)
        return 0

    client = ArPlatformClient(args.web_base, args.api_base, today_ist, retries=args.retries)
    try:
        user = client.login(email, password)
        print(f"Logged in user_id={user.get('id')} is_subscribed={client.is_subscribed}")
    except Exception as e:
        record_info_note(rtdb, today_iso, "PRESERVED_ON_AUTH_OR_UPSTREAM_ISSUE", {"error": str(e)}, webhook_url)
        return 0

    # Daily rotation: rotate starting index across [0=-7d, 1=-8d, 2=-9d, 3=-10d] OR start at -7d first;
    # here we order missing dates starting from the daily rotated cursor while always filling newer -7d..-10d!
    # Wait: prioritizing newest eligible dates [-7d, -8d, -9d, -10d] ensures Day 1 starts at -7d,
    # Day 2 gets new -7d while yesterday's -7d becomes -8d, etc., and within each date fills EN then HI cleanly.
    cached_en_total = sum(count_existing_lang_passages(existing_dates.get(d), "en") for d in win_dates)
    cached_hi_total = sum(count_existing_lang_passages(existing_dates.get(d), "hi") for d in win_dates)
    lang_order = ("hi", "en") if cached_hi_total < cached_en_total else ("en", "hi")

    merged_updates = {}
    reports = []
    quota_exhausted = False

    for d_iso in win_dates:
        if quota_exhausted:
            break
        cur_day = existing_dates.get(d_iso) if isinstance(existing_dates.get(d_iso), dict) else {}
        day_out = dict(cur_day)
        day_out["date"] = d_iso
        day_out["importedAt"] = imported_ts
        day_out["sourcePlatform"] = "artypingplatform.com"
        day_changed = False

        for lkey in lang_order:
            if quota_exhausted:
                break
            already = count_existing_lang_passages(cur_day, lkey)
            if already >= limit and not args.force:
                print(f"  [{d_iso}][{lkey}] already cached ({already} passages); skipping to save free quota.")
                continue
            bundle, rep, stopped = fetch_lang_bundle(client, lkey, d_iso, limit, imported_ts)
            reports.append(rep)
            print(f"  [{d_iso}][{lkey}] available={rep['available']} selected={rep['selected']} counts={rep['counts']} stopped={stopped}")
            if bundle is not None:
                day_out[lkey] = bundle
                day_changed = True
            if stopped:
                quota_exhausted = True

        if day_changed:
            merged_updates[d_iso] = day_out

    if not merged_updates:
        record_info_note(
            rtdb,
            today_iso,
            "NO_NEW_PASSAGES_OLD_DATA_PRESERVED",
            {"window": win_dates, "quotaExhausted": quota_exhausted, "reports": reports},
            webhook_url,
        )
        print("No new passages imported on this run; existing Firebase data preserved untouched (exiting 0).")
        return 0

    if args.dry_run or rtdb is None:
        print(f"Dry-run complete (fetched dates={list(merged_updates.keys())}, no Firebase write).")
        return 0

    # Verify post-merge 4-day window will have data before pruning dates older than -10d
    win_set = set(win_dates)
    post_dates = {}
    for k, v in existing_dates.items():
        if k in win_set and isinstance(v, dict):
            post_dates[k] = v
    for k, v in merged_updates.items():
        post_dates[k] = v

    total_after_en = sum(count_existing_lang_passages(v, "en") for v in post_dates.values())
    total_after_hi = sum(count_existing_lang_passages(v, "hi") for v in post_dates.values())
    total_after_win = total_after_en + total_after_hi

    run_id = f"stage_{today_iso}_{imported_ts}"
    rtdb.put(f"arTypingDaily/staging/{run_id}", merged_updates)
    staged_check = rtdb.get(f"arTypingDaily/staging/{run_id}")
    if not staged_check:
        record_info_note(rtdb, today_iso, "STAGING_EMPTY_OLD_DATA_PRESERVED", {"reports": reports}, webhook_url)
        return 0

    patch_map = {}
    for d_iso, day_obj in merged_updates.items():
        patch_map[f"dates/{d_iso}"] = day_obj

    deleted_old = []
    if total_after_win > 0 and total_after_en > 0 and total_after_hi > 0:
        for old_key in list(existing_dates.keys()):
            if old_key not in win_set:
                patch_map[f"dates/{old_key}"] = None
                deleted_old.append(old_key)

    patch_map["active"] = {
        "today": today_iso,
        "windowDates": win_dates,
        "timezone": "Asia/Kolkata",
        "updatedAt": imported_ts,
        "perLangLimit": limit,
        "mode": "free-4day-rolling",
        "status": "partial_quota" if quota_exhausted else "ok",
        "reports": reports,
    }
    patch_map[f"staging/{run_id}"] = None

    rtdb.patch("arTypingDaily", patch_map)
    final_dates = rtdb.get("arTypingDaily/dates") or {}
    print(f"Sync succeeded! Updated={sorted(merged_updates.keys())}, active={sorted(final_dates.keys())}, pruned={deleted_old}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
