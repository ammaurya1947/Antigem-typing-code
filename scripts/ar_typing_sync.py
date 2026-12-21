#!/usr/bin/env python3
"""
AR Typing Platform -> Firebase Realtime Database Daily Sync (05:00 AM IST).
Collects up to 6 passages per language (en, hi Mangal Inscript) per IST date:
  - Priority: 2 Easy (E), 2 Medium/Moderate (M), 2 Hard (H) using authentic platform classifications.
  - Fallback policy (default): never fabricates or reclassifies; takes genuine available passages
    up to 6/language/date while reporting any missing difficulty slots. Use --strict-222 to require 2+2+2.
  - Maintains two-day rolling active window in Asia/Kolkata: TODAY and YESTERDAY.
  - Stages payload first and commits atomically via Firebase RTDB multi-path PATCH.
  - Refuses to bypass account subscription or quota gates (is_subscribed == false aborts safely).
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
DIFF_BUCKET = {"E": "easy", "M": "medium", "H": "hard"}
DIFF_LABEL = {"E": "Easy", "M": "Moderate", "H": "Hard"}
LANG_MAP = {
    "en": {"id": 1, "name": "English", "layout": "Standard"},
    "hi": {"id": 3, "name": "Hindi", "layout": "Mangal Inscript"},
}


def b64url(data: bytes) -> str:
    return base64.urlsafe_b64encode(data).rstrip(b"=").decode("ascii")


def ist_today_yesterday(override_today: str = "") -> tuple[str, str]:
    if override_today:
        today_d = datetime.date.fromisoformat(override_today)
    else:
        today_d = datetime.datetime.now(IST).date()
    yesterday_d = today_d - datetime.timedelta(days=1)
    return today_d.isoformat(), yesterday_d.isoformat()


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
            hdrs = {"User-Agent": "TypingMaestro-ARSync/1.0"}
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
            if e.code in (401, 403, 404):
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
    def __init__(self, web_base: str, api_base: str, retries: int = 3):
        self.web_base = web_base.rstrip("/")
        self.api_base = api_base.rstrip("/")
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
        hdr = {"Authorization": f"JWT {self.jwt}"}
        url = f"{self.api_base}/learning/passages/?language={lang_id}&created_at={date_iso}"
        code, res = http_json_with_retry(self.opener, "GET", url, headers=hdr, retries=self.retries)
        if code == 404:
            return []
        if code >= 400:
            raise RuntimeError(f"Passage list HTTP {code} for lang={lang_id} date={date_iso}: {res}")
        if isinstance(res, dict):
            return res.get("results") or []
        return res if isinstance(res, list) else []

    def fetch_passage_detail(self, pid) -> dict:
        hdr = {"Authorization": f"JWT {self.jwt}"}
        url = f"{self.api_base}/learning/passages/?id={urllib.parse.quote(str(pid))}"
        code, res = http_json_with_retry(self.opener, "GET", url, headers=hdr, retries=self.retries)
        if code >= 400:
            raise RuntimeError(f"Passage detail HTTP {code} for id={pid}: {res}")
        item = res[0] if isinstance(res, list) and res else res
        if not isinstance(item, dict):
            raise RuntimeError(f"Unexpected detail payload for id={pid}")
        return item


def select_daily_passages(raw_list: list[dict], strict_222: bool) -> tuple[list[dict], list[str], dict]:
    """
    Strictly preserves original platform difficulty classification (E, M, H).
    Deduplicates by original passage id. Never fabricates or reclassifies.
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
    missing = []
    for code in ("E", "M", "H"):
        avail = by_code[code]
        if len(avail) < 2:
            missing.append(f"{DIFF_BUCKET[code]}:got_{len(avail)}_of_2")
        for x in avail[:2]:
            chosen.append(x)
            chosen_ids.add(str(x["id"]).strip())

    if strict_222 and missing:
        return [], missing, {"E": len(by_code["E"]), "M": len(by_code["M"]), "H": len(by_code["H"])}

    # Authentic fallback (only when strict_222 is False): keep exact original difficulty,
    # fill remaining unused slots on the same date up to 6 total without fabricating.
    if len(chosen) < 6:
        for code in ("M", "E", "H"):
            for x in by_code[code]:
                if len(chosen) >= 6:
                    break
                pid = str(x["id"]).strip()
                if pid not in chosen_ids:
                    chosen.append(x)
                    chosen_ids.add(pid)

    sel_counts = {"E": 0, "M": 0, "H": 0}
    for x in chosen:
        sel_counts[str(x["difficulty"]).upper()] += 1
    return chosen, missing, sel_counts


