# Copyright (C) 2026 StarMiner, https://github.com/ustarminer
# Written by SatSmith, https://github.com/satsmith
# SPDX-License-Identifier: GPL-3.0-only
"""A cloud for one miner, for the tests.

It speaks the protocol of main/cloud/cloud_protocol.h on a port of this computer, and it says what a test tells
it to say. That includes things that a real cloud never says, because the miner has to cope with those, too.

    Server      waits for the miner. Which certificate it shows, and how it behaves, can be changed at any time.
    Visit       one connection of the miner, from the first byte to the last

It is not a complete MQTT server, only the few packets that this protocol needs (MQTT 3.1.1, chapter 3). Only the
Python standard library is used.
"""
import json
import queue
import select
import socket
import ssl
import struct
import threading
import time
from collections import namedtuple

NAME = 'cloud.test'     # what the miner calls this server; see ../firmware.sh and ../firmware/start/cloud_name.c
TOPIC = 'starminer/v1/'

CONNECT, CONNACK, PUBLISH, PUBACK, SUBSCRIBE, SUBACK, PINGREQ, PINGRESP, DISCONNECT = 1, 2, 3, 4, 8, 9, 12, 13, 14

Login = namedtuple('Login', 'identifier user password clean keepalive will level name')


def packet(kind, body=b'', flags=0):
    """One MQTT packet: the kind, the length in groups of seven bits, and the rest."""
    head, length = bytearray([kind << 4 | flags]), len(body)
    while True:
        length, part = length >> 7, length & 127
        head.append(part | (128 if length else 0))
        if not length:
            return bytes(head) + body


def text(value):
    data = value.encode('utf-8') if isinstance(value, str) else value
    return struct.pack('>H', len(data)) + data


def publish(topic, data, qos=0, retain=False):
    body = text(topic) + (struct.pack('>H', 1) if qos else b'') + data
    return packet(PUBLISH, body, qos << 1 | retain)


class Visit:
    """One connection of the miner. A thread reads what comes, answers the simple things and keeps the messages."""

    def __init__(self, sock, server):
        self.sock, self.server, self.answer = sock, server, server.answer
        self.lock = threading.Lock()          # the encryption takes one direction at a time
        self.login, self.topics = None, []
        self.messages = queue.Queue()         # (name, data as it came)
        self.heard = []                       # all of them: (time, topic, data)
        self.said_goodbye, self.over = threading.Event(), threading.Event()

    # ---- reading -------------------------------------------------------------------------------
    def run(self):
        data = b''
        try:
            while True:
                if not self.sock.pending() and not select.select([self.sock], [], [], 0.1)[0]:
                    continue
                with self.lock:
                    part = self.sock.recv(65536)
                if not part:
                    break
                data = self._take(data + part)
        except (OSError, ValueError):
            pass     # the connection is gone; it does not matter how
        finally:
            self.over.set()
            self.sock.close()
            if not self.login:
                self.server.failures.put(('closed before the login', data))

    def _take(self, data):
        """Takes all complete packets, and returns what is left."""
        while len(data) >= 2:
            length, at = 0, 1
            while at < len(data) and data[at] & 128 and at < 4:
                length |= (data[at] & 127) << 7 * (at - 1)
                at += 1
            if at >= len(data):
                break
            length |= (data[at] & 127) << 7 * (at - 1)
            at += 1
            if len(data) < at + length:
                break
            self._handle(data[0] >> 4, data[0] & 15, data[at:at + length])
            data = data[at + length:]
        return data

    def _handle(self, kind, flags, body):
        if kind == CONNECT:
            self._log_in(body)
        elif kind == SUBSCRIBE:
            topics, rest = [], body[2:]
            while rest:
                size = struct.unpack('>H', rest[:2])[0]
                topics.append(rest[2:2 + size].decode())
                rest = rest[3 + size:]
            self.topics += topics
            self.raw(packet(SUBACK, body[:2] + b'\0' * len(topics)))
        elif kind == PUBLISH:
            size, qos = struct.unpack('>H', body[:2])[0], flags >> 1 & 3
            topic, rest = body[2:2 + size].decode(), body[2 + size:]
            if qos:
                self.raw(packet(PUBACK, rest[:2]))
                rest = rest[2:]
            self.heard.append((time.time(), topic, rest))
            self.messages.put((topic.rsplit('/', 1)[-1], rest))
        elif kind == PINGREQ:
            self.raw(packet(PINGRESP))
        elif kind == DISCONNECT:
            self.said_goodbye.set()

    def _log_in(self, body):
        level, flags, keepalive = body[6], body[7], struct.unpack('>H', body[8:10])[0]
        fields, rest = [], body[10:]
        while rest:
            size = struct.unpack('>H', rest[:2])[0]
            fields.append(rest[2:2 + size].decode())
            rest = rest[2 + size:]
        fields += [''] * 3
        self.login = Login(fields[0], fields[1], fields[2], bool(flags & 2), keepalive, bool(flags & 4), level,
                           getattr(self.sock, 'asked_for', None))
        if callable(self.answer):
            self.answer(self)       # a test wants to do this part itself
        else:
            self.raw(packet(CONNACK, bytes([0, self.answer])))
        self.server.visits.put(self)

    # ---- writing -------------------------------------------------------------------------------
    def raw(self, data):
        try:
            with self.lock:
                self.sock.sendall(data)
            return True
        except (OSError, ValueError):
            return False

    def topic(self, name):
        return TOPIC + self.login.identifier + '/' + name

    def send(self, name, message, **more):
        """message: something for json.dumps, or bytes that go out as they are."""
        data = message if isinstance(message, bytes) else json.dumps(message).encode('utf-8')
        return self.raw(publish(self.topic(name), data, **more))

    def state(self, reason='', online=False, registered=False, **more):
        return self.send('state', dict(more, online=online, registered=registered, reason=reason))

    # ---- waiting -------------------------------------------------------------------------------
    def wait(self, name, seconds=10, fits=lambda message: True):
        """The next message with this name that fits, or None. The ones before it are dropped."""
        until = time.time() + seconds
        while time.time() < until:
            try:
                got, data = self.messages.get(timeout=max(0.01, until - time.time()))
            except queue.Empty:
                break
            if got == name:
                message = json.loads(data)
                if fits(message):
                    return message
        return None

    def ends(self, seconds=10):
        """True when the miner closes the connection, and says goodbye before it does."""
        return self.over.wait(seconds) and self.said_goodbye.is_set()

    def hang_up(self):
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        self.over.wait(2)


