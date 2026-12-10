#!/usr/bin/env python3
"""Proof of concept, step 2: start an xHome session, connect over WebRTC, save sample video frames.

Protocol follows unknownskl/xbox-xcloud-player (src/lib/stream.ts, player.ts, channel/*) and
Greenlight (packages/desktop/main/helpers/xcloudapi.ts).

Run with the project venv:
  .venv/bin/python xbox_stream.py [--seconds 30] [--out frames/]
Needs tokens from `xbox_auth.py login` first.
"""
import argparse
import asyncio
import ipaddress
import json
import logging
import os
import struct
import sys
import time
import uuid

from aiortc import RTCPeerConnection, RTCRtpReceiver, RTCSessionDescription
from aiortc.sdp import candidate_from_sdp

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import xbox_auth  # noqa: E402

log = logging.getLogger("xbox")

DEVICE_INFO = json.dumps({
    "appInfo": {"env": {"clientAppId": "Microsoft.GamingApp", "clientAppType": "native",
                        "clientAppVersion": "2203.1001.4.0", "clientSdkVersion": "8.5.2",
                        "httpEnvironment": "prod", "sdkInstallId": ""}},
    "dev": {"hw": {"make": "Microsoft", "model": "Surface Pro", "sdktype": "native"},
            "os": {"name": "Windows 11", "ver": "22631.2715", "platform": "desktop"},
            "displayInfo": {"dimensions": {"widthInPixels": 1920, "heightInPixels": 1080},
                            "pixelDensity": {"dpiX": 1, "dpiY": 1}}},
})

SDP_CONFIGURATION = {
    "chatConfiguration": {"bytesPerSample": 2, "expectedClipDurationMs": 20,
                          "format": {"codec": "opus", "container": "webm"},
                          "numChannels": 1, "sampleFrequencyHz": 24000},
    "chat": {"minVersion": 1, "maxVersion": 1},
    "control": {"minVersion": 1, "maxVersion": 3},
    "input": {"minVersion": 1, "maxVersion": 9},
    "message": {"minVersion": 1, "maxVersion": 1},
    "reliableinput": {"minVersion": 9, "maxVersion": 9},
    "unreliableinput": {"minVersion": 9, "maxVersion": 9},
}


class Api:
    """Thin async wrapper over xbox_auth.http for the session REST calls."""

    def __init__(self, xhome):
        self.base = xhome["baseUri"].rstrip("/")
        self.auth = {"Authorization": "Bearer " + xhome["gsToken"], "Accept": "application/json"}

    async def call(self, method, path, body=None, headers=None):
        h = dict(self.auth, **(headers or {}))
        st, res = await asyncio.to_thread(xbox_auth.http, method, self.base + "/" + path.lstrip("/"), body, h)
        log.debug("%s %s -> %s %s", method, path, st, str(res)[:300])
        return st, res

    async def poll_exchange(self, path, timeout=30):
        """GET an /sdp or /ice exchange until it is ready (204 = not yet)."""
        deadline = time.time() + timeout
        while time.time() < deadline:
            st, res = await self.call("GET", path)
            if st == 200 and res:
                return res
            await asyncio.sleep(0.5)
        raise TimeoutError(f"No response on {path}")


def teredo_candidates(cand):
    """Greenlight adds IPv4 host candidates decoded from the console's Teredo address."""
    parts = cand["candidate"].split()
    if len(parts) > 4 and parts[4].startswith("2001"):
        try:
            addr = ipaddress.IPv6Address(parts[4])
        except ValueError:
            return []
        if addr.teredo:
            client = addr.teredo[1]
            port = int(addr.exploded.split(":")[5], 16) ^ 0xFFFF
            return [f"candidate:10 1 UDP 1 {client} 9002 typ host",
                    f"candidate:11 1 UDP 1 {client} {port} typ host"]
    return []


