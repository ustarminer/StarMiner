"""Optional LAN service. No personal identifiers or printer clients in the miner."""
import hashlib
import json
import math
import os
import queue
import re
import sqlite3
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

env = os.environ.get
BASE = env("MINER_URL", "http://starminer.local").rstrip("/")
DEVICE = env("DEVICE_ID", "starminer")
DB = env("DATABASE", "/data/history.db")
TOPIC = "starminer/" + DEVICE
CONTROL = env("ALLOW_COMMANDS") == "1"
ORIGIN = env("AXEOS_ORIGIN", BASE)
if not re.fullmatch(r"[a-zA-Z0-9_-]{1,48}", DEVICE) or urlsplit(BASE).scheme not in ("https", "http"):
    raise ValueError("Invalid device or URL")
FIELDS = {
    "hashRate": "GH/s", "hashRate_1m": "GH/s", "hashRate_10m": "GH/s", "hashRate_1h": "GH/s",
    "temp": "°C", "vrTemp": "°C", "power": "W", "efficiency": "J/TH", "fanrpm": "rpm",
    "fanspeed": "%", "sharesAccepted": "", "sharesRejected": "", "bestDiff": "",
    "blockFound": "", "actualFrequency": "MHz", "coreVoltageActual": "mV", "errorPercentage": "%",
    "networkDifficulty": "", "uptimeSeconds": "s", "profile": "", "phase": "", "status": "",
    "quiet": "", "poolsUnavailable": "", "update": "", "blockHeight": "", "isUsingFallbackStratum": ""
}
COMMANDS = ("pause", "resume", "restart", "eco", "balanced", "performance", "off", "quiet_on", "quiet_off", "check")
EVENTS = ["block_found", "new_record", "pool_changed", "fault", "recovered", "offline", "online", "update",
          "paused", "pool_unavailable", "thermal_warning", "low_hashrate", "running"]
commands = queue.Queue(16)
latest = {}
mqtt = None


def send(path, data=None, method=None):
    req = urllib.request.Request(path, None if data is None else json.dumps(data).encode(),
                                 {"Content-Type": "application/json", "User-Agent": "StarMiner-Bridge"}, method=method)
    with urllib.request.urlopen(req, timeout=6) as response:
        raw = response.read(1048576)
        return json.loads(raw) if raw else {}


def command(name):
    if name not in COMMANDS:
        raise ValueError("Unsupported command")
    if name == "check":
        r = send("https://api.github.com/repos/maelremrem/StarMiner/releases/latest")
        return r["tag_name"] if re.fullmatch(r"v\d+\.\d+\.\d+", r["tag_name"]) else "unknown"
    if name.startswith("quiet_"):
        send(BASE + "/api/system/controls", {"quiet": int(name == "quiet_on")})
    elif name in ("pause", "resume", "restart"):
        send(BASE + "/api/system/" + name, {})
    else:
        send(BASE + "/api/system", {"autoTune": name}, "PATCH")


def discovery():
    common = {"availability_topic": TOPIC + "/availability",
              "device": {"identifiers": [DEVICE], "name": DEVICE, "manufacturer": "StarMiner",
                         "configuration_url": BASE}}
    for key, unit in FIELDS.items():
        sensor = {"name": key, "state_topic": TOPIC + "/state",
                  "value_template": "{{ value_json." + key + " }}"}
        if unit:
            sensor["unit_of_measurement"] = unit
        yield "sensor", key, common | sensor
    yield "event", "events", common | {"name": "Mining events", "state_topic": TOPIC + "/event",
                                       "event_types": EVENTS}
    if CONTROL:
        for key in COMMANDS:
            yield "button", key, common | {"name": key, "command_topic": TOPIC + "/command",
                                          "payload_press": key}


def publish(kind, value, retain=False):
    if mqtt is not None and mqtt.is_connected():
        data = value if isinstance(value, str) else json.dumps(value, allow_nan=False)
        return mqtt.publish(TOPIC + "/" + kind, data, qos=1, retain=retain)


