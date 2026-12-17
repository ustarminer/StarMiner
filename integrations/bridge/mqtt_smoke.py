"""Run against an isolated, anonymous loopback broker only."""
import json
import os
import queue
import threading
import time
import unittest
import paho.mqtt.client as paho

os.environ.update(MINER_URL="http://localhost", DEVICE_ID="smoke", MQTT_HOST="127.0.0.1",
                  MQTT_PORT="18885", MQTT_TLS="0", MQTT_USER="", TELEGRAM_TOKEN="", ALLOW_COMMANDS="1")
import bridge as b


class BrokerTest(unittest.TestCase):
    def test_delivery(self):
        received = queue.Queue()
        ready = threading.Event()
        client = paho.Client(paho.CallbackAPIVersion.VERSION2)
        client.on_message = lambda c, u, msg: received.put(msg)
        client.on_subscribe = lambda *args: ready.set()
        for attempt in range(25):
            try:
                client.connect("127.0.0.1", 18885)
                break
            except ConnectionRefusedError:
                time.sleep(0.2)
        client.loop_start()
        self.addCleanup(client.loop_stop)
        self.addCleanup(client.disconnect)
        config = "homeassistant/event/smoke_events/config"
        event = b.TOPIC + "/event"
        control = b.TOPIC + "/command"
        client.subscribe([(config,1),(event,1)])
        self.assertTrue(ready.wait(5))
        client.publish(control,"restart",qos=1,retain=True).wait_for_publish(5)
        b.connect()
        self.addCleanup(b.mqtt.loop_stop)
        self.addCleanup(b.mqtt.disconnect)
        discovery = received.get(timeout=10)
        self.assertEqual(discovery.topic,config)
        self.assertIn("block_found",json.loads(discovery.payload)["event_types"])
        time.sleep(0.5)
        client.publish(control,"pause",qos=1).wait_for_publish(5)
        self.assertEqual(b.commands.get(timeout=5),"pause")
        self.assertTrue(b.commands.empty())

        db = b.db_open(":memory:")
        self.addCleanup(db.close)
        info = dict(bootId=10,candidateCount=0,candidateHeight=42,candidateDifficulty=1,
                    quietActive=False,hashRate=1200,power=20,bestDiff=1)
        b.ingest(db,info,10)
        info["candidateCount"]=1
        b.ingest(db,info,20)
        b.drain(db)
        msg = received.get(timeout=5)
        self.assertEqual(msg.topic,event)
        self.assertEqual(json.loads(msg.payload)["id"],"smoke-block_found-10-1")
        ready.clear()
        client.unsubscribe(event)
        client.subscribe(event,1)
        self.assertTrue(ready.wait(5))
        b.ingest(db,info,30)
        b.drain(db)
        with self.assertRaises(queue.Empty):
            received.get(timeout=1)


if __name__=="__main__":
    unittest.main()
