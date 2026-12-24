#!/usr/bin/env python3
# Copyright (C) 2026 StarMiner, https://github.com/ustarminer
# Written by SatSmith, https://github.com/satsmith
# SPDX-License-Identifier: GPL-3.0-only
"""Tests the cloud part of the firmware, with a cloud that runs on this computer.

The firmware runs in the emulator, and firmware.sh starts this program next to it. server.py plays the cloud: at
first a friendly one, and then all the others that a miner may meet. Somebody who only pretends to be the cloud.
Somebody who has recorded an old command. A cloud that has been taken over and sends whatever it likes. After each
of them the miner has to be the same as before, with the same settings and the same owner.

What the miner and the cloud say to each other is explained in main/cloud/cloud_protocol.h.

usage: test_cloud.py --certificates FOLDER --log FILE [--web-port N] [--service-port N] [--button-port N] [--output FILE]
"""
import argparse
import base64
import hashlib
import hmac
import json
import os
import re
import socket
import sys
import time
from collections import deque

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', '..', 'device'))

from device_client import Kit, Service, Web, password_hidden, same_settings     # noqa: E402
from server import CONNACK, NAME, PUBLISH, SUBACK, Server, packet, publish      # noqa: E402

LINK = 'https://github.com/login/device'
OWNER = 'octo-cat'
STORED = (b'test-password', b'test-pool-password')     # the passwords in the settings of the emulator, see firmware.sh

# answers of the miner, from main/self_test/errcode.h
OK, BAD_PARAMETER, NOT_ON_THE_LIST, TOO_OLD, SEEN_BEFORE, BAD_SIGNATURE = 0, -2, -5, -6, -7, -406


class Scene:
    """Everybody who has to do with the miner: its owner in front of the web page, the app, and the cloud."""

    def __init__(self, web, service, button, server, log):
        self.web, self.service, self.button, self.server, self.log = web, service, button, server, log
        self.kit = Kit(web, service, emulator=True)
        self.check = self.kit.check
        self.visit = None              # the connection of the miner that is open right now
        self.key = b''                 # what the miner and the app share
        self.offset = None             # the clock of the miner minus the clock of this computer (monotonic, so nobody can set it),
        self.asked_in = None           # and the connection in which it said so
        self.identifier = service.get('/local/product/duid').json.get('duid') or ''
        # The miner answers 30 orders and 30 other questions a minute. This program stays below that.
        self.asked = {'order': deque(maxlen=28), 'question': deque(maxlen=28)}

    # ---- the web page of the miner ---------------------------------------------------------------
    def page(self):
        return self.web.call('GET', '/api/system/cloud').json()

    def press(self, action, **more):
        if action == 'verify':
            more.setdefault('terms', 1)
        return self.web.call('POST', '/api/system/cloud', body=dict(more, action=action)).status

    def until(self, fits, seconds=20):
        """Looks at the page until it shows what we wait for. Returns (page, True when it did)."""
        end = time.time() + seconds
        while True:
            page = self.page()
            if page and fits(page):
                return page, True
            if time.time() > end:
                return page, False
            time.sleep(0.3)

    # ---- the cloud ---------------------------------------------------------------------------------
    def next_visit(self, first, seconds=20):
        """Waits for the miner to come, and for its first message. Returns that message, or None."""
        self.visit = self.server.visit(seconds)
        return self.visit and self.visit.wait(first)

    def online(self, seconds=20, **more):
        """The miner comes to work, and the cloud lets it in. Returns its hello, or None."""
        hello = self.next_visit('hello', seconds)
        if hello is not None:
            self.visit.state(online=True, registered=True, developer=OWNER, **more)
            self.until(lambda page: page.get('online'), 5)
        return hello

    def back_to_work(self):
        """Presses "Connect" and lets the miner in."""
        self.server.use('good')
        self.server.answer = 0
        self.press('connect')
        return self.online() is not None

    def start_over(self):
        """Disconnects and connects. The miner waits longer after every failure, and this wipes the slate clean."""
        self.press('disconnect')
        self.until(lambda page: page.get('mode') == 'off', 5)
        self.server.forget()
        return self.back_to_work()

    def is_well(self):
        """Still connected, still answering, and nothing has started again in between."""
        return not self.visit.over.is_set() and self.ask_clock() is not None

    # ---- the app -------------------------------------------------------------------------------------
    def pace(self, kind):
        times = self.asked[kind]
        if len(times) == times.maxlen and time.time() - times[0] < 61:
            time.sleep(61 - (time.time() - times[0]))
        times.append(time.time())

    def ask_clock(self):
        """The only question that everybody may ask: what does your clock say?"""
        self.pace('question')
        self.visit.send('command', {'cmd': '/api/v1/tick_get', 'tick': 123, 'token': '123'})
        answer = self.visit.wait('result', 5, lambda m: m['path'] == '/api/v1/tick_get')
        if answer is None:
            return None
        self.offset, self.asked_in = answer['tick'] - time.monotonic() * 1000, self.visit
        return answer['tick']

    def clock(self):
        """What the clock of the miner says now. It starts anew with every connection, so the first time somebody has to ask."""
        if self.asked_in is not self.visit:
            self.ask_clock()
        return int(time.monotonic() * 1000 + self.offset) - 50     # a little in the past, never in the future

    def sign(self, cmd, tick, key=None):
        text = '%s%s%d' % (self.identifier, cmd, tick)
        return hmac.new(self.key if key is None else key, text.encode('ascii'), hashlib.sha256).hexdigest()

    def message(self, cmd, param=None, tick=None, token=None):
        tick = self.clock() if tick is None else tick
        message = {'duid': self.identifier, 'cmd': cmd, 'tick': tick, 'token': self.sign(cmd, tick) if token is None else token}
        if param is not None:
            message['param'] = param
        return message

    def order(self, cmd, param=None, kind='order', **more):
        """Sends a command that the owner has signed, and returns what the miner answers (or {})."""
        self.pace(kind)
        message = self.message('/api/v1/' + cmd if cmd[0] != '/' else cmd, param, **more)
        self.visit.send('command', message)
        return self.visit.wait('result', 5, lambda m: m['path'] == message['cmd'] and m['tick'] == message['tick']) or {}

    def refused(self, cmd, param=None, **more):
        return self.order(cmd, param, kind='question', **more).get('code')

    def nobody_answers(self, *messages):
        """Sends the messages under "command". True when the first answer after them is the one to a later question."""
        for message in messages:
            self.visit.send('command', message)
        self.pace('question')
        self.visit.send('command', {'cmd': '/api/v1/tick_get', 'tick': 123, 'token': '123'})
        answer = self.visit.wait('result', 8)
        return answer is not None and answer['path'] == '/api/v1/tick_get'

    # ---- what the emulator tells ----------------------------------------------------------------------
    def read_log(self):
        with open(self.log, encoding='utf-8', errors='replace') as file:
            return file.read()

    def starts(self):
        return self.read_log().count('emulator: start, reason')

    def memory(self):
        """[(free now, the least that was ever free)], internal memory. The firmware writes this down every ten seconds."""
        return [(int(now), int(least)) for now, least in re.findall(r'emulator: memory: internal (\d+), at least (\d+)', self.read_log())]

    def memory_at_rest(self):
        """The free memory while nobody wants anything: the best one of the next three lines."""
        before = len(self.memory())
        while len(self.memory()) < before + 3:
            time.sleep(1)
        return max(now for now, _ in self.memory()[before:])