def connect():
    import paho.mqtt.client as paho
    global mqtt
    mqtt = paho.Client(paho.CallbackAPIVersion.VERSION2, client_id=DEVICE + "-bridge")
    if env("MQTT_USER"):
        mqtt.username_pw_set(env("MQTT_USER"), env("MQTT_PASSWORD"))
    if env("MQTT_TLS") == "1":
        mqtt.tls_set()
    mqtt.will_set(TOPIC + "/availability", "offline", qos=1, retain=True)

    def connected(client, userdata, flags, reason, props):
        if reason.is_failure:
            return
        for kind, key, payload in discovery():
            uid = DEVICE + "_" + key
            topic = "homeassistant/" + kind + "/" + uid + "/config"
            client.publish(topic, json.dumps(payload | {"unique_id": uid}), qos=1, retain=True)
        if not CONTROL:
            for key in COMMANDS:
                client.publish(f"homeassistant/button/{DEVICE}_{key}/config", "", qos=1, retain=True)
        if CONTROL:
            client.subscribe(TOPIC + "/command", qos=0)

    def received(client, userdata, msg):
        if not CONTROL or msg.retain or msg.topic != TOPIC + "/command" or len(msg.payload) > 24:
            return
        name = msg.payload.decode("ascii", "replace")
        if name in COMMANDS and not commands.full():
            commands.put_nowait(name)

    mqtt.on_connect, mqtt.on_message = connected, received
    mqtt.connect_async(env("MQTT_HOST"), int(env("MQTT_PORT", "1883")), 45)
    mqtt.loop_start()


def db_open(path):
    db = sqlite3.connect(path)
    db.executescript("""
        PRAGMA journal_mode=WAL;
        CREATE TABLE IF NOT EXISTS samples(t INTEGER PRIMARY KEY,hash REAL,power REAL,temp REAL,vr REAL);
        CREATE TABLE IF NOT EXISTS events(id TEXT PRIMARY KEY,t INTEGER,payload TEXT,sent INTEGER);
        CREATE TABLE IF NOT EXISTS last(k TEXT PRIMARY KEY,v TEXT);
    """)
    return db


def ingest(db, info, now):
    state = {k: info.get(k, 0) for k in FIELDS}
    at = info.get("autoTune", {})
    boot = int(info["bootId"])
    status = "running"
    if info.get("hardware_fault") or info.get("power_fault") or at.get("phase") == "halted" or info.get("overheat_mode"):
        status = "fault"
    elif info.get("miningPaused"):
        status = "paused"
    elif info.get("poolsUnavailable"):
        status = "pool_unavailable"
    elif state["temp"] >= 65 or state["vrTemp"] >= 85:
        status = "thermal_warning"
    elif state["uptimeSeconds"] >= 300 and state["hashRate_1m"] < 0.7*info.get("expectedHashrate",0):
        status = "low_hashrate"
    state.update(status=status, quiet=bool(info["quietActive"]), profile=at.get("profile", "off"),
                 phase=at.get("phase", "idle"), update=latest.get("update", "unknown"),
                 efficiency=round(1000*state["power"]/state["hashRate"], 3) if state["hashRate"] else 0)
    if any(not math.isfinite(float(state[k])) for k in FIELDS if k not in ("status", "phase", "profile", "update")):
        raise ValueError("Invalid sample")
    old = dict(db.execute("SELECT k,v FROM last"))
    pools = [(p.get("id"), p.get("stratumURL"), p.get("stratumPort"), p.get("stratumUser"))
             for p in (info.get("pools") or [])]
    fingerprint = hashlib.sha256(json.dumps([pools, info.get("primaryPoolIndex"),
                                             info.get("secondaryPoolIndex"), state["isUsingFallbackStratum"]]).encode()).hexdigest()
    count = int(info["candidateCount"])
    prev = int(old["count"]) if old.get("boot") == str(boot) else 0
    events = []
    if count > prev and old:
        for i in range(max(prev+1, count-31), count+1):
            detail = {"count": i, "boot": boot}
            if i == count:
                detail.update(height=info["candidateHeight"], difficulty=info["candidateDifficulty"])
            events.append(("block_found", f"{boot}-{i}", detail))
    if old and int(state["bestDiff"]) > int(old["best"]):
        events.append(("new_record", str(state["bestDiff"]), {"difficulty": state["bestDiff"]}))
    if old and old["pool"] != fingerprint:
        events.append(("pool_changed", str(now), {}))
    if old.get("status", "running") != status:
        kind = "recovered" if old.get("status") == "fault" and status == "running" else status
        events.append((kind, str(now), {"previous":old.get("status","unknown"),
                                       "temp":state["temp"],"vrTemp":state["vrTemp"]}))
    with db:
        for kind, ident, detail in events:
            eid = f"{DEVICE}-{kind}-{ident}"
            payload = dict(event_type=kind, id=eid, timestamp=now, **detail)
            db.execute("INSERT OR IGNORE INTO events VALUES(?,?,?,0)", (eid, now, json.dumps(payload)))
        db.executemany("INSERT OR REPLACE INTO last VALUES(?,?)",
                       {"count": str(count), "boot": str(boot), "best": str(state["bestDiff"]),
                        "pool": fingerprint, "status": status}.items())
        db.execute("INSERT OR REPLACE INTO samples VALUES(?,?,?,?,?)",
                   (now, state["hashRate"], state["power"], state["temp"], state["vrTemp"]))
        db.execute("DELETE FROM samples WHERE t < ?", (now-31*86400,))
        db.execute("DELETE FROM events WHERE t < ?", (now-31*86400,))
    return state