def build_lang_bundle(client: ArPlatformClient, lang_key: str, date_iso: str, strict_222: bool, imported_ts: int) -> tuple[dict | None, dict]:
    info = LANG_MAP[lang_key]
    listing = client.list_passages(info["id"], date_iso)
    chosen, missing, counts = select_daily_passages(listing, strict_222)
    report = {
        "language": lang_key,
        "date": date_iso,
        "available": len(listing),
        "selected": len(chosen),
        "counts": counts,
        "missing": missing,
    }
    if not chosen:
        return None, report
    if strict_222 and (len(chosen) != 6 or missing):
        return None, report

    bucketed = {"easy": {}, "medium": {}, "hard": {}, "meta": {
        "date": date_iso,
        "language": lang_key,
        "layout": info["layout"],
        "total": 0,
        "counts": {"E": 0, "M": 0, "H": 0},
        "missing": missing,
        "importedAt": imported_ts,
    }}
    slot_idx = {"easy": 0, "medium": 0, "hard": 0}

    for meta_item in chosen:
        pid = str(meta_item["id"]).strip()
        detail = meta_item if (meta_item.get("passage_text") or "").strip() else client.fetch_passage_detail(pid)
        text = " ".join(str(detail.get("passage_text") or "").split())
        if not text:
            raise RuntimeError(f"Empty passage_text for id={pid} ({lang_key} {date_iso})")
        diff = str(detail.get("difficulty") or meta_item.get("difficulty")).strip().upper()
        if diff not in DIFF_BUCKET:
            raise RuntimeError(f"Unexpected difficulty '{diff}' for id={pid}")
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

    return bucketed, report


def extract_ids_from_day(day_obj: dict | None) -> list[str]:
    if not isinstance(day_obj, dict):
        return []
    ids = []
    for lang_key in ("en", "hi"):
        lo = day_obj.get(lang_key) or {}
        if not isinstance(lo, dict):
            continue
        for b in ("easy", "medium", "hard"):
            bo = lo.get(b) or {}
            if isinstance(bo, dict):
                for sk in sorted(bo.keys()):
                    p = bo[sk]
                    if isinstance(p, dict) and p.get("id"):
                        ids.append(f"{lang_key}:{b}:{p['id']}")
    return sorted(ids)