# ---- a normal life -----------------------------------------------------------------------------------------
def quiet(t):
    """nobody has asked for the cloud, so there is no cloud"""
    page = t.page()
    t.check('the page says that the cloud is off', page.get('mode'),
            page.get('available') is True and page.get('network') is True and page.get('mode') == 'off' and not page.get('on') and
            not page.get('online') and not page.get('developer') and not page.get('inApp'))
    t.press('connect')
    t.press('release')
    t.check('without a developer, "Connect" and "Give up" do nothing', t.page().get('mode'), t.page().get('mode') == 'off')
    t.check('the miner does not call anybody', 'for 8 s', t.server.visit(8) is None and t.server.failures.empty())


def buttons(t):
    """the buttons of the page are for people on the local network"""
    body = {'action': 'verify', 'terms': 1}
    for title, headers in (('a page on the internet', {'Origin': 'https://example.com'}), ('a page without a name', {'Origin': 'null'}),
                           ('a name that leads here', {'Host': 'example.com'}), ('another miner', {'Origin': 'http://192.168.1.50'})):
        reply = t.web.call('POST', '/api/system/cloud', body=body, headers=headers)
        t.check('%s cannot press a button' % title, reply.brief(), reply.status == 403)
    reply = t.web.call('GET', '/api/system/cloud', headers={'Host': 'example.com'})
    t.check('and cannot read the page either', reply.brief(), reply.status == 403)
    for title, raw in (('no action', b'{}'), ('an unknown action', b'{"action":"explode"}'), ('two actions', b'{"action":"verify","action":"cancel"}'),
                       ('an unknown field', b'{"action":"verify","host":"example.com"}'), ('something after the end', b'{"action":"verify"} {}'),
                       ('no JSON', b'action=verify'), ('nothing but brackets', b'[' * 40), ('too long', b'{"action":"verify"' + b' ' * 200 + b'}')):
        reply = t.web.call('POST', '/api/system/cloud', raw=raw)
        t.check('%s: refused' % title, reply.brief(), reply.status == 400)
    reply = t.web.call('POST', '/api/system/cloud', body={'action': 'verify', 'news': False})
    t.check('nobody is verified without the terms of use', reply.brief(), reply.status == 400)
    t.check('nothing has happened', t.page().get('mode'), t.page().get('mode') == 'off' and t.server.visits.empty())