def notify(event):
    token, chat = env("TELEGRAM_TOKEN"), env("TELEGRAM_CHAT")
    if token and chat:
        try:
            send("https://api.telegram.org/bot" + token + "/sendMessage",
                 {"chat_id": chat, "text": DEVICE + " · " + json.dumps(event)})
        except Exception:
            print("Notification failed", flush=True)


def drain(db):
    for eid, payload in db.execute("SELECT id,payload FROM events WHERE sent=0 ORDER BY t LIMIT 8").fetchall():
        if mqtt is not None:
            result = publish("event", payload)
            if result is None:
                break
            result.wait_for_publish(timeout=3)
            if not result.is_published():
                break
        notify(json.loads(payload))
        with db:
            db.execute("UPDATE events SET sent=1 WHERE id=?", (eid,))


def history(db, days, now):
    step = {1:300, 7:1800, 30:7200}[days]
    start = now - days*86400
    points = db.execute("SELECT min(t),avg(hash),avg(power),avg(temp),avg(vr) FROM samples WHERE t>=? GROUP BY t / ? ORDER BY t",
                        (start, step)).fetchall()
    energy = db.execute("""SELECT coalesce(sum(power*dt),0)/3600000,coalesce(sum(dt),0)
        FROM (SELECT power,lead(t) OVER (ORDER BY t)-t dt FROM samples WHERE t>=?) WHERE dt <= 30""",
                        (start,)).fetchone()
    records = [json.loads(row[0]) for row in db.execute("SELECT payload FROM events WHERE t>=? ORDER BY t DESC LIMIT 100",(start,))]
    return dict(points=points,kwh=energy[0],seconds=energy[1],events=records,device=DEVICE)


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/metrics":
            body = "".join(f"starminer_{k} {float(v)}\n" for k,v in latest.items()
                           if isinstance(v,(int,float))).encode()
            mime = "text/plain; version=0.0.4"
        elif self.path in ("/history/1","/history/7","/history/30"):
            db = sqlite3.connect(DB)
            try:
                body = json.dumps(history(db,int(self.path.split("/")[-1]),int(time.time()))).encode()
            finally:
                db.close()
            mime = "application/json"
        else:
            return self.send_error(404)
        self.send_response(200)
        self.send_header("Content-Type",mime)
        self.send_header("Access-Control-Allow-Origin",ORIGIN)
        self.send_header("Cache-Control","no-store")
        self.send_header("Content-Length",str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def main():
    global latest
    db = db_open(DB)
    if env("MQTT_HOST"):
        connect()
    server = ThreadingHTTPServer((env("BIND","127.0.0.1"), 9080), Handler)
    threading.Thread(target=server.serve_forever,daemon=True).start()
    failures = 0
    while True:
        if not commands.empty():
            name = commands.get_nowait()
            try:
                result = command(name)
                if result:
                    latest["update"] = result
                    publish("event", {"event_type":"update","tag":result})
                publish("ack", {"command": name, "accepted": True})
            except Exception:
                publish("ack", {"command":name,"accepted":False})
        try:
            info = send(BASE+"/api/system/info")
            latest = ingest(db,info,int(time.time())) | {"up":1}
            publish("state",latest)
            publish("availability","online",True)
            if failures>=3:
                notify({"event_type":"online"})
                publish("event",{"event_type":"online"})
            failures=0
        except Exception as exc:
            print("Poll failed",type(exc).__name__,flush=True)
            failures+=1
            if failures>=3:
                latest={"up":0}
                if failures==3:
                    notify({"event_type":"offline"})
                    publish("event",{"event_type":"offline"})
                publish("availability","offline",True)
        try:
            drain(db)
        except Exception:
            print("Event delivery pending",flush=True)
        time.sleep(10)


if __name__=="__main__":
    main()