def input_metadata_packet(max_touchpoints=1):
    # u16 reportType (8 = ClientMetadata), u32 sequence, f64 timestamp ms, u8 maxTouchpoints
    return struct.pack("<HIdB", 8, 0, time.monotonic() * 1000, max_touchpoints)


def message(target, content):
    return json.dumps({"type": "Message", "content": json.dumps(content), "id": str(uuid.uuid4()),
                       "target": target, "cv": ""})


class Session:
    def __init__(self, api, server_id, out_dir, seconds):
        self.api, self.server_id, self.out_dir, self.seconds = api, server_id, out_dir, seconds
        self.path = None
        self.pc = RTCPeerConnection()
        self.channels = {}
        self.stats = {"video_frames": 0, "audio_frames": 0, "first_video": None, "size": None}
        self.done = asyncio.Event()

    # ---- REST session lifecycle -------------------------------------------------------
    async def start(self):
        st, res = await self.api.call("POST", "v5/sessions/home/play", {
            "titleId": "", "systemUpdateGroup": "", "clientSessionId": "",
            "settings": {"nanoVersion": "V3;WebrtcTransport.dll", "enableTextToSpeech": False,
                         "highContrast": 0, "locale": "en-GB", "useIceConnection": False,
                         "timezoneOffsetMinutes": 0, "sdkType": "web", "osName": "windows"},
            "serverId": self.server_id, "fallbackRegionNames": []},
            {"X-MS-Device-Info": DEVICE_INFO})
        if st not in (200, 202):
            raise RuntimeError(f"Session start failed ({st}): {res}")
        self.path = res["sessionPath"]
        log.info("Session started: %s", self.path)

    async def wait_provisioned(self, tokens):
        connected = False
        last = None
        for _ in range(120):
            st, res = await self.api.call("GET", self.path + "/state")
            state = (res or {}).get("state") if isinstance(res, dict) else None
            if state != last:
                log.info("Session state: %s", state)
                last = state
            if state == "ReadyToConnect" and not connected:
                lpt = await asyncio.to_thread(xbox_auth.get_transfer_token, tokens)
                st, res2 = await self.api.call("POST", self.path + "/connect", {"userToken": lpt})
                log.info("Sent transfer token -> %s", st)
                connected = True
            elif state == "Provisioned":
                return
            elif state in ("Failed", "Error") or st >= 400:
                raise RuntimeError(f"Session failed: {res}")
            await asyncio.sleep(1)
        raise TimeoutError("Session never reached Provisioned")

    async def keepalive(self):
        while not self.done.is_set():
            await asyncio.sleep(30)
            st, res = await self.api.call("POST", self.path + "/keepalive")
            log.info("Keepalive -> %s %s", st, res)

    async def stop(self):
        await self.pc.close()
        if self.path:
            st, _ = await self.api.call("DELETE", self.path)
            log.info("Session deleted -> %s", st)

    # ---- WebRTC ---------------------------------------------------------------------
    def setup_peer(self):
        for name, proto in (("chat", "chatV1"), ("control", "controlV1"),
                            ("input", "1.0"), ("message", "messageV1")):
            ch = self.pc.createDataChannel(name, ordered=True, protocol=proto)
            self.channels[name] = ch
            ch.on("message", lambda m, n=name: self.on_channel_message(n, m))
        self.channels["message"].on("open", self.on_message_open)

        self.pc.addTransceiver("audio", direction="sendrecv")
        video = self.pc.addTransceiver("video", direction="recvonly")
        codecs = RTCRtpReceiver.getCapabilities("video").codecs
        video.setCodecPreferences([c for c in codecs if c.mimeType == "video/H264"] +
                                  [c for c in codecs if c.mimeType == "video/rtx"])

        @self.pc.on("connectionstatechange")
        async def _state():
            log.info("Peer connection: %s", self.pc.connectionState)
            if self.pc.connectionState in ("failed", "closed"):
                self.done.set()

        @self.pc.on("track")
        def _track(track):
            log.info("Got %s track", track.kind)
            asyncio.ensure_future(self.consume(track))

    async def negotiate(self):
        offer = await self.pc.createOffer()
        await self.pc.setLocalDescription(offer)  # aiortc gathers ICE candidates here
        local = self.pc.localDescription.sdp
        log.debug("Local SDP:\n%s", local)

        await self.api.call("POST", self.path + "/sdp",
                            {"messageType": "offer", "sdp": local, "requestId": "1",
                             "configuration": SDP_CONFIGURATION})
        res = await self.api.poll_exchange(self.path + "/sdp")
        answer = json.loads(res["exchangeResponse"])
        if answer.get("status") not in (None, "success"):
            raise RuntimeError(f"SDP rejected: {answer}")
        log.debug("Remote SDP:\n%s", answer["sdp"])
        await self.pc.setRemoteDescription(RTCSessionDescription(sdp=answer["sdp"], type="answer"))

        # Send our candidates (from the gathered SDP) the way the browser player does.
        cands, mid, idx = [], None, -1
        ufrag = None
        for line in local.splitlines():
            if line.startswith("m="):
                idx += 1
            elif line.startswith("a=mid:"):
                mid = line[6:]
            elif line.startswith("a=ice-ufrag:"):
                ufrag = line[12:]
            elif line.startswith("a=candidate:") and idx == 0:
                cands.append(json.dumps({"candidate": line[2:], "sdpMid": mid,
                                         "sdpMLineIndex": 0, "usernameFragment": ufrag}))
        log.info("Sending %d local ICE candidates", len(cands))
        await self.api.call("POST", self.path + "/ice", {"candidates": cands})
        res = await self.api.poll_exchange(self.path + "/ice")
        remote = json.loads(res["exchangeResponse"])
        log.info("Got %d remote ICE candidates", len(remote))
        for c in remote:
            log.debug("Remote candidate: %s", c)
            if c.get("candidate") in (None, "", "a=end-of-candidates"):
                continue
            for s in teredo_candidates(c) + [c["candidate"]]:
                s = s.removeprefix("a=").removeprefix("candidate:")
                cand = candidate_from_sdp(s)
                cand.sdpMid = c.get("sdpMid") or "0"
                cand.sdpMLineIndex = int(c.get("sdpMLineIndex") or 0)
                await self.pc.addIceCandidate(cand)

    # ---- Data channel protocol --------------------------------------------------------
    def send(self, name, data):
        ch = self.channels[name]
        if ch.readyState == "open":
            ch.send(data)
        else:
            log.warning("Channel %s not open (%s), dropped send", name, ch.readyState)

    def on_message_open(self):
        log.info("Message channel open, sending handshake")
        self.send("message", json.dumps({"type": "Handshake", "version": "messageV1",
                                         "id": str(uuid.uuid4()), "cv": "0"}))

    def on_channel_message(self, name, msg):
        if name == "message":
            data = json.loads(msg)
            log.info("[message] %s %s", data.get("type"), data.get("target", ""))
            log.debug("[message] %s", data)
            if data.get("type") == "HandshakeAck":
                self.after_handshake()
            elif data.get("type") == "TransactionStart" and data.get("target", "").endswith(
                    "serverInitiatedDisconnect"):
                self.send("message", json.dumps({"type": "TransactionComplete", "content": '""',
                                                 "id": data["id"], "cv": ""}))
                self.done.set()
        else:
            preview = msg if isinstance(msg, str) else msg[:32].hex()
            log.info("[%s] %s", name, str(preview)[:200])

    def after_handshake(self):
        log.info("Handshake acknowledged: authorising control channel and sending config")
        self.send("control", json.dumps({"message": "authorizationRequest",
                                         "accessKey": "4BDB3609-C1F1-4195-9B37-FEFF45DA8B8E"}))
        for added in (True, False):
            self.send("control", json.dumps({"message": "gamepadChanged", "gamepadIndex": 0,
                                             "wasAdded": added}))
        self.send("input", input_metadata_packet())
        for target, content in (
            ("/streaming/systemUi/configuration", {"version": [0, 2, 0], "systemUis": []}),
            ("/streaming/properties/clientappinstallidchanged",
             {"clientAppInstallId": str(uuid.uuid4())}),
            ("/streaming/characteristics/orientationchanged", {"orientation": 0}),
            ("/streaming/characteristics/touchinputenabledchanged", {"touchInputEnabled": False}),
            ("/streaming/characteristics/clientdevicecapabilities", {}),
            ("/streaming/characteristics/dimensionschanged",
             {"horizontal": 1920, "vertical": 1080, "preferredWidth": 1920, "preferredHeight": 1080,
              "safeAreaLeft": 0, "safeAreaTop": 0, "safeAreaRight": 1920, "safeAreaBottom": 1080,
              "supportsCustomResolution": True}),
        ):
            self.send("message", message(target, content))
        asyncio.ensure_future(self.keyframe_loop())

    async def keyframe_loop(self):
        while not self.done.is_set():
            self.send("control", json.dumps({"message": "videoKeyframeRequested",
                                             "ifrRequested": True}))
            await asyncio.sleep(5)

    # ---- Media ------------------------------------------------------------------------
    async def consume(self, track):
        next_save = 0.0
        while not self.done.is_set():
            try:
                frame = await track.recv()
            except Exception as e:  # MediaStreamError when the track ends
                log.info("%s track ended: %s", track.kind, e)
                return
            if track.kind == "audio":
                self.stats["audio_frames"] += 1
                continue
            self.stats["video_frames"] += 1
            if self.stats["first_video"] is None:
                self.stats["first_video"] = time.time()
                log.info("First video frame: %dx%d", frame.width, frame.height)
            self.stats["size"] = f"{frame.width}x{frame.height}"
            now = time.time()
            if now >= next_save:
                path = os.path.join(self.out_dir, f"frame_{self.stats['video_frames']:05d}.jpg")
                await asyncio.to_thread(frame.to_image().save, path, quality=85)
                log.info("Saved %s", path)
                next_save = now + 5

    async def run(self, tokens):
        await self.start()
        await self.wait_provisioned(tokens)
        self.setup_peer()
        await self.negotiate()
        ka = asyncio.ensure_future(self.keepalive())
        try:
            await asyncio.wait_for(self.done.wait(), timeout=self.seconds)
        except asyncio.TimeoutError:
            log.info("Capture time (%ds) reached", self.seconds)
        finally:
            ka.cancel()
        s = self.stats
        if s["first_video"]:
            dur = time.time() - s["first_video"]
            log.info("RESULT: %d video frames (%s) in %.1fs = %.1f fps; %d audio frames",
                     s["video_frames"], s["size"], dur, s["video_frames"] / max(dur, 0.1),
                     s["audio_frames"])
        else:
            log.info("RESULT: no video received; %d audio frames", s["audio_frames"])


async def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=30, help="how long to capture after connecting")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "frames"))
    ap.add_argument("--console", help="serverId (default: first console)")
    ap.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()

    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO,
                        format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    if not args.verbose:
        for noisy in ("aioice", "aiortc"):
            logging.getLogger(noisy).setLevel(logging.WARNING)
    os.makedirs(args.out, exist_ok=True)

    tokens = xbox_auth.get_xhome()
    api = Api(tokens["xhome"])
    server_id = args.console or xbox_auth.list_consoles(tokens["xhome"])[0]["serverId"]
    log.info("Using console %s", server_id)

    session = Session(api, server_id, args.out, args.seconds)
    try:
        await session.run(tokens)
    finally:
        await session.stop()


if __name__ == "__main__":
    asyncio.run(main())
