"""Part data from JLCPCB's public parts pages, cached on disk.

Only LCSC part numbers (and, for the search, a value and package) are sent.
The cache lives in $XDG_CACHE_HOME/compact64-bom (default ~/.cache), one
JSON file per part, and is reused for --max-age days. A part JLCPCB did
not return, or whose Preferred flag the search could not tell, is not
cached, so that a failed request is tried again on the next run.
"""

import http.client
import json
import os
import re
import time
import urllib.request
from datetime import datetime, timezone

DETAIL_URL = ("https://cart.jlcpcb.com/shoppingCart/smtGood/"
              "getComponentDetail?componentCode={code}")
SEARCH_URL = ("https://jlcpcb.com/api/overseas-pcb-order/v1/shoppingCart/"
              "smtGood/selectSmtComponentList/v2")
AGENT = "compact64-bom-audit/1.0"
LCSC = re.compile(r"C\d+")
# Network and protocol failures: URLError and timeouts are OSErrors; a
# connection cut in the middle of a reply is an HTTPException; bad JSON is
# a ValueError.
NET_ERRORS = (OSError, http.client.HTTPException, ValueError)


def cache_dir():
    base = os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache")
    d = os.path.join(base, "compact64-bom")
    os.makedirs(d, exist_ok=True)
    return d


def _get(url):
    req = urllib.request.Request(url, headers={
        "User-Agent": AGENT, "Accept": "application/json"})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def _post(url, body):
    req = urllib.request.Request(url, data=json.dumps(body).encode(), headers={
        "User-Agent": AGENT, "Accept": "application/json",
        "Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def search(keyword, basic_only=False, size=25):
    body = {"currentPage": 1, "pageSize": size, "keyword": keyword,
            "searchSource": "search",
            "componentLibraryType": "base" if basic_only else None,
            "stockFlag": True, "firstSortName": None, "secondSortName": None,
            "componentBrandList": [], "componentSpecificationList": [],
            "componentAttributeList": [], "paramList": []}
    data = (_post(SEARCH_URL, body) or {}).get("data") or {}
    return (data.get("componentPageInfo") or {}).get("list") or []


def normalize(code, data, preferred):
    return {
        "lcsc": code,
        "fetched_at": datetime.now(timezone.utc).isoformat(),
        "mpn": data.get("componentModelEn") or "",
        "manufacturer": data.get("componentBrandEn") or "",
        "description": data.get("describe") or data.get("erpComponentName")
        or "",
        "package": data.get("componentSpecificationEn") or "",
        "category": data.get("firstTypeNameEn") or "",
        "subcategory": data.get("secondTypeNameEn") or "",
        "library_type": data.get("componentLibraryType") or "",
        "preferred": preferred,
        "process": data.get("assemblyProcess") or "",
        "status": data.get("componentStatus"),
        "stock": data.get("stockCount") or 0,
        "attributes": {a.get("attribute_name_en"): a.get("attribute_value_name")
                       for a in data.get("attributes") or []},
        "datasheet": data.get("dataManualUrl") or "",
    }


def fetch(code):
    payload = _get(DETAIL_URL.format(code=code))
    data = (payload or {}).get("data")
    if not data:
        return {"lcsc": code, "missing": True,
                "fetched_at": datetime.now(timezone.utc).isoformat()}
    preferred = False
    try:
        for item in search(code, size=10):
            if str(item.get("componentCode", "")).upper() == code.upper():
                preferred = bool(item.get("preferredComponentFlag"))
    except NET_ERRORS:
        preferred = None  # unknown: a refused or failed search
    return normalize(code, data, preferred)


def detail(code, max_age=30.0, offline=False):
    """Part data for one LCSC number; None if it could not be fetched."""
    if not LCSC.fullmatch(code.upper()):
        return {"lcsc": code, "error": "no valid LCSC number"}
    path = os.path.join(cache_dir(), code.upper() + ".json")
    if os.path.exists(path):
        try:
            d = json.load(open(path))
            age = (datetime.now(timezone.utc) - datetime.fromisoformat(
                d["fetched_at"])).total_seconds() / 86400
            if offline or age <= max_age:
                return d
        except (ValueError, KeyError):
            pass
    if offline:
        return None
    try:
        d = fetch(code)
    except NET_ERRORS as e:
        return {"lcsc": code, "error": str(e) or type(e).__name__}
    if not d.get("missing") and d.get("preferred") is not None:
        with open(path, "w") as f:
            json.dump(d, f, indent=1)
    time.sleep(0.3)
    return d


def is_basic(d):
    return d.get("library_type") == "base"


def fee_free(d):
    """Basic, or Preferred Extended (no setup fee for economic assembly)."""
    return is_basic(d) or bool(d.get("preferred"))