def verify(t):
    """the owner verifies the miner with GitHub"""
    t.press('verify', news=True)
    first = t.next_visit('verify')
    login = t.visit and t.visit.login
    if not login:
        t.check('the miner calls the cloud', 'no', False)
        return
    t.check('it asks for the right server', login.name, login.name == NAME)
    t.check('it logs in with its identifier and a key', '%d and %d characters' % (len(login.identifier), len(login.password)),
            login.identifier == login.user == t.identifier and len(login.identifier) == 64 and re.fullmatch(r'[A-Za-z0-9_-]{43}', login.password) is not None)
    t.check('MQTT 3.1.1, nothing kept at the server, a sign of life every minute', (login.level, login.clean, login.keepalive, login.will),
            (login.level, login.clean, login.keepalive, login.will) == (4, True, 60, False))
    t.check('it listens to two channels, its own', len(t.visit.topics), sorted(t.visit.topics) == [t.visit.topic('command'), t.visit.topic('state')])
    t.check('the first message says what the owner wants', sorted(first or {}),
            first is not None and set(first) == {'protocol', 'firmware', 'news', 'terms'} and first['protocol'] == 1 and first['news'] is True and first['terms'] == 1)

    # The code on the page. A cloud that wants to send the owner somewhere else must not get through.
    for link in ('https://github.com.example.com/login/device', 'http://github.com/login/device', 'https://github.com@example.com/',
                 'https://example.com/?https://github.com/', 'javascript:alert(1)', 'https://github.com/"><script>',
                 'https://github.com/login/oauth/authorize?client_id=another-app', 'https://github.com/example/page'):
        t.visit.state('confirm', link=link, code='WDJB-MJHT', seconds=900)
        page, _ = t.until(lambda p: p.get('code') == 'WDJB-MJHT', 5)
        t.check('the page does not show the link %s' % link.replace('example.com', 'EXAMPLE'), page.get('link') or 'nothing', page.get('link') == '')
        t.visit.state('confirm', link=LINK, code='AAAA-0000', seconds=900)
        t.until(lambda p: p.get('code') == 'AAAA-0000', 5)
    t.visit.state('confirm', link=LINK, code='<b>1</b>', seconds=1e300)
    page, ok = t.until(lambda p: p.get('code') == '', 5)
    t.check('nor a code that is none', (page.get('code'), page.get('seconds')), ok and page.get('seconds') == 0)
    t.visit.state('confirm', link=LINK, code='WDJB-MJHT', seconds=900)
    page, ok = t.until(lambda p: p.get('code') == 'WDJB-MJHT', 5)
    t.check('the real one is on the page', (page.get('mode'), page.get('seconds')),
            ok and page.get('link') == LINK and page.get('mode') == 'verifying' and 880 < page.get('seconds', 0) <= 900)

    old = t.service.get('/api/v1/secret_key').json.get('secret_key')
    t.visit.state('welcome', developer=OWNER)
    t.check('after the welcome the miner says goodbye', '', t.visit.ends())
    hello = t.online()
    t.check('and comes to work with the key that was good', '', hello is not None and t.visit.login.password == login.password)
    if hello is None:
        return
    page = t.page()
    t.check('the page knows the developer', '%s, %s, %s' % (page.get('developer'), page.get('mode'), page.get('result')),
            page.get('online') and page.get('on') and page.get('developer') == OWNER and
            page.get('mode') == 'working' and page.get('result') == '' and not page.get('inApp'))
    new = t.service.get('/api/v1/secret_key').json.get('secret_key')
    t.check('the key for the app is a new one, too', '%d characters' % len(new or ''), bool(new) and new != old and len(base64.b64decode(new)) >= 32)
    t.key = base64.b64decode(new)
    t.check('the hello says what kind of miner it is', '%d facts' % len(hello),
            set(hello) == {'protocol', 'pairing', 'bluetooth', 'firmware', 'sdk', 'model', 'hardware', 'local_ip', 'timezone', 'work_mode',
                           'power_mode', 'pools', 'schedules'} and hello['pairing'] is False and len(hello['pools']) == 2 and
            all(set(pool) == {'url', 'port', 'user', 'tls'} for pool in hello['pools']))
    now = t.ask_clock()
    t.check('a key that somebody has read before the welcome opens nothing', '', now is not None and
            t.refused('led_start', tick=now, token=t.sign('/api/v1/led_start', now, base64.b64decode(old or ''))) == BAD_SIGNATURE)


def reports(t):
    """a miner at work sends a report every few seconds"""
    seen = []
    for _ in range(3):
        report = t.visit.wait('status', 8)
        seen.append((time.time(), report))
    if any(report is None for _, report in seen):
        t.check('three reports', 'missing', False)
        return
    gaps = [b[0] - a[0] for a, b in zip(seen, seen[1:])]
    size = max(len(data) for _, topic, data in t.visit.heard if topic.endswith('/status'))
    t.check('after a change it is quick', ', '.join('%.1f s' % gap for gap in gaps), all(3 < gap < 7 for gap in gaps))
    t.check('a report is small enough for the cloud', '%d bytes' % size, size <= 8192)
    ticks = [report['tick'] for _, report in seen]
    t.check('its clock runs, and has at most 15 digits', '', all(isinstance(tick, int) and tick < 10 ** 15 for tick in ticks) and
            all(abs((b - a) - gap * 1000) < 1500 for a, b, gap in zip(ticks, ticks[1:], gaps)))
    t.check('it does not contain an address on the internet', '', all('wan_ip' not in report for _, report in seen))


def app(t):
    """the app adds the miner, and removes it again"""
    def ask():
        return t.service.http('POST', '/api/v1/bind', body={
            'duid': t.identifier, 'cmd': '/api/v1/bind', 'tick': int(time.time() * 1000),
            'param': {'server_url': 'https://example.com', 'timezone': 'UTC+8'}})

    t.press('disconnect')
    t.until(lambda page: page.get('mode') == 'off', 5)
    t.server.forget()
    ask()
    page, ok = t.until(lambda page: page.get('appWaits'), 5)
    t.check('the owner has switched the cloud off, and an app does not switch it on again', page.get('mode'),
            ok and page.get('mode') == 'off' and not page.get('on') and t.server.visit(5) is None)
    t.check('the button on the page does', '', t.back_to_work() and not t.page().get('appWaits'))

    before = t.visit
    reply = ask()
    t.check('the app asks on the local network, and gets the key for its orders', reply.brief(),
            reply.code == 0 and base64.b64decode(reply.json.get('secret_key') or '') == t.key)
    hello = t.next_visit('hello')
    t.check('the miner says hello again, and that an app is waiting', '', before.ends() and hello is not None and hello['pairing'] is True)
    if hello is None:
        return
    info = t.service.get('/api/v1/info').json
    t.check('the app has to wait until the cloud is ready', info.get('register'), info.get('register') is False)
    t.visit.state(online=True, registered=True, developer=OWNER)
    t.until(lambda page: page.get('online'), 5)
    for _ in range(20):
        info = t.service.get('/api/v1/info').json
        if info.get('register'):
            break
        time.sleep(0.25)
    t.check('then it hears so', info.get('register'), info.get('register') is True and info.get('server_status') == 1)

    def notice(word, there):
        t.pace('question')
        t.visit.send('command', {'cmd': '/mqtt/user/' + word, 'tick': int(time.time()), 'token': '0000', 'param': {}})
        answer = t.visit.wait('result', 5, lambda m: m['path'] == '/mqtt/user/' + word)
        page, ok = t.until(lambda page: page.get('inApp') is there, 5)
        return answer is not None and answer['code'] == OK and ok

    t.check('the cloud says that somebody has added the miner', '', notice('bind', True))
    t.check('the cloud says that somebody has removed it', '', notice('unbind', False))
    t.check('so another app at home may ask for it', '', t.service.get('/api/v1/info').json.get('pair_required') is True)
    t.check('but the word of a cloud does not open Bluetooth for new phones', '', (t.web.info() or {}).get('bindUser') is True)
    t.check('and back in the app', '', notice('bind', True))
    heart = t.message('/api/v1/heart', tick=int(time.time()), token='0000')
    t.visit.wait('status', 20)
    began = time.time()
    t.visit.send('command', heart)
    report = t.visit.wait('status', 8)
    t.check('"are you there?" - the answer is a report, right away', '%.1f s' % (time.time() - began), report is not None and time.time() - began < 4)
    t.check('and nothing else', '', t.nobody_answers(heart))


