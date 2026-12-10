#!/usr/bin/env python3
"""Proof of concept, step 1: Microsoft device-code sign-in -> Xbox xHome token -> list consoles.

Standard library only. Flow mirrors unknownskl/xal-node (src/msal.ts), as used by Greenlight:
  1. Device code (login.microsoftonline.com)      -> MSA access + refresh token
  2. user.auth.xboxlive.com /user/authenticate   -> Xbox user token
  3. xsts.auth.xboxlive.com (RP gssv.xboxlive.com) -> GSSV XSTS token
  4. xhome.gssv-play-prod.xboxlive.com /v2/login/user -> gsToken + region baseUri
  5. {baseUri}/v6/servers/home                    -> consoles

Usage:
  xbox_auth.py login      # device-code sign-in (prints a code for microsoft.com/link), then lists consoles
  xbox_auth.py consoles   # reuse/refresh saved tokens and list consoles
"""
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

# Public client ID used by xal-node / Greenlight. Fine for a proof of concept.
CLIENT_ID = "1f907974-e22b-4810-a9de-d9647380c97e"
SCOPE = "xboxlive.signin openid profile offline_access"
TOKEN_FILE = os.path.expanduser("~/.config/tv-xbox/tokens.json")


def http(method, url, body=None, headers=None, form=False):
    headers = dict(headers or {})
    # Python's default "Python-urllib/x.y" User-Agent may be what Azure's gateway
    # rejected (403) on the xHome login; send a plain client name instead.
    headers.setdefault("User-Agent", "tv-xbox-poc/0.1")
    data = None
    if body is not None:
        if form:
            data = urllib.parse.urlencode(body).encode()
            headers.setdefault("Content-Type", "application/x-www-form-urlencoded")
        else:
            data = json.dumps(body).encode()
            headers.setdefault("Content-Type", "application/json")
    req = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            raw = r.read()
            return r.status, (json.loads(raw) if raw else None)
    except urllib.error.HTTPError as e:
        raw = e.read()
        try:
            return e.code, json.loads(raw)
        except ValueError:
            return e.code, raw.decode(errors="replace")