def notify_alert(rtdb: FirebaseRtdb | None, date_iso: str, reason: str, details: dict, webhook_url: str = ""):
    payload = {
        "date": date_iso,
        "reason": reason,
        "details": details,
        "timestampMs": int(time.time() * 1000),
    }
    print(f"[ALERT] {reason}: {json.dumps(details, ensure_ascii=False)}", file=sys.stderr)
    if rtdb is not None:
        try:
            rtdb.put(f"arTypingAlerts/{date_iso}", payload)
        except Exception as e:
            print(f"[WARN] Could not write arTypingAlerts/{date_iso}: {e}", file=sys.stderr)
    if webhook_url:
        try:
            req = urllib.request.Request(
                webhook_url,
                data=json.dumps({"text": f"AR Typing Sync Alert ({date_iso}): {reason}", "payload": payload}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            urllib.request.urlopen(req, timeout=10).read()
        except Exception as e:
            print(f"[WARN] Alert webhook failed: {e}", file=sys.stderr)


def main() -> int:
    ap = argparse.ArgumentParser(description="AR Typing Daily Importer (2-day Asia/Kolkata rotation)")
    ap.add_argument("--date", default="", help="Override IST Today YYYY-MM-DD (testing only)")
    ap.add_argument("--web-base", default=os.environ.get("AR_WEB_BASE", "https://www.artypingplatform.com"))
    ap.add_argument("--api-base", default=os.environ.get("AR_API_BASE", "https://artypingplatform-efb5438ddb1b.herokuapp.com/api/v1"))
    ap.add_argument("--firebase-url", default=os.environ.get("FIREBASE_DB_URL", ""))
    ap.add_argument("--firebase-sa", default=os.environ.get("FIREBASE_SERVICE_ACCOUNT_JSON", ""))
    ap.add_argument("--firebase-token", default=os.environ.get("FIREBASE_AUTH_TOKEN", ""))
    ap.add_argument("--strict-222", action="store_true", help="Require exact 2E+2M+2H per language per date")
    ap.add_argument("--allow-unsubscribed", action="store_true", help="Allow continuing if account is free (testing only)")
    ap.add_argument("--force", action="store_true", help="Re-import even if today's date already exists with same passages")
    ap.add_argument("--dry-run", action="store_true", help="Validate without writing Firebase RTDB")
    ap.add_argument("--retries", type=int, default=3)
    args = ap.parse_args()

    today_ist, yest_ist = ist_today_yesterday(args.date)
    imported_ts = int(time.time() * 1000)
    webhook_url = os.environ.get("AR_ALERT_WEBHOOK_URL", "")
    print(f"=== AR Typing Daily Sync | Timezone: Asia/Kolkata | Today: {today_ist} | Yesterday: {yest_ist} ===")

    rtdb = None
    if args.firebase_url and not args.dry_run:
        aparam, aval = get_firebase_auth_param(args.firebase_sa, args.firebase_token)
        rtdb = FirebaseRtdb(args.firebase_url, aparam, aval, retries=args.retries)

    email = os.environ.get("AR_TYPING_EMAIL", "").strip()
    password = os.environ.get("AR_TYPING_PASSWORD", "")
    if not email or not password:
        notify_alert(rtdb, today_ist, "MISSING_CREDENTIALS", {"hint": "Set AR_TYPING_EMAIL and AR_TYPING_PASSWORD secrets"}, webhook_url)
        return 2

    client = ArPlatformClient(args.web_base, args.api_base, retries=args.retries)
    try:
        user = client.login(email, password)
    except Exception as e:
        notify_alert(rtdb, today_ist, "AUTH_FAILED", {"error": str(e)}, webhook_url)
        return 2

    print(f"Logged in user_id={user.get('id')} is_subscribed={client.is_subscribed}")
    if not client.is_subscribed and not args.allow_unsubscribed:
        notify_alert(
            rtdb,
            today_ist,
            "ACCOUNT_NOT_SUBSCRIBED",
            {
                "message": "Configured account is not subscribed (is_subscribed=false). Platform restricts latest 6 days and enforces a 3 passages/day limit. Existing Firebase passages preserved untouched.",
                "today": today_ist,
                "yesterday": yest_ist,
            },
            webhook_url,
        )
        return 3

    existing_dates = (rtdb.get("arTypingDaily/dates") or {}) if rtdb is not None else {}
    dates_to_sync = [today_ist]
    if yest_ist not in existing_dates:
        dates_to_sync.insert(0, yest_ist)

    built_days = {}
    reports = []
    try:
        for d_iso in dates_to_sync:
            day_obj = {"date": d_iso, "importedAt": imported_ts, "sourcePlatform": "artypingplatform.com"}
            has_any = False
            all_strict_ok = True
            for lkey in ("en", "hi"):
                bundle, rep = build_lang_bundle(client, lkey, d_iso, args.strict_222, imported_ts)
                reports.append(rep)
                print(f"  [{d_iso}][{lkey}] available={rep['available']} selected={rep['selected']} counts={rep['counts']} missing={rep['missing']}")
                if bundle is not None:
                    day_obj[lkey] = bundle
                    has_any = True
                else:
                    all_strict_ok = False
            if not has_any or (args.strict_222 and not all_strict_ok):
                raise RuntimeError(f"Incomplete or missing source passages for {d_iso}: {reports}")
            built_days[d_iso] = day_obj
    except Exception as e:
        notify_alert(rtdb, today_ist, "IMPORT_ABORTED_PRESERVED_EXISTING", {"error": str(e), "reports": reports}, webhook_url)
        return 4

    # Duplicate import prevention
    if not args.force and today_ist in existing_dates:
        cur_ids = extract_ids_from_day(existing_dates.get(today_ist))
        new_ids = extract_ids_from_day(built_days.get(today_ist))
        if cur_ids and cur_ids == new_ids and len(dates_to_sync) == 1:
            print(f"Duplicate import prevented: {today_ist} already active with identical {len(cur_ids)} passage IDs.")
            return 0

    if args.dry_run or rtdb is None:
        print("Dry-run complete (no Firebase write performed).")
        return 0

    # Staged + atomic rotation: NEVER delete yesterday; delete only keys older than yesterday
    run_id = f"stage_{today_ist}_{imported_ts}"
    rtdb.put(f"arTypingDaily/staging/{run_id}", built_days)
    staged_check = rtdb.get(f"arTypingDaily/staging/{run_id}")
    if not staged_check or today_ist not in staged_check:
        raise RuntimeError("Staging verification failed; aborting commit cleanly.")

    patch_map = {}
    for d_iso, day_obj in built_days.items():
        patch_map[f"dates/{d_iso}"] = day_obj

    keep_set = {today_ist, yest_ist}
    deleted_old = []
    for old_key in list(existing_dates.keys()):
        if old_key not in keep_set:
            patch_map[f"dates/{old_key}"] = None
            deleted_old.append(old_key)

    any_missing = any(r["missing"] for r in reports)
    patch_map["active"] = {
        "today": today_ist,
        "yesterday": yest_ist,
        "timezone": "Asia/Kolkata",
        "updatedAt": imported_ts,
        "status": "partial" if any_missing else "ok",
        "reports": reports,
    }
    patch_map[f"staging/{run_id}"] = None

    rtdb.patch("arTypingDaily", patch_map)

    # Post-commit verification: active DB must contain ONLY Today and Yesterday (no older records!)
    final_dates = rtdb.get("arTypingDaily/dates") or {}
    stray = [k for k in final_dates.keys() if k not in keep_set]
    if stray:
        raise RuntimeError(f"Post-commit retention verification failed, stray keys found: {stray}")
    if yest_ist in existing_dates and yest_ist not in final_dates:
        raise RuntimeError(f"CRITICAL: Yesterday ({yest_ist}) missing after sync!")

    print(f"Atomic sync succeeded! Active keys={sorted(final_dates.keys())}, deleted_old={deleted_old}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