def orders(t):
    """what the owner can do with the app"""
    start = t.web.info()
    for cmd, param in (('led_start', None), ('led_stop', None), ('reset', None), ('scheduled_get', None), ('power_mode', {'power_mode': 'low'}),
                       ('power_mode', {'power_mode': 'normal'}), ('scheduled', {'scheduleds': [dict.fromkeys(
                           ('on_hour', 'on_min', 'on_sec', 'off_hour', 'off_min', 'off_sec'), 0)]})):
        answer = t.order(cmd, param)
        t.check('%s %s' % (cmd, param or ''), answer.get('code'), answer.get('code') == OK)
    pools = t.order('pools_get').get('pools') or []
    t.check('pools_get, without the passwords', '%d pools' % len(pools), len(pools) >= 2 and all(password_hidden(p.get('passwd')) for p in pools))
    network = t.order('wifi_get')
    t.check('wifi_get, without the password', network.get('code'), network.get('code') == OK and b'test-password' not in json.dumps(network).encode())
    names = ['frequency', 'coreVoltage', 'voltageTuningEnabled']
    param = t.order('config_get', names).get('param')
    t.check('config_get', param, isinstance(param, dict) and set(param) == set(names))
    choices = t.web.call('GET', '/api/system/asic').json()
    low = {'frequency': min(choices.get('frequencyOptions') or [0]), 'coreVoltage': min(choices.get('voltageOptions') or [0])}
    answer = t.order('config_set', low)
    now = t.web.info() or {}
    t.check('config_set: the lowest frequency and voltage of the page', low, answer.get('code') == OK and all(now.get(k) == v for k, v in low.items()))
    back = {'frequency': start['frequency'], 'coreVoltage': start['coreVoltage']}
    t.check('config_set: and back', back, t.order('config_set', back).get('code') == OK)

    # New pools: the owner has to allow that at home first.
    def pool(host, user):
        return {'url': host, 'port': 3333, 'user': user, 'passwd': '*****', 'tls': 0, 'cert': ''}

    def names():
        now = t.web.info() or {}
        return now.get('stratumURL'), now.get('stratumUser'), now.get('fallbackStratumURL')
    mine = [pool(start['stratumURL'], start['stratumUser']), pool(start['fallbackStratumURL'], start['fallbackStratumUser'])]
    mine[0]['port'], mine[1]['port'] = start['stratumPort'], start['fallbackStratumPort']
    new = {'pools': [pool('new.example.org', 'worker.one'), pool('spare.example.org', 'worker.two')]}
    old = names()
    code = t.refused('pools', new)
    page, ok = t.until(lambda page: page.get('poolsAsked'), 5)
    t.check('pools: not allowed, and the page says so', code, code == NOT_ON_THE_LIST and names() == old and ok and page.get('poolsAllowed') is False)
    t.press('allow-pools')
    page, ok = t.until(lambda page: page.get('poolsAllowed'), 5)
    answer = t.order('pools', new)
    t.check('pools: two others, after the owner has allowed it', names(), ok and not page.get('poolsAsked') and page.get('online') and answer.get('code') == OK and
            names() == ('new.example.org', 'worker.one', 'spare.example.org'))
    answer = t.order('pools', {'pools': mine})
    t.check('pools: and back', answer.get('code'), answer.get('code') == OK and names() == old)

    t.kit.check_settings(start)

    # exactly as long as a message can be, and one byte longer
    text = json.dumps(t.message('/api/v1/led_stop')).encode()
    t.pace('order')
    t.visit.send('command', text + b' ' * (4096 - len(text)))
    answer = t.visit.wait('result', 5) or {}
    t.check('a message of 4096 bytes is read', answer.get('code'), answer.get('path') == '/api/v1/led_stop' and answer.get('code') == OK)
    text = json.dumps(t.message('/api/v1/led_stop')).encode()
    t.check('a longer one is not', '', t.nobody_answers(text + b' ' * (4097 - len(text))))