def save_tokens(tokens):
    os.makedirs(os.path.dirname(TOKEN_FILE), mode=0o700, exist_ok=True)
    fd = os.open(TOKEN_FILE, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
    with os.fdopen(fd, "w") as f:
        json.dump(tokens, f, indent=2)


def load_tokens():
    try:
        with open(TOKEN_FILE) as f:
            return json.load(f)
    except FileNotFoundError:
        return None


def device_code_login():
    st, dc = http("POST", "https://login.microsoftonline.com/consumers/oauth2/v2.0/devicecode",
                  {"client_id": CLIENT_ID, "scope": SCOPE}, form=True)
    if st != 200:
        sys.exit(f"Device code request failed ({st}): {dc}")
    print(f"\n>>> Go to {dc['verification_uri']} and enter code: {dc['user_code']}\n", flush=True)
    interval = int(dc.get("interval", 5))
    deadline = time.time() + int(dc.get("expires_in", 900))
    while time.time() < deadline:
        time.sleep(interval)
        st, tok = http("POST", "https://login.microsoftonline.com/consumers/oauth2/v2.0/token",
                       {"grant_type": "urn:ietf:params:oauth:grant-type:device_code",
                        "client_id": CLIENT_ID, "device_code": dc["device_code"]}, form=True)
        if st == 200:
            print("Signed in.", flush=True)
            return tok
        err = tok.get("error") if isinstance(tok, dict) else tok
        if err == "slow_down":
            interval += 5
        elif err != "authorization_pending":
            sys.exit(f"Sign-in failed: {tok}")
    sys.exit("Sign-in timed out.")


def refresh_msa(refresh_token):
    st, tok = http("POST", "https://login.microsoftonline.com/consumers/oauth2/v2.0/token",
                   {"client_id": CLIENT_ID, "grant_type": "refresh_token",
                    "refresh_token": refresh_token, "scope": SCOPE}, form=True)
    if st != 200:
        sys.exit(f"Token refresh failed ({st}): {tok}\nRun 'login' again.")
    return tok


XBL_HEADERS = {"x-xbl-contract-version": "1", "Origin": "https://www.xbox.com",
               "Referer": "https://www.xbox.com/"}


def xbox_tokens(msa_access_token):
    st, user = http("POST", "https://user.auth.xboxlive.com/user/authenticate", {
        "Properties": {"AuthMethod": "RPS", "RpsTicket": "d=" + msa_access_token,
                       "SiteName": "user.auth.xboxlive.com"},
        "RelyingParty": "http://auth.xboxlive.com", "TokenType": "JWT"}, XBL_HEADERS)
    if st != 200:
        sys.exit(f"Xbox user auth failed ({st}): {user}")
    st, gssv = http("POST", "https://xsts.auth.xboxlive.com/xsts/authorize", {
        "Properties": {"SandboxId": "RETAIL", "UserTokens": [user["Token"]]},
        "RelyingParty": "http://gssv.xboxlive.com/", "TokenType": "JWT"}, XBL_HEADERS)
    if st != 200:
        sys.exit(f"XSTS (gssv) failed ({st}): {gssv}")
    st, xhome = http("POST", "https://xhome.gssv-play-prod.xboxlive.com/v2/login/user",
                     {"token": gssv["Token"], "offeringId": "xhome"},
                     {"x-gssv-client": "XboxComBrowser", "Cache-Control": "no-store"})
    if st != 200:
        sys.exit(f"xHome login failed ({st}): {xhome}")
    region = next(r for r in xhome["offeringSettings"]["regions"] if r["isDefault"])
    return {"gsToken": xhome["gsToken"], "baseUri": region["baseUri"], "region": region["name"],
            "expires": time.time() + xhome["durationInSeconds"]}


def get_xhome(force_login=False):
    tokens = None if force_login else load_tokens()
    if tokens and tokens.get("xhome", {}).get("expires", 0) > time.time() + 300:
        return tokens
    if tokens and tokens.get("msa", {}).get("refresh_token"):
        msa = refresh_msa(tokens["msa"]["refresh_token"])
    else:
        msa = device_code_login()
    # Save the sign-in first, so a failure in a later Xbox step doesn't force another login.
    tokens = {"msa": {"refresh_token": msa["refresh_token"]}}
    save_tokens(tokens)
    tokens["xhome"] = xbox_tokens(msa["access_token"])
    save_tokens(tokens)
    return tokens


def get_transfer_token(tokens):
    """Console transfer token ("lpt") sent to a session's /connect endpoint (xal-node getMsalToken)."""
    st, res = http("POST", "https://login.live.com/oauth20_token.srf", {
        "client_id": CLIENT_ID, "grant_type": "refresh_token",
        "refresh_token": tokens["msa"]["refresh_token"],
        "scope": "service::http://Passport.NET/purpose::PURPOSE_XBOX_CLOUD_CONSOLE_TRANSFER_TOKEN"}, form=True)
    if st != 200:
        raise RuntimeError(f"Transfer token request failed ({st}): {res}")
    return res["access_token"]


def list_consoles(xhome):
    st, res = http("GET", xhome["baseUri"].rstrip("/") + "/v6/servers/home",
                   headers={"Authorization": "Bearer " + xhome["gsToken"]})
    if st != 200:
        sys.exit(f"Console list failed ({st}): {res}")
    return res.get("results", [])


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else "consoles"
    if cmd not in ("login", "consoles"):
        sys.exit(__doc__)
    xhome = get_xhome(force_login=(cmd == "login"))["xhome"]
    print(f"xHome region: {xhome['region']} ({xhome['baseUri']})")
    consoles = list_consoles(xhome)
    if not consoles:
        print("No consoles found. Is remote play enabled on the Xbox?")
    for c in consoles:
        print(json.dumps(c, indent=2))


if __name__ == "__main__":
    main()