class Server:
    def __init__(self, certificates, port=8883):
        self.certificates = certificates
        self.visits = queue.Queue()
        self.failures = queue.Queue()     # connections that did not get as far as a login: (why, what came)
        self.all = []                     # every visit since the start
        self.answer = 0                   # what a login gets: a code of MQTT, or a function
        self.use('good')
        self.socket = socket.create_server(('127.0.0.1', port))
        threading.Thread(target=self._run, daemon=True).start()

    def use(self, certificate, old=False):
        """The name of a certificate (see certificates.sh), or None for a server without any encryption.

        old: a server that only knows the versions of TLS from before 2008."""
        self.context = None
        if certificate:
            context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            path = '%s/%s' % (self.certificates, certificate)
            context.load_cert_chain(path + '.pem', path + '.key')
            context.sni_callback = lambda sock, name, _: setattr(sock, 'asked_for', name)
            if old:
                context.set_ciphers('ALL:@SECLEVEL=0')
                context.minimum_version, context.maximum_version = ssl.TLSVersion.TLSv1, ssl.TLSVersion.TLSv1_1
            self.context = context

    def _run(self):
        while True:
            sock, _ = self.socket.accept()
            threading.Thread(target=self._receive, args=(sock,), daemon=True).start()

    def _receive(self, sock):
        sock.settimeout(10)
        if not self.context:
            came = sock.recv(65536)
            sock.sendall(packet(CONNACK, b'\0\0'))
            try:
                while True:
                    part = sock.recv(65536)
                    if not part:
                        break
                    came += part
            except OSError:
                pass
            sock.close()
            self.failures.put(('no encryption', came))
            return
        try:
            sock = self.context.wrap_socket(sock, server_side=True)
        except (OSError, ssl.SSLError) as error:
            sock.close()
            self.failures.put((getattr(error, 'reason', None) or type(error).__name__, b''))
            return
        visit = Visit(sock, self)
        self.all.append(visit)
        visit.run()

    def visit(self, seconds=15):
        """The next connection that has logged in, or None."""
        try:
            return self.visits.get(timeout=seconds)
        except queue.Empty:
            return None

    def forget(self):
        """Drops the connections that nobody has asked for yet."""
        for waiting in (self.visits, self.failures):
            while not waiting.empty():
                waiting.get()

    def failure(self, seconds=15):
        try:
            return self.failures.get(timeout=seconds)
        except queue.Empty:
            return (None, b'')