# ---- people who want to give orders -------------------------------------------------------------------------
def signatures(t):
    """without the signature of the owner nothing happens"""
    start = t.web.info()
    now = t.clock()
    right = t.sign('/api/v1/power_off', now)
    for title, token in (('no signature', ''), ('any 64 digits', '0' * 64), ('one digit is wrong', right[:-1] + ('0' if right[-1] != '0' else '1')),
                         ('capital letters', right.upper()), ('too short', right[:62]), ('too long', right + '00'), ('the signature of another command', t.sign('/api/v1/power_on', now)),
                         ('the signature of another moment', t.sign('/api/v1/power_off', now - 1)), ('an empty key', t.sign('/api/v1/power_off', now, b'')),
                         ('not a text', 0), ('a list', [right])):
        code = t.refused('power_off', tick=now, token=token)
        t.check('power_off, %s: refused' % title, code, code == BAD_SIGNATURE)
    for title, away in (('six minutes old', -6 * 60 * 1000), ('from the future', 60 * 1000), ('from the last start', -(now // 2))):
        code = t.refused('power_off', tick=now + away)
        t.check('power_off, a good signature, but %s: refused' % title, code, code == TOO_OLD)
    tick = t.clock()
    first, second = t.order('led_stop', tick=tick).get('code'), t.refused('led_stop', tick=tick)
    t.check('the same order twice: only the first one counts', '%s, %s' % (first, second), (first, second) == (OK, SEEN_BEFORE))
    later = t.clock() + 20 * 1000
    kept = t.message('/api/v1/power_off', tick=later)      # a cloud that lies about the clock could let the owner sign this
    ok = t.start_over() and abs(t.clock() - later) > 10 ** 6
    t.pace('question')
    t.visit.send('command', kept)
    answer = t.visit.wait('result', 5) or {}
    t.check('a signature for a moment that the clock never reaches: every connection has a new clock', answer.get('code'), ok and answer.get('code') == TOO_OLD)
    now = t.clock()
    for title, tick in (('0', 0), ('negative', -5), ('not whole', now + 0.5), ('a text', str(now)), ('far too large', 10 ** 18), ('nothing', None)):
        message = t.message('/api/v1/power_off', tick=now)
        message['tick'] = tick
        t.check('a time that is %s: not even an answer' % title, '', t.nobody_answers(message))
    t.check('the miner is at work as before', '', t.is_well() and t.service.get('/api/v1/heart').json.get('work_mode') != 'sleep' and same_settings(t.web.info(), start))


def forbidden(t):
    """some things cannot be done through the cloud, not even with the signature of the owner"""
    start, starts = t.web.info(), t.starts()
    for cmd, param in (('/api/v1/upgrade', {'url': 'https://example.com/x.bin', 'md5sum': '0' * 32}),
                       ('/api/v1/wifi_config_station', {'ssid': 'other', 'password': 'other-password'}), ('/api/v1/wifi_set', {'ssid': 'other'}),
                       ('/api/v1/secret_key', None), ('/api/v1/bind', {'server_url': 'https://example.com'}), ('/api/v1/time_set', {'UtcTime': 1}),
                       ('/local/miner/reboot', None), ('/local/miner/factory', None), ('/api/v1/info', None), ('/api/v1/power_off/', None),
                       ('/API/v1/power_off', None), ('/api/v1/nothing', None)):
        code = t.refused(cmd, param)
        t.check('%s: not on the list' % cmd, code, code == NOT_ON_THE_LIST)
    t.check('nothing has happened', '', t.is_well() and t.starts() == starts and same_settings(t.web.info(), start) and
            t.service.get('/api/v1/wifi_get').code == 0)


def parameters(t):
    """an order of the owner with parameters that make no sense, or that mean harm"""
    start = t.web.info()
    slot = dict(on_hour=8, on_min=0, on_sec=0, off_hour=20, off_min=0, off_sec=0)
    good = {'url': 'pool.example.org', 'port': 3333, 'user': 'worker', 'passwd': 'x', 'tls': 0}
    for cmd, title, param in (
            ('config_set', 'more than the board can take', {'frequency': 2000}), ('config_set', 'a voltage that burns the chip', {'coreVoltage': 1900}),
            ('config_set', 'zero', {'coreVoltage': 0}), ('config_set', 'below zero', {'frequency': -525}), ('config_set', 'endless', {'frequency': 1e300}),
            ('config_set', 'a text', {'frequency': '525'}), ('config_set', 'half a millivolt', {'coreVoltage': 1150.5}),
            ('config_set', 'another setting', {'stratumURL': 'example.com'}), ('config_set', 'one good, one bad', {'frequency': 525, 'autofanspeed': 0}),
            ('config_set', 'another spelling', {'Frequency': 525}), ('config_set', 'nothing', {}), ('config_set', 'a list', [525]),
            ('config_get', 'a password', ['wifiPass']), ('config_get', 'the same twice', ['frequency', 'frequency']),
            ('pools', 'a quote', {'pools': [dict(good, user='a","x":"b'), good]}), ('pools', 'a new line', {'pools': [dict(good, passwd='a\nb'), good]}),
            ('pools', 'a very long name', {'pools': [dict(good, user='w' * 192), good]}), ('pools', 'a port that does not exist', {'pools': [dict(good, port=65536), good]}),
            ('pools', 'only one', {'pools': [good]}), ('pools', 'no list', {'pools': good}),
            ('scheduled', 'hour 24', {'scheduleds': [dict(slot, off_hour=24)]}),
            ('scheduled', 'seven of them', {'scheduleds': [slot] * 7}), ('scheduled', 'half of it', {'scheduleds': [{'on_hour': 8}]}),
            ('power_mode', 'an unknown one', {'power_mode': 'turbo'}), ('power_mode', 'none', None)):
        code = t.refused(cmd, param)
        t.check('%s, %s: refused' % (cmd, title), code, code == BAD_PARAMETER)
    text = json.dumps(t.message('/api/v1/config_set', {'frequency': 525})).replace('"frequency": 525', '"frequency": 525, "frequency": 9000')
    tick = json.loads(text)['tick']
    t.pace('question')
    t.visit.send('command', text.encode())
    answer = t.visit.wait('result', 5, lambda m: m['tick'] == tick) or {}
    t.check('config_set, the same name with two values: refused', answer.get('code'), answer.get('code') == BAD_PARAMETER)
    schedule = t.service.schedule() or []
    t.check('all settings are as before', '', t.is_well() and same_settings(t.web.info(), start) and not any(any(slot.values()) for slot in schedule))
    good_ones = {'pools': [good, good]}
    code = t.refused('pools', good_ones, token='0' * 64)
    t.check('pools: allowed at home, but somebody else has signed it', code, code == BAD_SIGNATURE and same_settings(t.web.info(), start))


def garbage(t):
    """a cloud that sends nonsense"""
    starts = t.starts()
    good = json.dumps(t.message('/api/v1/power_off')).encode()
    t.check('nonsense in the place of a command: no answer, and no harm', '', t.nobody_answers(
        b'', b'\0', b'{', b'}{', b'null', b'[]', b'"text"', b'\xff' * 200, b'\0' * 4000, b'[' * 4000, b'{"a":' * 700, os.urandom(4000), good[:-1], good + b'x', good + b'\0', good + good,
        b'\0' + good, b'{"cmd":5}', b'{"cmd":null,"tick":1}', b'{"cmd":"' + b'/' * 3000 + b'","tick":1}', b'{"cmd":"\\u0000/api/v1/power_off","tick":1}'))
    order = t.message('/api/v1/power_off')
    order.pop('cmd')
    t.check('an order without a name', '', t.nobody_answers(order))
    good = json.dumps(t.message('/api/v1/power_off')).encode()
    mine = t.visit.topic('command')
    for topic in (mine + '/', mine[:-1], mine.replace(t.identifier, 'A' * 64), 'command', '', mine.upper(), t.visit.topic('status'), t.visit.topic('hello'), '\0' + mine):
        t.visit.raw(publish(topic, good))
    t.check('a good order in the wrong place', '9 topics', t.nobody_answers())
    t.visit.raw(publish(mine, good, retain=True))
    t.check('a good order that has been lying around at the server', '', t.nobody_answers())
    t.visit.raw(publish(mine, good + b' ' * 20000))
    t.check('a message that comes in pieces', '20 kB', t.nobody_answers())
    for state in (b'', b'{', b'[]', b'\0', b'[' * 4000, b'{"online":"no","reason":5,"seconds":"x","link":[],"code":{},"developer":7}', b'{"online":true,"developer":"<img src=x>"}'):
        t.visit.send('state', state)
    t.visit.state(online=True, developer=OWNER)
    page, ok = t.until(lambda page: page.get('online'), 5)
    t.check('nonsense about itself', page.get('developer'), ok and page.get('developer') == OWNER and t.is_well())

    # From here on it is not even MQTT any more. The miner may hang up, but it has to come back by itself.
    for title, data in (('no packets at all', b'\xff' * 300), ('a packet without an end', bytes([PUBLISH << 4, 255, 255, 255, 127]) + b'x' * 100),
                        ('a length that goes on for ever', bytes([PUBLISH << 4]) + b'\xff' * 50), ('a topic that is longer than its packet', packet(PUBLISH, b'\xff\xffabc')),
                        ('an empty packet', packet(PUBLISH)), ('answers to questions that nobody has asked', packet(SUBACK, b'\0\7\0') + packet(CONNACK, b'\0\0') + packet(4, b'\0\7') + packet(6, b'\0\7', 2)),
                        ('random bytes', os.urandom(3000))):
        t.visit.raw(data)
        time.sleep(1)
        gone = t.visit.over.is_set()
        # After a connection that has worked for a while, the miner takes up to a minute: it might not be the only one.
        ok = t.online(70) is not None if gone else t.is_well()
        if not ok and not gone:      # it still waits for the rest of the packet
            t.visit.hang_up()
            gone, ok = True, t.online(70) is not None
        t.check('%s: the miner is %s' % (title, 'back after a new connection' if gone else 'still there'), '', ok)
        if gone:
            t.start_over()
    t.check('it has not started again', '', t.starts() == starts)
    t.check('and the owner still allows the app to change the pools', '', t.page().get('poolsAllowed') is True)
    t.press('lock-pools')
    page, ok = t.until(lambda page: page.get('poolsAllowed') is False, 5)
    code = t.refused('pools', {'pools': [{}, {}]})
    t.check('until they change their mind', code, ok and code == NOT_ON_THE_LIST)


# ---- the cloud says no -----------------------------------------------------------------------------------------
def answers(t):
    """every "no" of the cloud ends in the right place, and none of them costs the owner the key"""
    key = t.visit.login.password
    for reason in ('declined', 'expired', 'no-email', 'taken', 'limit', 'try-later', 'blocked', 'something-new'):
        t.press('verify')
        first = t.next_visit('verify')
        if first is None:
            t.check('a new verification', reason, False)
            t.start_over()
            continue
        fresh = t.visit.login.password
        t.visit.state(reason)
        over = t.visit.ends()
        shown = 'other' if reason == 'something-new' else reason
        page, ok = t.until(lambda page: page.get('result') == shown, 5)
        back = t.online() is not None
        t.check('a new key, and the answer "%s": the old key stays' % reason, page.get('result'), first.get('previous') == key != fresh and over and ok and
                back and t.visit.login.password == key and t.page().get('developer') == OWNER)
        if not back:
            t.start_over()
    t.press('verify')
    first = t.next_visit('verify')
    t.press('cancel')
    t.check('"Cancel" brings the miner back to work', '', first is not None and t.visit.ends() and t.online() is not None and t.visit.login.password == key)

    t.visit.state('something-new')
    page, ok = t.until(lambda page: page.get('reason') == 'other', 5)
    t.visit.state(online=True, registered=True, developer=OWNER)
    _, back = t.until(lambda page: page.get('online'), 5)
    t.check('at work, a word that the miner does not know: it says so, and stays', page.get('reason'), ok and page.get('on') and back and t.is_well())
    for reason in ('elsewhere', 'blocked', 'verify'):
        t.visit.state(reason)
        over = t.visit.ends()
        page, ok = t.until(lambda page: page.get('retry', 0) > 60, 5)
        t.check('at work, "%s": the miner leaves, and does not come back at once' % reason, '%d s' % page.get('retry', 0),
                over and ok and page.get('retry', 0) > 1500 and page.get('on') and page.get('developer') == OWNER and not page.get('online') and
                t.server.visit(3) is None)
        t.check('until the owner wants it', '', t.back_to_work() and t.visit.login.password == key)
    for code, least, most in ((1, 3 * 3600, 6 * 3600), (2, 3 * 3600, 6 * 3600), (3, 60, 120), (4, 3 * 3600, 6 * 3600), (5, 3 * 3600, 6 * 3600)):
        t.server.answer = code
        t.visit.hang_up()
        refused = t.server.visit(15)
        page, ok = t.until(lambda page: page.get('retry', 0) > 30, 5)
        t.check('login refused with code %d: again much later' % code, '%s, %d s' % (page.get('reason'), page.get('retry', 0)),
                refused is not None and ok and least - 5 <= page.get('retry', 0) <= most)
        t.start_over()
    t.server.answer = lambda visit: None
    t.visit.hang_up()
    silent = t.server.visit(15)
    t.check('no answer to the login: the miner does not wait for ever', '', silent is not None and silent.over.wait(90))
    t.start_over()


def impostors(t):
    """somebody else says: I am the cloud"""
    key = t.visit.login.password.encode()
    for title, certificate, old in (('signed by an unknown authority', 'stranger', False), ('signed by itself', 'self-signed', False),
                                    ('a good one, for another server', 'other-name', False), ('a good one, but the encryption of 2006', 'good', True)):
        t.server.use(certificate, old)
        t.visit.hang_up()
        why, _ = t.server.failure(20)
        t.check('a certificate %s: the miner leaves before it says anything' % title, why, why is not None and t.server.visits.empty())
        t.start_over()
    t.server.use(None)
    t.visit.hang_up()
    why, came = t.server.failure(40)
    t.check('no encryption at all: the miner does not say who it is, and not its key', '%d bytes' % len(came),
            why == 'no encryption' and came[:2] == b'\x16\x03' and key not in came and t.identifier.encode() not in came)
    t.check('at the real cloud it is back at work', '', t.start_over())


def new_key(t):
    """the owner makes a new key, because somebody may have copied the old one"""
    old, old_app = t.visit.login.password, t.key
    t.press('verify')
    first = t.next_visit('verify') or {}
    t.check('the miner shows the old key once more, so that the cloud knows it', '', first.get('previous') == old != t.visit.login.password)
    fresh = t.visit.login.password
    t.visit.state('welcome', developer=OWNER)
    ok = t.visit.ends() and t.online() is not None
    t.check('from now on it uses the new one', '', ok and t.visit.login.password == fresh)
    t.key = base64.b64decode(t.service.get('/api/v1/secret_key').json.get('secret_key') or '')
    t.ask_clock()
    t.check('an order that was signed with the old key of the app', '', t.key != old_app and
            t.refused('led_start', tick=(now := t.clock()), token=t.sign('/api/v1/led_start', now, old_app)) == BAD_SIGNATURE)
    t.check('the new one works', '', t.order('led_stop').get('code') == OK)
    page = t.page()
    t.check('the miner is in no app any more', page.get('inApp'), page.get('inApp') is False and page.get('developer') == OWNER)


def restarts(t):
    """asleep, awake, and started again"""
    key = t.visit.login.password
    t.check('sleep', '', t.order('sleep').get('code') == OK and
            t.visit.wait('status', 10, lambda report: report.get('work_mode') == 'sleep') is not None)
    recorded = t.message('/api/v1/power_off')           # signed by the owner, and never used
    before = t.ask_clock()
    t.check('power_on', '', t.order('power_on').get('code') == OK)
    hello = t.online(40)
    t.check('the miner starts again and comes back with its key', '', hello is not None and t.visit.login.password == key)
    if hello is None:
        return
    after = t.ask_clock()
    t.check('its clock begins at another random number', '', abs(after - before) > 10 ** 9)
    t.pace('question')
    t.visit.send('command', recorded)
    answer = t.visit.wait('result', 5) or {}
    t.check('an order from before the start is worth nothing', answer.get('code'), answer.get('code') == TOO_OLD)
    t.check('power_off', '', t.order('power_off').get('code') == OK)
    t.check('power_restart', '', t.order('power_restart').get('code') == OK and t.online(40) is not None and t.visit.login.password == key)


def flood(t):
    """a cloud that never stops talking"""
    t.ask_clock()
    starts, size = t.starts(), len(t.visit.heard)
    slowest = 0
    for n in range(20):
        for m in range(10):
            t.visit.send('command', {'cmd': '/api/v1/tick_get', 'tick': 123, 'token': '123'})
            t.visit.send('command', t.message('/api/v1/scheduled_get', tick=t.clock() - n * 10 - m))
            t.visit.send('command', t.message('/api/v1/power_off', token='0' * 64))
        began = time.time()
        ok = t.page().get('online')
        slowest = max(slowest, time.time() - began) if ok else 99
    time.sleep(3)
    results = [json.loads(data)['path'] for _, topic, data in t.visit.heard[size:] if topic.endswith('/result')]
    orders = results.count('/api/v1/scheduled_get')
    t.check('600 commands: the miner answers a few of them and drops the rest', '%d orders, %d others' % (orders, len(results) - orders),
            0 < orders <= 30 and len(results) - orders <= 30)
    t.check('the web page answers all the time', '%.1f s at most' % slowest, slowest < 5)
    before = t.read_log().count('cloud: online')
    for _ in range(400):
        t.visit.state(online=True, registered=True, developer=OWNER)
    time.sleep(3)
    read = t.read_log().count('cloud: online') - before
    t.check('400 times "you are online": the miner does not read all of that', '%d of them' % read, read <= 120)
    t.check('the connection has survived', '', not t.visit.over.is_set() and t.starts() == starts)


def goodbye(t):
    """a factory reset, and a new owner"""
    key = t.visit.login.password
    t.press('allow-pools')
    t.until(lambda page: page.get('poolsAllowed'), 5)
    starts = t.starts()
    socket.create_connection(('127.0.0.1', t.button), 5).close()
    t.check('the factory reset closes the connection', '', t.visit.over.wait(20))
    page, ok = t.until(lambda page: t.starts() > starts and page.get('available'), 60)
    t.check('the cloud is off, and nobody is the developer', page.get('mode'), ok and page.get('mode') == 'off' and not page.get('on') and not page.get('developer'))
    t.check('and the app may not change the pools any more', page.get('poolsAllowed'), page.get('poolsAllowed') is False)
    t.check('the miner does not call anybody', 'for 8 s', t.server.visit(8) is None)
    t.press('allow-pools')     # the next owner may tick this first, and verify the miner after that
    t.press('verify')
    first = t.next_visit('verify') or {}
    t.check('the next verification shows that it is still the same miner', '', first.get('previous') == key)
    t.visit.state('welcome', developer=OWNER)
    t.check('and it is back', '', t.visit.ends() and t.online() is not None and t.page().get('poolsAllowed') is True)
    # Whoever sells a miner presses the button and pulls the plug, before the cloud has said anything.
    t.press('release')
    t.next_visit('release')
    starts = t.starts()
    t.web.call('POST', '/api/system/restart')
    page, ok = t.until(lambda page: t.starts() > starts and page.get('available'), 60)
    t.check('"Give up this miner", and the power goes off at once: the next start is a silent one', (page.get('mode'), page.get('poolsAllowed')),
            ok and page.get('mode') == 'off' and not page.get('on') and page.get('poolsAllowed') is False and page.get('developer') == OWNER and
            t.server.visit(5) is None)
    t.press('allow-pools')
    t.press('verify')
    t.next_visit('verify')
    t.visit.state('welcome', developer='somebody-else')
    t.check('somebody else verifies the miner: what the last owner has allowed is over', '', t.visit.ends() and t.online() is not None and
            t.page().get('developer') == 'somebody-else' and t.page().get('poolsAllowed') is False)
    t.press('verify')
    t.next_visit('verify')
    t.visit.state('welcome', developer=OWNER)
    t.visit.ends()
    t.online()
    t.press('allow-pools')
    page, ok = t.until(lambda page: page.get('poolsAllowed'), 5)
    t.check('nothing is waiting to be stored', page.get('unsaved'), ok and page.get('unsaved') is False)
    key = t.visit.login.password
    t.press('release')
    t.next_visit('release')
    t.visit.state('blocked')
    over = t.visit.ends()
    page, ok = t.until(lambda page: page.get('mode') == 'off', 5)
    t.check('"Give up this miner", and the cloud says no: the miner is silent all the same', (page.get('mode'), page.get('result')),
            over and ok and not page.get('on') and page.get('result') == 'blocked' and page.get('developer') == OWNER and page.get('poolsAllowed') is False and
            t.server.visit(5) is None)
    t.press('release')
    first = t.next_visit('release')
    t.check('"Give up this miner": one last message, with the key that is good now', first, first == {} and t.visit.login.password == key)
    t.visit.state('released')
    over = t.visit.ends()
    page, ok = t.until(lambda page: page.get('result') == 'released', 5)
    t.check('the miner has forgotten its developer', page.get('developer'), over and ok and page.get('mode') == 'off' and not page.get('on') and not page.get('developer'))
    t.press('verify')
    first = t.next_visit('verify') or {}
    t.check('and its key', sorted(first), 'previous' not in first and 'protocol' in first and t.visit.login.password != key)
    t.press('cancel')
    t.visit.ends()


GROUPS = (quiet, buttons, verify, reports, app, orders, signatures, forbidden, parameters, garbage, answers, impostors, new_key, restarts, flood, goodbye)
ATTACKS = (signatures, restarts)     # from the first one until the second one, nobody is nice to the miner. It does not start again in between.


def after_all(t, at_rest):
    t.kit.group = 'after all'
    keys = {visit.login.password.encode() for visit in t.server.all if visit.login}
    texts = [(topic, data) for visit in t.server.all for _, topic, data in visit.heard]
    t.check('no password in anything that the miner has sent', '%d messages' % len(texts), not any(word in data for word in STORED for _, data in texts))
    t.check('its key is only in the first message of a verification', '%d keys' % len(keys), not any(key in data for key in keys for topic, data in texts if not topic.endswith('/verify')))
    t.check('nothing went to a place of another miner', '', all(topic.startswith('starminer/v1/%s/' % t.identifier) for topic, _ in texts))
    log = t.read_log()
    unused = [int(n) for n in re.findall(r'stack: (\d+) bytes of the task "cloud"', log)]
    t.check('the task "cloud" had enough stack', '%d bytes were never used' % min(unused or [0]), bool(unused) and min(unused) > 1500)
    least = min(least for _, least in t.memory())
    t.check('there was always enough memory', '%d kB at least' % (least // 1024), least > 60000)
    if len(at_rest) == 2:
        t.check('the attacks have not used up any memory', '%d bytes free before them, %d after them' % tuple(at_rest), at_rest[0] - at_rest[1] < 2000)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--certificates', required=True, metavar='FOLDER')
    parser.add_argument('--log', required=True, metavar='FILE', help='what the emulator writes')
    parser.add_argument('--web-port', type=int, default=8080)
    parser.add_argument('--service-port', type=int, default=10800)
    parser.add_argument('--button-port', type=int, default=8081)
    parser.add_argument('--output', metavar='FILE')
    parser.add_argument('--until', metavar='GROUP', help='stop after this group')
    options = parser.parse_args()
    t = Scene(Web('127.0.0.1', options.web_port), Service('127.0.0.1', options.service_port), options.button_port, Server(options.certificates), options.log)
    at_rest = []
    for group in GROUPS:
        t.kit.group = group.__name__.replace('_', ' ')
        print('\n%s: %s' % (t.kit.group, group.__doc__), flush=True)
        began = time.time()
        if group in ATTACKS:
            at_rest.append(t.memory_at_rest())
        try:
            group(t)
        except Exception as error:               # a test that cannot go on is a failure, but not the end
            t.check('the group came to its end', '%s: %s' % (type(error).__name__, error), False)
            t.start_over()
        print('      .. %d s' % (time.time() - began), flush=True)
        if group.__name__ == options.until:
            break
    after_all(t, at_rest)
    failed = [row for row in t.kit.results if row[4] is False]
    print('\n%d passed, %d failed' % (len(t.kit.results) - len(failed), len(failed)))
    for row in failed:
        print(t.kit.line(row))
    if options.output:
        with open(options.output, 'w', encoding='utf-8') as file:
            file.write('\n'.join(t.kit.line(row) for row in t.kit.results) + '\n')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
